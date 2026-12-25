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

/* round(x * y / 255) per byte */
static inline uint8x16_t mul255(uint8x16_t x, uint8x16_t y)
{
	uint16x8_t l = vmull_u8(vget_low_u8(x), vget_low_u8(y));
	uint16x8_t h = vmull_u8(vget_high_u8(x), vget_high_u8(y));

	return vcombine_u8(vraddhn_u16(l, vrshrq_n_u16(l, 8)),
			   vraddhn_u16(h, vrshrq_n_u16(h, 8)));
}

/*
 * Blend a layer (R,G,B,A) over dst (R,G,B,x), 64 bytes per step; len must be
 * a multiple of 64. blend is enum decon_blending: 0 none, 1 premultiplied,
 * 2 coverage. plane_alpha is 1..255. Same caller rules as above.
 */
void exynos_fb_blend_neon(void *dst, const void *src, size_t len,
			  u8 plane_alpha, unsigned int blend)
{
	const uint8x16_t pa = vdupq_n_u8(plane_alpha);
	const uint8x16_t opaque = vdupq_n_u8(0xff);
	const u8 *s = src;
	u8 *d = dst;
	size_t i;
	int c;

	for (i = 0; i < len; i += 64) {
		uint8x16x4_t in = vld4q_u8(s + i);
		uint8x16x4_t out;
		uint8x16_t a = blend ? in.val[3] : opaque;
		uint8x16_t inv;

		if (blend == 2)
			for (c = 0; c < 3; c++)
				in.val[c] = mul255(in.val[c], a);
		if (plane_alpha != 0xff) {
			for (c = 0; c < 3; c++)
				in.val[c] = mul255(in.val[c], pa);
			a = mul255(a, pa);
		}

		/* fully transparent: nothing to do */
		if (!vmaxvq_u8(vorrq_u8(vorrq_u8(in.val[0], in.val[1]),
					vorrq_u8(in.val[2], a))))
			continue;

		/* fully opaque: no need to read what is underneath */
		if (vminvq_u8(a) == 0xff) {
			in.val[3] = opaque;
			vst4q_u8(d + i, in);
			continue;
		}

		out = vld4q_u8(d + i);
		inv = vmvnq_u8(a);
		for (c = 0; c < 3; c++)
			out.val[c] = vqaddq_u8(in.val[c],
					       mul255(out.val[c], inv));
		out.val[3] = opaque;
		vst4q_u8(d + i, out);
	}
}
