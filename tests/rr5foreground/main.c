/* SPDX-License-Identifier: GPL-3.0+ */
#include "../../patch_manager/ridge_racer_v/render.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
	static const unsigned ratios[][2] = {{4, 3}, {16, 9}, {16, 10}, {21, 9}, {32, 9}};
	unsigned r, bank, bit;
	const uint64_t texture = (((uint64_t)6 << 32) | 0x28029a40u), alpha = (((uint64_t)128 << 32) | 0x44u);
	for (bank = 0; bank < 2; bank++)
	{
		uint64_t frame = (uint64_t)0xa0000u | (bank ? 70u : 0u);
		assert(rr5_render_silhouette_copy(frame, texture, 0x35c, 0x3001d, alpha));
		for (bit = 0; bit < 64; bit++)
		{
			assert(!rr5_render_silhouette_copy(frame, texture ^ ((uint64_t)1 << bit), 0x35c, 0x3001d, alpha));
			assert(!rr5_render_silhouette_copy(frame, texture, 0x35c, 0x3001d ^ ((uint64_t)1 << bit), alpha));
			assert(!rr5_render_silhouette_copy(frame, texture, 0x35c, 0x3001d, alpha ^ ((uint64_t)1 << bit)));
		}
		assert(!rr5_render_silhouette_copy(frame, texture, 0x356, 0x3001d, alpha));
		assert(!rr5_render_silhouette_copy(frame | ((uint64_t)1 << 24), texture, 0x35c, 0x3001d, alpha));
	}
	assert(!rr5_render_silhouette_copy(0xa00d2, texture, 0x35c, 0x3001d, alpha));
	for (r = 0; r < sizeof(ratios) / sizeof(ratios[0]); r++)
	{
		float aspect = (float)ratios[r][0] / (float)ratios[r][1];
		float scale = (4.0f / 3.0f) / aspect;
		int left = rr5_render_foreground_x(0, scale);
		int right = rr5_render_foreground_x(640 * 16, scale);
		float physical_span = (float)(right - left) / (640.0f * 16.0f) * aspect;
		assert(physical_span > 1.3330f && physical_span < 1.3337f);
		assert(left + right == 640 * 16);
		assert(rr5_render_foreground_x(320 * 16, scale) == 320 * 16);
	}
	for (r = 0; r <= 640 * 16; r++)
		assert(rr5_render_foreground_x((int)r, 1.0f) == (int)r);
	puts("RR5 silhouette: physical proportions preserved at five aspects; unrelated copies rejected");
	return 0;
}
