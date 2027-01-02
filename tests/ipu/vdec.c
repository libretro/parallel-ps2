/* VDEC's result: the decoded symbol in the low sixteen bits of
 * IPU_CMD, the length of the code read above it, and the bitstream
 * advanced by exactly that length (EE User's Manual, VDEC).
 *
 * Every sixteen-bit start of a bitstream is decoded through each of the
 * four tables -- macroblock address increment, macroblock type for I, P
 * and B pictures, motion code, dmvector -- by the real ipuVDEC
 * (IPU_MultiISA.c, included whole), and held to three things:
 *
 *   - the length it reports is the number of bits it took;
 *   - for the macroblock type, the motion code and dmvector, that
 *     length and the two vectors' values are the ones ISO/IEC 13818-2
 *     gives (tables B.2, B.3, B.10 and B.11, written out here from the
 *     standard, not taken from the decoder's tables);
 *   - where it reports no code (zero), ECD is set and no bits are taken.
 *
 * The macroblock type of an I or P picture used to come back without
 * its length, and a motion code with a length one short (its sign bit
 * was read but not counted) and, when negative, sign-extended over the
 * length, as a dmvector of -1 was.
 *
 * Built and run by vdec_build.sh. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Everything the decoder TU expects to find at link time.             */
/* ------------------------------------------------------------------ */

#include "IPU/IPU_MultiISA.h"
#include "IPU/IPUdma.h"
#include "IPU/ipu_bitstream.h"

/* ipuRegs and ipu0ch are references into eeHw, so defining that array is
 * what makes the register and channel state the decoder reads exist. */
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
PCSX2_ALIGN(16) cpuRegisters cpuRegs;

PCSX2_ALIGN(16) decoder_t decoder;
PCSX2_ALIGN(16) tIPU_BP g_BP;
PCSX2_ALIGN(16) tIPU_cmd ipu_cmd;
IPUStatus IPUCoreStatus;
PCSX2_ALIGN(16) IPU_Fifo ipu_fifo;
int coded_block_pattern;

/* From IPU.c, which the harness does not link: the MPEG-2 non-linear
 * quantiser scale table. */
PCSX2_ALIGN(16) const int non_linear_quantizer_scale[32] =
{
	0,  1,  2,  3,  4,  5,	6,	7,
	8, 10, 12, 14, 16, 18,  20,  22,
	24, 28, 32, 36, 40, 44,  48,  52,
	56, 64, 72, 80, 88, 96, 104, 112
};
PCSX2_ALIGN(16) u8 g_ipu_indx4[16 * 16 / 2];
rgb16_t g_ipu_vqclut[16];
u16 g_ipu_thresh[2];

void CPU_INT(EE_EventType n, int cycles) { (void)n; (void)cycles; }
void hwIntcIrq(int n) { (void)n; }

/* The IDEC and CSC paths reach EE memory. They are not on the route this
 * drives, and at -O1 and above the optimiser drops them, but the harness
 * should link without depending on that -- not least so it can be built at
 * -O0, where a sanitizer reports most clearly. */
RETURNS_R128 vtlb_memRead128(u32 mem) { (void)mem; return r128_zero(); }
void TAKES_R128 vtlb_memWrite128(u32 mem, r128 value) { (void)mem; (void)value; }

/* ---- the input FIFO: one quadword of the bits under test, then zeroes ---- */

static u8 g_src[16];
static int g_src_given;

int ipu_fifo_in_read(void *value)
{
	if (g_src_given)
		memset(value, 0, 16);
	else
		memcpy(value, g_src, 16);
	g_src_given = 1;
	return 1;
}

int ipu_fifo_out_write(const u32 *value, uint size)
{
	(void)value;
	return (int)size;
}

#include "IPU/IPU_MultiISA.c"

/* ISO/IEC 13818-2 table B.10, motion_code: the code before its sign bit,
 * by magnitude 1..16 (0 is the single bit '1') */
static const char* const spec_motion[17] = {
	"1", "01", "001", "0001", "000011", "0000101", "0000100", "0000011",
	"000001011", "000001010", "000001001", "0000010001", "0000010000",
	"0000001111", "0000001110", "0000001101", "0000001100"
};
/* Tables B.2 and B.3, macroblock_type in I and P pictures */
static const char* const spec_mb_i[] = { "1", "01", NULL };
static const char* const spec_mb_p[] = { "1", "01", "001", "00011", "00010", "00001", "000001", NULL };

/* Whether the sixteen bits start with this code */
static int starts(u32 bits16, const char* code)
{
	int i;
	for (i = 0; code[i]; i++)
		if (((bits16 >> (15 - i)) & 1u) != (u32)(code[i] - '0'))
			return 0;
	return 1;
}

static int fails;
static void fail(const char* what, unsigned tbl, unsigned pct, u32 bits, u32 data, u32 took)
{
	if (fails++ < 12)
		printf("  FAIL: %s: table %u, picture type %u, bits %04x: IPU_CMD %08x, %u bits taken\n", what, tbl, pct,
			(unsigned)bits, (unsigned)data, (unsigned)took);
}

int main(void)
{
	unsigned tbl, pct;
	u32 bits;
	long decoded = 0, errors = 0, unknown = 0;

	ipu_tables_init();
	for (tbl = 0; tbl < 4; tbl++)
		for (pct = 1; pct <= 3; pct++)
		{
			if (tbl != 1 && pct != 1)
				continue;
			for (bits = 0; bits < 0x10000; bits++)
			{
				u32 data, took;

				memset(&decoder, 0, sizeof(decoder));
				decoder.picture_structure = FRAME_PICTURE;
				memset(&ipu_cmd, 0, sizeof(ipu_cmd));
				memset(&g_BP, 0, sizeof(g_BP));
				memset(g_src, 0xA5, sizeof(g_src));
				g_src[0] = (u8)(bits >> 8);
				g_src[1] = (u8)bits;
				g_src_given = 0;
				ipuRegs.ctrl._u32 = 0;
				ipuRegs.ctrl.PCT = pct;
				ipuRegs.cmd.DATA = 0xdeadbeefu;

				if (!ipuVDEC((u32)tbl << 26))
				{
					fail("did not finish", tbl, pct, bits, 0, 0);
					continue;
				}
				data = ipuRegs.cmd.DATA;
				took = g_BP.BP;
				if (!data)
				{
					errors++;
					if (!ipuRegs.ctrl.ECD || took)
						fail("no code: ECD set and no bits taken", tbl, pct, bits, data, took);
					continue;
				}
				decoded++;
				if (ipuRegs.ctrl.ECD)
					fail("ECD on a decoded code", tbl, pct, bits, data, took);
				if ((data >> 16) != took || !took)
					fail("length is not the bits taken", tbl, pct, bits, data, took);

				if (tbl == 1 && pct != 3)
				{
					const char* const* t = pct == 1 ? spec_mb_i : spec_mb_p;
					int i, hit = 0;
					for (i = 0; t[i]; i++)
						if (starts(bits, t[i]))
						{
							hit = 1;
							if ((data >> 16) != strlen(t[i]))
								fail("macroblock type length against the standard", tbl, pct, bits, data, took);
						}
					if (!hit || !(data & 0xffff))
						fail("macroblock type the standard does not have", tbl, pct, bits, data, took);
				}
				if (tbl == 2)
				{
					int m, hit = 0;
					for (m = 0; m <= 16; m++)
						if (starts(bits, spec_motion[m]))
						{
							const int len = (int)strlen(spec_motion[m]) + (m ? 1 : 0);
							const int neg = m && ((bits >> (16 - len)) & 1u);
							const int want = neg ? -m : m;
							hit = 1;
							if ((int)(data >> 16) != len || (int)(s16)(data & 0xffff) != want)
								fail("motion code against the standard", tbl, pct, bits, data, took);
						}
					/* (bits that start no motion code are not held: the
					 * decoder reads them as a code of magnitude 1, and
					 * what the IPU makes of them is not known) */
					if (!hit)
						unknown++;
				}
				if (tbl == 3)
				{
					/* table B.11, dmvector: '0' is 0, '10' is 1, '11' is -1 */
					const int want = !(bits & 0x8000) ? 0 : ((bits & 0x4000) ? -1 : 1);
					const u32 len = (bits & 0x8000) ? 2 : 1;
					if ((data >> 16) != len || (int)(s16)(data & 0xffff) != want)
						fail("dmvector against the standard", tbl, pct, bits, data, took);
				}
			}
		}

	printf("ipu vdec\n");
	printf("  %s: %ld codes decoded through the four tables, %ld starts with no code: %d wrong\n",
		fails ? "FAIL" : "ok", decoded, errors, fails);
	printf("  (%ld starts that are no motion code, not held)\n", unknown);
	if (fails)
	{
		printf("ipu vdec: FAILED\n");
		return 1;
	}
	printf("ipu vdec: ok\n");
	return 0;
}
