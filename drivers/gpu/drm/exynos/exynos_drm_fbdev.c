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
#include <linux/dma-fence.h>
#include <linux/fdtable.h>
#include <linux/ktime.h>
#include <linux/file.h>
#include <linux/mm.h>
#include <linux/of.h>
#include <linux/printk.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/sync_file.h>
#include <linux/workqueue.h>
#include <linux/cpumask.h>
#include <linux/moduleparam.h>

#include <asm/cacheflush.h>
#include <asm/simd.h>

#include <drm/drm_client.h>
#include <drm/drm_crtc.h>
#include <drm/drm_crtc_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_modeset_lock.h>
#include <drm/drm_prime.h>
#include <drm/exynos_drm.h>

#include "exynos_drm_drv.h"
#include "exynos_drm_fb.h"
#include "exynos_drm_fbdev.h"
#include "exynos_drm_fbdev_neon.h"

#define MAX_CONNECTOR		4

/* Cached fbdev scanout buffer: DECON must see the flushed CPU writes. */
static struct device *fbdev_dma_dev;
static dma_addr_t fbdev_dma_addr;
static size_t fbdev_dma_size;
static unsigned int fbdev_pages = 1;	/* 2 on gtaxl if the memory was there */

static bool blit_flip = true;
module_param(blit_flip, bool, 0644);

/* Make the CPU writes to one screen page visible to DECON. */
static void exynos_fb_sync_page(struct fb_info *info, u32 yoffset)
{
	if (fbdev_dma_dev && fbdev_dma_size)
		dma_sync_single_for_device(fbdev_dma_dev, fbdev_dma_addr +
					   (size_t)yoffset * info->fix.line_length,
					   fbdev_dma_size / fbdev_pages,
					   DMA_TO_DEVICE);
}

/*
 * A flip commits through the DRM client, which would switch a blanked display
 * back on. fb_blank and this ioctl are both serialised by lock_fb_info().
 */
static bool exynos_fb_can_flip(struct fb_info *info)
{
	struct drm_fb_helper *helper = info->par;
	struct drm_mode_set *modeset;
	bool active = false;

	if (fbdev_pages < 2 || !READ_ONCE(blit_flip))
		return false;

	mutex_lock(&helper->client.modeset_mutex);
	drm_client_for_each_modeset(modeset, &helper->client) {
		if (!modeset->num_connectors)
			continue;
		drm_modeset_lock(&modeset->crtc->mutex, NULL);
		active |= modeset->crtc->state->active;
		drm_modeset_unlock(&modeset->crtc->mutex);
	}
	mutex_unlock(&helper->client.modeset_mutex);
	return active;
}

/*
 * Show the page at yoffset. The commit is blocking and returns after a vblank,
 * so the other page is free to draw into. If it is refused, put the finished
 * frame on the visible page instead.
 */
static bool exynos_fb_flip(struct fb_info *info, u32 yoffset)
{
	struct fb_var_screeninfo var = info->var;
	size_t page = fbdev_dma_size / fbdev_pages;
	int ret;

	var.yoffset = yoffset;
	ret = drm_fb_helper_pan_display(&var, info);
	if (!ret)
		return true;

	pr_warn_ratelimited("gtaxl: flip refused: %d\n", ret);
	memcpy(info->screen_buffer +
	       (size_t)info->var.yoffset * info->fix.line_length,
	       info->screen_buffer + (size_t)yoffset * info->fix.line_length,
	       page);
	exynos_fb_sync_page(info, info->var.yoffset);
	return false;
}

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
		k = 0;
		if (IS_ENABLED(CONFIG_KERNEL_MODE_NEON)) {
			size_t bulk = round_down(len, 64);

			scoped_ksimd()
				exynos_fb_swap_rb_neon(dst, src, bulk);
			k = bulk / 4;
		}
		for (; k < n; k++) {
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
 * The composer's buffers come from the "system-uncached" heap, so reading them
 * through dma_buf_vmap() (Normal-NC) is what limits the blit. The pages also
 * sit in the cacheable linear map: discard any lines held there, then read
 * them through it. Nothing is written through the cacheable address and no
 * new mapping is created. The invalidate must come after the producer is done
 * (in-fence already waited on). gtaxl only.
 */
static bool exynos_fb_copy_convert_cached(void *dst, struct dma_buf *dmabuf,
					  const void *src, size_t len,
					  int rpos, int gpos, int bpos)
{
#ifdef CONFIG_ARM64
	size_t off, n;

	if (!of_machine_is_compatible("samsung,gtaxllte") &&
	    !of_machine_is_compatible("samsung,gtaxlwifi"))
		return false;

	/* Only this exporter is known to vmap ordinary kernel pages. */
	if (strcmp(dmabuf->exp_name, "system-uncached") ||
	    !is_vmalloc_addr(src))
		return false;

	for (off = 0; off < len; off += n) {
		unsigned long va;

		n = min_t(size_t, len - off, PAGE_SIZE);
		va = (unsigned long)page_address(vmalloc_to_page(src + off));
		dcache_clean_inval_poc(va, va + n);
		exynos_fb_copy_convert(dst + off, (const void *)va, n,
				       rpos, gpos, bpos);
	}
	return true;
#else
	return false;
#endif
}

/*
 * The blit is CPU bound and every output row is independent, so it is cut into
 * stripes: one runs in the caller, the rest on unbound workers, and all have
 * finished before the caller goes on. exynos_fb_wq exists on gtaxl only.
 * blit_threads=1 gives the old single-threaded behaviour.
 */
#define EXYNOS_FB_MAX_JOBS	4

static unsigned int blit_threads = EXYNOS_FB_MAX_JOBS;
module_param(blit_threads, uint, 0644);

static struct workqueue_struct *exynos_fb_wq;

struct exynos_fb_job {
	struct work_struct work;
	void (*fn)(struct exynos_fb_job *job);
	const void *ctx;
	size_t first, end;	/* rows or bytes, as fn defines */
	u8 *line;		/* compose scratch row */
};

static void exynos_fb_job_work(struct work_struct *work)
{
	struct exynos_fb_job *job = container_of(work, struct exynos_fb_job,
						 work);

	job->fn(job);
}

static unsigned int exynos_fb_nr_jobs(void)
{
	if (!exynos_fb_wq)
		return 1;
	return clamp(READ_ONCE(blit_threads), 1U,
		     min(num_online_cpus(), (unsigned int)EXYNOS_FB_MAX_JOBS));
}

static void exynos_fb_run_jobs(struct exynos_fb_job *job, unsigned int nr)
{
	unsigned int i;

	for (i = 1; i < nr; i++) {
		INIT_WORK_ONSTACK(&job[i].work, exynos_fb_job_work);
		queue_work(exynos_fb_wq, &job[i].work);
	}
	job[0].fn(&job[0]);
	for (i = 1; i < nr; i++) {
		flush_work(&job[i].work);
		destroy_work_on_stack(&job[i].work);
	}
}

struct exynos_fb_copy_ctx {
	void *dst;
	struct dma_buf *dmabuf;
	const void *src;
	int rpos, gpos, bpos;
};

static void exynos_fb_copy_job(struct exynos_fb_job *job)
{
	const struct exynos_fb_copy_ctx *c = job->ctx;
	size_t len = job->end - job->first;

	if (!exynos_fb_copy_convert_cached(c->dst + job->first, c->dmabuf,
					   c->src + job->first, len,
					   c->rpos, c->gpos, c->bpos))
		exynos_fb_copy_convert(c->dst + job->first, c->src + job->first,
				       len, c->rpos, c->gpos, c->bpos);
}

/* Single-buffer blit. Stripes start on page boundaries of the source. */
static void exynos_fb_copy(const struct exynos_fb_copy_ctx *c, size_t len)
{
	struct exynos_fb_job job[EXYNOS_FB_MAX_JOBS];
	unsigned int nr = exynos_fb_nr_jobs(), i;
	size_t chunk = PAGE_ALIGN(DIV_ROUND_UP(len, nr));

	for (i = 0; i < nr; i++) {
		job[i].fn = exynos_fb_copy_job;
		job[i].ctx = c;
		job[i].first = min(len, i * chunk);
		job[i].end = min(len, (i + 1) * chunk);
	}
	exynos_fb_run_jobs(job, nr);
}

/*
 * TEMP D25: the ioctl carries 8 window configs of 176 bytes from offset 8 and
 * only config[0] is used below. Report when the composer enables others.
 */
static void exynos_fb_d25_windows(const u8 *cfg)
{
	static unsigned int last_mask = ~0U, dumps;
	unsigned int mask = 0, i;

	for (i = 0; i < 8; i++)
		if (*(const u32 *)&cfg[8 + i * 176])
			mask |= BIT(i);

	if (mask == last_mask)
		return;
	last_mask = mask;
	pr_info_ratelimited("gtaxl-d25: window mask %#x\n", mask);

	if (!(mask & ~BIT(0)) || dumps >= 6)
		return;
	dumps++;
	for (i = 0; i < 8; i++)
		if (mask & BIT(i)) {
			pr_info("gtaxl-d25: config[%u]\n", i);
			print_hex_dump(KERN_INFO, "gtaxl-d25: ", DUMP_PREFIX_OFFSET,
				       16, 4, &cfg[8 + i * 176], 176, false);
		}
}

/*
 * struct decon_win_config as the composer passes it (stock decon.h): 176 bytes
 * per window starting at byte 8. Window i is hardware window i, so a higher
 * index is drawn on top. Index 7 is the partial-update slot, not a layer.
 */
#define EXYNOS_FB_WIN_SIZE	176
#define EXYNOS_FB_NR_WIN	7
#define EXYNOS_FB_WIN(cfg, i)	((cfg) + 8 + (i) * EXYNOS_FB_WIN_SIZE)
#define EXYNOS_FB_WIN_BUFFER	2

struct exynos_fb_layer {
	struct dma_buf *buf;
	struct iosys_map map;
	u32 sx, sy, stride, dx, dy, w, h, blend;
	u8 alpha;
	bool linear;	/* read through the cacheable linear map */
};

static u32 exynos_fb_win_u32(const u8 *win, unsigned int off)
{
	return *(const u32 *)(win + off);
}

/* True if the gtaxl composer asked for any buffer window above window 0. */
static bool exynos_fb_has_overlays(const u8 *cfg)
{
	unsigned int i;

	if (!of_machine_is_compatible("samsung,gtaxllte") &&
	    !of_machine_is_compatible("samsung,gtaxlwifi"))
		return false;

	for (i = 1; i < EXYNOS_FB_NR_WIN; i++)
		if (exynos_fb_win_u32(EXYNOS_FB_WIN(cfg, i), 0) ==
		    EXYNOS_FB_WIN_BUFFER)
			return true;
	return false;
}

/* Wait for one window's producer, map its buffer and check its rectangles. */
static int exynos_fb_layer_get(struct fb_info *info, const u8 *win,
			       unsigned int i, struct exynos_fb_layer *l)
{
	int fd = exynos_fb_win_u32(win, 8);
	int fence_fd = exynos_fb_win_u32(win, 20);
	int alpha = exynos_fb_win_u32(win, 24);
	u32 format = exynos_fb_win_u32(win, 36);
	u32 dw = exynos_fb_win_u32(win, 152);
	u32 dh = exynos_fb_win_u32(win, 156);
	int ret;

	/* window 0's fence (byte 28) is already waited on by the caller */
	if (i && fence_fd >= 0) {
		struct dma_fence *f = sync_file_get_fence(fence_fd);

		if (f) {
			if (!dma_fence_wait_timeout(f, false,
						    msecs_to_jiffies(1000)))
				pr_warn_ratelimited("gtaxl: win%u acquire fence timeout\n",
						    i);
			dma_fence_put(f);
		}
	}

	l->blend = exynos_fb_win_u32(win, 28);
	/*
	 * XRGB, XBGR, RGBX and BGRX carry no alpha, the fourth byte is
	 * undefined. Stock decon gives them no per-pixel alpha whatever the
	 * blend mode says (decon_transp_length() == 0); plane alpha still
	 * applies.
	 */
	if (l->blend <= 2 && format >= 4 && format <= 7)
		l->blend = 0;
	l->alpha = (alpha > 0 && alpha < 255) ? alpha : 255;
	l->sx = exynos_fb_win_u32(win, 120);
	l->sy = exynos_fb_win_u32(win, 124);
	l->w = exynos_fb_win_u32(win, 128);
	l->h = exynos_fb_win_u32(win, 132);
	l->stride = exynos_fb_win_u32(win, 136);
	l->dx = exynos_fb_win_u32(win, 144);
	l->dy = exynos_fb_win_u32(win, 148);

	/* No scaling; negative values wrap to huge ones and fail here. */
	if (l->blend > 2 || !l->w || !l->h || l->w != dw || l->h != dh ||
	    l->stride > 8192 || (u64)l->sx + l->w > l->stride ||
	    l->sy > 8192 || l->h > 8192 ||
	    (u64)l->dx + l->w > info->var.xres ||
	    (u64)l->dy + l->h > info->var.yres) {
		pr_warn_ratelimited("gtaxl: win%u unsupported: blend %u src %u,%u %ux%u/%u dst %u,%u %ux%u\n",
				    i, l->blend, l->sx, l->sy, l->w, l->h,
				    l->stride, l->dx, l->dy, dw, dh);
		return -EINVAL;
	}

	l->buf = dma_buf_get(fd);
	if (IS_ERR(l->buf))
		return PTR_ERR(l->buf);

	ret = -EINVAL;
	if ((u64)(l->sy + l->h) * l->stride * 4 > l->buf->size)
		goto err_put;

	ret = dma_buf_vmap(l->buf, &l->map);
	if (ret)
		goto err_put;
	ret = dma_buf_begin_cpu_access(l->buf, DMA_BIDIRECTIONAL);
	if (ret)
		goto err_vunmap;

	l->linear = !strcmp(l->buf->exp_name, "system-uncached") &&
		    is_vmalloc_addr(l->map.vaddr);
	return 0;

err_vunmap:
	dma_buf_vunmap(l->buf, &l->map);
err_put:
	dma_buf_put(l->buf);
	return ret;
}

static void exynos_fb_blend(void *dst, const void *src, size_t len,
			    const struct exynos_fb_layer *l)
{
	size_t bulk = round_down(len, 64);
	u8 ts[64] = {}, td[64] = {};

	scoped_ksimd() {
		exynos_fb_blend_neon(dst, src, bulk, l->alpha, l->blend);
		if (len != bulk) {
			memcpy(ts, src + bulk, len - bulk);
			memcpy(td, dst + bulk, len - bulk);
			exynos_fb_blend_neon(td, ts, 64, l->alpha, l->blend);
			memcpy(dst + bulk, td, len - bulk);
		}
	}
}

static void exynos_fb_blend_row(u8 *dst, const struct exynos_fb_layer *l, u32 y)
{
	size_t off = ((size_t)(l->sy + y - l->dy) * l->stride + l->sx) * 4;
	size_t left = (size_t)l->w * 4, n;

	for (dst += (size_t)l->dx * 4; left; off += n, dst += n, left -= n) {
		const void *src = l->map.vaddr + off;

		n = left;
#ifdef CONFIG_ARM64
		/* see exynos_fb_copy_convert_cached() */
		if (l->linear) {
			n = min_t(size_t, left, PAGE_SIZE - offset_in_page(src));
			src = page_address(vmalloc_to_page(src)) +
			      offset_in_page(src);
			dcache_clean_inval_poc((unsigned long)src,
					       (unsigned long)src + n);
		}
#endif
		exynos_fb_blend(dst, src, n, l);
	}
}

struct exynos_fb_compose_ctx {
	struct fb_info *info;
	const struct exynos_fb_layer *layer;
	void *out;		/* screen page being drawn */
	unsigned int nr;
	size_t row;
};

static void exynos_fb_compose_job(struct exynos_fb_job *job)
{
	const struct exynos_fb_compose_ctx *c = job->ctx;
	struct fb_info *info = c->info;
	u8 *line = job->line;
	unsigned int i;
	u32 y;

	for (y = job->first; y < job->end; y++) {
		size_t dst = (size_t)y * info->fix.line_length;

		if (dst + c->row > info->screen_size / fbdev_pages)
			break;
		memset(line, 0, c->row);
		for (i = 0; i < c->nr; i++)
			if (y >= c->layer[i].dy &&
			    y - c->layer[i].dy < c->layer[i].h)
				exynos_fb_blend_row(line, &c->layer[i], y);
		/* R,G,B,x composer order -> XRGB8888 scanout */
		exynos_fb_copy_convert(c->out + dst, line, c->row,
				       0, 1, 2);
	}
}

/*
 * Compose all buffer windows, bottom to top, one line at a time in a cached
 * buffer, so a scanout page only ever receives finished pixels.
 */
static noinline_for_stack int exynos_fb_compose(struct fb_info *info,
					      const u8 *cfg, void *out)
{
	struct exynos_fb_layer layer[EXYNOS_FB_NR_WIN];
	size_t row = (size_t)info->var.xres * 4;
	unsigned int i, nr = 0;
	unsigned int jobs = exynos_fb_nr_jobs();
	u8 *line;
	int ret = 1;	/* nothing drawn */

	line = kmalloc_array(jobs, row, GFP_KERNEL);
	if (!line)
		return -ENOMEM;

	for (i = 0; i < EXYNOS_FB_NR_WIN; i++) {
		const u8 *win = EXYNOS_FB_WIN(cfg, i);

		/* a window we cannot handle is left out, not fatal */
		if (exynos_fb_win_u32(win, 0) == EXYNOS_FB_WIN_BUFFER &&
		    !exynos_fb_layer_get(info, win, i, &layer[nr]))
			nr++;
	}

	if (nr) {
		struct exynos_fb_compose_ctx c = {
			.info = info, .layer = layer, .out = out,
			.nr = nr, .row = row,
		};
		struct exynos_fb_job job[EXYNOS_FB_MAX_JOBS];
		u32 chunk = DIV_ROUND_UP(info->var.yres, jobs);

		for (i = 0; i < jobs; i++) {
			job[i].fn = exynos_fb_compose_job;
			job[i].ctx = &c;
			job[i].first = min(info->var.yres, i * chunk);
			job[i].end = min(info->var.yres, (i + 1) * chunk);
			job[i].line = line + i * row;
		}
		exynos_fb_run_jobs(job, jobs);
		ret = 0;
	}

	while (nr--) {
		dma_buf_end_cpu_access(layer[nr].buf, DMA_BIDIRECTIONAL);
		dma_buf_vunmap(layer[nr].buf, &layer[nr].map);
		dma_buf_put(layer[nr].buf);
	}
	kfree(line);
	return ret;
}

static int exynos_fb_win_config(struct fb_info *info, void __user *arg)
{
	struct dma_buf *dmabuf;
	struct iosys_map map;
	const char *exp_name; /* TEMP D20 */
	size_t copy;
	int fd, in_fence_fd, out_fd, ret = 0;
	int acq_fd, acq_found = 0;
	bool overlays, flip;
	u32 draw_y;
	void *out;
	u64 acq_us = 0;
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

	exynos_fb_d25_windows(cfg); /* TEMP D25 */

	/* config[0].state: 0=disabled 1=color 2=buffer 3=update */
	overlays = exynos_fb_has_overlays(cfg);
	if (cfg[8] != 2 && !overlays)
		return 0;

	/* The closed hwcomposer's win_config layout differs from stock decon.h:
	 * the live dmabuf fd is at byte 16 (fd12 is always 0). */
	in_fence_fd = *(int *)&cfg[0];
	if (in_fence_fd >= 0) {
		in_fence = sync_file_get_fence(in_fence_fd);
		if (in_fence) {
			/* Frame-pacing barrier (previous frame's vsync fence echoed
			 * in data.fence). Bound it so a stale fd cannot hang the
			 * closed hwcomposer forever. */
			if (!dma_fence_wait_timeout(in_fence, false,
						    msecs_to_jiffies(1000)))
				pr_warn_ratelimited("gtaxl: in_fence timeout (fd=%d)\n",
						    in_fence_fd);
			dma_fence_put(in_fence);
		}
	}

	/*
	 * config[0].fence_fd (byte 28) is the producer's acquire fence: the GPU
	 * may still be rendering the buffer until it signals. cfg[0] above is
	 * data.fence, which stock decon only writes (the release fence).
	 */
	acq_fd = *(int *)&cfg[28];
	if (acq_fd >= 0) {
		struct dma_fence *acq = sync_file_get_fence(acq_fd);

		if (acq) {
			u64 a0 = ktime_get_ns();

			acq_found = 1;
			if (!dma_fence_wait_timeout(acq, false,
						    msecs_to_jiffies(1000)))
				pr_warn_ratelimited("gtaxl: acquire fence timeout\n");
			acq_us = (ktime_get_ns() - a0) / 1000;
			dma_fence_put(acq);
		}
	}

	/* draw into the hidden page when we are going to flip to it */
	flip = exynos_fb_can_flip(info);
	draw_y = flip ? (info->var.yoffset ? 0 : info->var.yres) :
			info->var.yoffset;
	out = info->screen_buffer + (size_t)draw_y * info->fix.line_length;

	t1 = ktime_get_ns();
	if (overlays) {
		t2 = t1;
		t2a = t1;
		ret = exynos_fb_compose(info, cfg, out);
		if (ret < 0)
			return ret;
		if (ret)
			flip = false;	/* that page still holds an old frame */
		ret = 0;
		t2b = ktime_get_ns();
		exynos_fb_sync_page(info, draw_y);
		t2c = ktime_get_ns();
		t3 = t2c;
		t4 = t2c;
		copy = info->screen_size / fbdev_pages;
		exp_name = "compose"; /* TEMP D20 */
		goto release_fence;
	}
	fd = *(int *)&cfg[16];
	if (fd < 0)
		return 0;

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);
	exp_name = dmabuf->exp_name; /* TEMP D20: read before dma_buf_put */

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

	copy = min_t(size_t, (size_t)w * h * 4,
		     info->screen_size / fbdev_pages);
	copy = min_t(size_t, copy, dmabuf->size);
	t2a = ktime_get_ns();
	{
		struct exynos_fb_copy_ctx c = {
			.dst = out, .dmabuf = dmabuf,
			.src = map.vaddr,
			.rpos = rpos, .gpos = gpos, .bpos = bpos,
		};

		exynos_fb_copy(&c, copy);
	}
	t2b = ktime_get_ns();
	/* TEMP D22: raw composer format and source/dest pixel bytes */
	{
		static unsigned int d22_n;
		const u8 *s = map.vaddr;
		const u8 *d = out;
		size_t mid = ((size_t)(info->var.yres / 2) * info->var.xres +
			      info->var.xres / 2) * 4;

		if (!(d22_n++ % 64))
			pr_info("gtaxl-d22: cfg44=%u w=%u h=%u src0=%02x%02x%02x%02x dst0=%02x%02x%02x%02x srcmid=%02x%02x%02x%02x dstmid=%02x%02x%02x%02x\n",
				cfg[44], *(u32 *)&cfg[132], *(u32 *)&cfg[136],
				s[0], s[1], s[2], s[3], d[0], d[1], d[2], d[3],
				s[mid], s[mid + 1], s[mid + 2], s[mid + 3],
				d[mid], d[mid + 1], d[mid + 2], d[mid + 3]);
	}
	/* Flush cached fbdev buffer so DECON scanout sees the new frame. */
	exynos_fb_sync_page(info, draw_y);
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

release_fence:
	/* Stock decon_set_win_config() returns a display release fence in
	 * win_data->fence; Samsung's closed hwcomposer waits on it before
	 * submitting the next frame. Our blit is synchronous into the fbdev
	 * scanout buffer, so a signaled stub fence is sufficient.
	 *
	 * After a flip the frame is already on the panel, so its fence is
	 * signaled. A pending vsync fence here would cost one more refresh.
	 */
	if (flip && exynos_fb_flip(info, draw_y))
		out_fence = NULL;
	else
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
			pr_info("gtaxl-d18: gap %llu us | infence %llu us | vmap+begin %llu us | copy+end %llu us | vunmap %llu us | after %llu us | TOTAL %llu us | D19 copy_only %llu us sync_only %llu us bytes %zu heap %s | acq_fd %d found %d acq_wait %llu us\n",
				t_prev_exit ? (t0 - t_prev_exit) / 1000 : 0,
				(t1 - t0) / 1000, (t2 - t1) / 1000,
				(t3 - t2) / 1000, (t4 - t3) / 1000,
				(t5 - t4) / 1000, (t5 - t0) / 1000,
				(t2b - t2a) / 1000, (t2c - t2b) / 1000, copy, exp_name,
				acq_fd, acq_found, acq_us);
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

	/* Cached mapping: 9.2MB CPU blits into WC memory ran at ~34MB/s
	 * (~272ms/frame -> 3.5fps). Cached + explicit DMA sync fixes it.
	 *
	 * gtaxl gets a second page to flip to. It stays contiguous, as the
	 * sync is done by address.
	 */
	fbdev_pages = 1;
	exynos_gem = ERR_PTR(-ENOMEM);
	if (of_machine_is_compatible("samsung,gtaxllte") ||
	    of_machine_is_compatible("samsung,gtaxlwifi")) {
		exynos_gem = exynos_drm_gem_create(dev, EXYNOS_BO_CACHABLE,
						   size * 2, true);
		if (!IS_ERR(exynos_gem)) {
			fbdev_pages = 2;
			mode_cmd.height *= 2;
			size *= 2;
		}
	}
	if (IS_ERR(exynos_gem))
		exynos_gem = exynos_drm_gem_create(dev, EXYNOS_BO_CACHABLE,
						   size, true);
	if (IS_ERR(exynos_gem))
		return PTR_ERR(exynos_gem);
	fbdev_dma_dev = to_dma_dev(dev);
	fbdev_dma_addr = exynos_gem->dma_addr;
	fbdev_dma_size = size;

	/* without it the blit just stays single-threaded */
	if (!exynos_fb_wq &&
	    (of_machine_is_compatible("samsung,gtaxllte") ||
	     of_machine_is_compatible("samsung,gtaxlwifi")))
		exynos_fb_wq = alloc_workqueue("gtaxl-blit",
					       WQ_UNBOUND | WQ_HIGHPRI, 0);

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
