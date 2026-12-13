/* The x86 recompilers' delay-slot swap rules (pcsx2/x86/iDelaySwap.h),
 * one case per rule PCSX2/pcsx2#15256 and its follow-ups changed:
 *
 * - JALR's link register as the base of LWC1/SWC1/LQC2/SQC2 (and the
 *   IOP's LWC2/SWC2) read the old value once swapped;
 * - a delay slot writing JALR's link register lost to the link write;
 * - DSRA32 was listed as funct 64, DSRL32 as 31, the MMI groups by the
 *   wrong functs;
 * - C.F and CTC1 to the condition register changed what BC1x tests;
 * - CTC2 to CMSAR1/FBRST can start or stop VU1, which BC2x tests;
 * - DIV, MTC0, MTC1, QMTC2 and the IOP's MULT/DIV read GPRs the link
 *   check did not look at. */
#include <stdio.h>

#include "Common.h"
#include "x86/iDelaySwap.h"

static int failures;
static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		failures++;
}

#define OP(o)    ((u32)(o) << 26)
#define RS(r)    ((u32)(r) << 21)
#define RT(r)    ((u32)(r) << 16)
#define RD(r)    ((u32)(r) << 11)
#define SA(s)    ((u32)(s) << 6)
#define RA 31

int main(void)
{
	/* JALR $t9 linking $ra: rs=25, rd=31 */
	const u32 lqc2_ra = OP(54) | RS(RA) | RT(1);
	const u32 lqc2_sp = OP(54) | RS(29) | RT(1);
	check(!eeDelaySlotSwapSafe(lqc2_ra, 25, 0, RA, 1), "EE: LQC2 based on JALR's link stays put");
	check(eeDelaySlotSwapSafe(lqc2_sp, 25, 0, RA, 1), "EE: LQC2 off another base swaps");
	check(!eeDelaySlotSwapSafe(OP(57) | RS(RA), 25, 0, RA, 1), "EE: SWC1 based on the link stays put");
	check(!eeDelaySlotSwapSafe(lqc2_sp, 0, 0, 0, 0), "EE: LQC2 under BC0/BC2 stays put");

	/* the delay slot writing the link register */
	check(!eeDelaySlotSwapSafe(OP(0) | RS(4) | RT(5) | RD(RA) | 33, 25, 0, RA, 1),
		"EE: ADDU writing JALR's link stays put");
	check(!eeDelaySlotSwapSafe(OP(28) | RS(4) | RT(5) | RD(RA) | 8, 25, 0, RA, 1),
		"EE: MMI0 writing JALR's link stays put");
	check(!eeDelaySlotSwapSafe(OP(28) | RS(RA) | RT(5) | RD(6) | 8, 25, 0, RA, 1),
		"EE: MMI0 reading JALR's link stays put");

	/* functs */
	check(eeDelaySlotSwapSafe(OP(0) | RT(4) | RD(5) | SA(1) | 63, 6, 7, 0, 1), "EE: DSRA32 (63) swaps");
	check(eeDelaySlotSwapSafe(OP(0) | RT(4) | RD(5) | SA(1) | 62, 6, 7, 0, 1), "EE: DSRL32 (62) swaps");
	check(!eeDelaySlotSwapSafe(OP(0) | RT(4) | RD(6) | SA(1) | 63, 6, 7, 0, 1), "EE: DSRA32 over the compared rs stays put");
	check(eeDelaySlotSwapSafe(OP(28) | RS(4) | RT(5) | RD(8) | 40, 6, 7, 0, 1), "EE: MMI1 (40) swaps");
	check(eeDelaySlotSwapSafe(OP(28) | RS(4) | RT(5) | RD(8) | 9, 6, 7, 0, 1), "EE: MMI2 (9) swaps");
	check(!eeDelaySlotSwapSafe(OP(28) | RS(4) | RT(5) | RD(8) | 10, 6, 7, 0, 1), "EE: MMI funct 10 is no op, stays put");

	/* COP1 condition */
	check(!eeDelaySlotSwapSafe(OP(17) | RS(16) | RT(2) | RD(1) | 48, 0, 0, 0, 1), "EE: C.F under BC1 stays put");
	check(!eeDelaySlotSwapSafe(OP(17) | RS(16) | RT(2) | RD(1) | 50, 0, 0, 0, 1), "EE: C.EQ under BC1 stays put");
	check(eeDelaySlotSwapSafe(OP(17) | RS(16) | RT(2) | RD(1) | 50, 4, 5, 0, 1), "EE: C.EQ under BEQ swaps");
	check(!eeDelaySlotSwapSafe(OP(17) | RS(6) | RT(2) | RD(31), 0, 0, 0, 1), "EE: CTC1 to FCR31 under BC1 stays put");
	check(eeDelaySlotSwapSafe(OP(17) | RS(4) | RT(2) | RD(1), 0, 0, 0, 1), "EE: MTC1 under BC1 swaps");
	check(!eeDelaySlotSwapSafe(OP(17) | RS(4) | RT(RA) | RD(1), 25, 0, RA, 1), "EE: MTC1 of JALR's link stays put");

	/* COP2 */
	check(!eeDelaySlotSwapSafe(OP(18) | RS(6) | RT(2) | RD(REG_FBRST), 0, 0, 0, 1), "EE: CTC2 to FBRST stays put");
	check(!eeDelaySlotSwapSafe(OP(18) | RS(6) | RT(2) | RD(REG_CMSAR1), 0, 0, 0, 1), "EE: CTC2 to CMSAR1 stays put");
	check(eeDelaySlotSwapSafe(OP(18) | RS(6) | RT(2) | RD(1), 0, 0, 0, 1), "EE: CTC2 to VI1 swaps");
	check(!eeDelaySlotSwapSafe(OP(18) | RS(5) | RT(RA) | RD(1), 25, 0, RA, 1), "EE: QMTC2 of JALR's link stays put");

	/* readers of the link */
	check(!eeDelaySlotSwapSafe(OP(0) | RS(RA) | RT(5) | 26, 25, 0, RA, 1), "EE: DIV of JALR's link stays put");
	check(eeDelaySlotSwapSafe(OP(0) | RS(4) | RT(5) | 26, 25, 0, RA, 1), "EE: DIV of others swaps");
	check(!eeDelaySlotSwapSafe(OP(16) | RS(4) | RT(RA) | RD(12), 25, 0, RA, 1), "EE: MTC0 of JALR's link stays put");
	check(eeDelaySlotSwapSafe(OP(43) | RS(4) | RT(6), 6, 7, 0, 1), "EE: SW of the compared rs swaps (stores write no GPR)");

	/* IOP */
	check(!psxDelaySlotSwapSafe(OP(50) | RS(RA) | RT(1), 25, 0, RA), "IOP: LWC2 based on JALR's link stays put");
	check(psxDelaySlotSwapSafe(OP(50) | RS(29) | RT(1), 25, 0, RA), "IOP: LWC2 off another base swaps");
	check(!psxDelaySlotSwapSafe(OP(0) | RS(4) | RT(5) | RD(RA) | 33, 25, 0, RA), "IOP: ADDU writing JALR's link stays put");
	check(!psxDelaySlotSwapSafe(OP(0) | RS(RA) | RT(5) | 24, 25, 0, RA), "IOP: MULT of JALR's link stays put");
	check(!psxDelaySlotSwapSafe(OP(16) | RS(4) | RT(RA) | RD(12), 25, 0, RA), "IOP: MTC0 of JALR's link stays put");
	check(psxDelaySlotSwapSafe(OP(18) | RS(16) | 1, 4, 5, 0), "IOP: a GTE op swaps");
	check(!psxDelaySlotSwapSafe(OP(17) | RS(16) | 1, 4, 5, 0), "IOP: a COP1 op stays put");

	printf(failures ? "delayswap: %d failure(s)\n" : "delayswap: ok\n", failures);
	return failures != 0;
}
