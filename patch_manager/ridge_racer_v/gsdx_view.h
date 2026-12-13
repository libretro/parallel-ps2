/* SPDX-License-Identifier: GPL-3.0+ */
#ifndef LRPS2_RR5_GSDX_VIEW_H
#define LRPS2_RR5_GSDX_VIEW_H
#include "render.h"
#if defined(_MSC_VER)
#define RR5_GSDX_INLINE static __inline
#else
#define RR5_GSDX_INLINE static __inline__
#endif
/* The unused upper FOG bits carry the packed XYZF fraction only between
 * the boot-selected MAX GIF handler and its renderer-owned vertex view.
 * Native XYZ remains untouched; neither shaders nor state files see tags. */
RR5_GSDX_INLINE uint32_t rr5_gsdx_depth_tag(uint32_t packed)
{
	return 0x1000u | ((packed & 15u) << 8);
}
RR5_GSDX_INLINE uint32_t rr5_gsdx_vertex_depth(uint32_t native, uint32_t fog)
{
	return (fog & 0x1000u) ? ((native << 4) | ((fog >> 8) & 15u)) : rr5_render_depth(native, 0);
}
/* A 1x host scale still renders the enhanced main surface at 480 rows.
 * Native integer-grid rejection would discard triangles which cover pixels
 * after that transform. Keep the subpixel cull used for other upscaled draws;
 * native auxiliary textures retain their original rejection rules. */
RR5_GSDX_INLINE int rr5_gsdx_native_cull(int nativeres, int enhanced, uint64_t frame)
{
 return nativeres && (!enhanced || !rr5_render_main(frame));
}
/* Only these original GS channel copies already carry full-height
 * positions. Ordinary scene vertices remain on their native culling grid. */
RR5_GSDX_INLINE int rr5_gsdx_full_channel(unsigned prim, unsigned full_overlay,
	uint64_t texture, uint64_t clamp, uint64_t alpha, uint64_t frame)
{
	return prim == 6 && full_overlay && rr5_render_channel_tile(texture, clamp, alpha, frame);
}
/* Points and lines on the progressive surface keep their native pixel
 * footprint after the display transform scales each axis separately. */
RR5_GSDX_INLINE int rr5_gsdx_display_footprint(uint64_t frame, unsigned width, float scale[2])
{
	unsigned page = (unsigned)frame & 1023u;
	if ((width != 640 && width != 720) ||
		(page != 512u && page != 512u + rr5_render_pages(width)) ||
		((frame >> 16) & 63u) != (width == 720 ? 12u : 10u))
		return 0;
	scale[0] = (float)width / 640.0f;
	scale[1] = 480.0f / 224.0f;
	return 1;
}
#undef RR5_GSDX_INLINE
#endif
