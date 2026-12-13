/* SPDX-License-Identifier: GPL-3.0+ */
#include "../../patch_manager/ridge_racer_v/gsdx_view.h"
#include <assert.h>
#include <stdio.h>
#ifdef RR5_TEST_CULL_KERNEL
#include "GS/GSVertexKick.h"
static gs_vec4i vertex(int x, int y)
{
 int q[4];
 q[0] = x; q[1] = y; q[2] = x >> 4; q[3] = y >> 4;
 return gs_v4i_loadu(q);
}
static void check_progressive_cull(void)
{
 unsigned prim, phase, span, cases = 0;
 gs_vec4i lo = vertex(0, 0), hi = vertex(640 * 16, 224 * 16);
 for (prim = GS_TRIANGLELIST; prim <= GS_TRIANGLEFAN; prim++)
  for (phase = 0; phase < 16; phase++)
   for (span = 1; span + phase < 16; span++)
   {
    int y0 = 100 * 16 + (int)phase, y1 = y0 + (int)span;
    gs_vec4i v0, v1, v2, pmin, pmax;
    int native;
    if ((rr5_render_scale(y0, 480, 224) >> 4) == (rr5_render_scale(y1, 480, 224) >> 4)) continue;
    v0 = vertex(300 * 16, y0); v1 = vertex(320 * 16, y0); v2 = vertex(310 * 16, y1);
    gs_vk_prim_bbox(prim, v0, v1, v2, &pmin, &pmax);
    assert(gs_vk_cull_skip(prim, pmin, pmax, v0, v1, v2, lo, hi, 1));
    native = rr5_gsdx_native_cull(1, 1, 0xa0046);
#ifdef RR5_TEST_LEGACY_CULL
    native = 1;
#endif
    assert(!gs_vk_cull_skip(prim, pmin, pmax, v0, v1, v2, lo, hi, native));
    /* Coincident vertices and an out-of-scissor primitive still reject. */
    gs_vk_prim_bbox(prim, v0, v0, v2, &pmin, &pmax);
    assert(gs_vk_cull_skip(prim, pmin, pmax, v0, v0, v2, lo, hi, native));
    v0 = vertex(650 * 16, y0); v1 = vertex(670 * 16, y0); v2 = vertex(660 * 16, y1);
    gs_vk_prim_bbox(prim, v0, v1, v2, &pmin, &pmax);
    assert(gs_vk_cull_skip(prim, pmin, pmax, v0, v1, v2, lo, hi, native));
    cases++;
   }
 assert(cases);
 printf("RRV progressive cull: %u thin triangles kept; degenerates/scissor still reject\n", cases);
}
#endif
int main(void)
{
	unsigned width, bank, fraction;
	float s[2];
 assert(rr5_gsdx_native_cull(1, 0, 0xa0000));
 assert(!rr5_gsdx_native_cull(1, 1, 0xa0000));
 assert(!rr5_gsdx_native_cull(1, 1, 0xa0046));
 assert(rr5_gsdx_native_cull(1, 1, 0x100d2));
 assert(!rr5_gsdx_native_cull(0, 0, 0x100d2));
#ifdef RR5_TEST_CULL_KERNEL
 check_progressive_cull();
#endif

	for (width = 640; width <= 720; width += 80)
	{
		for (bank = 0; bank < 2; bank++)
		{
			uint64_t f = (512u + bank * rr5_render_pages(width)) | ((uint64_t)(width == 720 ? 12 : 10) << 16);
			assert(rr5_gsdx_display_footprint(f, width, s));
			assert(s[0] == (float)width / 640.0f && s[1] == 480.0f / 224.0f);
			/* A horizontal native-pixel band covers the entire 480-row raster;
    * a vertical one retains the independent horizontal width. */
			assert((int)(224.0f * s[1] + 0.5f) == 480);
			assert((int)(640.0f * s[0] + 0.5f) == (int)width);
		}
		assert(!rr5_gsdx_display_footprint(((uint64_t)10 << 16) | 210u, width, s));
		assert(!rr5_gsdx_display_footprint(((uint64_t)10 << 16) | 140u, width, s));
	}
	assert(!rr5_gsdx_display_footprint(((uint64_t)10 << 16) | 512u, 0, s));
	for (fraction = 0; fraction < 16; fraction++)
	{
		uint32_t raw = 0x1234560u | fraction, tag = rr5_gsdx_depth_tag(raw);
		assert(rr5_gsdx_vertex_depth(raw >> 4, tag | 127u) == raw);
		assert((tag & 255u) == 0);
	}
	assert(rr5_gsdx_vertex_depth(0xffffffu, 0) == 0xfffffffu);
	assert(rr5_gsdx_vertex_depth(1u, 255u) == 16u);

	{
		const uint64_t tex = (((uint64_t)2 << 32) | 0x28029a40u), alpha = (((uint64_t)0x80 << 32) | 0x68u), frame = (((uint64_t)0xff000000u << 32) | 0x000a0000u);
		const uint64_t native_scissor = ((uint64_t)639 << 16) | ((uint64_t)223 << 48);
		unsigned x, y, native_tiles, full_tiles;
		uint64_t clip;
		assert(rr5_gsdx_full_channel(6, 1, tex, 5, alpha, frame));
		assert(!rr5_gsdx_full_channel(6, 0, tex, 5, alpha, frame));
		assert(!rr5_gsdx_full_channel(4, 1, tex, 5, alpha, frame));
		assert(!rr5_gsdx_full_channel(6, 1, tex, 5, alpha, frame ^ ((uint64_t)1 << 32)));
		for (width = 640; width <= 720; width += 80)
		{
			clip = rr5_render_scissor(native_scissor, width);
			native_tiles = full_tiles = 0;
			for (y = 0; y < 480; y += 32)
				for (x = 0; x < width; x += 64)
				{
					native_tiles += (x <= ((native_scissor >> 16) & 2047u) && y <= (native_scissor >> 48));
					full_tiles += (x <= ((clip >> 16) & 2047u) && y <= (clip >> 48));
				}
			assert(native_tiles == 70);
			assert(full_tiles == (width == 640 ? 150u : 180u));
		}
	}
	puts("RRV GSdx footprint and packed-depth view passed");
	return 0;
}
