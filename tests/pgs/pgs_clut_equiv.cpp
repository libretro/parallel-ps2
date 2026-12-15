/* pgs_clut_load_check and pgs_clut_forward (pgs_clut.c) against the front
 * of GSInterface::handle_clut_upload and rewrite_forwarded_clut_upload they
 * replace (pgs_clut_reference.hpp, from git).
 *
 * Loads: random TEX0s, every CLD, palette and other formats, CSM, CSA and
 * the CPSM PSMCT24 fix-up, with cached CBPs that match or not: whether it
 * loads, the cached CBPs after, the size, the CSA mask and the descriptor.
 *
 * Forwarding: each case starts as a palette two lines drew into the frame
 * from a 32-bit texture, as the palette-lines test makes them, with a pair
 * before it that the new one may make undrawable; then, most of the time,
 * one condition is pulled out of shape (the frame, the CLUT's format or
 * base, the write mask, the lines' state, sampling, the combiner, the
 * blend, the alpha test, the texture index, the pair before). The upload,
 * the size, the forwarded pair and every primitive's box must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_clut_reference.hpp"
#include "pgs_clut.h"

using namespace RefClut;

static uint64_t s_rng = 0x6a09e667f3bcc909ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static const uint32_t psms[] = { PSMCT32, PSMCT24, PSMCT16, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32 };

static unsigned check_loads(unsigned n)
{
	unsigned fails = 0, loads = 0;
	for (unsigned i = 0; i < n; i++)
	{
		Interface o;
		const uint32_t cbp = rnd_n(4) ? rnd_n(8) : rnd_n(1u << 14);
		uint64_t tex0 = ((uint64_t)rnd() << 32 | rnd());
		tex0 = (tex0 & ~((uint64_t)0x3f << 20)) | (uint64_t)psms[rnd_n(9)] << 20;
		tex0 = (tex0 & ~((uint64_t)0x3fff << 37)) | (uint64_t)cbp << 37;
		if (rnd_n(3) == 0)
			tex0 = (tex0 & ~((uint64_t)0xf << 51)) | (uint64_t)(rnd_n(2) ? PSMCT24 : PSMCT32) << 51;
		const unsigned ctx = rnd_n(2);
		o.registers.ctx[ctx].tex0.bits = tex0;
		o.registers.texclut.bits = rnd();
		o.registers.cached_cbp[0] = rnd_n(2) ? cbp : rnd_n(8);
		o.registers.cached_cbp[1] = rnd_n(2) ? cbp : rnd_n(8);
		uint32_t cached[2] = { o.registers.cached_cbp[0], o.registers.cached_cbp[1] };

		PaletteUploadDescriptor d;
		memset(&d, 0, sizeof(d));
		PageRectCLUT page = {};
		uint32_t w = 0, h = 0;
		const bool old_loads = o.clut_front(ctx, d, page, w, h);
		pgs_clut_load load;
		const int new_loads = pgs_clut_load_check(tex0, cached, &load);
		loads += old_loads;
		bool bad = old_loads != (new_loads != 0) || cached[0] != o.registers.cached_cbp[0] ||
		           cached[1] != o.registers.cached_cbp[1];
		if (!bad && old_loads)
			bad = d.tex0.bits != load.tex0 || w != load.width || h != load.height || page.csa_mask != load.csa_mask;
		if (bad && fails++ < 5)
			printf("FAIL load %u: %d/%d tex0 %016llx/%016llx\n", i, old_loads, new_loads,
			       (unsigned long long)d.tex0.bits, (unsigned long long)load.tex0);
	}
	printf("  loads: %u TEX0 writes, %u load\n", n, loads);
	return fails;
}

static unsigned check_forwarding(unsigned n)
{
	unsigned fails = 0, forwarded = 0, dropped = 0;
	enum { MAXP = 300 };
	for (unsigned i = 0; i < n; i++)
	{
		Interface o;
		PrimitiveAttribute prims_old[MAXP], prims_new[MAXP];
		VertexPosition pos[3 * MAXP];
		VertexAttribute attr[3 * MAXP];
		memset(prims_old, 0, sizeof(prims_old));
		memset(pos, 0, sizeof(pos));
		memset(attr, 0, sizeof(attr));

		const uint32_t page = rnd_n(64);
		const uint32_t instance = rnd_n(4);
		o.render_pass.current_instance = instance;
		o.render_pass.instances[instance].frame.bits = (uint64_t)page | (uint64_t)10 << 16 | (uint64_t)PSMCT32 << 24;
		o.render_pass.instances[instance].color_write_mask = 0xffffff;
		const unsigned ctx = rnd_n(2);
		o.registers.ctx[ctx].tex0.bits = (uint64_t)PSMT4 << 20 | (uint64_t)(page * 32) << 37 | (uint64_t)PSMCT32 << 51;
		o.registers.prim.bits = (uint64_t)(rnd_n(2)) << 9; /* CTXT */
		o.registers.ctx[o.registers.prim.desc.CTXT].tex1.bits = rnd_n(4) ? 0 : (uint64_t)rnd_n(2) << 5 | (uint64_t)rnd_n(6) << 6;

		/* mostly short passes; some long enough for the 256-primitive
		 * limit on the pair before */
		const uint32_t count = rnd_n(8) ? 2 + rnd_n(22) : 258 + rnd_n(MAXP - 258);
		const uint32_t a = count - 2;
		o.render_pass.primitive_count = count;
		StateVector sv;
		memset(&sv, 0, sizeof(sv));
		sv.combiner = COMBINER_TME_BIT | COMBINER_DECAL << COMBINER_MODE_OFFSET;
		sv.blend_mode = rnd_n(2) ? 0 : (BLEND_MODE_ATE_BIT | (rnd_n(2) ? ATST_ALWAYS : ATST_NEVER) << BLEND_MODE_ATE_MODE_OFFSET |
		                                rnd_n(4) << BLEND_MODE_AFAIL_MODE_OFFSET);
		o.render_pass.state_vectors.push_back(StateVector());
		o.render_pass.state_vectors.push_back(sv);
		TextureSource src;
		uint64_t t0 = (uint64_t)PSMCT32 << 20 | (uint64_t)8 << 26 | (uint64_t)6 << 30 | rnd_n(1u << 14) | (uint64_t)rnd_n(64) << 14;
		uint64_t cl = 0;
		memcpy(&src.tex0, &t0, 8);
		memcpy(&src.clamp, &cl, 8);
		o.render_pass.tex_sources.push_back(src);
		o.render_pass.tex_sources.push_back(src);

		/* every primitive: some other instance's or this one's */
		for (uint32_t p = 0; p < count; p++)
		{
			prims_old[p].state = 1u | (rnd_n(3) ? (instance + 1 + rnd_n(3)) & 3 : instance) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
			prims_old[p].bb.x = (int16_t)rnd_n(100); prims_old[p].bb.z = (int16_t)rnd_n(100);
		}
		const uint32_t line_state = 1u | (1u << STATE_BIT_LINE) | instance << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
		prims_old[a].state = prims_old[a + 1].state = line_state;
		prims_old[a].tex = prims_old[a + 1].tex = 1;

		/* the lines (as the palette-lines test makes a passing pair) */
		{
			VertexPosition *pp = pos + 3 * a;
			VertexAttribute *aa = attr + 3 * a;
			const uint32_t v = rnd_n(64 * 16), u_start = rnd_n(128 * 16);
			pp[1].pos.x = 0; pp[1].pos.y = 0;
			pp[0].pos.x = 7 * 16 + 1 + (int32_t)rnd_n(16); pp[0].pos.y = 0;
			pp[4].pos.x = 0; pp[4].pos.y = 16;
			pp[3].pos.x = pp[0].pos.x; pp[3].pos.y = 16;
			for (unsigned k = 0; k < 6; k++)
				aa[k].uv.y = (uint16_t)v;
			aa[1].uv.x = (uint16_t)u_start;
			aa[0].uv.x = (uint16_t)(u_start + 16 * (pp[0].pos.x >> 4));
			aa[4].uv.x = (uint16_t)(u_start + 8 * 16);
			aa[3].uv.x = (uint16_t)(aa[4].uv.x + 16 * (pp[3].pos.x >> 4));
		}
		o.render_pass.scissor_lo.x = 0; o.render_pass.scissor_lo.y = 0;
		o.render_pass.scissor_hi.x = 7; o.render_pass.scissor_hi.y = 1;

		/* a pair before it, sometimes */
		if (a >= 2 && rnd_n(2))
		{
			const uint32_t prev = a >= 258 && rnd_n(2) ? a - 255 - rnd_n(3) : rnd_n(a - 1);
			o.render_pass.forwarded_palette_lines = prev;
			prims_old[prev].state = line_state;
			if (rnd_n(2))
				for (uint32_t p = prev + 2; p < a; p++)
					prims_old[p].state = ((instance + 1) & 3) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
		}
		else if (rnd_n(2))
			o.render_pass.forwarded_palette_lines = rnd();

		/* one thing out of shape */
		switch (rnd_n(24))
		{
		case 0: o.registers.ctx[ctx].tex0.bits ^= (uint64_t)1 << (37 + rnd_n(14)); break;
		case 1: o.render_pass.instances[instance].frame.bits ^= (uint64_t)1 << (24 + rnd_n(6)); break;
		case 2: o.registers.ctx[ctx].tex0.bits |= (uint64_t)1 << 55; break;
		case 3: o.render_pass.instances[instance].color_write_mask = rnd(); break;
		case 4: o.registers.ctx[ctx].tex0.bits ^= (uint64_t)1 << (51 + rnd_n(4)); break;
		case 5: o.registers.ctx[ctx].tex0.bits ^= (uint64_t)1 << (20 + rnd_n(6)); break;
		case 6: prims_old[a + 1].state ^= 1u << rnd_n(32); break;
		case 7: prims_old[a].tex ^= 1u << rnd_n(32); prims_old[a + 1].tex = prims_old[a].tex; break;
		case 8: prims_old[a].state &= ~(1u << STATE_BIT_LINE); prims_old[a + 1].state = prims_old[a].state; break;
		case 9: prims_old[a].state |= 1u << (rnd_n(3) == 0 ? STATE_BIT_PERSPECTIVE : rnd_n(2) ? STATE_BIT_Z_TEST : STATE_BIT_Z_WRITE);
		        prims_old[a + 1].state = prims_old[a].state; break;
		case 10: o.render_pass.state_vectors[1].combiner ^= 1u << rnd_n(32); break;
		case 11: o.render_pass.state_vectors[1].blend_mode ^= 1u << rnd_n(32); break;
		case 12: o.render_pass.tex_sources.resize(1); break;
		case 13: o.render_pass.primitive_count = rnd_n(2); break;
		case 14: o.registers.ctx[o.registers.prim.desc.CTXT].tex1.bits = (uint64_t)rnd() << 5; break;
		case 15: pos[3 * a + rnd_n(6)].pos.x += 1; break;
		case 16:
		{
			/* the lines drawn into another frame */
			const uint32_t other = ((instance + 1 + rnd_n(3)) & 3) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
			prims_old[a].state = (prims_old[a].state & ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) - 1u)) | other;
			prims_old[a + 1].state = prims_old[a].state;
			break;
		}
		default: break;
		}

		memcpy(prims_new, prims_old, sizeof(prims_old));
		o.render_pass.prim = prims_old;
		o.render_pass.positions = pos;
		o.render_pass.attributes = attr;

		PaletteUploadDescriptor d;
		memset(&d, 0, sizeof(d));
		d.tex0.bits = (o.registers.ctx[ctx].tex0.bits & 0x00ff'ffe0'03f0'0000ull) | (uint64_t)rnd_n(32) << 56;
		d.texclut.bits = rnd();
		uint32_t w_old = 16, h_old = 1;
		pgs_palette_upload up;
		memcpy(&up, &d, sizeof(up));
		uint32_t w_new = 16, h_new = 1, fwd_new = o.render_pass.forwarded_palette_lines;

		pgs_clut_forward_state st;
		st.tex0 = o.registers.ctx[ctx].tex0.bits;
		st.frame = o.render_pass.instances[instance].frame.bits;
		st.color_write_mask = o.render_pass.instances[instance].color_write_mask;
		st.vram_size = o.vram_size;
		st.draw_tex1 = o.registers.ctx[o.registers.prim.desc.CTXT].tex1.bits;
		st.prims = prims_new;
		st.primitive_count = o.render_pass.primitive_count;
		st.current_instance = instance;
		st.state_vectors = o.render_pass.state_vectors.data();
		st.tex_sources = reinterpret_cast<const uint64_t *>(o.render_pass.tex_sources.data());
		st.num_tex_sources = (uint32_t)o.render_pass.tex_sources.size();
		st.positions = pos;
		st.attributes = attr;
		st.scissor_lo = &o.render_pass.scissor_lo.x;
		st.scissor_hi = &o.render_pass.scissor_hi.x;

		o.rewrite_forwarded_clut_upload(o.registers.ctx[ctx], d, w_old, h_old);
		const int did = pgs_clut_forward(&st, &up, &w_new, &h_new, &fwd_new);
		forwarded += did != 0;
		for (uint32_t p = 0; p < MAXP; p++)
			dropped += prims_new[p].bb.z == -1 && prims_new[p].bb.w == -1 && prims_new[p].bb.x == 0;

		/* (forwarded: the old code always set the alpha mask, 0 before) */
		const bool bad = (did != 0) != (d.csm1_mask == 0xff000000u) || memcmp(&d, &up, sizeof(up)) != 0 || w_old != w_new || h_old != h_new ||
		                 fwd_new != o.render_pass.forwarded_palette_lines ||
		                 memcmp(prims_old, prims_new, sizeof(prims_old)) != 0;
		if (bad && fails++ < 5)
			printf("FAIL forward %u: did %d, width %u/%u, lines %u/%u\n", i, did, w_old, w_new,
			       o.render_pass.forwarded_palette_lines, fwd_new);
	}
	printf("  forwarding: %u cases, %u forwarded, %u primitive boxes emptied\n", n, forwarded, dropped);
	return fails;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 300000;
	unsigned fails = check_loads(n) + check_forwarding(n);
	printf("%s: pgs_clut, %u loads and %u forwarding cases, %u differ\n", fails ? "FAIL" : "PASS", n, n, fails);
	return fails ? 1 : 0;
}
