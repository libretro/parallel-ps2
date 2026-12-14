/* pgs_draw_is_degenerate (pgs_util.c) against the draw_is_degenerate it
 * replaces (pgs_degenerate_reference.hpp). The registers it reads are
 * small: each field that matters is walked over every value it has
 * (scissors equal, crossed and not, every Z and alpha test and failure
 * mode, 24-bit and other formats, the blend's A, B and D), over write
 * masks of none, all, colour only, alpha only and at random, and the
 * remaining bits of every register are random, so that nothing outside a
 * field leaks in. */
#include <stdio.h>
#include <stdlib.h>
#include "pgs_degenerate_reference.hpp"
#include "pgs_util.h"

using namespace pgs_degenerate_reference;

static uint64_t s_rng = 0x8CB92BA72F3D8DD7ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200000;
	static const uint32_t psms[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16, PSMZ16S };
	static const uint32_t fbmsks[] = { 0, UINT32_MAX, 0xffffffu, 0xff000000u, 0x00ffffffu, 0x7fffffffu };
	unsigned i, fails = 0, degenerate = 0;

	for (i = 0; i < n; i++)
	{
		Reg64<PRIMBits> prim;
		ContextState ctx;
		const uint64_t r = rnd64();
		bool d_old;
		int d_new;

		prim.bits = rnd64();
		ctx.scissor.bits = rnd64();
		ctx.test.bits = rnd64();
		ctx.frame.bits = rnd64();
		ctx.zbuf.bits = rnd64();
		ctx.alpha.bits = rnd64();

		/* the fields that matter, over their values */
		if (r & 1)
		{
			/* a scissor with area, an edge or none */
			ctx.scissor.desc.SCAX0 = (uint32_t)(r >> 8) & 7;
			ctx.scissor.desc.SCAX1 = (uint32_t)(r >> 11) & 7;
			ctx.scissor.desc.SCAY0 = (uint32_t)(r >> 14) & 7;
			ctx.scissor.desc.SCAY1 = (uint32_t)(r >> 17) & 7;
			if (r & 2)
			{
				ctx.scissor.desc.SCAX1 = ctx.scissor.desc.SCAX0 + ((r >> 20) & 1);
				ctx.scissor.desc.SCAY1 = ctx.scissor.desc.SCAY0 + ((r >> 21) & 1);
			}
		}
		if (r & 4)
			ctx.frame.desc.PSM = psms[(r >> 22) % 8];
		if (r & 8)
			ctx.frame.desc.FBMSK = fbmsks[(r >> 25) % 6];
		if (r & 16)
		{
			/* one of the three blend fields equal to another */
			ctx.alpha.desc.B = ctx.alpha.desc.A;
			if (r & 32)
				ctx.alpha.desc.D = BLEND_RGB_DEST;
		}
		if (r & 64)
			ctx.zbuf.desc.ZMSK = (uint32_t)(r >> 28) & 1;

		d_old = draw_is_degenerate(prim, ctx);
		d_new = pgs_draw_is_degenerate(prim.bits, ctx.scissor.bits, ctx.test.bits, ctx.frame.bits, ctx.zbuf.bits,
		                               ctx.alpha.bits);
		degenerate += d_old;
		if (d_old != (d_new != 0) && fails++ < 10)
			printf("FAIL %u: %d against %d (scissor %llx test %llx frame %llx zbuf %llx alpha %llx prim %llx)\n", i,
			       (int)d_old, d_new, (unsigned long long)ctx.scissor.bits, (unsigned long long)ctx.test.bits,
			       (unsigned long long)ctx.frame.bits, (unsigned long long)ctx.zbuf.bits,
			       (unsigned long long)ctx.alpha.bits, (unsigned long long)prim.bits);
	}
	printf("%s: pgs_draw_is_degenerate, %u draws (%u degenerate), %u differ\n", fails ? "FAIL" : "PASS", n,
	       degenerate, fails);
	return fails != 0;
}
