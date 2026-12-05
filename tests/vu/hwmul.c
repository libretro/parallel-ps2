/* VMUL and VMULx against a physical PS2 (silver slim SCPH-90000 series),
 * scored through pcsx2/ps2float.c's ps2f_mul, which the interpreter's
 * VMUL family calls.
 *
 * Seven ordered Fs/Ft pairs, each loaded into every lane of vf1 and vf2,
 * run as VMUL.xyzw vf3,vf1,vf2 (4BE208EA) and VMULx.xyzw vf3,vf1,vf2x
 * (4BE208D8), each after 32 and after 64 VNOPs: 28 records, record order
 * VMUL32[0..6], VMULx32[0..6], VMUL64[0..6], VMULx64[0..6]. Case 2 tells
 * the multiplier's discarded-carry correction apart (3F800001 * 3F808000
 * is 3F808001, not 3F808000), case 1 is 1.0 * 129.5 coming out one ulp
 * short, cases 3 and 4 are further discarded-carry pairs and 5 and 6 the
 * operand swaps of 2 and 1.
 *
 * Provenance, kept apart: the x lane of records 0-13 is read off the
 * console's screen in a photograph of the run (PHOTO below). The y, z and
 * w lanes and records 14-27 (RECONCILED) follow from the test program's
 * own zero lane-mismatch and zero 32/64-gap-mismatch checks, which it ran
 * on the console and reported as 0 errors; they are not a RAM dump. No
 * value comes from an emulator or a software model. The program's
 * checksum over all 112 result words, shown in the photograph, is checked
 * here against the table, so a mistyped word fails before any multiply.
 *
 *   payload VUMULTEST.ELF  sha256 E705D41805F64FA78A459D2DD345FCA0D44C87963E81080FD31511B1D1BA53E1
 *   photograph             sha256 F62F86E3382C861BE07B24476A267F9A45C2F40C143389EE1E4EBDFE8DEB5FE2
 *   checksum 74A99055: h = 2166136261; h = (h ^ word) * 16777619 for
 *   each result word, x y z w, in record order.
 *
 * A second run on the same console, VUMULTEST2.ELF: eight pairs of
 * mantissas spread over [1, 2), and the swaps of pairs 1, 4, 5 and 8, as
 * VMUL and VMULx after 32 and 64 VNOPs: 48 records, record order
 * VMUL32[0..11], VMULx32[0..11], VMUL64[0..11], VMULx64[0..11]. Pairs 4
 * and 8 come out one ulp apart in the two orders, so the multiply is
 * not commutative; round to nearest misses six of the twelve. Same
 * provenance split: the x lane of records 0-23 is photographed, the rest
 * reconciled. Its checksum runs over all 32 words of each 128-byte
 * record (case, opcode, Fs, Ft, the sources before and after, result,
 * guard DEADBEEF, swapped, group, pair, done, gap, record id, mismatch
 * bits), each of which kRecord2 rebuilds from the table.
 *
 *   payload VUMULTEST2.ELF sha256 4A8BFAEC379BA77D9FFA5CB36597365EA347CD7D47EA7BAF693A2466EF1DEFD4
 *   photograph             sha256 6A090A77E02E12907B80E3BD130B536DEBBAEA5BD3428C9993E3DBAD2FC2E141
 *   checksum A0E0FBE5
 */

#include <stdio.h>
#include "ps2float.h"

#define PHOTO      1 /* x lane read off the photographed screen */
#define RECONCILED 0 /* from the program's own on-console cross-checks */

static const unsigned kPairs[7][3] = {
	/* Fs          Ft           result */
	{ 0x3F800000u, 0x40000000u, 0x40000000u }, /* 0 control */
	{ 0x3F800000u, 0x43018000u, 0x43017FFFu }, /* 1 1.0 * 129.5 */
	{ 0x3F800001u, 0x3F808000u, 0x3F808001u }, /* 2 primary discriminator */
	{ 0x3F800040u, 0x3F800020u, 0x3F800060u }, /* 3 discarded carry */
	{ 0x3F800100u, 0x3F800008u, 0x3F800108u }, /* 4 discarded carry */
	{ 0x3F808000u, 0x3F800001u, 0x3F808001u }, /* 5 case 2 swapped */
	{ 0x43018000u, 0x3F800000u, 0x43018000u }  /* 6 case 1 swapped */
};

/* Fs, Ft, result, pair (1-8), swapped. */
static const unsigned kPairs2[12][5] = {
	{ 0x3FE04998u, 0x3FDECD06u, 0x40433372u, 1, 0 },
	{ 0x3FF57540u, 0x3FB6C282u, 0x402F3BDAu, 2, 0 },
	{ 0x3F96042Du, 0x3FCA8F3Cu, 0x3FED6676u, 3, 0 },
	{ 0x3FA22617u, 0x3FDCCCFEu, 0x400BDA93u, 4, 0 },
	{ 0x3F8FCD33u, 0x3FB1E8CFu, 0x3FC7DF4Cu, 5, 0 },
	{ 0x3F8E559Cu, 0x3F8E6E27u, 0x3F9E6175u, 6, 0 },
	{ 0x3F96B3C2u, 0x3FDD2392u, 0x40022E1Eu, 7, 0 },
	{ 0x3FAF2D93u, 0x3FBA9995u, 0x3FFF6069u, 8, 0 },
	{ 0x3FDECD06u, 0x3FE04998u, 0x40433372u, 1, 1 },
	{ 0x3FDCCCFEu, 0x3FA22617u, 0x400BDA92u, 4, 1 }, /* 4 swapped: one ulp less */
	{ 0x3FB1E8CFu, 0x3F8FCD33u, 0x3FC7DF4Cu, 5, 1 },
	{ 0x3FBA9995u, 0x3FAF2D93u, 0x3FFF606Au, 8, 1 }  /* 8 swapped: one ulp more */
};

/* Word w of second-run record rec, as the console laid it out. */
static unsigned kRecord2(int rec, int w)
{
	const unsigned* p = kPairs2[rec % 12];
	if (w == 0)  return (unsigned)(rec % 12);
	if (w == 1)  return ((rec / 12) & 1) ? 0x4BE208D8u : 0x4BE208EAu;
	if (w == 2)  return p[0];
	if (w == 3)  return p[1];
	if (w < 24)  return w < 8 || (w >= 16 && w < 20) ? p[0]
	                  : (w < 12 || w >= 20) ? p[1] : p[2];
	if (w == 24) return 0xDEADBEEFu;
	if (w == 25) return p[4];
	if (w == 26) return p[3] >= 5;
	if (w == 27) return p[3];
	if (w == 28) return 1;
	if (w == 29) return rec < 24 ? 32 : 64;
	if (w == 30) return (unsigned)rec;
	return 0;
}

static int run2(void)
{
	unsigned h = 2166136261u;
	int rec, w, lane, pass = 0, photo = 0, bad = 0;

	for (rec = 0; rec < 48; rec++)
		for (w = 0; w < 32; w++)
			h = (h ^ kRecord2(rec, w)) * 16777619u;
	if (h != 0xA0E0FBE5u)
	{
		printf("hwmul: second table checksum %08X, the console printed A0E0FBE5\n", h);
		return 1;
	}

	for (rec = 0; rec < 48; rec++)
	{
		const unsigned* p = kPairs2[rec % 12];
		const unsigned got = ps2f_raw(ps2f_mul(p[0], p[1]));
		for (lane = 0; lane < 4; lane++)
		{
			const int source = (rec < 24 && lane == 0) ? PHOTO : RECONCILED;
			if (got == p[2])
			{
				pass++;
				photo += source == PHOTO;
			}
			else if (bad++ < 8)
				printf("  run 2 record %2d %s %s lane %d: %08X * %08X console %08X ours %08X (%s)\n",
				       rec, ((rec / 12) & 1) ? "VMULx" : "VMUL ", rec < 24 ? "32" : "64", lane,
				       p[0], p[1], p[2], got, source == PHOTO ? "photographed" : "reconciled");
		}
	}
	printf("hwmul: %d/192 result words (%d/24 photographed), checksum A0E0FBE5\n", pass, photo);
	return pass != 192;
}

int main(void)
{
	unsigned h = 2166136261u;
	int rec, lane, pass = 0, photo = 0, bad = 0;

	/* The checksum the console printed, over the table as written. */
	for (rec = 0; rec < 28; rec++)
		for (lane = 0; lane < 4; lane++)
			h = (h ^ kPairs[rec % 7][2]) * 16777619u;
	if (h != 0x74A99055u)
	{
		printf("hwmul: table checksum %08X, the console printed 74A99055\n", h);
		return 1;
	}

	for (rec = 0; rec < 28; rec++)
	{
		const unsigned fs = kPairs[rec % 7][0], ft = kPairs[rec % 7][1];
		const unsigned want = kPairs[rec % 7][2];
		const int vmulx = (rec / 7) & 1;
		for (lane = 0; lane < 4; lane++)
		{
			/* VMULx multiplies every lane by Ft.x; with Ft in every lane
			 * the operands are the same, the instruction is not. */
			const unsigned got = ps2f_raw(ps2f_mul(fs, ft));
			const int source = (rec < 14 && lane == 0) ? PHOTO : RECONCILED;
			if (got == want)
			{
				pass++;
				photo += source == PHOTO;
			}
			else if (bad++ < 8)
				printf("  record %2d %s %s lane %d: %08X * %08X console %08X ours %08X (%s)\n",
				       rec, vmulx ? "VMULx" : "VMUL ", rec < 14 ? "32" : "64", lane,
				       fs, ft, want, got, source == PHOTO ? "photographed" : "reconciled");
		}
	}
	printf("hwmul: %d/112 result words (%d/14 photographed), checksum 74A99055\n", pass, photo);
	return run2() | (pass != 112);
}
