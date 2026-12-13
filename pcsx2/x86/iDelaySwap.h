/* Whether a branch's delay slot can be recompiled ahead of the branch.
 *
 * rs and rt are the GPRs the branch compares, rd the link register it
 * writes (JALR); zero means none. Swapping is unsafe when the delay slot
 * writes a register the branch reads, reads or writes the link register,
 * or changes a condition the branch tests. Kept free of the recompilers
 * so tests/delayswap can check them on their own. */
#ifndef PCSX2_IDELAYSWAP_H
#define PCSX2_IDELAYSWAP_H

#include "VU.h"

#define DSWAP_RS(op) (((op) >> 21) & 0x1F)
#define DSWAP_RT(op) (((op) >> 16) & 0x1F)
#define DSWAP_RD(op) (((op) >> 11) & 0x1F)

/* the slot writes w and reads r0, r1 */
static __fi int dswap_conflict(u32 rs, u32 rt, u32 rd, u32 w, u32 r0, u32 r1)
{
	if (w != 0 && (rs == w || rt == w || rd == w))
		return 1;
	return rd != 0 && (rd == r0 || rd == r1);
}

static __fi int eeDelaySlotSwapSafe(u32 op, u32 rs, u32 rt, u32 rd, int allow_loadstore)
{
	const u32 ors = DSWAP_RS(op);
	const u32 ort = DSWAP_RT(op);
	const u32 ord = DSWAP_RD(op);

	if (op == 0)
		return 1;

	switch (op >> 26)
	{
		case 8:  /* ADDI */
		case 9:  /* ADDIU */
		case 10: /* SLTI */
		case 11: /* SLTIU */
		case 12: /* ANDI */
		case 13: /* ORI */
		case 14: /* XORI */
		case 15: /* LUI */
		case 24: /* DADDI */
		case 25: /* DADDIU */
			return !dswap_conflict(rs, rt, rd, ort, ors, 0);

		case 26: /* LDL */
		case 27: /* LDR */
		case 30: /* LQ */
		case 32: /* LB */
		case 33: /* LH */
		case 34: /* LWL */
		case 35: /* LW */
		case 36: /* LBU */
		case 37: /* LHU */
		case 38: /* LWR */
		case 39: /* LWU */
		case 55: /* LD */
			/* No loadstore swaps for BC0x/BC2x: they could change the condition. */
			return allow_loadstore && !dswap_conflict(rs, rt, rd, ort, ors, 0);

		case 31: /* SQ */
		case 40: /* SB */
		case 41: /* SH */
		case 42: /* SWL */
		case 43: /* SW */
		case 44: /* SDL */
		case 45: /* SDR */
		case 46: /* SWR */
		case 63: /* SD */
			return allow_loadstore && !dswap_conflict(rs, rt, rd, 0, ors, ort);

		case 49: /* LWC1 */
		case 57: /* SWC1 */
		case 54: /* LQC2 */
		case 62: /* SQC2 */
			/* a link register used as the base would address the old value */
			return allow_loadstore && !dswap_conflict(rs, rt, rd, 0, ors, 0);

		case 0: /* SPECIAL */
			switch (op & 0x3F)
			{
				case 0:  /* SLL */
				case 2:  /* SRL */
				case 3:  /* SRA */
				case 4:  /* SLLV */
				case 6:  /* SRLV */
				case 7:  /* SRAV */
				case 10: /* MOVZ */
				case 11: /* MOVN */
				case 20: /* DSLLV */
				case 22: /* DSRLV */
				case 23: /* DSRAV */
				case 24: /* MULT */
				case 25: /* MULTU */
				case 32: /* ADD */
				case 33: /* ADDU */
				case 34: /* SUB */
				case 35: /* SUBU */
				case 36: /* AND */
				case 37: /* OR */
				case 38: /* XOR */
				case 39: /* NOR */
				case 42: /* SLT */
				case 43: /* SLTU */
				case 44: /* DADD */
				case 45: /* DADDU */
				case 46: /* DSUB */
				case 47: /* DSUBU */
				case 56: /* DSLL */
				case 58: /* DSRL */
				case 59: /* DSRA */
				case 60: /* DSLL32 */
				case 62: /* DSRL32 */
				case 63: /* DSRA32 */
					return !dswap_conflict(rs, rt, rd, ord, ors, ort);

				case 15: /* SYNC */
					return 1;

				case 26: /* DIV */
				case 27: /* DIVU */
					return !dswap_conflict(rs, rt, rd, 0, ors, ort);

				default:
					return 0;
			}

		case 16: /* COP0 */
			switch (ors)
			{
				case 0: /* MFC0 */
				case 2: /* CFC0 */
					return !dswap_conflict(rs, rt, rd, ort, 0, 0);

				case 4: /* MTC0 */
				case 6: /* CTC0 */
					return !dswap_conflict(rs, rt, rd, 0, ort, 0);

				case 16: /* TLB (technically would be safe, but we don't use it anyway) */
				default:
					return 0;
			}

		case 17: /* COP1 */
			switch (ors)
			{
				case 0: /* MFC1 */
				case 2: /* CFC1 */
					return !dswap_conflict(rs, rt, rd, ort, 0, 0);

				case 4: /* MTC1 */
				case 6: /* CTC1 */
					if (dswap_conflict(rs, rt, rd, 0, ort, 0))
						return 0;
					/* fallthrough */
				case 16: /* S */
					/* With any GPR given it is not a COP1 branch, and the
					 * condition flag does not matter. */
					if (rs != 0 || rt != 0 || rd != 0)
						return 1;
					/* CTC1 writing the condition register */
					if (ors == 6 && ord == 31)
						return 0;
					if (ors == 16)
					{
						const u32 funct = op & 0x3F;
						/* C.F, C.EQ, C.LT, C.LE set the condition flag */
						if (funct == 48 || funct == 50 || funct == 52 || funct == 54)
							return 0;
					}
					return 1;

				case 20: /* W */
					return 1;

				default:
					return 0;
			}

		case 18: /* COP2 */
			switch (ors)
			{
				case 8: /* BC2XX */
					return 0;

				case 1: /* QMFC2 */
				case 2: /* CFC2 */
					return !dswap_conflict(rs, rt, rd, ort, 0, 0);

				case 5: /* QMTC2 */
					return !dswap_conflict(rs, rt, rd, 0, ort, 0);

				case 6: /* CTC2 */
					/* can change VU1's running state */
					if (ord == REG_CMSAR1 || ord == REG_FBRST)
						return 0;
					return !dswap_conflict(rs, rt, rd, 0, ort, 0);

				default:
					return 1;
			}

		case 28: /* MMI */
			switch (op & 0x3F)
			{
				case 8:  /* MMI0 */
				case 9:  /* MMI2 */
				case 40: /* MMI1 */
				case 41: /* MMI3 */
				case 52: /* PSLLH */
				case 54: /* PSRLH */
				case 55: /* PSRAH */
				case 60: /* PSLLW */
				case 62: /* PSRLW */
				case 63: /* PSRAW */
					return !dswap_conflict(rs, rt, rd, ord, ors, ort);

				default:
					return 0;
			}

		default:
			return 0;
	}
}

static __fi int psxDelaySlotSwapSafe(u32 op, u32 rs, u32 rt, u32 rd)
{
	const u32 ors = DSWAP_RS(op);
	const u32 ort = DSWAP_RT(op);
	const u32 ord = DSWAP_RD(op);

	if (op == 0)
		return 1;

	switch (op >> 26)
	{
		case 8:  /* ADDI */
		case 9:  /* ADDIU */
		case 10: /* SLTI */
		case 11: /* SLTIU */
		case 12: /* ANDI */
		case 13: /* ORI */
		case 14: /* XORI */
		case 15: /* LUI */
		case 32: /* LB */
		case 33: /* LH */
		case 34: /* LWL */
		case 35: /* LW */
		case 36: /* LBU */
		case 37: /* LHU */
		case 38: /* LWR */
		case 39: /* LWU */
			return !dswap_conflict(rs, rt, rd, ort, ors, 0);

		case 40: /* SB */
		case 41: /* SH */
		case 42: /* SWL */
		case 43: /* SW */
		case 46: /* SWR */
			return !dswap_conflict(rs, rt, rd, 0, ors, ort);

		case 50: /* LWC2 */
		case 58: /* SWC2 */
			return !dswap_conflict(rs, rt, rd, 0, ors, 0);

		case 0: /* SPECIAL */
			switch (op & 0x3F)
			{
				case 0:  /* SLL */
				case 2:  /* SRL */
				case 3:  /* SRA */
				case 4:  /* SLLV */
				case 6:  /* SRLV */
				case 7:  /* SRAV */
				case 32: /* ADD */
				case 33: /* ADDU */
				case 34: /* SUB */
				case 35: /* SUBU */
				case 36: /* AND */
				case 37: /* OR */
				case 38: /* XOR */
				case 39: /* NOR */
				case 42: /* SLT */
				case 43: /* SLTU */
					return !dswap_conflict(rs, rt, rd, ord, ors, ort);

				case 15: /* SYNC */
					return 1;

				case 24: /* MULT */
				case 25: /* MULTU */
				case 26: /* DIV */
				case 27: /* DIVU */
					return !dswap_conflict(rs, rt, rd, 0, ors, ort);

				default:
					return 0;
			}

		case 16: /* COP0 */
		case 17: /* COP1 */
		case 18: /* COP2 */
		case 19: /* COP3 */
			switch (ors)
			{
				case 0: /* MFC0 */
				case 2: /* CFC0 */
					return !dswap_conflict(rs, rt, rd, ort, 0, 0);

				case 4: /* MTC0 */
				case 6: /* CTC0 */
					return !dswap_conflict(rs, rt, rd, 0, ort, 0);

				default:
					/* swap when it's GTE */
					return (op >> 26) == 18;
			}

		default:
			return 0;
	}
}

#endif
