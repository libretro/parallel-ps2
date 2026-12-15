/* pgs_gif_packed_handler (pgs_util.c) and the table
 * GSInterface::update_optimized_gif_handler now indexes, against the
 * chain of tests it replaces (pgs_gif_handler_reference.hpp, from git),
 * on GIF tags of every FLG, NLOOP zero or not, every NREG and PRIM type,
 * with REGS random, one of the known layouts, A+D only, or either with a
 * register changed (often with the layout's own NREG and PRIM type): the handler chosen must be the same member. */
#include <stdio.h>
#include <stdlib.h>
#include "pgs_gif_handler_reference.hpp"

using namespace ParallelGS;

static uint64_t s_rng = 0x510e527fade682d1ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 2000000;
	static const uint64_t layouts[] = {
		0x512, 0x412, 0x513, 0x413,                    /* ST/UV RGBAQ XYZ2/XYZF2 */
		0x41242, 0x51252,                              /* sprites */
		0x512512, 0x412412,                            /* lines */
		0x512512512ull, 0x412412412ull,                /* triangles */
		0xeeeeeeeeeeeeeeeeull,                         /* A+D */
	};
	static const unsigned lengths[] = { 3, 3, 3, 3, 5, 5, 6, 6, 9, 9, 16 };
	static const unsigned prims[] = { 4, 3, 5, 0, 6, 6, 1, 1, 3, 3, 2 };
	unsigned fails = 0, chosen = 0;
	GSInterface o;
	for (unsigned i = 0; i < n; i++)
	{
		GIFTagBits &tag = o.paths[i & 3].tag;
		const uint64_t r = rnd64();
		tag.FLG = r % 4 == 0 ? (r >> 2) & 3 : 0;
		tag.NLOOP = (r >> 4) % 8 == 0 ? 0 : (r >> 8) & 0x7fff;
		tag.NREG = (r >> 24) % 3 ? ((r >> 26) % 2 ? 3 : (r >> 27) % 16) : ((r >> 28) % 3 == 0 ? 5 : (r >> 28) % 3 == 1 ? 6 : 9);
		o.registers.prim.bits = (r >> 32) & 0x7ff;
		const uint64_t s = rnd64();
		const unsigned layout = (unsigned)((s >> 2) % 11);
		switch (s % 4)
		{
		case 0: tag.REGS = rnd64(); break;
		case 1: tag.REGS = layouts[layout] | (rnd64() & ~(uint64_t)0 << 36); break;
		case 2: tag.REGS = layouts[layout] ^ ((uint64_t)(1 + (s >> 8) % 15) << (((s >> 12) % lengths[layout]) * 4)); break;
		default: tag.REGS = layouts[layout]; break;
		}
		if (s % 4 && (s >> 20) % 2)
		{
			/* the count and PRIM type the layout is for, so a changed
			 * register is all that keeps it off its handler */
			tag.NREG = lengths[layout] & 15;
			o.registers.prim.bits = (o.registers.prim.bits & ~7u) | prims[layout];
		}
		o.old_handler(i & 3);
		const GSInterface::OptimizedPacketHandler a = o.optimized_draw_handler[i & 3];
		o.new_handler(i & 3);
		const GSInterface::OptimizedPacketHandler b = o.optimized_draw_handler[i & 3];
		chosen += a != nullptr;
		if (a != b && fails++ < 5)
			printf("FAIL %u: FLG %u NLOOP %u NREG %u PRIM %u REGS %016llx\n", i, unsigned(tag.FLG), unsigned(tag.NLOOP),
			       unsigned(tag.NREG), unsigned(o.registers.prim.desc.PRIM), (unsigned long long)tag.REGS);
	}
	printf("%s: pgs_gif_handler, %u tags (%u on a handler), %u differ\n", fails ? "FAIL" : "PASS", n, chosen, fails);
	return fails ? 1 : 0;
}
