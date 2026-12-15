/* pgs_prim_raster.h against the middle of GSInterface::drawing_kick_append
 * it replaces (pgs_prim_raster_reference.hpp, from git), on random
 * primitives: points' sprites, lines and triangles, AA1 on and off, field
 * aware rendering or not at every Y sampling rate, scissors that clip them
 * partly or away (recomputed or kept), frame buffers of every width, some
 * of them drawn past the frame buffer's edge and wrapped (by 64 and 128
 * pixel pages), and scissors with their pad bits set. The scissor state,
 * the pixel box, the subpixel box, the shape's state bits, the wrap's box and
 * moved positions, and the render pass box grown must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_prim_raster_reference.hpp"
#include "pgs_prim_raster.h"

using namespace RefPrimRaster;

static uint64_t s_rng = 0x6a09e667f3bcc909ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }
static int32_t sub(void)
{
	/* subpixel coordinates: mostly on screen, sometimes far off it */
	return rnd_n(8) ? (int32_t)rnd_n(2048 * 16) : (int32_t)rnd_n(65536 * 4) - 65536 * 2;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, kept = 0, wrapped = 0, grown = 0;
	Interface o;
	int32_t sci_lo[2] = { 0, 0 }, sci_hi[2] = { 0, 0 }, hi_x_fb = 0;
	int can_wrap = 0;
	uint64_t frame = 0;

	for (unsigned i = 0; i < n; i++)
	{
		ContextState ctx;
		const uint32_t sx0 = rnd_n(2048), sy0 = rnd_n(2048);
		const uint32_t sx1 = rnd_n(2) ? sx0 + rnd_n(2048 - sx0) : rnd_n(2048);
		const uint32_t sy1 = rnd_n(2) ? sy0 + rnd_n(2048 - sy0) : rnd_n(2048);
		ctx.scissor.bits = (uint64_t)sx0 | (uint64_t)sx1 << 16 | (uint64_t)sy0 << 32 | (uint64_t)sy1 << 48 |
		                   (((uint64_t)rnd() << 40 ^ (uint64_t)rnd() << 20 ^ rnd()) & 0xf800f800f800f800ull) * (rnd_n(4) == 0);
		o.registers.prim.bits = rnd_n(2048);
		o.render_pass.field_aware_rendering = rnd_n(3) == 0;
		o.sampling_rate_y_log2 = rnd_n(4);
		/* FRAME changes dirty the scissor, as in GSInterface */
		if (rnd_n(3) == 0 || i == 0)
		{
			o.state_tracker.dirty_flags |= STATE_DIRTY_SCISSOR_BIT;
			frame = (uint64_t)(rnd_n(4) ? rnd_n(12) : rnd_n(64)) << 16 | rnd();
		}
		ctx.frame.bits = frame;

		const unsigned num_vertices = 1 + rnd_n(3);
		const bool quad = num_vertices == 2 && rnd_n(2);
		const bool field_line = num_vertices == 2 && !quad && rnd_n(8) == 0;
		const bool field_point = num_vertices == 1 && rnd_n(4) == 0;
		const bool is_line = !quad && num_vertices == 2 && !field_line;
		VertexPosition pos[3], npos[3];
		memset(pos, 0, sizeof(pos));
		for (unsigned v = 0; v < 3; v++)
		{
			pos[v].pos.x = sub();
			pos[v].pos.y = sub();
		}
		if (rnd_n(2))
		{
			/* small primitives near each other */
			for (unsigned v = 1; v < 3; v++)
			{
				pos[v].pos.x = pos[0].pos.x + (int32_t)rnd_n(64) - 16;
				pos[v].pos.y = pos[0].pos.y + (int32_t)rnd_n(64) - 16;
			}
		}
		memcpy(npos, pos, sizeof(pos));

		/* the new: scissor when dirty, then the box */
		const bool dirty = (o.state_tracker.dirty_flags & STATE_DIRTY_SCISSOR_BIT) != 0;
		if (dirty)
			pgs_scissor_derive(ctx.scissor.bits, uint32_t(ctx.frame.desc.FBW), sci_lo, sci_hi, &hi_x_fb, &can_wrap);
		const int32_t snap = o.render_pass.field_aware_rendering ? 0 :
		                     (1 << int(PGS_SUBPIXEL_BITS - o.sampling_rate_y_log2)) - 1;
		const bool aa1 = o.registers.prim.desc.enables_aa1();
		int32_t nbb[4], npre_lo[2], npre_hi[2];
		const int nkeep = pgs_prim_bb(&npos[0].pos, &npos[1].pos, &npos[2].pos, num_vertices == 3, snap,
		                              is_line || aa1, sci_lo, sci_hi, npre_lo, npre_hi, nbb);

		ivec2 pre_lo = {}, pre_hi = {};
		ivec4 bb;
		const bool keep = o.box(pos, num_vertices, is_line, ctx, pre_lo, pre_hi, bb);

		bool bad = keep != (nkeep != 0) || o.render_pass.scissor_lo.x != sci_lo[0] ||
		           o.render_pass.scissor_lo.y != sci_lo[1] || o.render_pass.scissor_hi.x != sci_hi[0] ||
		           o.render_pass.scissor_hi.y != sci_hi[1] || o.render_pass.scissor_hi_x_fb != hi_x_fb ||
		           o.render_pass.can_fb_wraparound != (can_wrap != 0);
		if (keep && !bad)
			bad = memcmp(&bb, nbb, sizeof(nbb)) || pre_lo.x != npre_lo[0] || pre_lo.y != npre_lo[1] ||
			      pre_hi.x != npre_hi[0] || pre_hi.y != npre_hi[1];

		/* the shape */
		const uint32_t state = rnd();
		o.render_pass.current_instance = rnd_n(8);
		if (o.shape(state, quad, field_line, field_point, is_line, num_vertices) !=
		    pgs_prim_shape_state(state, quad || field_line || field_point, is_line, num_vertices == 1,
		                         o.render_pass.current_instance))
			bad = true;

		if (keep && !bad)
		{
			kept++;
			/* the wrap, where it can */
			Instance inst;
			inst.fb_page_width_log2 = 6 + (rnd_n(4) == 0); /* 8-bit frames' pages are 128 wide */
			inst.fb_page_height_log2 = 5 + rnd_n(2);
			const bool past = o.render_pass.can_fb_wraparound && bb.x > o.render_pass.scissor_hi_x_fb;
			const bool wkeep = o.wrap(bb, pos, num_vertices, ctx, inst);
			int wnkeep = 1;
			if (can_wrap)
			{
				int32_t sx, sy;
				wnkeep = pgs_prim_fb_wrap(nbb, hi_x_fb, -int(ctx.frame.desc.FBW << inst.fb_page_width_log2),
				                          int(1u << inst.fb_page_height_log2), &sx, &sy);
				if (sx | sy)
					for (unsigned v = 0; v < num_vertices; v++)
					{
						npos[v].pos.x += sx * (1 << PGS_SUBPIXEL_BITS);
						npos[v].pos.y += sy * (1 << PGS_SUBPIXEL_BITS);
					}
			}
			wrapped += past;
			if (wkeep != (wnkeep != 0) || memcmp(pos, npos, sizeof(pos)) || (wkeep && memcmp(&bb, nbb, sizeof(nbb))))
				bad = true;

			/* the render pass box */
			if (wkeep && !bad)
			{
				ivec4 cur;
				int32_t ncur[4];
				cur.x = (int32_t)rnd_n(2048); cur.y = (int32_t)rnd_n(2048);
				cur.z = (int32_t)rnd_n(2048); cur.w = (int32_t)rnd_n(2048);
				if (rnd_n(4) == 0)
					cur = bb;
				memcpy(ncur, &cur, sizeof(ncur));
				const bool g = o.grow(cur, bb);
				grown += g;
				if (g != (pgs_bb_grow(ncur, nbb) != 0) || memcmp(&cur, ncur, sizeof(ncur)))
					bad = true;
			}
		}

		if (bad && fails++ < 5)
			printf("FAIL %u: nv %u keep %d/%d bb %d %d %d %d / %d %d %d %d\n", i, num_vertices, keep, nkeep,
			       bb.x, bb.y, bb.z, bb.w, nbb[0], nbb[1], nbb[2], nbb[3]);
	}
	printf("%s: pgs_prim_raster, %u primitives (%u not clipped away, %u wrapped, %u grew the box), %u differ\n",
	       fails ? "FAIL" : "PASS", n, kept, wrapped, grown, fails);
	return fails ? 1 : 0;
}
