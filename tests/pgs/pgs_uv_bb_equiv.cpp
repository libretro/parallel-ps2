/* pgs_compute_uv_bb and pgs_deduce_color_feedback_mode (pgs_util.c)
 * against the compute_uv_bb and deduce_color_feedback_mode templates
 * they replace (pgs_uv_bb_reference.hpp), for sprites, triangles and
 * lines, conservative or not.
 *
 * Half the primitives are built to map 1:1: each vertex's texel is its
 * pixel plus a fixed offset in subtexels (8 is the centre), as UV or as
 * S/T over a shared Q, so that the pixel answer and the slice answer
 * around it both come up. The rest are random: Q of zero, NaN, infinity,
 * negative, tiny and huge (S/Q past an int32), Q differing per vertex,
 * any texture size, wrap mode and region, linear and nearest
 * magnification, frame boxes inside and outside the texture. Every box,
 * every vertex coordinate given back, the perspective flag and the mode
 * must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "pgs_uv_bb_reference.hpp"
#include "pgs_util.h"

using namespace pgs_uv_bb_reference;

static uint64_t s_rng = 0xD1B54A32D192ED03ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static float rnd_q(void)
{
	switch (rnd_n(12))
	{
	case 0: return 0.0f;
	case 1: return -0.0f;
	case 2: return NAN;
	case 3: return INFINITY;
	case 4: return -1.0f - (float)rnd_n(100) / 7.0f;
	case 5: return 1e-30f;
	case 6: return 1e30f;
	default: return 0.25f + (float)rnd_n(1000) / 250.0f;
	}
}

static float rnd_st(void)
{
	switch (rnd_n(10))
	{
	case 0: return NAN;
	case 1: return 1e20f;
	case 2: return -1e20f;
	default: return ((float)rnd_n(4000) - 1000.0f) / 997.0f;
	}
}

static unsigned s_fails, s_checks;
static unsigned s_modes[4];

template <bool quad, unsigned num_vertices>
static void check(const VertexPosition *pos, const VertexAttribute *attr, const ContextState &ctx,
                  const Reg64<PRIMBits> &prim, const ivec4 &bb, unsigned i)
{
	/* the conservative and the plain box, coordinates and perspective */
	for (int conservative = 0; conservative < 2; conservative++)
	{
		ivec4 bb_old = { 1, 2, 3, 4 }, bb_new = { 1, 2, 3, 4 };
		ivec2 uvs_old[3] = {};
		int32_t uvs_new[6] = { 0, 0, 0, 0, 0, 0 };
		bool persp_old = true;
		int persp_new = 1;
		const bool with_out = rnd_n(4) != 0;
		if (conservative)
			compute_uv_bb<quad, num_vertices, true>(attr, ctx, prim.desc, bb_old, with_out ? uvs_old : nullptr,
			                                         with_out ? &persp_old : nullptr);
		else
			compute_uv_bb<quad, num_vertices, false>(attr, ctx, prim.desc, bb_old, with_out ? uvs_old : nullptr,
			                                          with_out ? &persp_old : nullptr);
		pgs_compute_uv_bb(attr, ctx.tex0.bits, ctx.tex1.bits, prim.bits, quad, conservative,
		                  &bb_new.x, with_out ? uvs_new : nullptr, with_out ? &persp_new : nullptr);
		s_checks++;
		if (memcmp(&bb_old, &bb_new, sizeof(bb_old)) != 0
		    || (with_out && (memcmp(uvs_old, uvs_new, sizeof(uvs_new)) != 0 || persp_old != (persp_new != 0))))
		{
			if (s_fails++ < 10)
				printf("FAIL %u: uv box (quad %d, %u vertices, conservative %d): %d %d %d %d against %d %d %d %d\n",
				       i, quad, num_vertices, conservative, bb_old.x, bb_old.y, bb_old.z, bb_old.w, bb_new.x,
				       bb_new.y, bb_new.z, bb_new.w);
		}
	}

	{
		ivec4 uv_old = { 5, 6, 7, 8 }, uv_new = { 5, 6, 7, 8 };
		const FBFeedbackMode m_old = deduce_color_feedback_mode<quad, num_vertices>(pos, attr, ctx, prim.desc,
		                                                                           uv_old, bb);
		const int m_new = pgs_deduce_color_feedback_mode(pos, attr, ctx.tex0.bits, ctx.tex1.bits, ctx.clamp.bits,
		                                                 prim.bits, quad, num_vertices, &uv_new.x, &bb.x);
		s_checks++;
		s_modes[(int)m_old & 3]++;
		if ((int)m_old != m_new || memcmp(&uv_old, &uv_new, sizeof(uv_old)) != 0)
		{
			if (s_fails++ < 10)
				printf("FAIL %u: mode (quad %d, %u vertices) %d against %d\n", i, quad, num_vertices, (int)m_old,
				       m_new);
		}
	}
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 400000;
	unsigned i;

	for (i = 0; i < n; i++)
	{
		VertexPosition pos[3];
		VertexAttribute attr[3];
		ContextState ctx;
		Reg64<PRIMBits> prim;
		ivec4 bb;
		const unsigned shape = rnd_n(4); /* sprite, triangle, line (2 and 3) */
		const bool mapped = rnd_n(2) != 0;
		const uint32_t tw = rnd_n(8) ? rnd_n(11) : rnd_n(16);
		const uint32_t th = rnd_n(8) ? rnd_n(11) : rnd_n(16);
		unsigned k;

		memset(pos, 0, sizeof(pos));
		memset(attr, 0, sizeof(attr));
		ctx.tex0.bits = ((uint64_t)rnd() << 32 | rnd()) & ~((uint64_t)0xff << 26);
		ctx.tex0.bits |= (uint64_t)tw << 26 | (uint64_t)th << 30;
		ctx.tex1.bits = (uint64_t)rnd() << 32 | rnd();
		ctx.clamp.bits = (uint64_t)rnd() << 32 | rnd();
		prim.bits = (uint64_t)rnd() << 32 | rnd();

		if (mapped)
		{
			/* texel = pixel + offset subtexels: 8 the centre, 0..15
			 * nearest's snap, outside it the slices */
			const int32_t off = rnd_n(3) ? 8 : (int32_t)rnd_n(24) - 4;
			/* (one vertex, any of them, sometimes off by its own amount) */
			const uint32_t odd_vertex = rnd_n(3);
			const int32_t off2 = rnd_n(4) ? off : (int32_t)rnd_n(24) - 4;
			const int32_t size_x = 1 << (tw > 10 ? 10 : tw), size_y = 1 << (th > 10 ? 10 : th);
			const bool fst = rnd_n(2) != 0;
			const float q = rnd_n(4) ? 1.0f : 0.5f + (float)rnd_n(8) / 4.0f;
			prim.bits = (prim.bits & ~(uint64_t)(1u << 8)) | (uint64_t)fst << 8;
			if (rnd_n(2))
				ctx.tex1.bits = (ctx.tex1.bits & ~(uint64_t)(1u << 5)) | (uint64_t)(off == 8) << 5;
			for (k = 0; k < 3; k++)
			{
				const int32_t px = (int32_t)rnd_n((uint32_t)size_x + 4) << 4;
				const int32_t py = (int32_t)rnd_n((uint32_t)size_y + 4) << 4;
				const int32_t u = px + (k == odd_vertex ? off2 : off);
				const int32_t v = py + (k == odd_vertex && rnd_n(2) ? off2 : off);
				pos[k].pos.x = px;
				pos[k].pos.y = py;
				attr[k].q = q;
				if (fst)
				{
					attr[k].uv.x = (uint16_t)u;
					attr[k].uv.y = (uint16_t)v;
				}
				else
				{
					attr[k].st.x = (float)u / (float)(size_x * 16) * q;
					attr[k].st.y = (float)v / (float)(size_y * 16) * q;
				}
			}
			bb.x = pos[0].pos.x >> 4;
			bb.y = pos[0].pos.y >> 4;
			bb.z = bb.x + (int32_t)rnd_n(8);
			bb.w = bb.y + (int32_t)rnd_n(8);
		}
		else
		{
			for (k = 0; k < 3; k++)
			{
				pos[k].pos.x = (int32_t)rnd_n(1u << 16) - (1 << 14);
				pos[k].pos.y = (int32_t)rnd_n(1u << 16) - (1 << 14);
				attr[k].st.x = rnd_st();
				attr[k].st.y = rnd_st();
				attr[k].q = rnd_n(3) ? rnd_q() : attr[0].q;
				attr[k].uv.x = (uint16_t)rnd();
				attr[k].uv.y = (uint16_t)rnd();
			}
			bb.x = (int32_t)rnd_n(1100) - 30;
			bb.y = (int32_t)rnd_n(1100) - 30;
			bb.z = bb.x + (int32_t)rnd_n(64);
			bb.w = bb.y + (int32_t)rnd_n(64);
		}

		switch (shape)
		{
		case 0: check<true, 2>(pos, attr, ctx, prim, bb, i); break;
		case 1: check<false, 3>(pos, attr, ctx, prim, bb, i); break;
		case 2: check<false, 2>(pos, attr, ctx, prim, bb, i); break;
		default: check<true, 1>(pos, attr, ctx, prim, bb, i); break;
		}
	}

	printf("%s: pgs_uv_bb, %u primitives, %u checks (modes: %u none, %u pixel, %u sliced), %u differ\n",
	       s_fails ? "FAIL" : "PASS", n, s_checks, s_modes[0], s_modes[1], s_modes[2], s_fails);
	return s_fails != 0;
}
