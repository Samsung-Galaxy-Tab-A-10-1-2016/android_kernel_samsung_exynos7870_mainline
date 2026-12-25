/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _EXYNOS_DRM_FBDEV_NEON_H_
#define _EXYNOS_DRM_FBDEV_NEON_H_

#include <linux/types.h>

void exynos_fb_swap_rb_neon(void *dst, const void *src, size_t len);
void exynos_fb_blend_neon(void *dst, const void *src, size_t len,
			  u8 plane_alpha, unsigned int blend);

#endif
