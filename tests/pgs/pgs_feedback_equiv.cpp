/* pgs_feedback_check (pgs_feedback.c) against the
 * GSInterface::update_color_feedback_state it replaces
 * (pgs_feedback_reference.hpp, from git), on random draw states shaped to
 * hit each of its cases: no texture, mipmaps, channel shuffles, textures
 * at the frame or depth buffer (swizzled alike or not), REGION_CLAMP and
 * REGION_REPEAT, textures that could straddle into either from below,
 * render passes that write depth or not. The flags, the potential
 * feedback's pages and whether the state is rechecked every draw must
 * match. */
#include <stdio.h>
#include <string.h>
#include "pgs_feedback_reference.hpp"
#include "pgs_feedback.h"

static uint64_t s_rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static const uint32_t psms[] = { 0x00, 0x01, 0x02, 0x0a, 0x13, 0x14, 0x1b, 0x24, 0x2c, 0x30, 0x31, 0x32, 0x3a };
static uint32_t psm(void) { return psms[rnd_n(sizeof(psms) / sizeof(psms[0]))]; }

int main(int argc, char **argv)
{
	const unsigned runs = argc > 1 ? (unsigned)atoi(argv[1]) : 400000;
	unsigned differ = 0, cases[6] = { 0 };

	for (unsigned run = 0; run < runs; run++)
	{
		using namespace RefFeedback;
		Interface o;
		const uint32_t vram = rnd_n(4) ? 4u << 20 : 8u << 20;
		const uint32_t pages = vram / 8192;
		o.vram_size = vram;

		uint64_t prim = rnd();
		if (rnd_n(8))
			prim |= 1u << 4; /* TME */
		o.registers.prim.bits = prim;

		/* the frame and depth buffers, the texture often at one of them */
		const uint32_t fbp = rnd_n(pages), zbp = rnd_n(pages);
		const uint32_t fpsm = psm(), zpsm = rnd_n(4) | (rnd_n(4) ? 0 : 0x8);
		const uint32_t fbw = rnd_n(4) ? 10 : rnd_n(64);
		o.context.frame.bits = (uint64_t)fbp | (uint64_t)fbw << 16 | (uint64_t)fpsm << 24 | (uint64_t)rnd() << 32;
		o.context.zbuf.bits = (uint64_t)zbp | (uint64_t)zpsm << 24 | (uint64_t)rnd_n(2) << 32;
		uint32_t tbp;
		switch (rnd_n(5))
		{
		case 0: tbp = fbp * 32; break;
		case 1: tbp = zbp * 32; break;
		case 2: tbp = (fbp > 2 ? fbp - 1 - rnd_n(2) : 0) * 32 + rnd_n(2) * rnd_n(32); break;
		case 3: tbp = (zbp > 2 ? zbp - 1 - rnd_n(2) : 0) * 32 + rnd_n(32); break;
		default: tbp = rnd_n(pages * 32); break;
		}
		const uint32_t tpsm = rnd_n(3) ? fpsm : psm();
		const uint32_t tbw = rnd_n(3) ? fbw : rnd_n(64);
		o.context.tex0.bits = (uint64_t)(tbp & 0x3fff) | (uint64_t)tbw << 14 | (uint64_t)tpsm << 20 |
		                      (uint64_t)rnd_n(11) << 26 | (uint64_t)rnd_n(11) << 30 | (uint64_t)rnd() << 34;
		o.texture_base = rnd_n(8) ? tbp : rnd_n(pages * 32);
		o.context.tex1.bits = rnd_n(3) ? 0 : rnd();
		o.context.clamp.bits = rnd_n(3) ? 0 : ((uint64_t)rnd() | (uint64_t)rnd() << 32);
		o.hacks.disable_mipmaps = rnd_n(4) == 0;
		o.z_sensitive = rnd_n(2);

		Interface::Instance &inst = o.render_pass.instances[0];
		inst.frame.bits = rnd_n(3) ? o.context.frame.bits : ((uint64_t)rnd_n(pages) | (uint64_t)psm() << 24);
		inst.zbuf.bits = rnd_n(3) ? o.context.zbuf.bits : ((uint64_t)rnd_n(pages) | (uint64_t)rnd_n(4) << 24);
		inst.z_write = rnd_n(2);
		inst.z_sensitive = rnd_n(2);
		/* left from before: the C leaves the potential pages as they were
		 * where there is none, as the old code did */
		o.render_pass.potential_feedback = { rnd(), rnd(), rnd(), rnd(), rnd(), rnd() };
		pgs_potential_feedback pf;
		memcpy(&pf, &o.render_pass.potential_feedback, sizeof(pf));
		o.state_tracker.dirty_flags = STATE_DIRTY_FEEDBACK_BIT;

		pgs_feedback_input in;
		in.prim = o.registers.prim.bits;
		in.tex0 = o.context.tex0.bits;
		in.tex1 = o.context.tex1.bits;
		in.clamp = o.context.clamp.bits;
		in.frame = o.context.frame.bits;
		in.zbuf = o.context.zbuf.bits;
		in.texture_base = o.texture_base;
		in.pass_frame = inst.frame.bits;
		in.pass_zbuf = inst.zbuf.bits;
		in.pass_z_write = inst.z_write;
		in.pass_z_sensitive = inst.z_sensitive;
		in.z_sensitive = o.z_sensitive;
		in.disable_mipmaps = o.hacks.disable_mipmaps;
		in.vram_size = vram;

		o.update_color_feedback_state();
		pgs_feedback_result out;
		memset(&out, 0xcd, sizeof(out));
		pgs_feedback_check(&in, &out, &pf);

		const bool recheck = (o.state_tracker.dirty_flags & (STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT)) != 0;
		const auto &r = o.render_pass;
		const bool bad = r.is_color_feedback != (out.color != 0) || r.is_depth_feedback != (out.depth != 0) ||
		                 r.is_awkward_color_feedback != (out.awkward != 0) ||
		                 r.is_potential_feedback != (out.potential != 0) ||
		                 r.is_potential_channel_shuffle != (out.potential_channel_shuffle != 0) ||
		                 recheck != (out.recheck_every_draw != 0) ||
		                 memcmp(&pf, &r.potential_feedback, sizeof(pf)) != 0;
		cases[0] += out.color && !out.awkward;
		cases[1] += out.awkward;
		cases[2] += out.depth;
		cases[3] += out.potential;
		cases[4] += out.potential_channel_shuffle;
		cases[5] += !out.color && !out.depth && !out.potential;
		if (bad && differ++ < 5)
			printf("run %u: color %d/%d depth %d/%d awkward %d/%d potential %d/%d\n", run, r.is_color_feedback, out.color,
			       r.is_depth_feedback, out.depth, r.is_awkward_color_feedback, out.awkward,
			       r.is_potential_feedback, out.potential);
	}

	printf("%s: pgs_feedback, %u draw states (%u feedback, %u awkward, %u depth, %u potential, %u shuffle, %u none), %u differ\n",
	       differ ? "FAIL" : "PASS", runs, cases[0], cases[1], cases[2], cases[3], cases[4], cases[5], differ);
	return differ ? 1 : 0;
}
