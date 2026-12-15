/* pgs_prim_state.c against GSInterface::drawing_kick_update_state and
 * drawing_kick_update_state_vector it replaces
 * (pgs_prim_state_reference.hpp, from git), on random registers: every
 * primitive kind, texture filters, mipmaps on and off, wrap modes, alpha
 * and depth tests (the degenerate alpha tests among them), blending from
 * the frame, dithering, AA1, scan masks with tall and short boxes,
 * per-sample textures, the feedback texture index, and feedback per pixel
 * or not. The state vector, the template's words, the per-primitive
 * record's base and the render pass's AA1, scan mask and progressive
 * timeout must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_prim_state_reference.hpp"
#include "pgs_prim_state.h"

using namespace RefPrimState;

static uint64_t s_rng = 0xbb67ae8584caa73bull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }
static uint64_t rnd64(void) { return (uint64_t)rnd() << 32 ^ rnd() ^ (uint64_t)rnd() << 16; }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, textured = 0, opaque = 0, aa1 = 0, tall = 0;

	for (unsigned i = 0; i < n; i++)
	{
		static Interface o;
		o = Interface();
		const unsigned ctxt = rnd_n(2);
		ContextState &c = o.registers.ctx[ctxt];
		/* PRIM: a kind, then flags (CTXT the context set up) */
		o.registers.prim.bits = (rnd64() & ~(uint64_t)(1u << 9)) | (uint64_t)ctxt << 9;
		c.tex0.bits = rnd64();
		c.tex1.bits = rnd_n(3) ? (rnd64() & ~((uint64_t)7 << 6)) | (uint64_t)rnd_n(8) << 6 : 0;
		c.clamp.bits = rnd64();
		c.alpha.bits = rnd_n(3) ? rnd64() : 0;
		/* tests: the degenerate alpha tests often */
		uint64_t test = rnd64() & 0x7ffff;
		if (rnd_n(2))
			test = (test & ~(uint64_t)0xe) | (uint64_t)(rnd_n(2) ? ATST_NEVER : ATST_ALWAYS) << 1;
		c.test.bits = test;
		c.fba.bits = rnd64();
		c.frame.bits = rnd64();
		c.zbuf.bits = rnd64();
		o.registers.texa.bits = rnd64();
		o.registers.fogcol.bits = rnd64();
		o.registers.dimx.bits = rnd64();
		o.registers.dthe.bits = rnd64();
		o.registers.colclamp.bits = rnd64();
		o.registers.pabe.bits = rnd64();
		o.registers.scanmsk.bits = rnd64();
		o.hacks.disable_mipmaps = rnd_n(4) == 0;
		o.render_pass.is_color_feedback = rnd_n(4) == 0;
		o.render_pass.is_depth_feedback = rnd_n(6) == 0;
		const uint32_t tex_index = rnd_n(4) ? rnd_n(MaxTextures) : (rnd_n(2) ? 1u << (TEX_TEXTURE_INDEX_BITS - 1) | rnd_n(8) : rnd_n(1u << TEX_TEXTURE_INDEX_BITS));
		o.test_tex_index = tex_index;
		if (tex_index < MaxTextures)
		{
			o.render_pass.tex_infos[tex_index].info.arrayed = rnd_n(3) == 0;
			o.render_pass.tex_infos[tex_index].info.flags = rnd_n(2) ? TEX_INFO_FORCE_SAMPLE_MAPPING : 0;
		}
		o.state_index = rnd_n(1u << 12);
		const FBFeedbackMode mode = FBFeedbackMode(rnd_n(4));
		ivec4 bb;
		bb.x = (int32_t)rnd_n(640); bb.y = (int32_t)rnd_n(480); bb.z = bb.x + (int32_t)rnd_n(640);
		bb.w = bb.y + (int32_t)(rnd_n(2) ? rnd_n(1000) : 399 + rnd_n(4));
		const ivec4 uv_bb = bb;

		o.drawing_kick_update_state(mode, uv_bb, bb);

		/* the C, as the interface drives it */
		pgs_prim_regs r;
		r.prim = o.registers.prim.bits; r.test = c.test.bits; r.alpha = c.alpha.bits; r.fba = c.fba.bits;
		r.tex0 = c.tex0.bits; r.tex1 = c.tex1.bits; r.clamp = c.clamp.bits; r.zbuf = c.zbuf.bits; r.frame = c.frame.bits;
		r.texa = o.registers.texa.bits; r.dthe = o.registers.dthe.bits; r.dimx = o.registers.dimx.bits;
		r.pabe = o.registers.pabe.bits; r.colclamp = o.registers.colclamp.bits; r.scanmsk = o.registers.scanmsk.bits;
		r.fogcol = o.registers.fogcol.bits;
		uint32_t tex = 0, tex2 = 0;
		if (o.registers.prim.desc.TME)
		{
			const bool ps = tex_index < MaxTextures && o.render_pass.tex_infos[tex_index].info.arrayed;
			const bool fm = tex_index < MaxTextures && (o.render_pass.tex_infos[tex_index].info.flags & TEX_INFO_FORCE_SAMPLE_MAPPING);
			pgs_prim_texture_words(&r, tex_index, ps, fm, o.hacks.disable_mipmaps, &tex, &tex2);
			textured++;
		}
		StateVector sv;
		memset(&sv, 0xcd, sizeof(sv));
		pgs_state_vector_build(&r, &sv);
		int a1, sm, tl;
		const uint32_t state = pgs_prim_state_word(&r, o.state_index,
		                                           (o.render_pass.is_color_feedback || o.render_pass.is_depth_feedback) &&
		                                           mode == FBFeedbackMode::Pixel, &bb.x, &a1, &sm, &tl);
		PrimitiveAttribute base;
		memset(&base, 0, sizeof(base));
		pgs_prim_attribute_base(&r, tex, tex2, state, &base);

		const auto &p = o.state_tracker.prim_template;
		const auto &ob = o.state_tracker.prim_attr_base;
		opaque += (state >> STATE_BIT_OPAQUE) & 1;
		aa1 += a1;
		tall += tl;
		if (p.tex != tex || p.tex2 != tex2 || p.state != state ||
		    memcmp(&o.last_state, &sv, sizeof(sv)) != 0 ||
		    ob.tex != base.tex || ob.tex2 != base.tex2 || ob.state != base.state || ob.fbmsk != base.fbmsk ||
		    ob.fogcol != base.fogcol || ob.alpha != base.alpha ||
		    o.render_pass.has_aa1 != (a1 != 0) || o.render_pass.has_scanmsk != (sm != 0) ||
		    (o.state_tracker.has_complex_scanmsk_timeout != 0) != (tl != 0))
		{
			if (fails++ < 5)
				printf("FAIL %u: tex %08x/%08x tex2 %08x/%08x state %08x/%08x sv %08x/%08x %08x/%08x\n", i, p.tex, tex,
				       p.tex2, tex2, p.state, state, o.last_state.combiner, sv.combiner, o.last_state.blend_mode,
				       sv.blend_mode);
		}
	}
	printf("%s: pgs_prim_state, %u draws (%u textured, %u opaque, %u AA1, %u tall scan masks), %u differ\n",
	       fails ? "FAIL" : "PASS", n, textured, opaque, aa1, tall, fails);
	return fails ? 1 : 0;
}
