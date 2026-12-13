/* SPDX-License-Identifier: GPL-3.0+ */
#ifndef LRPS2_RR5_RENDER_H
#define LRPS2_RR5_RENDER_H

#if defined(_MSC_VER)
#define RR5_RENDER_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define RR5_RENDER_NOINLINE __attribute__((noinline))
#else
#define RR5_RENDER_NOINLINE
#endif

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#if defined(_MSC_VER)
#define RR5_RENDER_INLINE static __inline
#else
#define RR5_RENDER_INLINE static __inline__
#endif

/* A renderer-owned view of native GS state. Keep the guest registers
 * untouched: savestates, transfers and palette uploads consume their
 * native representation. The derived context is memoized by its owner;
 * this small copy represents different coordinates and physical bases,
 * not a duplicate pixel buffer or an asynchronous borrow of guest RAM. */
RR5_RENDER_INLINE unsigned rr5_render_pages(unsigned width)
{
	return (width == 720 ? 12u : 10u) * 15u;
}

RR5_RENDER_INLINE int rr5_render_main(uint64_t frame)
{
	const unsigned page = (unsigned)frame & 511u;
	return ((frame >> 16) & 63u) == 10 && (page == 0 || page == 70);
}

/* The game clears Z through FRAME, using the depth swizzle as a colour
 * target. Relocating only ZBUF leaves the active depth allocation uncleared. */
RR5_RENDER_INLINE int rr5_render_depth_target(uint64_t frame)
{
	const unsigned psm = (unsigned)(frame >> 24) & 63u;
	return ((frame >> 16) & 63u) == 10 && ((unsigned)frame & 511u) == 140 &&
		(psm == 0x30 || psm == 0x31);
}

/* Verified full-screen decorative field-line overlay: 112 horizontal
 * lines, descending every two native rows. Match every vertex before
 * omitting it in the progressive view; arbitrary line art stays intact. */
RR5_RENDER_INLINE int rr5_render_field_line_vertex(unsigned i, int x, int y,
 unsigned rgba)
{
 return i < 224 && x == ((i & 1u) ? 640 * 16 : 0) &&
  y == (222 - (int)(i / 2) * 2) * 16 && rgba == 0x20408700u;
}

RR5_RENDER_INLINE int rr5_render_field_line_alpha(uint64_t alpha)
{
 /* FIX is unused when C selects source alpha. */
 return (alpha & ~((uint64_t)255 << 32)) == 0x44;
}
RR5_RENDER_INLINE int rr5_render_field_line_segment(int x0, int y0,
 int x1, int y1, unsigned rgba)
{
 int swap;
 unsigned i;
 if (y0 < y1 || (y0 == y1 && x0 > x1))
 {
  swap = x0; x0 = x1; x1 = swap;
  swap = y0; y0 = y1; y1 = swap;
 }
 if (y0 < 0 || y0 > 222 * 16 || (y0 & 31)) return 0;
 i = (unsigned)(222 * 16 - y0) / 32 * 2;
 if (x0 == 640 * 16) i++;
 return rr5_render_field_line_vertex(i, x0, y0, rgba) &&
  rr5_render_field_line_vertex(i + 1, x1, y1, rgba);
}

/* The menu's model mask is composed from native page 210. Unlike the
 * circle backdrop, this foreground keeps its 4:3 proportions. Match the
 * observed mask copy, not other auxiliary textures or car materials. */
RR5_RENDER_INLINE int rr5_render_silhouette_copy(uint64_t frame, uint64_t texture,
	uint64_t prim, uint64_t test, uint64_t alpha)
{
	return rr5_render_main(frame) && ((frame >> 24) & 63u) == 0 &&
		texture == (((uint64_t)6 << 32) | 0x28029a40u) && prim == 0x35cu &&
		test == 0x3001du && alpha == (((uint64_t)128 << 32) | 0x44u);
}

RR5_RENDER_INLINE int32_t rr5_render_foreground_x(int32_t x, float scale)
{
	float delta = (float)(x - 320 * 16) * scale;
	return 320 * 16 + (int32_t)(delta < 0.0f ? delta - 0.5f : delta + 0.5f);
}

/* Qualification overlay packets mix centre-anchored and already left-
 * anchored pieces. Match the panel cell and its fixed HUD rows, not all
 * bottom-screen sprites (the red RANK label already has the right anchor).
 * CBP is deliberately excluded: palette allocation is region-dependent. */
RR5_RENDER_INLINE int rr5_render_qualify_piece(uint64_t texture, unsigned prim,
 int x0, int y0, int x1, int y1, unsigned u0, unsigned v0, unsigned u1, unsigned v1)
{
 uint64_t descriptor = texture & ((((uint64_t)1) << 37) - 1);
 if (x1 <= x0) return 0;
 if (prim == 0x356u && descriptor == (((uint64_t)5 << 32) | 0xe5419a80u))
  return (y0 == 2744 && y1 == 3576 && u0 == 0 && v0 == 0 && u1 == 6128 && v1 == 1664) ? 6144 : 0;
 if (descriptor != (((uint64_t)6 << 32) | 0x65421a80u)) return 0;
 if (prim == 0x24au) return (y0 == 3128 && y1 == 3128) ? 4064 : 0;
 if (prim != 0x356u) return 0;
 if (y0 == 3008 && y1 == 3168) return (u1 > u0 && v1 - v0 == 320) ? 320 : 0;
 return (y0 == 3192 && y1 == 3352 && u0 == 4160 && v0 == 4416 && u1 == 4480 && v1 == 4752) ? 320 : 0;
}
RR5_RENDER_INLINE int rr5_render_qualify_panel_offset(int native_span)
{
 /* The original panel ends at field row 223.5. Cover the last progressive
  * row by moving this background alone to its integral field endpoint. */
 return native_span == 6144 ? 8 : 0;
}
RR5_RENDER_INLINE int rr5_render_qualify_shift(int native_span, int span, float scale)
{
 float expected = native_span * scale, shift;
 if (!native_span || span < expected - 2.0f || span > expected + 2.0f) return 0;
 shift = (1.0f - scale) * 5120.0f;
 return (int)(shift < 0.0f ? shift - 0.5f : shift + 0.5f);
}
/* The additive channel passes repeat one 64x32 page, with half-texel UVs.
 * Their nominal 1024x256 view includes neighboring pages;
 * native pixel centres never reach those pages, enlarged sprites do. */
RR5_RENDER_INLINE int rr5_render_channel_tile(uint64_t texture, uint64_t clamp,
	uint64_t alpha, uint64_t frame)
{
	unsigned base = (unsigned)texture & 16383u;
	return rr5_render_main(frame) && ((frame >> 24) & 63u) == 0 &&
		(frame >> 32) == 0xff000000u && (base == 6720 || base == 6752 || base == 6784) &&
		((texture >> 14) & 63u) == 10 && ((texture >> 20) & 63u) == 0 &&
		((texture >> 26) & 15u) == 10 && ((texture >> 30) & 15u) == 8 &&
		((texture >> 34) & 7u) == 0 && (clamp & 15u) == 5 &&
		(alpha & (((uint64_t)255 << 32) | 255u)) == (((uint64_t)128 << 32) | 0x68u);
}

/* These two native auxiliary colour views are composed one-to-one into
 * the main screen. Enlarging only the destination changes rho from one
 * to magnification, selecting MMAG=nearest instead of the native linear
 * minifier and exposing the background's high-frequency mesh texture.
 * Preserve that filter only for the observed complete one-to-one FST
 * copies; a native magnifying/subrect draw keeps its requested filter. */
RR5_RENDER_INLINE int rr5_render_aux_min_filter(uint64_t texture, uint64_t tex1,
	uint64_t frame, uint64_t prim, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
	unsigned u0, unsigned v0, unsigned u1, unsigned v1)
{
	unsigned base;
	base = (unsigned)texture & 16383u;
	if (!rr5_render_main(frame) || ((frame >> 24) & 63u) != 0 ||
		(prim & 0x117u) != 0x116u || (base != 8960u && base != 11200u) ||
		((texture >> 14) & 63u) != 10 || ((texture >> 20) & 63u) != 0 ||
		((texture >> 26) & 15u) != 10 || ((texture >> 30) & 15u) != 9 ||
		((tex1 >> 2) & 7u) != 0 || ((tex1 >> 6) & 7u) != 1 || (tex1 & 32u))
		return 0;
	return ((x0 == 0 && x1 == 640 * 16) || (x1 == 0 && x0 == 640 * 16)) &&
		   ((y0 == 0 && y1 == 224 * 16) || (y1 == 0 && y0 == 224 * 16)) &&
		   x0 == (int32_t)u0 && x1 == (int32_t)u1 && y0 == (int32_t)v0 && y1 == (int32_t)v1;
}

/* Byte-wise color lookup of one of the native 640x224 color buffers.
 * Page-offset views are used while the pass walks each native GS page. */
RR5_RENDER_INLINE int rr5_render_colour_lookup(uint64_t texture, uint64_t clamp, unsigned *page)
{
	unsigned base = (unsigned)texture & 16383u;
	if (!page)
		return 0;
	*page = 0;
	if (((texture >> 20) & 63u) != 0x13 || ((texture >> 14) & 63u) != 20 ||
		base >= 4480 || ((texture >> 26) & 15u) == 8 || (clamp & 15u) != 15)
		return 0;
	*page = base < 2240 ? 0 : 70;
	return 1;
}

/* TW8 distinguishes the verified EE full-height byte-view descriptor.
 * Its two virtual banks stay separate even after the page loop grows.
 * Only the physical source address changes; palette and GS draws remain. */
RR5_RENDER_INLINE int rr5_render_full_lookup(uint64_t texture, unsigned width)
{
	unsigned base, pitch, pages;
	if (width != 640 && width != 720)
		return 0;
	base = (unsigned)texture & 16383u;
	pitch = width == 720 ? 12u : 10u;
	pages = pitch * 15u;
	if (base >= 8960u)
		base -= 8960u;
	return !(base & 31u) && base < pages * 32u &&
		   ((texture >> 14) & 63u) == pitch * 2u &&
		   ((texture >> 20) & 63u) == 0x13 &&
		   ((texture >> 26) & 15u) == 8 && ((texture >> 30) & 15u) == 6;
}
RR5_RENDER_INLINE unsigned rr5_render_colour_page(unsigned native_page, unsigned width)
{
	return 512u + (native_page == 70 ? rr5_render_pages(width) : 0u);
}

RR5_RENDER_INLINE int32_t rr5_render_scale(int32_t value, unsigned numerator, unsigned denominator)
{
	int64_t n = (int64_t)value * numerator;
	if (n < 0)
		return (int32_t)-((-n + denominator / 2) / denominator);
	return (int32_t)((n + denominator / 2) / denominator);
}

/* The menu's two binary oval masks share one indexed atlas. */
RR5_RENDER_INLINE int rr5_render_button_mask(uint64_t texture, uint64_t tex1,
	uint64_t prim, uint64_t test, uint64_t alpha,
	unsigned u0, unsigned v0, unsigned u1, unsigned v1)
{
	unsigned swap;
	unsigned palette = (unsigned)(texture >> 37) & 16383u;
	if (u0 > u1)
	{
		swap = u0; u0 = u1; u1 = swap;
		swap = v0; v0 = v1; v1 = swap;
	}
	return palette >= 0x3421u && palette <= 0x3423u &&
		(texture & 16383u) == 0x3380u && ((texture >> 14) & 63u) == 4 &&
		((texture >> 20) & 63u) == 20 && ((texture >> 26) & 15u) == 8 &&
		((texture >> 30) & 15u) == 8 && ((texture >> 34) & 7u) == 1 &&
		(tex1 & 0x1e0u) == 0 && (prim & 0x1ffu) == 0x156u &&
		test == 0x3140du && alpha == 0x44u &&
		(u0 == 128 * 16 || u0 == 192 * 16) &&
		(u1 == u0 + 64 * 16 || u1 == u0 + 65 * 16) &&
		v0 == 80 * 16 && (v1 == 144 * 16 || v1 == 145 * 16);
}

typedef struct rr5_button_shape
{
	int cx, cy;
	int bounds[4];
	unsigned rx, ry, u, v;
} rr5_button_shape;

/* Fit the original 48x46 / 64x62 mask bounds. Bands retain the native
 * sprite material and sample its filled centre, preserving its palette.
 * One GS subpixel per band leaves no bitmap stair steps at high scanout. */
RR5_RENDER_INLINE int rr5_render_button_shape(int x0, int y0, int x1, int y1,
	unsigned u0, unsigned u1, rr5_button_shape *shape)
{
	int swap;
	unsigned left = u0 < u1 ? u0 : u1;
	if (x0 > x1)
	{
		swap = x0; x0 = x1; x1 = swap;
		swap = y0; y0 = y1; y1 = swap;
	}
	if (x0 < 0 || y0 < 0 || x1 - x0 != 64 * 16 || y1 - y0 != 32 * 16 ||
		(left != 128 * 16 && left != 192 * 16))
		return 0;
	shape->cx = (x0 + x1) / 2;
	shape->cy = (y0 + y1) / 2;
	shape->bounds[0] = x0; shape->bounds[1] = y0;
	shape->bounds[2] = x1; shape->bounds[3] = y1;
	shape->rx = left == 128 * 16 ? 24 * 16 : 32 * 16;
	shape->ry = left == 128 * 16 ? 23 * 8 : 31 * 8;
	shape->u = left + 32 * 16;
	shape->v = 112 * 16;
	return 1;
}

RR5_RENDER_INLINE unsigned rr5_render_button_sqrt(unsigned value)
{
	unsigned root = 0, bit = 1u << 18;
	while (bit > value) bit >>= 2;
	while (bit)
	{
		if (value >= root + bit)
		{
			value -= root + bit;
			root = (root >> 1) + bit;
		}
		else root >>= 1;
		bit >>= 2;
	}
	return root;
}

RR5_RENDER_INLINE void rr5_render_button_band(const rr5_button_shape *shape,
	unsigned row, int xy[4])
{
	int dy = 2 * (int)row + 1 - 2 * (int)shape->ry;
	unsigned denominator = 4 * shape->ry * shape->ry;
	uint64_t numerator = (uint64_t)shape->rx * shape->rx * (denominator - (unsigned)(dy * dy));
	unsigned half = rr5_render_button_sqrt((unsigned)(numerator / denominator));
	if (4 * numerator >= ((uint64_t)4 * half * (half + 1) + 1) * denominator)
		half++;
	xy[0] = shape->cx - (int)half;
	xy[1] = shape->cy - (int)shape->ry + (int)row;
	xy[2] = shape->cx + (int)half;
	xy[3] = xy[1] + 1;
}

/* AFAIL=FB_ONLY lets transparent bitmap texels write destination alpha.
 * Keep that full rectangle as the first piece, then paint the oval. */
RR5_RENDER_INLINE void rr5_render_button_piece(const rr5_button_shape *shape,
	unsigned piece, int xy[4], unsigned uv[2])
{
	if (!piece)
	{
		unsigned i;
		for (i = 0; i < 4; i++) xy[i] = shape->bounds[i];
		uv[0] = shape->u - 32 * 16; uv[1] = 80 * 16;
	}
	else
	{
		rr5_render_button_band(shape, piece - 1, xy);
		uv[0] = shape->u; uv[1] = shape->v;
	}
}

/* Exact N-to-N+1 endpoint mappings retain their native nearest samples. */
RR5_RENDER_INLINE unsigned rr5_render_sprite_uv_end(int x0, int x1,
	unsigned u0, unsigned u1, unsigned ratio)
{
	int span = x1 - x0;
	if (x0 < 0 || span <= 0 || (span & 15) || (ratio != 1 && ratio != 2) ||
		(u0 & 15u) || u1 <= u0 || ((unsigned)x0 & (ratio == 1 ? 15u : 7u)) ||
		(uint64_t)(u1 - u0) != (uint64_t)(unsigned)span * ratio + 16u)
		return u1;
	return u1 - 16u;
}

/* Bound an enlarged atlas sprite to the texels touched by its native
 * raster. Half-pixel endpoint sprites otherwise reach neighboring rows
 * that no native sample could see. Preserve the supplied UV mapping. */
RR5_RENDER_INLINE int rr5_render_sprite_axis_clipped(int x0, int x1, unsigned u0,
	unsigned u1, unsigned dimension, int linear, unsigned clip_lo, unsigned clip_hi,
	unsigned *lo, unsigned *hi)
{
	int first, last, swap;
	unsigned uswap;
	int64_t a, b, span, denominator;
	if (x0 > x1)
	{
		swap = x0; x0 = x1; x1 = swap;
		uswap = u0; u0 = u1; u1 = uswap;
	}
	if (x1 <= x0 || !dimension || dimension > 1024 ||
		clip_lo > clip_hi || clip_hi > 2047)
		return 0;
	first = (x0 + 15) / 16;
	last = (x1 + 15) / 16 - 1;
	if (first < (int)clip_lo) first = (int)clip_lo;
	if (last > (int)clip_hi) last = (int)clip_hi;
	if (last < first)
		return 0;
	span = x1 - x0;
	denominator = span * 16;
	a = (int64_t)u0 * span + ((int64_t)first * 16 - x0) * ((int)u1 - (int)u0);
	b = (int64_t)u0 * span + ((int64_t)last * 16 - x0) * ((int)u1 - (int)u0);
	if (a > b) { int64_t tmp = a; a = b; b = tmp; }
	if (linear) { a -= span * 8; b -= span * 8; }
	if (a < 0 || b < 0)
		return 0;
	*lo = (unsigned)(a / denominator);
	*hi = (unsigned)((b + (linear ? denominator - 1 : 0)) / denominator);
	return *lo <= *hi && *hi < dimension;
}

RR5_RENDER_INLINE int rr5_render_sprite_axis(int x0, int x1, unsigned u0,
	unsigned u1, unsigned dimension, int linear, unsigned *lo, unsigned *hi)
{
	return rr5_render_sprite_axis_clipped(x0, x1, u0, u1, dimension, linear,
		0, 2047, lo, hi);
}

typedef struct rr5_field_ui_axis
{
	int p[2];
	unsigned uv[2];
} rr5_field_ui_axis;

/* A nearest UI cell stores two texture rows per native field sample.
 * Recover both rows instead of stretching its half-line endpoint into
 * the next atlas cell. Shared endpoint scaling preserves tiled joins
 * and smooth scrolling. */
RR5_RENDER_INLINE int rr5_render_field_ui_axis(int y0, int y1,
	unsigned v0, unsigned v1, unsigned dimension, rr5_field_ui_axis *out)
{
	unsigned rows, end, phase, delta, native_span;
	phase = v0 & 15u;
	if (y0 < 0 || y1 <= y0 || y1 > 224 * 16 || ((y0 | y1) & 7) ||
		(phase != 0 && phase != 8) || (v1 & 15u) != phase ||
		v1 <= v0 || !dimension || dimension > 1024 || v0 >= dimension * 16)
		return 0;
	delta = v1 - v0;
	native_span = (unsigned)(y1 - y0) * 2;
	if (delta != native_span && (phase || delta != native_span + 16))
		return 0;
	rows = (unsigned)(y1 - y0) / 16;
	if (!rows || (delta == native_span && rows * 32 != delta)) return 0;
	v0 -= phase;
	end = v0 + rows * 32;
	if (end > dimension * 16) return 0;
	out->p[0] = rr5_render_scale(y0, 480, 224);
	out->p[1] = rr5_render_scale(y1, 480, 224);
	out->uv[0] = v0;
	out->uv[1] = end;
	return 1;
}

/* Convert centre-addressed atlas endpoints to cell edges for the
 * reconstructed point-sampled output, without entering adjacent cells. */
RR5_RENDER_INLINE int rr5_render_ui_texel_edges(unsigned u0, unsigned u1,
	unsigned dimension, unsigned edges[2])
{
	unsigned p0 = u0 & 15u, p1 = u1 & 15u;
	if (!dimension || dimension > 1024 || u1 <= u0 ||
		(p0 != 0 && p0 != 8) || (p1 != 0 && p1 != 8)) return 0;
	u0 -= p0; u1 -= p1;
	if (u1 <= u0 || u1 > dimension * 16) return 0;
	edges[0] = u0; edges[1] = u1;
	return 1;
}

/* A native full-frame STQ copy uses the linear minifier at rho=1.
 * Keep that filter after the framebuffer view and destination grow. */
RR5_RENDER_INLINE int rr5_render_linear_frame_copy(uint64_t texture,
	uint64_t tex1, uint64_t clamp, uint64_t frame, uint64_t prim,
	int x0, int y0, int x1, int y1,
	float s0, float t0, float q0, float s1, float t1, float q1)
{
	unsigned base = (unsigned)texture & 16383u;
	return rr5_render_main(frame) && ((prim & 0x1bfu) == 0x16u) &&
		(base == 0 || base == 2240) && ((texture >> 14) & 63u) == 10 &&
		((texture >> 20) & 63u) <= 1 && ((texture >> 26) & 15u) == 10 &&
		(((texture >> 30) & 15u) == 8 || ((texture >> 30) & 15u) == 9) && tex1 == 0x40u &&
		(clamp & 15u) == 5 && x0 >= -16 && x0 <= 16 && y0 >= -16 && y0 <= 16 &&
		x1 - x0 == 640 * 16 && y1 - y0 == 224 * 16 &&
		s0 == 0.0f && t0 == 0.0f && q0 == 1.0f &&
		s1 == 0.625f && t1 == (((texture >> 30) & 15u) == 8 ? 0.875f : 0.4375f) && q1 == 1.0f;
}

/* Preserve CLAMP's original zero lower border. Only its far edge needs
 * tightening when an enlarged, clipped sprite reaches a neighboring
 * atlas row. REPEAT sprites need both ends bounded to their native span. */
RR5_RENDER_INLINE uint64_t rr5_render_sprite_clamp(uint64_t original,
	unsigned x0, unsigned x1, unsigned y0, unsigned y1)
{
	if ((original & 3u) == 1) x0 = 0;
	if (((original >> 2) & 3u) == 1) y0 = 0;
	return 10u | ((uint64_t)x0 << 4) | ((uint64_t)x1 << 14) |
		((uint64_t)y0 << 24) | ((uint64_t)y1 << 34);
}

RR5_RENDER_INLINE void rr5_render_restore_clamp(uint64_t *clamp, uint64_t saved,
	uint32_t *dirty, uint32_t mask, unsigned changed)
{
	if (changed)
	{
		*clamp = saved;
		*dirty |= mask;
	}
}

/* Restore renderer-owned sampler edits after every primitive path. */
RR5_RENDER_INLINE void rr5_render_restore_texture_state(uint64_t* clamp,
	uint64_t saved_clamp, uint64_t* tex1, uint64_t saved_tex1,
	uint32_t* dirty, uint32_t mask, unsigned changed)
{
	rr5_render_restore_clamp(clamp, saved_clamp, dirty, mask, changed & 1u);
	rr5_render_restore_clamp(tex1, saved_tex1, dirty, mask, changed & 2u);
}

RR5_RENDER_INLINE unsigned rr5_render_lower(unsigned value, unsigned n, unsigned d)
{
	return value * n / d;
}

RR5_RENDER_INLINE unsigned rr5_render_upper(unsigned value, unsigned n, unsigned d)
{
	unsigned scaled = ((value + 1) * n + d - 1) / d;
	return scaled > 2048 ? 2047 : scaled - 1;
}

RR5_RENDER_INLINE uint64_t rr5_render_scissor(uint64_t raw, unsigned width)
{
	unsigned x0, x1, y0, y1;
	if (width != 640 && width != 720)
		return raw;
	x0 = (unsigned)raw & 2047u;
	x1 = (unsigned)(raw >> 16) & 2047u;
	y0 = (unsigned)(raw >> 32) & 2047u;
	y1 = (unsigned)(raw >> 48) & 2047u;
	/* An empty native scissor must remain empty. */
	if (x0 > x1 || y0 > y1)
		return raw;
	x0 = rr5_render_lower(x0, width, 640);
	x1 = rr5_render_upper(x1, width, 640);
	y0 = rr5_render_lower(y0, 480, 224);
	y1 = rr5_render_upper(y1, 480, 224);
	if (x0 > 2047) x0 = 2047;
	if (y0 > 2047) y0 = 2047;
	return (uint64_t)x0 | ((uint64_t)x1 << 16) |
		((uint64_t)y0 << 32) | ((uint64_t)y1 << 48);
}

/* Texture keys retain native bases. The renderer resolves those keys to
 * physical storage explicitly; no texture-control bit doubles as a bank. */
RR5_RENDER_INLINE int rr5_render_indexed(unsigned psm)
{
	return psm == 0x13 || psm == 0x14 || psm == 0x1b || psm == 0x24 || psm == 0x2c;
}

RR5_RENDER_INLINE int rr5_render_frame_texture(uint64_t raw)
{
	const unsigned base = (unsigned)raw & 16383u;
	const unsigned psm = (unsigned)(raw >> 20) & 63u;
	/* High-byte indexed formats share the CT32 pixel address layout. */
	return (psm == 0 || psm == 1 || psm == 0x1b || psm == 0x24 || psm == 0x2c) &&
		((raw >> 14) & 63u) == 10 && (base == 0 || base == 2240);
}

RR5_RENDER_INLINE uint64_t rr5_render_clamp(uint64_t raw, unsigned width)
{
	unsigned axis, shift, minimum, maximum, n, d;
	for (axis = 0; axis < 2; axis++)
	{
		if (((raw >> (axis * 2)) & 3u) != 2)
			continue;
		shift = 4 + axis * 20;
		minimum = (unsigned)(raw >> shift) & 1023u;
		maximum = (unsigned)(raw >> (shift + 10)) & 1023u;
		n = axis ? 480 : width;
		d = axis ? 224 : 640;
		minimum = rr5_render_lower(minimum, n, d);
		maximum = rr5_render_upper(maximum, n, d);
		if (minimum > 1023) minimum = 1023;
		if (maximum > 1023) maximum = 1023;
		raw &= ~((uint64_t)0xfffffu << shift);
		raw |= ((uint64_t)minimum | ((uint64_t)maximum << 10)) << shift;
	}
	return raw;
}

RR5_RENDER_INLINE void rr5_render_attribute(float *s, float *t, uint16_t *u, uint16_t *v,
	uint64_t native_texture, unsigned width)
{
	unsigned height;
	if ((width != 640 && width != 720) || !rr5_render_frame_texture(native_texture))
		return;
	height = 1u << ((unsigned)(native_texture >> 30) & 15u);
	*s *= (float)width / 640.0f;
	*t *= ((float)height / 512.0f) * (480.0f / 224.0f);
	*u = (uint16_t)rr5_render_scale(*u, width, 640);
	*v = (uint16_t)rr5_render_scale(*v, 480, 224);
}

/* Packed XYZF contains the VU's FTOI4 Z result. Hardware Z24 discards
 * its four fractional bits. The MAX view retains those bits in Z32;
 * fixed-depth/register-list values move to the same 28-bit scale.
 * This is four additional useful bits, not a claim of 32-bit geometry. */
RR5_RENDER_INLINE uint32_t rr5_render_depth(uint32_t value, int packed_ftoi4)
{
	if (packed_ftoi4)
		return value & 0x0fffffffu;
	value &= 0x00ffffffu;
	return value == 0x00ffffffu ? 0x0fffffffu : value << 4;
}

RR5_RENDER_INLINE uint32_t rr5_render_texture_base(uint64_t raw, unsigned width)
{
	unsigned psm = (unsigned)(raw >> 20) & 63u;
	uint32_t base = (uint32_t)raw & 16383u;
	unsigned stride = (unsigned)(raw >> 14) & 63u;
	if (width != 640 && width != 720)
		return base;
	if (rr5_render_full_lookup(raw, width))
	{
		unsigned bank = base >= 8960u;
		return rr5_render_colour_page(bank ? 70u : 0u, width) * 32u + base - (bank ? 8960u : 0u);
	}
	if ((psm == 0 || psm == 1 || psm == 0x1b || psm == 0x24 || psm == 0x2c) &&
		(stride == 10 || (width == 720 && stride == 12)) &&
		(base == 0 || base == 2240))
		base = rr5_render_colour_page(base / 32u, width) * 32u;
	return base;
}

RR5_RENDER_INLINE uint64_t rr5_render_texture(uint64_t raw, unsigned width)
{
	unsigned base = (unsigned)raw & 16383u;
	unsigned stride = (unsigned)(raw >> 14) & 63u;
	if (width != 640 && width != 720)
		return raw;
	if (!rr5_render_frame_texture(raw) || stride != 10 || (base != 0 && base != 70u * 32u))
		return raw;
	raw &= ~(((uint64_t)63 << 14) | ((uint64_t)15 << 30));
	raw |= (uint64_t)(width == 720 ? 12 : 10) << 14;
	raw |= (uint64_t)9 << 30; /* 512 source rows for a full-height buffer. */
	return raw;
}

RR5_RENDER_INLINE void rr5_render_context(void *destination, const void *source,
	unsigned width, unsigned mode)
{
	uint64_t q[12];
	uint64_t native_texture;
	unsigned physical;
	memcpy(q, source, sizeof(q));
	if (!mode || (width != 640 && width != 720))
	{
		memcpy(destination, q, sizeof(q));
		return;
	}
	/* Context order: TEX0, TEX1, CLAMP, XYOFFSET, MIPTBP1, MIPTBP2,
	 * SCISSOR, ALPHA, TEST, FBA, FRAME, ZBUF. */
	native_texture = q[0];
	q[0] = rr5_render_texture(q[0], width);
	if (rr5_render_channel_tile(native_texture, q[2], q[7], q[10]))
	{
		q[0] &= ~(((uint64_t)15 << 26) | ((uint64_t)15 << 30));
		q[0] |= ((uint64_t)6 << 26) | ((uint64_t)5 << 30);
	}
	if (rr5_render_frame_texture(native_texture))
		q[2] = rr5_render_clamp(q[2], width);
	if (rr5_render_main(q[10]))
	{
		physical = rr5_render_colour_page((unsigned)q[10] & 511u, width);
		q[10] &= ~((uint64_t)1023u | ((uint64_t)63u << 16));
		q[10] |= physical | ((uint64_t)(width == 720 ? 12 : 10) << 16);
		q[6] = rr5_render_scissor(q[6], width);
		if (((unsigned)q[11] & 511u) == 140)
		{
			q[11] &= ~(uint64_t)1023u;
			q[11] |= 512u + 2u * rr5_render_pages(width);
			if (mode == 2 && ((q[11] >> 24) & 15u) == 1)
				q[11] &= ~((uint64_t)1 << 24); /* PSMZ24 -> PSMZ32 */
		}
	}
	else if (rr5_render_depth_target(q[10]))
	{
		q[10] &= ~((uint64_t)1023u | ((uint64_t)63u << 16));
		q[10] |= (512u + 2u * rr5_render_pages(width)) |
			((uint64_t)(width == 720 ? 12 : 10) << 16);
		if (mode == 2)
		{
			q[10] &= ~((uint64_t)1 << 24);
			/* The FRAME clear writes the same 28-bit scale as geometry. */
			q[10] = (q[10] & 0xffffffffu) |
				((uint64_t)(((uint32_t)(q[10] >> 32) & 0x00ffffffu) << 4) << 32);
		}
		q[6] = rr5_render_scissor(q[6], width);
		if (((unsigned)q[11] & 511u) == 140)
		{
			q[11] &= ~(uint64_t)1023u;
			q[11] |= 512u + 2u * rr5_render_pages(width);
			if (mode == 2 && ((q[11] >> 24) & 15u) == 1)
				q[11] &= ~((uint64_t)1 << 24);
		}
	}
	memcpy(destination, q, sizeof(q));
}

RR5_RENDER_INLINE uint64_t rr5_render_dispfb(uint64_t raw, unsigned width)
{
	unsigned base = (unsigned)raw & 511u;
	unsigned physical;
	if (width != 640 && width != 720)
		return raw;
	if (((raw >> 9) & 63u) != 10 || (base != 0 && base != 70))
		return raw;
	physical = rr5_render_colour_page(base, width);
	raw &= ~((uint64_t)32767u | ((uint64_t)1 << 20));
	raw |= (physical & 511u) | ((uint64_t)(width == 720 ? 12 : 10) << 9);
	if (physical & 512u)
		raw |= (uint64_t)1 << 20;
	return raw;
}

typedef struct rr5_render_cache
{
	unsigned width, mode, valid;
	uint64_t source[2][12];
	/* The adapter lends two typed, 96-byte context objects for the cache's
	 * lifetime. The cache owns only its keys, not those borrowed objects. */
	void *view[2];
} rr5_render_cache;

/* These are boot/teardown operations. OFF allocates no context cache. */
RR5_RENDER_INLINE rr5_render_cache *rr5_render_cache_create(unsigned width, unsigned mode)
{
	rr5_render_cache *cache;
	if ((width != 640 && width != 720) || (mode != 1 && mode != 2))
		return NULL;
	cache = (rr5_render_cache *)malloc(sizeof(*cache));
	if (!cache)
		return NULL;
	cache->width = width;
	cache->mode = mode;
	cache->valid = 0;
	cache->view[0] = cache->view[1] = NULL;
	return cache;
}

RR5_RENDER_INLINE void *rr5_render_cache_view(rr5_render_cache *cache, void *source, unsigned index)
{
	if (!cache || index > 1 || !cache->view[index])
		return source;
	if (!(cache->valid & (1u << index)) ||
		memcmp(cache->source[index], source, sizeof(cache->source[index])))
	{
		memcpy(cache->source[index], source, sizeof(cache->source[index]));
		rr5_render_context(cache->view[index], source, cache->width, cache->mode);
		cache->valid |= 1u << index;
	}
	return cache->view[index];
}

RR5_RENDER_INLINE void rr5_render_cache_destroy(rr5_render_cache *cache)
{
	free(cache);
}

#undef RR5_RENDER_INLINE
#endif
