// SPDX-License-Identifier: GPL-2.0-or-later
/* exynos_drm_fbdev.c
 *
 * Copyright (c) 2011 Samsung Electronics Co., Ltd.
 * Authors:
 *	Inki Dae <inki.dae@samsung.com>
 *	Joonyoung Shim <jy0922.shim@samsung.com>
 *	Seung-Woo Kim <sw0312.kim@samsung.com>
 */

#include <asm/cacheflush.h>
#include <asm/io.h>
#include <linux/fb.h>
#include <linux/dma-buf.h>
#include <linux/dma-fence.h>
#include <linux/fdtable.h>
#include <linux/ktime.h>
#include <linux/file.h>
#include <linux/scatterlist.h>
#include <linux/sync_file.h>

#include <drm/drm_crtc_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_prime.h>
#include <drm/exynos_drm.h>

#include "exynos_drm_drv.h"
#include "exynos_drm_fb.h"
#include "exynos_drm_fbdev.h"

#define MAX_CONNECTOR		4

void exynos_fb_copy_xrgb_neon(void *dst, const void *src, size_t len);

/* Cached CPU alias of the DECON scanout buffer; dcache_clean_poc()
 * makes cached blits visible to DECON (dma_alloc_attrs is MT_NORMAL_NC). */
static void *fbdev_cached;
static size_t fbdev_cached_size;

static int exynos_drm_fb_mmap(struct fb_info *info, struct vm_area_struct *vma)
{
	struct drm_fb_helper *helper = info->par;
	struct drm_gem_object *obj = drm_gem_fb_get_obj(helper->fb, 0);

	return drm_gem_prime_mmap(obj, vma);
}

static void exynos_drm_fb_destroy(struct fb_info *info)
{
	struct drm_fb_helper *fb_helper = info->par;
	struct drm_framebuffer *fb = fb_helper->fb;

	drm_fb_helper_fini(fb_helper);

	drm_framebuffer_remove(fb);

	drm_client_release(&fb_helper->client);
	drm_fb_helper_unprepare(fb_helper);
	kfree(fb_helper);
}

/* Samsung's closed hwcomposer issues S3CFB private ioctls on fb0.
 * S3CFB_SET_VSYNC_INT (_IOW('F', 206, __u32)) toggles the vsync interrupt.
 * Our DECON driver keeps the frame IRQ armed for the legacy vsync sysfs, so
 * accept the ioctl and report success instead of ENOTTY (which makes the
 * blob fall back to a bogus 0x0 framebuffer path). */
/* Legacy Samsung S3CFB_WIN_CONFIG layout (decon.h, arm64, MAX_DECON_WIN=7):
 *   struct decon_win_config_data { int fence; int fd_odma;
 *                                  struct decon_win_config config[8]; };
 *   config[0] at byte 8, fd_idma[0] at config+4, src at config+116.
 * The blob in this ROM uses 1416 bytes (8 * 176 + 8); both put the first
 * buffer fd at offset 12. Copy the first BUFFER layer into the console fb. */
/* Byte index of the R, G and B components inside a 32-bit source pixel for
 * enum decon_pixel_format values 0..7 (ARGB, ABGR, RGBA, BGRA, XRGB, XBGR,
 * RGBX, BGRX), named in memory byte order like the Android HAL formats. */
static void exynos_fb_fmt_to_pos(u32 fmt, int *r, int *g, int *b)
{
	static const s8 pos[8][3] = {
		{ 1, 2, 3 },	/* ARGB */
		{ 3, 2, 1 },	/* ABGR */
		{ 0, 1, 2 },	/* RGBA */
		{ 2, 1, 0 },	/* BGRA */
		{ 1, 2, 3 },	/* XRGB */
		{ 3, 2, 1 },	/* XBGR */
		{ 0, 1, 2 },	/* RGBX */
		{ 2, 1, 0 },	/* BGRX */
	};

	if (fmt > 7)
		fmt = 6;
	*r = pos[fmt][0];
	*g = pos[fmt][1];
	*b = pos[fmt][2];
}

/* Convert 32-bit pixels to XRGB8888 (bytes B,G,R,X). len is a multiple of 4. */
static void exynos_fb_copy_convert(void *dst, const void *src, size_t len,
				   int rpos, int gpos, int bpos)
{
	const u32 *s = src;
	u32 *d = dst;
	size_t n = len / 4, k;

	if (bpos == 0 && gpos == 1 && rpos == 2) {
		memcpy(dst, src, len);
		return;
	}

	if (rpos == 0 && gpos == 1 && bpos == 2) {
		/* R,G,B,x -> B,G,R,x: swap bytes 0 and 2 */
		for (k = 0; k < n; k++) {
			u32 v = s[k];

			d[k] = (v & 0xff00ff00) | ((v & 0xff) << 16) |
			       ((v >> 16) & 0xff);
		}
		return;
	}

	/* gtaxl fmt=6: [X,R,G,B] -> [B,G,R,0xff]. Scalar loop measured
	 * ~274ms per 9.2MB frame; NEON helper is in a separate TU
	 * compiled with FPSIMD enabled. */
	if (rpos == 1 && gpos == 2 && bpos == 3 &&
	    IS_ENABLED(CONFIG_KERNEL_MODE_NEON)) {
		exynos_fb_copy_xrgb_neon(dst, src, len);
		return;
	}

	for (k = 0; k < n; k++) {
		u32 v = s[k];

		d[k] = ((v >> (8 * bpos)) & 0xff) |
		       (((v >> (8 * gpos)) & 0xff) << 8) |
		       (((v >> (8 * rpos)) & 0xff) << 16) | 0xff000000;
	}
}

static int exynos_fb_win_config(struct fb_info *info, void __user *arg)
{
	struct dma_buf *dmabuf;
	struct iosys_map map;
	size_t copy;
	int fd, in_fence_fd, out_fd, ret = 0;
	struct dma_fence *in_fence, *out_fence;
	struct sync_file *sync_file;
	int rpos, gpos, bpos;
	u32 w, h, fmt;
	u8 cfg[1416];
	/* TEMP D18: split the per-frame ioctl time */
	static u64 t_prev_exit;
	static unsigned int t_n;
	u64 t0 = ktime_get_ns(), t1, t2, t2a, t2b, t2c, t3, t4;

	if (copy_from_user(cfg, arg, sizeof(cfg)))
		return -EFAULT;

	/* config[0].state: 0=disabled 1=color 2=buffer 3=update */
	if (cfg[8] != 2)
		return 0;

	/* The closed hwcomposer's win_config layout differs from stock decon.h:
	 * the live dmabuf fd is at byte 16 (fd12 is always 0). */
	in_fence_fd = *(int *)&cfg[0];
	if (in_fence_fd >= 0) {
		in_fence = sync_file_get_fence(in_fence_fd);
		if (in_fence) {
			dma_fence_wait(in_fence, false);
			dma_fence_put(in_fence);
		}
	}

	t1 = ktime_get_ns();
	fd = *(int *)&cfg[16];
	if (fd < 0)
		return 0;

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	/* Use the CPU vmap of the dma-buf pages, not dma_buf_attach() +
	 * dma_buf_map_attachment(): the latter runs dma_map_sgtable()/unmap on a
	 * buffer already used by the display pipeline, and the cache sync in
	 * dma_direct_unmap_sg() faults on an invalid sg_dma_address()
	 * (dcache_inval_poc_nosync at ffffffffc0000000 -> oops=panic reboot).
	 *
	 * begin/end_cpu_access() must be called WHILE the vmap is active:
	 * system_heap invalidates/flushes the vmap range only when
	 * buffer->vmap_cnt > 0. Otherwise stale CPU cache lines survive
	 * suspend/resume and show up as corrupted colours.
	 */
	ret = dma_buf_vmap(dmabuf, &map);
	if (ret)
		goto out_buf;

	ret = dma_buf_begin_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
	if (ret)
		goto out_vunmap;
	t2 = ktime_get_ns();

	/* config[0].src.w/h @ config[0]+116+8 = byte 132 (decon_frame.x,y,w,h) */
	w = *(u32 *)&cfg[132];
	h = *(u32 *)&cfg[136];
	if (!w || !h || w > info->var.xres || h > info->var.yres) {
		w = info->var.xres;
		h = info->var.yres;
	}

	/* config[0].format (enum decon_pixel_format) sits at byte 44 of this
	 * blob's layout. The fbdev/DRM scanout buffer is XRGB8888 (memory
	 * bytes B,G,R,X); the composer hands us 32-bit RGB in the byte order
	 * named by the format, so convert while copying (a raw memcpy swaps
	 * red and blue). Unknown values keep the order the composer is
	 * observed to use (R,G,B,x). */
	/* The composer always hands us 32-bit RGBX (verified: fmt=6 in every
	 * sampled frame, and the R/G/B<->X swap produces the correct colours).
	 * cfg[44] was observed to read differently on some post-resume frames,
	 * which made the swap flip randomly (teal -> yellow -> magenta). Pin
	 * the known-good layout instead of trusting that volatile field. */
	fmt = 6;
	exynos_fb_fmt_to_pos(fmt, &rpos, &gpos, &bpos);

	copy = min_t(size_t, (size_t)w * h * 4, info->screen_size);
	copy = min_t(size_t, copy, dmabuf->size);
	t2a = ktime_get_ns();
	exynos_fb_copy_convert(info->screen_buffer, map.vaddr, copy,
			       rpos, gpos, bpos);
	t2b = ktime_get_ns();
	/* Flush cached CPU alias so DECON scanout sees the new frame. */
	if (fbdev_cached && fbdev_cached_size)
		dcache_clean_poc((unsigned long)fbdev_cached,
				 (unsigned long)fbdev_cached + fbdev_cached_size);
	t2c = ktime_get_ns();

	t3 = ktime_get_ns();
	dma_buf_end_cpu_access(dmabuf, DMA_BIDIRECTIONAL);
out_vunmap:
	dma_buf_vunmap(dmabuf, &map);
	t4 = ktime_get_ns();
out_buf:
	dma_buf_put(dmabuf);
	if (ret)
		return ret;

	/* Stock decon_set_win_config() returns a display release fence in
	 * win_data->fence; Samsung's closed hwcomposer waits on it before
	 * submitting the next frame. Our blit is synchronous into the fbdev
	 * scanout buffer, so a signaled stub fence is sufficient. */
	out_fence = exynos_decon_get_vsync_fence();
	sync_file = sync_file_create(out_fence ? out_fence : dma_fence_get_stub());
	if (out_fence)
		dma_fence_put(out_fence);
	if (!sync_file)
		return -ENOMEM;
	out_fd = get_unused_fd_flags(O_CLOEXEC);
	if (out_fd < 0) {
		fput(sync_file->file);
		return out_fd;
	}
	fd_install(out_fd, sync_file->file);
	if (copy_to_user(arg, &out_fd, sizeof(out_fd))) {
		close_fd(out_fd);
		return -EFAULT;
	}

	/* TEMP D18: every 8th frame (all frames if one is slow) */
	{
		u64 t5 = ktime_get_ns();

		if (!(t_n++ % 8) || t5 - t0 > 50000000ULL)
			pr_info("gtaxl-d18: gap %llu us | infence %llu us | vmap+begin %llu us | copy+end %llu us | vunmap %llu us | after %llu us | TOTAL %llu us | D19 copy_only %llu us sync_only %llu us bytes %zu\n",
				t_prev_exit ? (t0 - t_prev_exit) / 1000 : 0,
				(t1 - t0) / 1000, (t2 - t1) / 1000,
				(t3 - t2) / 1000, (t4 - t3) / 1000,
				(t5 - t4) / 1000, (t5 - t0) / 1000,
				(t2b - t2a) / 1000, (t2c - t2b) / 1000, copy);
		t_prev_exit = t5;
	}
	return 0;
}

static int exynos_drm_fb_ioctl(struct fb_info *info, unsigned int cmd,
			      unsigned long arg)
{
	switch (cmd) {
	case 0x400446ce: { /* S3CFB_SET_VSYNC_INT */
		u32 active;
		if (copy_from_user(&active, (void __user *)arg, sizeof(active)))
			return -EFAULT;
		exynos_decon_set_vsync_int(!!active);
		return 0;
	}
	default:
		/* S3CFB_WIN_CONFIG (_IOW('F', 209, ...)): Samsung's hwcomposer
		 * hands the composed framebuffer to DECON as a dma-buf fd. fbdev
		 * emulation cannot program DECON overlay windows, so import that
		 * buffer and blit it into the fbdev console buffer, which is the
		 * DRM framebuffer the DECON scanout actually reads. Without this the
		 * panel stays black even though SurfaceFlinger renders correctly. */
		if (_IOC_TYPE(cmd) == 'F' && _IOC_NR(cmd) == 209)
			return exynos_fb_win_config(info, (void __user *)arg);
		return drm_fb_helper_ioctl(info, cmd, arg);
	}
}

static const struct fb_ops exynos_drm_fb_ops = {
	.owner		= THIS_MODULE,
	__FB_DEFAULT_DMAMEM_OPS_RDWR,
	DRM_FB_HELPER_DEFAULT_OPS,
	__FB_DEFAULT_DMAMEM_OPS_DRAW,
	.fb_mmap        = exynos_drm_fb_mmap,
	.fb_ioctl       = exynos_drm_fb_ioctl,
	.fb_destroy	= exynos_drm_fb_destroy,
};

static int exynos_drm_fbdev_update(struct drm_fb_helper *helper,
				   struct drm_fb_helper_surface_size *sizes,
				   struct exynos_drm_gem *exynos_gem)
{
	struct fb_info *fbi;
	struct drm_framebuffer *fb = helper->fb;
	unsigned int size = fb->width * fb->height * fb->format->cpp[0];
	unsigned long offset;

	fbi = drm_fb_helper_alloc_info(helper);
	if (IS_ERR(fbi)) {
		DRM_DEV_ERROR(to_dma_dev(helper->dev),
			      "failed to allocate fb info.\n");
		return PTR_ERR(fbi);
	}

	fbi->fbops = &exynos_drm_fb_ops;

	drm_fb_helper_fill_info(fbi, helper, sizes);

	offset = fbi->var.xoffset * fb->format->cpp[0];
	offset += fbi->var.yoffset * fb->pitches[0];

	fbi->flags |= FBINFO_VIRTFB;
	fbi->screen_buffer = fbdev_cached + offset;
	fbi->screen_size = size;
	fbi->fix.smem_len = size;

	return 0;
}

static const struct drm_fb_helper_funcs exynos_drm_fbdev_helper_funcs = {
};

int exynos_drm_fbdev_driver_fbdev_probe(struct drm_fb_helper *helper,
					struct drm_fb_helper_surface_size *sizes)
{
	struct exynos_drm_gem *exynos_gem;
	struct drm_device *dev = helper->dev;
	struct drm_mode_fb_cmd2 mode_cmd = { 0 };
	unsigned long size;
	int ret;

	DRM_DEV_DEBUG_KMS(dev->dev,
			  "surface width(%d), height(%d) and bpp(%d\n",
			  sizes->surface_width, sizes->surface_height,
			  sizes->surface_bpp);

	mode_cmd.width = sizes->surface_width;
	mode_cmd.height = sizes->surface_height;
	mode_cmd.pitches[0] = sizes->surface_width * (sizes->surface_bpp >> 3);
	mode_cmd.pixel_format = drm_mode_legacy_fb_format(sizes->surface_bpp,
							  sizes->surface_depth);

	size = mode_cmd.pitches[0] * mode_cmd.height;

	exynos_gem = exynos_drm_gem_create(dev, EXYNOS_BO_WC, size, true);
	if (IS_ERR(exynos_gem))
		return PTR_ERR(exynos_gem);
	/* dma_alloc_attrs maps MT_NORMAL_NC on arm64 regardless of
	 * EXYNOS_BO_WC, so CPU blits ran at ~34MB/s (272ms/frame).
	 * Map a cached alias and flush to PoC before DECON scanout. */
	fbdev_cached = __ioremap_prot(exynos_gem->dma_addr, size, PAGE_KERNEL);
	if (!fbdev_cached) {
		ret = -ENOMEM;
		goto err_destroy_gem;
	}
	fbdev_cached_size = size;

	helper->fb =
		exynos_drm_framebuffer_init(dev,
					    drm_get_format_info(dev, mode_cmd.pixel_format,
								mode_cmd.modifier[0]),
					    &mode_cmd, &exynos_gem, 1);
	if (IS_ERR(helper->fb)) {
		DRM_DEV_ERROR(dev->dev, "failed to create drm framebuffer.\n");
		ret = PTR_ERR(helper->fb);
		goto err_destroy_gem;
	}
	helper->funcs = &exynos_drm_fbdev_helper_funcs;

	ret = exynos_drm_fbdev_update(helper, sizes, exynos_gem);
	if (ret < 0)
		goto err_destroy_framebuffer;

	return 0;

err_destroy_framebuffer:
	drm_framebuffer_cleanup(helper->fb);
	helper->fb = NULL;
err_destroy_gem:
	exynos_drm_gem_destroy(exynos_gem);
	return ret;
}
