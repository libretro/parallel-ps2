/* pgs_texture_cache_policy (pgs_texture_policy.c) against the middle of
 * GSInterface::drawing_kick_update_texture it replaces
 * (pgs_texture_policy_reference.hpp, from git), on random draws: every
 * feedback mode, sprites and not, channel shuffles, tiny sprites on wide
 * frames with their boxes close or far apart, in-place linear blurs,
 * region clamps that do or do not overlap the draw, parallelogram
 * candidates, potential feedback on textures wider than their stride, and
 * UV boxes inside, wrapping past and outside the texture. Whether it is
 * cached long term, whether its pages are tracked, and the upload's CLAMP
 * and TEX1 must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_texture_policy_reference.hpp"
#include "pgs_util.h"
#include "pgs_texture_policy.h"

using namespace RefTexPolicy;

static uint64_t s_rng = 0x3c6ef372fe94f82bull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }
static uint64_t rnd64(void) { return (uint64_t)rnd() << 32 ^ rnd() ^ (uint64_t)rnd() << 16; }
static int coord(int size) { return rnd_n(8) ? (int)rnd_n(size) : (int)rnd_n(2 * size + 64) - size - 32; }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, long_term = 0, tracked = 0;
	static const uint32_t psms[] = { PSMCT32, PSMCT16, PSMT8, PSMT4, PSMZ32 };

	for (unsigned i = 0; i < n; i++)
	{
		Interface o;
		o.render_pass.current_primitive_is_channel_shuffle = rnd_n(4) == 0;
		o.render_pass.last_triangle_is_parallelogram_candidate = rnd_n(2);
		o.render_pass.is_potential_feedback = rnd_n(3) == 0;
		o.hacks.disable_mipmaps = rnd_n(4) == 0;
		const FBFeedbackMode mode = FBFeedbackMode(rnd_n(5) < 3 ? 2 : rnd_n(4));

		Reg64<PRIMBits> prim;
		prim.bits = (rnd64() & ~(uint64_t)7) | (rnd_n(2) ? 6u : rnd_n(8));
		ContextState ctx;
		ctx.frame.bits = (uint64_t)(rnd_n(3) ? 4 + rnd_n(20) : rnd_n(64)) << 16 | rnd();

		TextureDescriptor d;
		const uint32_t tw = rnd_n(11), th = rnd_n(11);
		d.tex0.bits = (uint64_t)psms[rnd_n(5)] << 20 | (uint64_t)(rnd_n(3) ? rnd_n(4) : rnd_n(64)) << 14 |
		              (uint64_t)tw << 26 | (uint64_t)th << 30 | rnd_n(1u << 14);
		d.tex1.bits = rnd64();
		uint64_t clamp = rnd64() & ((uint64_t)1 << 44) - 1;
		if (rnd_n(2))
			clamp = (clamp & ~(uint64_t)15) | (rnd_n(2) ? 0xa : (rnd_n(4) | rnd_n(4) << 2));
		d.clamp.bits = clamp;

		/* boxes: often tiny and close, sometimes far, sometimes huge */
		ivec4 bb, uv;
		const int w = 1 << tw, h = 1 << th;
		bb.x = coord(w); bb.y = coord(h);
		bb.z = bb.x + (rnd_n(2) ? (int)rnd_n(16) : (int)rnd_n(2 * w));
		bb.w = bb.y + (rnd_n(2) ? (int)rnd_n(16) : (int)rnd_n(2 * h));
		switch (rnd_n(4))
		{
		case 0: uv = bb; break;
		case 1: uv.x = bb.x + (int)rnd_n(9) - 4; uv.y = bb.y + (int)rnd_n(9) - 4;
		        uv.z = uv.x + (bb.z - bb.x) + (int)rnd_n(4) - 1; uv.w = uv.y + (bb.w - bb.y) + (int)rnd_n(4) - 1; break;
		case 2: uv.x = bb.x + (int)rnd_n(200) - 100; uv.y = bb.y + (int)rnd_n(200) - 100;
		        uv.z = uv.x + (int)rnd_n(16); uv.w = uv.y + (int)rnd_n(16); break;
		default: uv.x = coord(w); uv.y = coord(h); uv.z = uv.x + (int)rnd_n(w + 32); uv.w = uv.y + (int)rnd_n(h + 32); break;
		}

		uint64_t new_clamp = d.clamp.bits, new_tex1 = d.tex1.bits;
		pgs_texture_policy_input in;
		in.feedback_mode = (uint32_t)mode;
		in.prim = prim.bits;
		in.frame = ctx.frame.bits;
		in.tex0 = d.tex0.bits;
		in.channel_shuffle = o.render_pass.current_primitive_is_channel_shuffle;
		in.parallelogram_candidate = o.render_pass.last_triangle_is_parallelogram_candidate;
		in.potential_feedback = o.render_pass.is_potential_feedback;
		in.disable_mipmaps = o.hacks.disable_mipmaps;
		in.uv_bb = &uv.x;
		in.bb = &bb.x;
		pgs_texture_policy p;
		pgs_texture_cache_policy(&in, &new_clamp, &new_tex1, &p);

		bool lt = false, tr = false;
		o.policy(mode, prim, ctx, d, uv, bb, uint32_t(d.tex0.desc.PSM), lt, tr);
		long_term += lt;
		tracked += tr;
		if (lt != (p.long_term != 0) || tr != (p.track_source_pages != 0) || d.clamp.bits != new_clamp ||
		    d.tex1.bits != new_tex1)
		{
			if (fails++ < 5)
				printf("FAIL %u: long %d/%d track %d/%d clamp %011llx/%011llx tex1 %016llx/%016llx\n", i, lt, p.long_term,
				       tr, p.track_source_pages, (unsigned long long)d.clamp.bits, (unsigned long long)new_clamp,
				       (unsigned long long)d.tex1.bits, (unsigned long long)new_tex1);
		}
	}
	printf("%s: pgs_texture_policy, %u draws (%u cached long term, %u pages tracked), %u differ\n",
	       fails ? "FAIL" : "PASS", n, long_term, tracked, fails);
	return fails ? 1 : 0;
}
