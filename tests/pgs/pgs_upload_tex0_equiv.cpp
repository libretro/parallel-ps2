/* pgs_texture_upload_tex0 (pgs_util.c) against the texture descriptor
 * clean-up in drawing_kick_update_texture it replaces
 * (pgs_upload_tex0_reference.hpp): every texture format against every
 * palette format (CT24 among them, and values the GS has no format for)
 * and every CSA, the rest of TEX0's bits random. The TEX0 an upload
 * sees, whether TEXA goes with it and the CLUT banks read must match. */
#include <stdio.h>
#include <stdlib.h>
#include "pgs_upload_tex0_reference.hpp"
#include "pgs_util.h"

using namespace pgs_upload_tex0_reference;

static uint64_t s_rng = 0x6A09E667F3BCC909ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned rounds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 64;
	unsigned fails = 0, cases = 0, palettes = 0, r;
	uint32_t psm, cpsm, csa;

	for (r = 0; r < rounds; r++)
		for (psm = 0; psm < 64; psm++)
			for (cpsm = 0; cpsm < 16; cpsm++)
				for (csa = 0; csa < 32; csa++)
				{
					Descriptor d;
					Registers regs;
					uint64_t t0 = rnd64(), out;
					uint32_t m_old, m_new;
					int texa_new;
					t0 &= ~(((uint64_t)0x3f << 20) | ((uint64_t)0xf << 51) | ((uint64_t)0x1f << 56));
					t0 |= (uint64_t)psm << 20 | (uint64_t)cpsm << 51 | (uint64_t)csa << 56;
					d.tex0.bits = t0;
					d.texa.bits = 0;
					regs.texa.bits = rnd64() | 1;

					m_old = upload_tex0(d, regs);
					m_new = pgs_texture_upload_tex0(t0, &out, &texa_new);
					cases++;
					palettes += m_old != 0;
					if ((m_old != m_new || d.tex0.bits != out || (d.texa.bits != 0) != (texa_new != 0)) &&
					    fails++ < 10)
						printf("FAIL psm 0x%x cpsm 0x%x csa %u: tex0 %llx/%llx banks %x/%x texa %d/%d\n", psm, cpsm,
						       csa, (unsigned long long)d.tex0.bits, (unsigned long long)out, m_old, m_new,
						       d.texa.bits != 0, texa_new);
				}
	printf("%s: pgs_texture_upload_tex0, %u textures (%u with a palette), %u differ\n", fails ? "FAIL" : "PASS", cases,
	       palettes, fails);
	return fails != 0;
}
