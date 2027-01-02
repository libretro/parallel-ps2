/* A write to local memory marks the CLUT stale exactly when it can touch
 * the blocks the palette is loaded from.
 *
 * GSState skips a CLUT load when TEX0 and TEXCLUT ask for the palette
 * already loaded and nothing has written over it since; every write and
 * draw asks gs_clut_invalidate_range whether its blocks cross the
 * palette's. A "no" for a block the loader reads leaves a stale palette
 * in use.
 *
 * The loader itself says which blocks those are: local memory is filled
 * with each block's own number, a palette is loaded, and the numbers
 * that arrive in the CLUT are the blocks it came from. Every block of
 * memory is then offered as a write, for CSM1 and CSM2 over the palette
 * formats, buffer widths and offsets, and for writes that wrap past the
 * end of memory. No block the loader read may go unnoticed.
 *
 * The negative control is the rule this replaced, CBP to CBP + 3 for
 * every palette: blind to a CSM2 row away from CBP, and to the start of
 * memory for a CSM1 palette in its last blocks.
 *
 * Built and run by build.sh.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/GSClut.h"
#include "GS/GSPsm.h"
#include "GS/GSTables.h"

#define BLOCKS 0x4000u

static u16* vm; /* two laps: what a loader reads past the end is the start */
static u8 from[BLOCKS];

/* The rule before: CBP to CBP + 3, whatever the palette */
static int old_rule(const GIFRegTEX0* TEX0, u32 start_block, u32 end_block)
{
	u32 cbp = TEX0->CBP;
	if ((end_block & 0xFFE0) < (start_block & 0xFFE0))
	{
		if ((cbp + 3u) <= end_block)
			cbp += BLOCKS;
		end_block += BLOCKS;
	}
	return (cbp + 3u) >= start_block && end_block >= cbp;
}

struct tally
{
	long cases, missed, old_missed, extra_max;
};

static void one(struct tally* t, unsigned csm, unsigned cpsm, unsigned psm, unsigned cbp, unsigned cbw,
	unsigned cou, unsigned cov)
{
	gs_clut c;
	GIFRegTEX0 TEX0;
	GIFRegTEXCLUT TEXCLUT;
	u32 b, i;
	long extra = 0;
	int any = 0;

	memset(&TEX0, 0, sizeof(TEX0));
	memset(&TEXCLUT, 0, sizeof(TEXCLUT));
	TEX0.PSM  = psm;
	TEX0.CBP  = cbp;
	TEX0.CPSM = cpsm;
	TEX0.CSM  = csm;
	TEX0.CLD  = 1;
	TEXCLUT.CBW = cbw;
	TEXCLUT.COU = cou;
	TEXCLUT.COV = cov;

	gs_clut_init(&c);
	gs_clut_write_test(&c, &TEX0, &TEXCLUT);
	gs_clut_write(&c, (const u8*)vm, &TEX0, &TEXCLUT);
	c.write.next_tex0 = TEX0.U64;

	/* the CLUT's 512 halves and their high halves: a block number, plus
	 * one, wherever the loader put a word of that block */
	memset(from, 0, sizeof(from));
	for (i = 0; i < 1024; i++)
		if (c.clut[i])
		{
			from[c.clut[i] - 1] = 1;
			any = 1;
		}
	if (!any)
	{
		printf("  FAIL: nothing loaded for csm %u cpsm %u psm %u\n", csm, cpsm, psm);
		t->missed++;
	}

	for (b = 0; b < BLOCKS; b++)
	{
		int got;
		c.write.dirty = 0;
		got = gs_clut_invalidate_range(&c, b, b, 0);
		t->cases++;
		if (from[b] && !got)
		{
			if (!t->missed)
				printf("  FAIL: csm %u cpsm %u psm %u cbp %u cbw %u cou %u cov %u: a write to block %u goes unnoticed\n",
					csm, cpsm, psm, cbp, cbw, cou, cov, (unsigned)b);
			t->missed++;
		}
		if (from[b] && !old_rule(&TEX0, b, b))
			t->old_missed++;
		if (!from[b] && got)
			extra++;
	}
	if (extra > t->extra_max)
		t->extra_max = extra;

	/* writes that wrap: from the last pages into the first */
	{
		static const u32 wraps[][2] = { { 0x3FE0, 0x001F }, { 0x3FC0, 0x005F }, { 0x3000, 0x0FFF }, { 0x3FE5, 0x0003 } };
		unsigned w;
		for (w = 0; w < sizeof(wraps) / sizeof(wraps[0]); w++)
		{
			int touches = 0, got;
			for (b = wraps[w][0]; b < BLOCKS; b++)
				touches |= from[b];
			for (b = 0; b <= wraps[w][1]; b++)
				touches |= from[b];
			c.write.dirty = 0;
			got = gs_clut_invalidate_range(&c, wraps[w][0], wraps[w][1], 0);
			t->cases++;
			if (touches && !got)
			{
				if (!t->missed)
					printf("  FAIL: csm %u cpsm %u psm %u cbp %u cbw %u cou %u cov %u: the write %04x..%04x goes unnoticed\n",
						csm, cpsm, psm, cbp, cbw, cou, cov, (unsigned)wraps[w][0], (unsigned)wraps[w][1]);
				t->missed++;
			}
		}
	}
	gs_clut_deinit(&c);
}

int main(void)
{
	static const unsigned cpsms[3] = { PSMCT32, PSMCT16, PSMCT16S };
	static const unsigned psms[2]  = { PSMT8, PSMT4 };
	static const unsigned cbps[8]  = { 0, 37, 0x1F00, 0x2FE3, 0x3FC0, 0x3FE0, 0x3FFC, 0x3FFF };
	static const unsigned cbws[5]  = { 1, 2, 5, 10, 63 };
	static const unsigned cous[5]  = { 0, 1, 7, 32, 63 };
	static const unsigned covs[6]  = { 0, 1, 9, 64, 200, 1023 };
	struct tally csm1, csm2;
	unsigned a, p, b, w, u, v;
	u32 i;

	gs_tables_init();
	gs_psm_init();
	vm = (u16*)malloc(2u * BLOCKS * 256u);
	if (!vm)
		return 1;
	for (i = 0; i < 2u * BLOCKS * 128u; i++)
		vm[i] = (u16)(((i >> 7) & (BLOCKS - 1u)) + 1u);

	memset(&csm1, 0, sizeof(csm1));
	memset(&csm2, 0, sizeof(csm2));
	for (a = 0; a < 3; a++)
		for (p = 0; p < 2; p++)
			for (b = 0; b < 8; b++)
			{
				one(&csm1, 0, cpsms[a], psms[p], cbps[b], 0, 0, 0);
				for (w = 0; w < 5; w++)
					for (u = 0; u < 5; u++)
						for (v = 0; v < 6; v++)
							one(&csm2, 1, cpsms[a], psms[p], cbps[b], cbws[w], cous[u], covs[v]);
			}

	printf("clut_invalidate\n");
	printf("  %s: CSM1, %ld writes offered: %ld to a palette block unnoticed\n", csm1.missed ? "FAIL" : "ok",
		csm1.cases, csm1.missed);
	printf("  %s: CSM2, %ld writes offered: %ld to a palette block unnoticed\n", csm2.missed ? "FAIL" : "ok",
		csm2.cases, csm2.missed);
	/* (a row is taken with the blocks between its first and last: four
	 * pages at most for 256 32-bit entries) */
	printf("  %s: at most %ld blocks off the palette taken for it\n",
		(csm1.extra_max > 160 || csm2.extra_max > 160) ? "FAIL" : "ok",
		csm1.extra_max > csm2.extra_max ? csm1.extra_max : csm2.extra_max);
	printf("  %s: negative control, CBP to CBP + 3 for every palette: CSM2 misses %ld (CSM1 %ld, off the end of memory)\n",
		csm2.old_missed ? "ok" : "FAIL", csm2.old_missed, csm1.old_missed);
	free(vm);
	if (csm1.missed || csm2.missed || csm1.extra_max > 160 || csm2.extra_max > 160 || !csm2.old_missed)
	{
		printf("clut_invalidate: FAILED\n");
		return 1;
	}
	printf("clut_invalidate: ok\n");
	return 0;
}
