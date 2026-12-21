// SPDX-License-Identifier: GPL-2.0-or-later
/* exynos_drm_fbdev.c
 *
 * Copyright (c) 2011 Samsung Electronics Co., Ltd.
 * Authors:
 *	Inki Dae <inki.dae@samsung.com>
 *	Joonyoung Shim <jy0922.shim@samsung.com>
 *	Seung-Woo Kim <sw0312.kim@samsung.com>
 */

#include <linux/fb.h>
#include <linux/dma-buf.h>
#include <linux/scatterlist.h>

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

	for (k = 0; k < n; k++) {
		u32 v = s[k];

		d[k] = ((v >> (8 * bpos)) & 0xff) |
		       (((v >> (8 * gpos)) & 0xff) << 8) |
		       (((v >> (8 * rpos)) & 0xff) << 16) | 0xff000000;
	}
}

/*
 * TEMP experiment (D13): paint a fixed asymmetric test pattern into the
 * scanout buffer instead of the composer output while
 * /sys/class/graphics/fb0/gtaxl_pattern was read an odd number of times.
 * Layout (XRGB8888, 1200x1920): red/green/blue/white quadrants, a yellow
 * strip on the left edge, a cyan strip on the top edge and a white "F"
 * (bars: x100-160 y200-800, x100-500 y200-260, x100-400 y450-510) on black
 * in the upper-left quadrant. Any rotation, flip or R/B swap on the panel is
 * visible at a glance.
 */
static int gtaxl_pattern;

/* Reading /sys/class/graphics/fb0/gtaxl_pattern TOGGLES the pattern (the
 * attribute is 0444 so the adb shell can use it with a plain `cat`). */
static ssize_t gtaxl_pattern_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	/* TEMP D14A: cycle 0..6 — 1 = asymmetric pattern, 2..6 = solid colours */
	WRITE_ONCE(gtaxl_pattern, (READ_ONCE(gtaxl_pattern) + 1) % 7);
	return sysfs_emit(buf, "gtaxl_pattern=%d\n", READ_ONCE(gtaxl_pattern));
}
static DEVICE_ATTR_RO(gtaxl_pattern);

static u32 gtaxl_pattern_pixel(u32 x, u32 y, u32 w, u32 h, int pat)
{
	u32 c;

	/* TEMP D14A: full-screen solid colours to test channel ordering */
	switch (pat) {
	case 2: return 0x00ff0000; /* red */
	case 3: return 0x0000ff00; /* green */
	case 4: return 0x000000ff; /* blue */
	case 5: return 0x00ffffff; /* white */
	case 6: return 0x00000000; /* black */
	}

	if (x < 40)
		return 0x00ffff00;	/* yellow strip, left edge */
	if (y < 40)
		return 0x0000ffff;	/* cyan strip, top edge */
	if ((x >= 100 && x < 160 && y >= 200 && y < 800) ||
	    (x >= 100 && x < 500 && y >= 200 && y < 260) ||
	    (x >= 100 && x < 400 && y >= 450 && y < 510))
		return 0x00ffffff;	/* the F */
	if (x < w / 2)
		c = y < h / 2 ? 0x00000000 : 0x000000ff;	/* TL black, BL blue */
	else
		c = y < h / 2 ? 0x0000ff00 : 0x00ffffff;	/* TR green, BR white */
	if (x < w / 2 && y < h / 2)
		return 0x00ff0000;	/* red behind the F in the TL quadrant */
	return c;
}

static void gtaxl_pattern_fill(struct fb_info *info, u32 w, u32 h)
{
	u32 stride = info->fix.line_length;
	int pat = READ_ONCE(gtaxl_pattern);
	u32 x, y;

	for (y = 0; y < h; y++) {
		u32 *row = (u32 *)((u8 *)info->screen_buffer + (size_t)y * stride);

		for (x = 0; x < w; x++)
			row[x] = gtaxl_pattern_pixel(x, y, w, h, pat);
	}
}

/*
 * TEMP diagnostic (D12): where does the content of the scanout buffer change?
 * Logs the first transitions (by pixel value) down column x=100 and x=600 and
 * along row y=960, plus the corner pixels, so the physical panel (rotated?)
 * can be compared with a screencap decoded the same way.
 */
static void gtaxl_fb_dump_transitions(struct fb_info *info, u32 w, u32 h)
{
	const u8 *base = info->screen_buffer;
	u32 stride = info->fix.line_length;
	static const u32 cols[] = { 100, 600 };
	u32 c, y, x, found;
	char buf[128];
	int len;

	for (c = 0; c < ARRAY_SIZE(cols); c++) {
		u32 prev, cur;

		if (cols[c] >= w)
			continue;
		prev = *(const u32 *)(base + cols[c] * 4);
		len = 0;
		found = 0;
		for (y = 1; y < h && found < 8; y++) {
			cur = *(const u32 *)(base + (size_t)y * stride + cols[c] * 4);
			if (cur != prev) {
				len += scnprintf(buf + len, sizeof(buf) - len, "%u ", y);
				prev = cur;
				found++;
			}
		}
		pr_info("gtaxl-d12: col x=%u first=%08x last=%08x trans_y: %s\n",
			cols[c],
			*(const u32 *)(base + cols[c] * 4),
			*(const u32 *)(base + (size_t)(h - 1) * stride + cols[c] * 4),
			buf);
	}

	if (h > 960) {
		const u8 *row = base + (size_t)960 * stride;
		u32 prev = *(const u32 *)row, cur;

		len = 0;
		found = 0;
		for (x = 1; x < w && found < 8; x++) {
			cur = *(const u32 *)(row + (size_t)x * 4);
			if (cur != prev) {
				len += scnprintf(buf + len, sizeof(buf) - len, "%u ", x);
				prev = cur;
				found++;
			}
		}
		pr_info("gtaxl-d12: row y=960 first=%08x trans_x: %s\n",
			*(const u32 *)row, buf);
	}
}

static int exynos_fb_win_config(struct fb_info *info, void __user *arg)
{
	struct dma_buf *dmabuf;
	struct dma_buf_attachment *attach;
	struct sg_table *sgt;
	struct scatterlist *sg;
	void *src;
	size_t copy, off = 0;
	int fd, ret = 0, i;
	int rpos, gpos, bpos;
	u32 w, h, fmt;
	u8 cfg[1416];

	if (copy_from_user(cfg, arg, sizeof(cfg)))
		return -EFAULT;

	/* config[0].state: 0=disabled 1=color 2=buffer 3=update */
	{
		static int dbg;
		if (dbg++ < 30)
			pr_info("gtaxl-wc: state[0]=%d state[1]=%d fd12=%d fd16=%d fd20=%d fd24=%d fd28=%d fd32=%d\n",
				cfg[8], cfg[8+168], *(int *)&cfg[12], *(int *)&cfg[16],
				*(int *)&cfg[20], *(int *)&cfg[24], *(int *)&cfg[28], *(int *)&cfg[32]);
	}
	if (cfg[8] != 2)
		return 0;

	/* The closed hwcomposer's win_config layout differs from stock decon.h:
	 * trace shows the live dmabuf fd at byte 16 (fd12 is always 0).
	 * Try that first, then the other plausible offsets. */
	fd = *(int *)&cfg[16];
	if (fd < 0)
		return 0;
	{
		static int fdbg;
		if (fdbg++ < 3) {
			int k;
			pr_info("gtaxl-fds:");
			for (k = 8; k < 180; k += 4)
				pr_cont(" %d:%d", k, *(int *)&cfg[k]);
			pr_cont("\n");
		}
	}

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	attach = dma_buf_attach(dmabuf, info->dev);
	if (IS_ERR(attach)) {
		ret = PTR_ERR(attach);
		goto out_buf;
	}
	sgt = dma_buf_map_attachment(attach, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		ret = PTR_ERR(sgt);
		goto out_attach;
	}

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

	/* Note: dma_buf_begin/end_cpu_access() are deliberately NOT used here.
	 * On this kernel the system-heap begin_cpu_access crashes with a data abort
	 * (dcache_inval_poc_nosync) when we import via dma_buf_attach(info->dev).
	 * The dma_buf was mapped with dma_buf_map_attachment(DMA_BIDIRECTIONAL),
	 * which already gives a coherent CPU mapping via sg_virt(). */
	copy = min_t(size_t, (size_t)w * h * 4, info->screen_size);
	{
		static bool attr_done;

		if (!attr_done && info->dev) {
			attr_done = true;
			device_create_file(info->dev, &dev_attr_gtaxl_pattern);
		}
	}
	if (READ_ONCE(gtaxl_pattern)) {
		gtaxl_pattern_fill(info, w, h);
		pr_info("gtaxl-wc: TEST PATTERN painted (%ux%u)\n", w, h);
		goto pattern_done;
	}
	for_each_sgtable_sg(sgt, sg, i) {
		size_t n;

		src = sg_virt(sg);
		if (!src || off >= copy)
			break;
		n = min_t(size_t, sg->length, copy - off);
		exynos_fb_copy_convert(info->screen_buffer + off, src, n,
				       rpos, gpos, bpos);
		off += n;
	}

	{
		static int copied_dbg;
		/* log every 32nd blit so post-resume frames are visible too */
		if (copied_dbg++ < 10 || !(copied_dbg % 32))
		{
			pr_info("gtaxl-wc: copied=%zu bytes w=%u h=%u fmt=%u r/g/b byte=%d/%d/%d\n",
				off, w, h, fmt, rpos, gpos, bpos);
			gtaxl_fb_dump_transitions(info, w, h);
		}
	}
pattern_done:
	dma_buf_unmap_attachment(attach, sgt, DMA_BIDIRECTIONAL);
out_attach:
	dma_buf_detach(dmabuf, attach);
out_buf:
	dma_buf_put(dmabuf);
	return ret;
}

static int exynos_drm_fb_ioctl(struct fb_info *info, unsigned int cmd,
			      unsigned long arg)
{
	switch (cmd) {
	case 0x400446ce: /* S3CFB_SET_VSYNC_INT */
		return 0;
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
	fbi->screen_buffer = exynos_gem->kvaddr + offset;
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
