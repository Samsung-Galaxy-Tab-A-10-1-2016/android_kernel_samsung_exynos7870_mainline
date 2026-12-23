// SPDX-License-Identifier: GPL-2.0-or-later
/* NEON fast path for the gtaxl 9.2MB RGBX -> BGRX fbdev blit. */

#include <linux/types.h>
#include <asm/neon-intrinsics.h>

#include "exynos_drm_fbdev_neon.h"

/*
 * R,G,B,x -> B,G,R,x (swap bytes 0 and 2 of every pixel), 64 bytes per step.
 * len must be a multiple of 64. The caller owns the FPSIMD registers
 * (scoped_ksimd()); this file is the only one built with FP enabled.
 */
void exynos_fb_swap_rb_neon(void *dst, const void *src, size_t len)
{
	static const u8 idx_bytes[16] = {
		2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15
	};
	const uint8x16_t idx = vld1q_u8(idx_bytes);
	const u8 *s = src;
	u8 *d = dst;
	size_t i;

	for (i = 0; i < len; i += 64) {
		uint8x16x4_t v = vld1q_u8_x4(s + i);

		v.val[0] = vqtbl1q_u8(v.val[0], idx);
		v.val[1] = vqtbl1q_u8(v.val[1], idx);
		v.val[2] = vqtbl1q_u8(v.val[2], idx);
		v.val[3] = vqtbl1q_u8(v.val[3], idx);
		vst1q_u8_x4(d + i, v);
	}
}
