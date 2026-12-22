// SPDX-License-Identifier: GPL-2.0-or-later
/* NEON fast path for the gtaxl 9.2MB RGBX -> BGRX fbdev blit. */

#include <linux/types.h>
#include <asm/neon.h>
#include <asm/neon-intrinsics.h>

/* [X,R,G,B] -> [B,G,R,0xff] : vrev32q_u8 reverses each 32-bit word,
 * then force the 4th byte of every word to 0xff. */
void exynos_fb_copy_xrgb_neon(void *dst, const void *src, size_t len)
{
	const uint8x16_t alpha = { 0, 0, 0, 0xff, 0, 0, 0, 0xff,
					   0, 0, 0, 0xff, 0, 0, 0, 0xff };
	const u8 *s8 = src;
	u8 *d8 = dst;
	size_t i;

	kernel_neon_begin(NULL);
	for (i = 0; i + 16 <= len; i += 16) {
		uint8x16_t v = vld1q_u8(s8 + i);

		v = vorrq_u8(vrev32q_u8(v), alpha);
		vst1q_u8(d8 + i, v);
	}
	kernel_neon_end(NULL);

	for (; i < len; i += 4) {
		u32 v = *(const u32 *)(s8 + i);

		*(u32 *)(d8 + i) = (v >> 24) |
					   ((v >> 8) & 0x0000ff00) |
					   ((v << 8) & 0x00ff0000) | 0xff000000;
	}
}
