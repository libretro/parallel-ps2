/* GSMipTable.h against GSState's MIPTBP1 load it replaces (reference.h,
 * cut from git): random TEX0 words with every PSM and TW, MTBA set, the
 * MIPTBP1 there before random (pad bits too); the word after, and whether
 * it was loaded, must match. Then gs_mip_table_bpp, which paraLLEl-GS
 * uses for GSPsm.c's table, against that table for all 64 PSMs. */
#include <stdio.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "pcsx2/GS/GSRegs.h"
#include "pcsx2/GS/GSPsm.h"
#include "pcsx2/GS/GSMipTable.h"
#include "reference.h"

static unsigned long long s_rng = 0x9e3779b97f4a7c15ull;
static unsigned long long rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}

int main(void)
{
	unsigned i, fails = 0;
	gs_psm_init();
	for (i = 0; i < 64; i++)
		if (gs_mip_table_bpp(i) != gs_psm[i].bpp && fails++ < 10)
			printf("FAIL: psm %02x bpp %u, the table's %u\n", i, gs_mip_table_bpp(i), gs_psm[i].bpp);
	for (i = 0; i < 2000000; i++)
	{
		struct ref_state s;
		GIFRegTEX0 tex0;
		u64 before, mine;
		int loaded;
		memset(&s, 0, sizeof(s));
		tex0.U64 = rnd64();
		s.ctx[0].TEX1.U64 = rnd64();
		s.ctx[0].TEX1.MTBA = 1;
		before = s.ctx[0].MIPTBP1.U64 = rnd64();
		ref_reg_tex0(&s, tex0, 0);
		mine = before;
		loaded = gs_mip_table_from_tex0(tex0.U64, gs_psm[tex0.PSM].bpp, &mine);
		if ((mine != s.ctx[0].MIPTBP1.U64 || loaded != (s.ctx[0].MIPTBP1.U64 != before ||
		     (tex0.TW >= 5 && tex0.TW <= (gs_psm[tex0.PSM].bpp < 32 ? 10u : 9u) && (tex0.PSM & 0x30) != 0x30))) &&
		    fails++ < 10)
			printf("FAIL %u: tex0 %016llx %016llx vs %016llx\n", i, (unsigned long long)tex0.U64,
			       (unsigned long long)mine, (unsigned long long)s.ctx[0].MIPTBP1.U64);
	}
	printf("%s: gs_mip_table_from_tex0 and gs_mip_table_bpp, %u differ\n", fails ? "FAIL" : "PASS", fails);
	return fails != 0;
}
