/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2010  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/*********************************************************
*   cached MMI opcodes                                   *
*                                                        *
*********************************************************/

#include "common/CpuFeatures.h"

#include "../Common.h"
#include "../R5900OpcodeTables.h"

#include "iR5900.h"
#include "common/emitter/c89ops.h"
#include "iMMI.h"

#include "../../common/MathUtils.h"
void recPLZCW(void)
{
	int x86regs = -1;
	int xmmregs = -1;
	uint8_t* label_notSigned;
	uint8_t* label_Zeroed;

	if (!_Rd_)
		return;

	/* TODO(Stenzek): Don't flush to memory at the end here. Careful of Rs == Rd. */

	if (GPR_IS_CONST1(_Rs_))
	{
		_eeOnWriteReg(_Rd_, 0);
		_deleteEEreg(_Rd_, 0);
		GPR_SET_CONST(_Rd_);

		/* Return the leading sign bits, excluding the original bit */
		g_cpuConstRegs[_Rd_].UL[0] = count_leading_sign_bits(g_cpuConstRegs[_Rs_].SL[0]) - 1;
		g_cpuConstRegs[_Rd_].UL[1] = count_leading_sign_bits(g_cpuConstRegs[_Rs_].SL[1]) - 1;

		return;
	}

	_eeOnWriteReg(_Rd_, 0);

	if ((xmmregs = _checkXMMreg(XMMTYPE_GPRREG, _Rs_, MODE_READ)) >= 0)
	{
		xe_movd_rx(XE_AX, xmmregs);
	}
	else if ((x86regs = _checkX86reg(X86TYPE_GPR, _Rs_, MODE_READ)) >= 0)
	{
		xe_mov32_rr(XE_AX, x86regs);
	}
	else
	{
		xe_mov32_rm(XE_AX, &cpuRegs.GPR.r[_Rs_].UL[0]);
	}

	_deleteEEreg(_Rd_, DELETE_REG_FREE_NO_WRITEBACK);

	/* Count the number of leading bits (MSB) that match the sign bit, excluding the sign */
	/* bit itself. */

	/* Strategy: If the sign bit is set, then negate the value.  And that way the same */
	/* bitcompare can be used for either bit status.  but be warned!  BSR returns undefined */
	/* results if the EAX is zero, so we need to have special checks for zeros before */
	/* using it. */

	/* --- first word --- */

	xe_mov32_ri(XE_CX, 31);
	xe_test32_rr(XE_AX, XE_AX); /* TEST sets the sign flag accordingly. */
	 xe_fwd_jcc8(Jcc_Unsigned /* JNS: 0x9 */, label_notSigned);
	xe_not32_r(XE_AX);
	xe_fwd_set8(label_notSigned);

	xe_bsr32_rr(XE_AX, XE_AX);
	 xe_fwd_jcc8(Jcc_Zero, label_Zeroed); /* If BSR sets the ZF, eax is "trash" */
	xe_sub32_rr(XE_CX, XE_AX);
	xe_dec32_r(XE_CX); /* PS2 doesn't count the first bit */

	xe_fwd_set8(label_Zeroed);
	xe_mov32_mr(&cpuRegs.GPR.r[_Rd_].UL[0], XE_CX);

	/* second word */

	if (xmmregs >= 0)
	{
		if (CPU_HAS_SSE41)
			xe_pextrd_rxi(XE_AX, xmmregs, 1);
		else
		{
			xe_movq_rx(XE_AX, xmmregs);
			xe_shr64_ri(XE_AX, 32);
		}
	}
	else if (x86regs >= 0)
	{
		xe_mov64_rr(XE_AX, x86regs);
		xe_shr64_ri(XE_AX, 32);
	}
	else
	{
		xe_mov32_rm(XE_AX, &cpuRegs.GPR.r[_Rs_].UL[1]);
	}

	xe_mov32_ri(XE_CX, 31);
	xe_test32_rr(XE_AX, XE_AX); /* TEST sets the sign flag accordingly. */
	xe_fwd_jcc8(Jcc_Unsigned /* JNS: 0x9 */, label_notSigned);
	xe_not32_r(XE_AX);
	xe_fwd_set8(label_notSigned);

	xe_bsr32_rr(XE_AX, XE_AX);
	xe_fwd_jcc8(Jcc_Zero, label_Zeroed); /* If BSR sets the ZF, eax is "trash" */
	xe_sub32_rr(XE_CX, XE_AX);
	xe_dec32_r(XE_CX); /* PS2 doesn't count the first bit */

	xe_fwd_set8(label_Zeroed);
	xe_mov32_mr(&cpuRegs.GPR.r[_Rd_].UL[1], XE_CX);

	GPR_DEL_CONST(_Rd_);
}

void recPMFHL(void)
{
	int info;
	int t0reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_WRITED | XMMINFO_READLO | XMMINFO_READHI);


	switch (_Sa_)
	{
		case 0x00: /* LW */

			t0reg = _allocTempXMMreg(XMMT_INT);
			xe_pshufd_xxi(t0reg, EEREC_HI, 0x88);
			xe_pshufd_xxi(EEREC_D, EEREC_LO, 0x88);
			xe_punpckldq_xx(EEREC_D, t0reg);

			_freeXMMreg(t0reg);
			break;

		case 0x01: /* UW */
			t0reg = _allocTempXMMreg(XMMT_INT);
			xe_pshufd_xxi(t0reg, EEREC_HI, 0xdd);
			xe_pshufd_xxi(EEREC_D, EEREC_LO, 0xdd);
			xe_punpckldq_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
			break;

		case 0x02: /* SLW */
		{
			/* Each lane's HI:LO clamped to s32 and sign-extended, branchless */
			/* and in registers. A lane is in range when its HI word is its LO */
			/* word sign-extended; otherwise it clamps to 0x7fffffff or */
			/* 0x80000000 by the sign of HI. MMI.c tests the top with >=, but */
			/* at exactly 0x7fffffff both forms give the same answer. */
			int t1reg;
			int t2reg;
			if (CPU_HAS_AVX512)
			{
				/* Build each lane's HI:LO as a qword and narrow it with */
				/* signed saturation: 5 instructions. */
				t0reg = _allocTempXMMreg(XMMT_INT);
				xe_vpunpckldq_xxx(t0reg, EEREC_LO, EEREC_HI, 0);   /* L0, H0, L1, H1 */
				xe_vpunpckhdq_xxx(EEREC_D, EEREC_LO, EEREC_HI, 0); /* L2, H2, L3, H3 */
				xe_vpunpcklqdq_xxx(t0reg, t0reg, EEREC_D, 0);      /* HI:LO lane 0, lane 1 */
				xe_vpmovsqd_xx(EEREC_D, t0reg);
				xe_vpmovsxdq_xx(EEREC_D, EEREC_D, 0);
				_freeXMMreg(t0reg);
				break;
			}
			t1reg = _allocTempXMMreg(XMMT_INT);
			t2reg = _allocTempXMMreg(XMMT_INT);
			t0reg = _allocTempXMMreg(XMMT_INT);

			xe_pshufd_xxi(EEREC_D, EEREC_LO, 0x88); /* L0, L2, L0, L2 */
			xe_pshufd_xxi(t1reg, EEREC_HI, 0x88);   /* H0, H2, H0, H2 */
			xe_movdqa_xx(t0reg, EEREC_D);
			xe_psrad_xi(t0reg, 31);
			xe_pcmpeqd_xx(t0reg, t1reg);            /* in range */
			xe_psrad_xi(t1reg, 31);
			xe_pcmpeqd_xx(t2reg, t2reg);
			xe_psrld_xi(t2reg, 1);
			xe_pxor_xx(t1reg, t2reg);               /* H < 0 ? 0x80000000 : 0x7fffffff */
			xe_pand_xx(EEREC_D, t0reg);
			xe_pandn_xx(t0reg, t1reg);
			xe_por_xx(EEREC_D, t0reg);
			xe_movdqa_xx(t0reg, EEREC_D);
			xe_psrad_xi(t0reg, 31);
			xe_punpckldq_xx(EEREC_D, t0reg);        /* sign-extend to 64 */

			_freeXMMreg(t0reg);
			_freeXMMreg(t1reg);
			_freeXMMreg(t2reg);
			break;
		}

		case 0x03: /* LH */
			t0reg = _allocTempXMMreg(XMMT_INT);
			xe_pshuflw_xxi(t0reg, EEREC_HI, 0x88);
			xe_pshuflw_xxi(EEREC_D, EEREC_LO, 0x88);
			xe_pshufhw_xxi(t0reg, t0reg, 0x88);
			xe_pshufhw_xxi(EEREC_D, EEREC_D, 0x88);
			xe_psrldq_xi(t0reg, 4);
			xe_psrldq_xi(EEREC_D, 4);
			xe_punpckldq_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
			break;

		case 0x04: /* SH */
			if (EEREC_D == EEREC_HI)
			{
				xe_packssdw_xx(EEREC_D, EEREC_LO);
				xe_pshufd_xxi(EEREC_D, EEREC_D, 0x72);
			}
			else
			{
				xe_movdqa_xx(EEREC_D, EEREC_LO);
				xe_packssdw_xx(EEREC_D, EEREC_HI);

				/* shuffle so a1a0b1b0->a1b1a0b0 */
				xe_pshufd_xxi(EEREC_D, EEREC_D, 0xd8);
			}
			break;
		default:
			break;
	}

	_clearNeededXMMregs();
}

void recPMTHL(void)
{
	int info;
	if (_Sa_ != 0)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READLO | XMMINFO_READHI | XMMINFO_WRITELO | XMMINFO_WRITEHI);

	if (CPU_HAS_SSE41)
		xe_blendps_xxi(EEREC_LO, EEREC_S, 0x5);
	else
	{
		/* LO = {S0, LO1, S2, LO3} */
		const int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movaps_xx(t0reg, EEREC_S);
		xe_shufps_xxi(t0reg, EEREC_LO, 0xd8); /* S0, S2, LO1, LO3 */
		xe_pshufd_xxi(EEREC_LO, t0reg, 0xd8);
		_freeXMMreg(t0reg);
	}
	xe_shufps_xxi(EEREC_HI, EEREC_S, 0xdd);
	xe_shufps_xxi(EEREC_HI, EEREC_HI, 0x72);

	_clearNeededXMMregs();
}

void recPSRLH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	if ((_Sa_ & 0xf) == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_psrlw_xi(EEREC_D, _Sa_ & 0xf);
	}
	_clearNeededXMMregs();
}

void recPSRLW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	if (_Sa_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_psrld_xi(EEREC_D, _Sa_);
	}
	_clearNeededXMMregs();
}

void recPSRAH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	if ((_Sa_ & 0xf) == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_psraw_xi(EEREC_D, _Sa_ & 0xf);
	}
	_clearNeededXMMregs();
}

void recPSRAW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	if (_Sa_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_psrad_xi(EEREC_D, _Sa_);
	}
	_clearNeededXMMregs();
}

void recPSLLH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	if ((_Sa_ & 0xf) == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_psllw_xi(EEREC_D, _Sa_ & 0xf);
	}
	_clearNeededXMMregs();
}

void recPSLLW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	if (_Sa_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_pslld_xi(EEREC_D, _Sa_);
	}
	_clearNeededXMMregs();
}

/*********************************************************
*   MMI0 opcodes                                         *
*                                                        *
*********************************************************/

/* Sign-extend the low two words of reg into its two 64-bit lanes. */
static void recSextLowDQ(int reg)
{
	if (CPU_HAS_SSE41)
		xe_pmovsxdq_xx(reg, reg);
	else
	{
		const int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, reg);
		xe_psrad_xi(t0reg, 31);
		xe_punpckldq_xx(reg, t0reg);
		_freeXMMreg(t0reg);
	}
}

/* PMAXW/PMINW: pmaxsd/pminsd, or on SSE2 a pcmpgtd mask selecting */
/* between rs and rt. */
static void recPMAXMINW(int is_max)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_S == EEREC_T)
	{
		if (EEREC_D != EEREC_S)
			xe_movdqa_xx(EEREC_D, EEREC_S);
	}
	else if (CPU_HAS_SSE41)
	{
		const int other = (EEREC_D == EEREC_T) ? EEREC_S : EEREC_T;
		if (EEREC_D != EEREC_S && EEREC_D != EEREC_T)
			xe_movdqa_xx(EEREC_D, EEREC_S);
		if (is_max)
			xe_pmaxsd_xx(EEREC_D, other);
		else
			xe_pminsd_xx(EEREC_D, other);
	}
	else
	{
		/* m = rs > rt; max = rs & m | rt & ~m, min the other way round. */
		/* rs and rt are read before rd is written. */
		const int t0reg = _allocTempXMMreg(XMMT_INT);
		const int t1reg = _allocTempXMMreg(XMMT_INT);
		const int keep = is_max ? EEREC_S : EEREC_T;
		const int other = is_max ? EEREC_T : EEREC_S;
		xe_movdqa_xx(t0reg, EEREC_S);
		xe_pcmpgtd_xx(t0reg, EEREC_T);
		xe_movdqa_xx(t1reg, keep);
		xe_pand_xx(t1reg, t0reg);
		xe_pandn_xx(t0reg, other);
		xe_por_xx(t0reg, t1reg);
		xe_movdqa_xx(EEREC_D, t0reg);
		_freeXMMreg(t1reg);
		_freeXMMreg(t0reg);
	}
	_clearNeededXMMregs();
}

void recPMAXW(void)
{
	recPMAXMINW(1);
}

void recPPACW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(((_Rs_ != 0) ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);

	if (_Rs_ == 0)
	{
		xe_pshufd_xxi(EEREC_D, EEREC_T, 0x88);
		xe_psrldq_xi(EEREC_D, 8);
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		if (EEREC_D == EEREC_T)
		{
			xe_pshufd_xxi(t0reg, EEREC_S, 0x88);
			xe_pshufd_xxi(EEREC_D, EEREC_T, 0x88);
			xe_punpcklqdq_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_pshufd_xxi(t0reg, EEREC_T, 0x88);
			xe_pshufd_xxi(EEREC_D, EEREC_S, 0x88);
			xe_punpcklqdq_xx(t0reg, EEREC_D);

			/* swap mmx regs.. don't ask */
			xmmregs[t0reg] = xmmregs[EEREC_D];
			xmmregs[EEREC_D].inuse = 0;
		}
	}

	_clearNeededXMMregs();
}

void recPPACH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		xe_pshuflw_xxi(EEREC_D, EEREC_T, 0x88);
		xe_pshufhw_xxi(EEREC_D, EEREC_D, 0x88);
		xe_pslldq_xi(EEREC_D, 4);
		xe_psrldq_xi(EEREC_D, 8);
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_pshuflw_xxi(t0reg, EEREC_S, 0x88);
		xe_pshuflw_xxi(EEREC_D, EEREC_T, 0x88);
		xe_pshufhw_xxi(t0reg, t0reg, 0x88);
		xe_pshufhw_xxi(EEREC_D, EEREC_D, 0x88);

		xe_psrldq_xi(t0reg, 4);
		xe_psrldq_xi(EEREC_D, 4);
		xe_punpcklqdq_xx(EEREC_D, t0reg);

		_freeXMMreg(t0reg);
	}
	_clearNeededXMMregs();
}

void recPPACB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		const int t0reg = _allocTempXMMreg(XMMT_INT);

		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_psllw_xi(EEREC_D, 8);
		xe_pxor_xx(t0reg, t0reg);
		xe_psrlw_xi(EEREC_D, 8);
		xe_packuswb_xx(EEREC_D, t0reg);

		_freeXMMreg(t0reg);
	}
	else
	{
		const int t0reg = _allocTempXMMreg(XMMT_INT);

		xe_movdqa_xx(t0reg, EEREC_S);
		xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_psllw_xi(t0reg, 8);
		xe_psllw_xi(EEREC_D, 8);
		xe_psrlw_xi(t0reg, 8);
		xe_psrlw_xi(EEREC_D, 8);

		xe_packuswb_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	_clearNeededXMMregs();
}

void recPEXT5(void)
{
	int info;
	int t0reg;
	int t1reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	t0reg = _allocTempXMMreg(XMMT_INT);
	t1reg = _allocTempXMMreg(XMMT_INT);

	xe_movdqa_xx(t0reg, EEREC_T); /* for bit 5..9 */
	xe_movdqa_xx(t1reg, EEREC_T); /* for bit 15 */

	xe_pslld_xi(t0reg, 22);
	xe_psrlw_xi(t1reg, 15);
	xe_psrld_xi(t0reg, 27);
	xe_pslld_xi(t1reg, 20);
	xe_por_xx(t0reg, t1reg);

	xe_movdqa_xx(t1reg, EEREC_T); /* for bit 10..14 */
	xe_movdqa_xx(EEREC_D, EEREC_T); /* for bit 0..4 */

	xe_pslld_xi(EEREC_D, 27);
	xe_pslld_xi(t1reg, 17);
	xe_psrld_xi(EEREC_D, 27);
	xe_psrlw_xi(t1reg, 11);
	xe_por_xx(EEREC_D, t1reg);

	xe_psllw_xi(EEREC_D, 3);
	xe_psllw_xi(t0reg, 11);
	xe_por_xx(EEREC_D, t0reg);

	_freeXMMreg(t0reg);
	_freeXMMreg(t1reg);
	_clearNeededXMMregs();
}

void recPPAC5(void)
{
	int info;
	int t0reg;
	int t1reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	t0reg = _allocTempXMMreg(XMMT_INT);
	t1reg = _allocTempXMMreg(XMMT_INT);

	xe_movdqa_xx(t0reg, EEREC_T); /* for bit 10..14 */
	xe_movdqa_xx(t1reg, EEREC_T); /* for bit 15 */

	xe_pslld_xi(t0reg, 8);
	xe_psrld_xi(t1reg, 31);
	xe_psrld_xi(t0reg, 17);
	xe_pslld_xi(t1reg, 15);
	xe_por_xx(t0reg, t1reg);

	xe_movdqa_xx(t1reg, EEREC_T); /* for bit 5..9 */
	xe_movdqa_xx(EEREC_D, EEREC_T); /* for bit 0..4 */

	xe_pslld_xi(EEREC_D, 24);
	xe_psrld_xi(t1reg, 11);
	xe_psrld_xi(EEREC_D, 27);
	xe_pslld_xi(t1reg, 5);
	xe_por_xx(EEREC_D, t1reg);

	xe_pcmpeqd_xx(t1reg, t1reg);
	xe_psrld_xi(t1reg, 22);
	xe_pand_xx(EEREC_D, t1reg);
	xe_pandn_xx(t1reg, t0reg);
	xe_por_xx(EEREC_D, t1reg);

	_freeXMMreg(t0reg);
	_freeXMMreg(t1reg);
	_clearNeededXMMregs();
}

void recPMAXH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_pmaxsw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_pmaxsw_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pmaxsw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPCGTB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D != EEREC_T)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpgtb_xx(EEREC_D, EEREC_T);
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpgtb_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	_clearNeededXMMregs();
}

void recPCGTH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D != EEREC_T)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpgtw_xx(EEREC_D, EEREC_T);
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpgtw_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	_clearNeededXMMregs();
}

void recPCGTW(void)
{
	int info;
	/* TODO:optimize RS | RT== 0 */
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D != EEREC_T)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpgtd_xx(EEREC_D, EEREC_T);
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpgtd_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	_clearNeededXMMregs();
}

void recPADDSB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_paddsb_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_paddsb_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_paddsb_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPADDSH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_paddsw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_paddsw_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_paddsw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

/* NOTE: check kh2 movies if changing this */
void recPADDSW(void)
{
	int info;
	int t0reg;
	int t1reg;
	int t2reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	t0reg = _allocTempXMMreg(XMMT_INT);
	t1reg = _allocTempXMMreg(XMMT_INT);
	t2reg = _allocTempXMMreg(XMMT_INT);

	/* The idea is: */
	/*  s = x + y; (wrap-arounded) */
	/*  if Sign(x) == Sign(y) && Sign(s) != Sign(x) && Sign(x) == 0 then positive overflow (clamp with 0x7fffffff) */
	/*  if Sign(x) == Sign(y) && Sign(s) != Sign(x) && Sign(x) == 1 then negative overflow (clamp with 0x80000000) */

	/* get sign bit */
	xe_movdqa_xx(t0reg, EEREC_S);
	xe_movdqa_xx(t1reg, EEREC_T);

	/* normal addition */
	if (EEREC_D == EEREC_S)
		xe_paddd_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_paddd_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_paddd_xx(EEREC_D, EEREC_T);
	}

	xe_pxor_xx(t0reg, t1reg); /* Sign(Rs) != Sign(Rt) */
	xe_pxor_xx(t1reg, EEREC_D); /* Sign(Rs) != Sign(Rd) */
	xe_pandn_xx(t0reg, t1reg); /* (Sign(Rs) == Sign(Rt)) & (Sign(Rs) != Sign(Rd)) */
	xe_psrad_xi(t0reg, 31);

	xe_pcmpeqd_xx(t1reg, t1reg);
	xe_pxor_xx(t0reg, t1reg); /* could've been avoided if Intel wasn't too prudish for a PORN instruction */
	xe_pslld_xi(t1reg, 31); /* 0x80000000 */

	xe_movdqa_xx(t2reg, EEREC_D);
	xe_psrad_xi(t2reg, 31);
	xe_pxor_xx(t1reg, t2reg); /* t2reg = (Rd < 0) ? 0x7fffffff : 0x80000000 */

	xe_pand_xx(EEREC_D, t0reg);
	xe_pandn_xx(t0reg, t1reg);
	xe_por_xx(EEREC_D, t0reg);

	_freeXMMreg(t0reg);
	_freeXMMreg(t1reg);
	_freeXMMreg(t2reg);
	_clearNeededXMMregs();
}

void recPSUBSB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_psubsb_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubsb_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubsb_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPSUBSH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_psubsw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubsw_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubsw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

/* NOTE: check kh2 movies if changing this */
void recPSUBSW(void)
{
	int info;
	int t0reg;
	int t1reg;
	int t2reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	t0reg = _allocTempXMMreg(XMMT_INT);
	t1reg = _allocTempXMMreg(XMMT_INT);
	t2reg = _allocTempXMMreg(XMMT_INT);

	/* The idea is: */
	/*  s = x - y; (wrap-arounded) */
	/*  if Sign(x) != Sign(y) && Sign(s) != Sign(x) && Sign(x) == 0 then positive overflow (clamp with 0x7fffffff) */
	/*  if Sign(x) != Sign(y) && Sign(s) != Sign(x) && Sign(x) == 1 then negative overflow (clamp with 0x80000000) */

	/* get sign bit */
	xe_movdqa_xx(t0reg, EEREC_S);
	xe_movdqa_xx(t1reg, EEREC_T);
	xe_psrld_xi(t0reg, 31);
	xe_psrld_xi(t1reg, 31);

	/* normal subtraction */
	if (EEREC_D == EEREC_S)
		xe_psubd_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		xe_movdqa_xx(t2reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubd_xx(EEREC_D, t2reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubd_xx(EEREC_D, EEREC_T);
	}

	/* overflow check */
	/* t2reg = 0xffffffff if NOT overflow, else 0 */
	xe_movdqa_xx(t2reg, EEREC_D);
	xe_psrld_xi(t2reg, 31);
	xe_pcmpeqd_xx(t1reg, t0reg); /* Sign(Rs) == Sign(Rt) */
	xe_pcmpeqd_xx(t2reg, t0reg); /* Sign(Rs) == Sign(Rd) */
	xe_por_xx(t2reg, t1reg); /* (Sign(Rs) == Sign(Rt)) | (Sign(Rs) == Sign(Rd)) */
	xe_pcmpeqd_xx(t1reg, t1reg);
	xe_psrld_xi(t1reg, 1); /* 0x7fffffff */
	xe_paddd_xx(t1reg, t0reg); /* t1reg = (Rs < 0) ? 0x80000000 : 0x7fffffff */

	/* saturation */
	xe_pand_xx(EEREC_D, t2reg);
	xe_pandn_xx(t2reg, t1reg);
	xe_por_xx(EEREC_D, t2reg);

	_freeXMMreg(t0reg);
	_freeXMMreg(t1reg);
	_freeXMMreg(t2reg);
	_clearNeededXMMregs();
}

void recPADDB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_paddb_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_paddb_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_paddb_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPADDH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | (_Rt_ != 0 ? XMMINFO_READT : 0) | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
			xe_pxor_xx(EEREC_D, EEREC_D);
		else
			xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else if (_Rt_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
	}
	else
	{
		if (EEREC_D == EEREC_S)
			xe_paddw_xx(EEREC_D, EEREC_T);
		else if (EEREC_D == EEREC_T)
			xe_paddw_xx(EEREC_D, EEREC_S);
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_S);
			xe_paddw_xx(EEREC_D, EEREC_T);
		}
	}
	_clearNeededXMMregs();
}

void recPADDW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | (_Rt_ != 0 ? XMMINFO_READT : 0) | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
			xe_pxor_xx(EEREC_D, EEREC_D);
		else
			xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else if (_Rt_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
	}
	else
	{
		if (EEREC_D == EEREC_S)
			xe_paddd_xx(EEREC_D, EEREC_T);
		else if (EEREC_D == EEREC_T)
			xe_paddd_xx(EEREC_D, EEREC_S);
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_S);
			xe_paddd_xx(EEREC_D, EEREC_T);
		}
	}
	_clearNeededXMMregs();
}

void recPSUBB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_psubb_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubb_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubb_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPSUBH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_psubw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubw_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPSUBW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_psubd_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubd_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubd_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPEXTLW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		xe_punpckldq_xx(EEREC_D, EEREC_T);
		xe_psrlq_xi(EEREC_D, 32);
	}
	else
	{
		if (EEREC_D == EEREC_T)
			xe_punpckldq_xx(EEREC_D, EEREC_S);
		else if (EEREC_D == EEREC_S)
		{
			int t0reg = _allocTempXMMreg(XMMT_INT);
			xe_movdqa_xx(t0reg, EEREC_S);
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckldq_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckldq_xx(EEREC_D, EEREC_S);
		}
	}
	_clearNeededXMMregs();
}

void recPEXTLB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		xe_punpcklbw_xx(EEREC_D, EEREC_T);
		xe_psrlw_xi(EEREC_D, 8);
	}
	else
	{
		if (EEREC_D == EEREC_T)
			xe_punpcklbw_xx(EEREC_D, EEREC_S);
		else if (EEREC_D == EEREC_S)
		{
			int t0reg = _allocTempXMMreg(XMMT_INT);
			xe_movdqa_xx(t0reg, EEREC_S);
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpcklbw_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpcklbw_xx(EEREC_D, EEREC_S);
		}
	}
	_clearNeededXMMregs();
}

void recPEXTLH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		xe_punpcklwd_xx(EEREC_D, EEREC_T);
		xe_psrld_xi(EEREC_D, 16);
	}
	else
	{
		if (EEREC_D == EEREC_T)
			xe_punpcklwd_xx(EEREC_D, EEREC_S);
		else if (EEREC_D == EEREC_S)
		{
			int t0reg = _allocTempXMMreg(XMMT_INT);
			xe_movdqa_xx(t0reg, EEREC_S);
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpcklwd_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpcklwd_xx(EEREC_D, EEREC_S);
		}
	}
	_clearNeededXMMregs();
}

/*********************************************************
*   MMI1 opcodes                                         *
*                                                        *
*********************************************************/

PCSX2_ALIGN(16) static const u32 s_pabsw_max[4] = { 0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff };

void recPABSW(void) /* needs clamping */
{
	int info;
	int t0reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	t0reg = _allocTempXMMreg(XMMT_INT);
	if (CPU_HAS_SSE41)
	{
		/* |0x80000000| stays 0x80000000; an unsigned min with 0x7fffffff */
		/* clamps it and leaves every other absolute value alone. */
		xe_pabsd_xx(EEREC_D, EEREC_T);
		xe_pminud_xm(EEREC_D, &s_pabsw_max[0]);
		_freeXMMreg(t0reg);
		_clearNeededXMMregs();
		return;
	}
	if (CPU_HAS_SSSE3)
		xe_pabsd_xx(EEREC_D, EEREC_T);
	else
	{
		/* (x ^ s) - s with s = x >> 31 */
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_psrad_xi(t0reg, 31);
		if (EEREC_D != EEREC_T)
			xe_movdqa_xx(EEREC_D, EEREC_T);
		xe_pxor_xx(EEREC_D, t0reg);
		xe_psubd_xx(EEREC_D, t0reg);
	}
	/* 0x80000000 is the one result still negative; adding -1 clamps it */
	/* to 0x7fffffff */
	xe_movdqa_xx(t0reg, EEREC_D);
	xe_psrad_xi(t0reg, 31);
	xe_paddd_xx(EEREC_D, t0reg);
	_freeXMMreg(t0reg);
	_clearNeededXMMregs();
}

void recPABSH(void)
{
	int info;
	int t0reg;
	if (!_Rd_)
		return;

	/* max(x, 0 - x) with a saturating subtract: 0x8000 -> 0x7fff on its */
	/* own, one instruction shorter than pabsw plus a fix-up, and SSE2. */
	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	t0reg = _allocTempXMMreg(XMMT_INT);
	xe_pxor_xx(t0reg, t0reg);
	xe_psubsw_xx(t0reg, EEREC_T);
	if (EEREC_D != EEREC_T)
		xe_movdqa_xx(EEREC_D, EEREC_T);
	xe_pmaxsw_xx(EEREC_D, t0reg);
	_freeXMMreg(t0reg);
	_clearNeededXMMregs();
}

void recPMINW(void)
{
	recPMAXMINW(0);
}

void recPADSBH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);

	if (EEREC_S == EEREC_T)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_paddw_xx(EEREC_D, EEREC_D);
		/* reset lower bits to 0s */
		xe_psrldq_xi(EEREC_D, 8);
		xe_pslldq_xi(EEREC_D, 8);
	}
	else
	{
		const int t0reg = _allocTempXMMreg(XMMT_INT);

		xe_movdqa_xx(t0reg, EEREC_T);

		if (EEREC_D == EEREC_S)
		{
			xe_paddw_xx(t0reg, EEREC_S);
			xe_psubw_xx(EEREC_D, EEREC_T);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_S);
			xe_psubw_xx(EEREC_D, EEREC_T);
			xe_paddw_xx(t0reg, EEREC_S);
		}

		/* t0reg - adds, EEREC_D - subs */
		xe_psrldq_xi(t0reg, 8);
		xe_movlhps_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}

	_clearNeededXMMregs();
}

void recPADDUW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ ? XMMINFO_READS : 0) | (_Rt_ ? XMMINFO_READT : 0) | XMMINFO_WRITED);

	if (_Rt_ == 0)
	{
		if (_Rs_ == 0)
		{
			xe_pxor_xx(EEREC_D, EEREC_D);
		}
		else
			xe_movdqa_xx(EEREC_D, EEREC_S);
	}
	else if (_Rs_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		int t1reg = _allocTempXMMreg(XMMT_INT);

		xe_pcmpeqb_xx(t0reg, t0reg);
		xe_pslld_xi(t0reg, 31); /* 0x80000000 */
		xe_movdqa_xx(t1reg, t0reg);
		xe_pxor_xx(t0reg, EEREC_S); /* invert MSB of Rs (for unsigned comparison) */

		/* normal 32-bit addition */
		if (EEREC_D == EEREC_S)
			xe_paddd_xx(EEREC_D, EEREC_T);
		else if (EEREC_D == EEREC_T)
			xe_paddd_xx(EEREC_D, EEREC_S);
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_S);
			xe_paddd_xx(EEREC_D, EEREC_T);
		}

		/* unsigned 32-bit comparison */
		xe_pxor_xx(t1reg, EEREC_D); /* invert MSB of Rd (for unsigned comparison) */
		xe_pcmpgtd_xx(t0reg, t1reg);

		/* saturate */
		xe_por_xx(EEREC_D, t0reg); /* clear word with 0xFFFFFFFF if (Rd < Rs) */

		_freeXMMreg(t0reg);
		_freeXMMreg(t1reg);
	}
	_clearNeededXMMregs();
}

void recPSUBUB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_psubusb_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubusb_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubusb_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPSUBUH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_psubusw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(t0reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubusw_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubusw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPSUBUW(void)
{
	int info;
	int t0reg;
	int t1reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	t0reg = _allocTempXMMreg(XMMT_INT);
	t1reg = _allocTempXMMreg(XMMT_INT);

	xe_pcmpeqb_xx(t0reg, t0reg);
	xe_pslld_xi(t0reg, 31); /* 0x80000000 */

	/* normal 32-bit subtraction */
	/* and invert MSB of Rs and Rt (for unsigned comparison) */
	if (EEREC_D == EEREC_S)
	{
		xe_movdqa_xx(t1reg, t0reg);
		xe_pxor_xx(t0reg, EEREC_S);
		xe_pxor_xx(t1reg, EEREC_T);
		xe_psubd_xx(EEREC_D, EEREC_T);
	}
	else if (EEREC_D == EEREC_T)
	{
		xe_movdqa_xx(t1reg, EEREC_T);
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubd_xx(EEREC_D, t1reg);
		xe_pxor_xx(t1reg, t0reg);
		xe_pxor_xx(t0reg, EEREC_S);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_psubd_xx(EEREC_D, EEREC_T);
		xe_movdqa_xx(t1reg, t0reg);
		xe_pxor_xx(t0reg, EEREC_S);
		xe_pxor_xx(t1reg, EEREC_T);
	}

	/* unsigned 32-bit comparison */
	xe_pcmpgtd_xx(t0reg, t1reg);

	/* saturate */
	xe_pand_xx(EEREC_D, t0reg); /* clear word with zero if (Rs <= Rt) */

	_freeXMMreg(t0reg);
	_freeXMMreg(t1reg);
	_clearNeededXMMregs();
}

void recPEXTUH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		xe_punpckhwd_xx(EEREC_D, EEREC_T);
		xe_psrld_xi(EEREC_D, 16);
	}
	else
	{
		if (EEREC_D == EEREC_T)
			xe_punpckhwd_xx(EEREC_D, EEREC_S);
		else if (EEREC_D == EEREC_S)
		{
			int t0reg = _allocTempXMMreg(XMMT_INT);
			xe_movdqa_xx(t0reg, EEREC_S);
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckhwd_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckhwd_xx(EEREC_D, EEREC_S);
		}
	}
	_clearNeededXMMregs();
}

PCSX2_ALIGN(16) static u32 tempqw[8];

void recQFSRV(void)
{
	int info;
	if (!_Rd_)
		return;

	if (_Rs_ == _Rt_ + 1)
	{
		_flushEEreg(_Rs_, 0);
		_flushEEreg(_Rt_, 0);
		info = eeRecompileCodeXMM(XMMINFO_WRITED);

		xe_mov32_rm(XE_AX, &cpuRegs.sa);
		xe_lea64_m(XE_CX, &cpuRegs.GPR.r[_Rt_]);
		{ struct e_mem xm; E_MEM(xm, XE_CX, XE_AX, 1, 0); xe_movdqu_xmem(EEREC_D, xm); }
		return;
	}

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);

	xe_mov32_rm(XE_AX, &cpuRegs.sa);
	xe_lea64_m(XE_CX, tempqw);
	{ struct e_mem xm; E_MEM(xm, XE_CX, E_NOREG, 0, 0); xe_movdqa_memx(xm, EEREC_T); }
	{ struct e_mem xm; E_MEM(xm, XE_CX, E_NOREG, 0, 16); xe_movdqa_memx(xm, EEREC_S); }
	{ struct e_mem xm; E_MEM(xm, XE_CX, XE_AX, 1, 0); xe_movdqu_xmem(EEREC_D, xm); }

	_clearNeededXMMregs();
}

void recPEXTUB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);

	if (_Rs_ == 0)
	{
		xe_punpckhbw_xx(EEREC_D, EEREC_T);
		xe_psrlw_xi(EEREC_D, 8);
	}
	else
	{
		if (EEREC_D == EEREC_T)
			xe_punpckhbw_xx(EEREC_D, EEREC_S);
		else if (EEREC_D == EEREC_S)
		{
			int t0reg = _allocTempXMMreg(XMMT_INT);
			xe_movdqa_xx(t0reg, EEREC_S);
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckhbw_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckhbw_xx(EEREC_D, EEREC_S);
		}
	}
	_clearNeededXMMregs();
}

void recPEXTUW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | XMMINFO_READT | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		xe_punpckhdq_xx(EEREC_D, EEREC_T);
		xe_psrlq_xi(EEREC_D, 32);
	}
	else
	{
		if (EEREC_D == EEREC_T)
			xe_punpckhdq_xx(EEREC_D, EEREC_S);
		else if (EEREC_D == EEREC_S)
		{
			int t0reg = _allocTempXMMreg(XMMT_INT);
			xe_movdqa_xx(t0reg, EEREC_S);
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckhdq_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_punpckhdq_xx(EEREC_D, EEREC_S);
		}
	}
	_clearNeededXMMregs();
}

void recPMINH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_pminsw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_pminsw_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pminsw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPCEQB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_pcmpeqb_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_pcmpeqb_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpeqb_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPCEQH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_pcmpeqw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_pcmpeqw_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpeqw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPCEQW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_pcmpeqd_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_pcmpeqd_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pcmpeqd_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPADDUB(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | (_Rt_ ? XMMINFO_READT : 0) | XMMINFO_WRITED);
	if (_Rt_)
	{
		if (EEREC_D == EEREC_S)
			xe_paddusb_xx(EEREC_D, EEREC_T);
		else if (EEREC_D == EEREC_T)
			xe_paddusb_xx(EEREC_D, EEREC_S);
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_S);
			xe_paddusb_xx(EEREC_D, EEREC_T);
		}
	}
	else
		xe_movdqa_xx(EEREC_D, EEREC_S);
	_clearNeededXMMregs();
}

void recPADDUH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
		xe_paddusw_xx(EEREC_D, EEREC_T);
	else if (EEREC_D == EEREC_T)
		xe_paddusw_xx(EEREC_D, EEREC_S);
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_paddusw_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

/*********************************************************
*   MMI2 opcodes                                         *
*                                                        *
*********************************************************/

/* PMULTW/PMULTUW/PMADDW/PMADDUW/PMSUBW: multiply words 0 and 2 of rs and */
/* rt into dst, which may already hold rs or rt. */
static void recPMUL_words(int info, int dst, int is_signed)
{
	int other = EEREC_T;
	int corr = -1;

	if (is_signed && !CPU_HAS_SSE41)
	{
		/* SSE2 has only the unsigned multiply. The signed product is the */
		/* unsigned one minus ((rs < 0 ? rt : 0) + (rt < 0 ? rs : 0)) << 32, */
		/* worked out before dst, which may be rs or rt, is written. */
		const int t1reg = _allocTempXMMreg(XMMT_INT);
		corr = _allocTempXMMreg(XMMT_INT);
		xe_movdqa_xx(corr, EEREC_S);
		xe_psrad_xi(corr, 31);
		xe_pand_xx(corr, EEREC_T);
		xe_movdqa_xx(t1reg, EEREC_T);
		xe_psrad_xi(t1reg, 31);
		xe_pand_xx(t1reg, EEREC_S);
		xe_paddd_xx(corr, t1reg);
		xe_psllq_xi(corr, 32);
		_freeXMMreg(t1reg);
	}

	if (dst == EEREC_T)
		other = EEREC_S;
	else if (dst != EEREC_S)
		xe_movdqa_xx(dst, EEREC_S);
	if (is_signed && corr < 0)
		xe_pmuldq_xx(dst, other);
	else
		xe_pmuludq_xx(dst, other);

	if (corr >= 0)
	{
		xe_psubq_xx(dst, corr);
		_freeXMMreg(corr);
	}
}

/* src holds the 64-bit results {r0, r2}: LO and HI get the sign-extended */
/* low and high words, read straight from src, which may be LO or HI. */
static void recPMUL_split(int info, int src, int accumulate)
{
	if (accumulate && CPU_HAS_AVX512)
	{
		/* HI = src >> 32 and LO = (src << 32) >> 32, arithmetic on qwords: */
		/* 3 shifts where SSE4.1 takes 2 shuffles and 2 pmovsxdq. Whichever */
		/* of LO/HI src is gets written last. Only for PMADDW/PMADDUW/PMSUBW, */
		/* where LO/HI feed the next accumulate: there it is faster in both */
		/* latency and throughput (tools/eerecbench). For PMULTW/PMULTUW the */
		/* split is off the dependency chain and the shifts compete with the */
		/* multiply for ports, so the SSE4.1 shuffles measure faster. */
		if (src == EEREC_HI)
		{
			xe_vpsllq_xxi(EEREC_LO, src, 32, 0);
			xe_vpsraq_xxi(EEREC_LO, EEREC_LO, 32);
			xe_vpsraq_xxi(EEREC_HI, src, 32);
		}
		else
		{
			xe_vpsraq_xxi(EEREC_HI, src, 32);
			xe_vpsllq_xxi(EEREC_LO, src, 32, 0);
			xe_vpsraq_xxi(EEREC_LO, EEREC_LO, 32);
		}
	}
	else if (CPU_HAS_SSE41)
	{
		if (src == EEREC_LO)
		{
			xe_pshufd_xxi(EEREC_HI, src, 0xdd);
			xe_pshufd_xxi(EEREC_LO, src, 0x88);
		}
		else
		{
			xe_pshufd_xxi(EEREC_LO, src, 0x88);
			xe_pshufd_xxi(EEREC_HI, src, 0xdd);
		}
		xe_pmovsxdq_xx(EEREC_LO, EEREC_LO);
		xe_pmovsxdq_xx(EEREC_HI, EEREC_HI);
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_pshufd_xxi(t0reg, src, 0xd8);
		xe_movdqa_xx(EEREC_LO, t0reg);
		xe_movdqa_xx(EEREC_HI, t0reg);
		xe_psrad_xi(t0reg, 31); /* get the signs */
		xe_punpckldq_xx(EEREC_LO, t0reg);
		xe_punpckhdq_xx(EEREC_HI, t0reg);
		_freeXMMreg(t0reg);
	}
}

/* PMADDW/PMADDUW/PMSUBW: HI:LO of each pipeline -/+ rs * rt. A $zero */
/* operand makes the product zero and the result the packed HI:LO itself, */
/* used where it is without touching rs or rt (PCSX2/pcsx2#15253). */
static void recPMADD_words(int is_signed, int sub)
{
	int info = eeRecompileCodeXMM((((_Rs_) && (_Rt_)) ? XMMINFO_READS : 0) | (((_Rs_) && (_Rt_)) ? XMMINFO_READT : 0) | (_Rd_ ? XMMINFO_WRITED : 0) | XMMINFO_WRITELO | XMMINFO_WRITEHI | XMMINFO_READLO | XMMINFO_READHI);
	int src = EEREC_LO;

	xe_shufps_xxi(EEREC_LO, EEREC_HI, 0x88);
	xe_pshufd_xxi(EEREC_LO, EEREC_LO, 0xd8); /* LO = {LO[0], HI[0], LO[2], HI[2]} */
	if (_Rs_ && _Rt_)
	{
		const int prod = _Rd_ ? EEREC_D : EEREC_HI;
		recPMUL_words(info, prod, is_signed);
		if (sub)
			xe_psubq_xx(EEREC_LO, prod);
		else
		{
			xe_paddq_xx(prod, EEREC_LO);
			src = prod;
		}
	}
	if (_Rd_ && src != EEREC_D)
		xe_movdqa_xx(EEREC_D, src);
	recPMUL_split(info, src, 1);
	_clearNeededXMMregs();
}

/* PMULTW/PMULTUW */
static void recPMULT_words(int is_signed)
{
	int info = eeRecompileCodeXMM((((_Rs_) && (_Rt_)) ? XMMINFO_READS : 0) | (((_Rs_) && (_Rt_)) ? XMMINFO_READT : 0) | (_Rd_ ? XMMINFO_WRITED : 0) | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	if (!_Rs_ || !_Rt_)
	{
		if (_Rd_)
			xe_pxor_xx(EEREC_D, EEREC_D);
		xe_pxor_xx(EEREC_LO, EEREC_LO);
		xe_pxor_xx(EEREC_HI, EEREC_HI);
	}
	else
	{
		const int dst = _Rd_ ? EEREC_D : EEREC_HI;
		recPMUL_words(info, dst, is_signed);
		recPMUL_split(info, dst, 0);
	}
	_clearNeededXMMregs();
}

void recPMADDW(void)
{
	recPMADD_words(1, 0);
}

/* PSLLVW/PSRLVW/PSRAVW on AVX2: one variable shift does both words. The */
/* counts are rs words 0 and 2 masked to 5 bits in place (odd words 0, so */
/* rt words 1 and 3 shift by nothing and are dropped by the pshufd). */
static void recPSxxVW_avx2(int info, int kind)
{
	const int t0reg = _allocTempXMMreg(XMMT_INT);
	xe_vpsllq_xxi(t0reg, EEREC_S, 27 + 32, 0);
	xe_vpsrlq_xxi(t0reg, t0reg, 27 + 32, 0);
	if (kind == 0)
		xe_vpsllvd_xxx(EEREC_D, EEREC_T, t0reg, 0);
	else if (kind == 1)
		xe_vpsrlvd_xxx(EEREC_D, EEREC_T, t0reg, 0);
	else
		xe_vpsravd_xxx(EEREC_D, EEREC_T, t0reg, 0);
	xe_pshufd_xxi(EEREC_D, EEREC_D, 0x88);
	xe_pmovsxdq_xx(EEREC_D, EEREC_D);
	_freeXMMreg(t0reg);
}

void recPSLLVW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ ? XMMINFO_READS : 0) | (_Rt_ ? XMMINFO_READT : 0) | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
		{
			xe_pxor_xx(EEREC_D, EEREC_D);
		}
		else
		{
			xe_pshufd_xxi(EEREC_D, EEREC_T, 0x88);
			recSextLowDQ(EEREC_D);
		}
	}
	else if (_Rt_ == 0)
	{
		xe_pxor_xx(EEREC_D, EEREC_D);
	}
	else if (CPU_HAS_AVX2)
		recPSxxVW_avx2(info, 0);
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		int t1reg = _allocTempXMMreg(XMMT_INT);

		/* shamt is 5-bit */
		xe_movdqa_xx(t0reg, EEREC_S);
		xe_psllq_xi(t0reg, 27 + 32);
		xe_psrlq_xi(t0reg, 27 + 32);

		/* EEREC_D[0] <- Rt[0], t1reg[0] <- Rt[2] */
		xe_movhlps_xx(t1reg, EEREC_T);
		if (EEREC_D != EEREC_T)
			xe_movdqa_xx(EEREC_D, EEREC_T);

		/* shift (left) Rt[0] */
		xe_pslld_xx(EEREC_D, t0reg);

		/* shift (left) Rt[2] */
		xe_movhlps_xx(t0reg, t0reg);
		xe_pslld_xx(t1reg, t0reg);

		/* merge & sign extend */
		xe_punpckldq_xx(EEREC_D, t1reg);
		recSextLowDQ(EEREC_D);

		_freeXMMreg(t0reg);
		_freeXMMreg(t1reg);
	}
	_clearNeededXMMregs();
}

void recPSRLVW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ ? XMMINFO_READS : 0) | (_Rt_ ? XMMINFO_READT : 0) | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
		{
			xe_pxor_xx(EEREC_D, EEREC_D);
		}
		else
		{
			xe_pshufd_xxi(EEREC_D, EEREC_T, 0x88);
			recSextLowDQ(EEREC_D);
		}
	}
	else if (_Rt_ == 0)
	{
		xe_pxor_xx(EEREC_D, EEREC_D);
	}
	else if (CPU_HAS_AVX2)
		recPSxxVW_avx2(info, 1);
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		int t1reg = _allocTempXMMreg(XMMT_INT);

		/* shamt is 5-bit */
		xe_movdqa_xx(t0reg, EEREC_S);
		xe_psllq_xi(t0reg, 27 + 32);
		xe_psrlq_xi(t0reg, 27 + 32);

		/* EEREC_D[0] <- Rt[0], t1reg[0] <- Rt[2] */
		xe_movhlps_xx(t1reg, EEREC_T);
		if (EEREC_D != EEREC_T)
			xe_movdqa_xx(EEREC_D, EEREC_T);

		/* shift (right logical) Rt[0] */
		xe_psrld_xx(EEREC_D, t0reg);

		/* shift (right logical) Rt[2] */
		xe_movhlps_xx(t0reg, t0reg);
		xe_psrld_xx(t1reg, t0reg);

		/* merge & sign extend */
		xe_punpckldq_xx(EEREC_D, t1reg);
		recSextLowDQ(EEREC_D);

		_freeXMMreg(t0reg);
		_freeXMMreg(t1reg);
	}
	_clearNeededXMMregs();
}

void recPMSUBW(void)
{
	recPMADD_words(1, 1);
}

void recPMULTW(void)
{
	recPMULT_words(1);
}
/* The parallel divides take Rs, Rt, LO and HI in XMM registers like the
 * other MMI ops and move one word at a time through EAX/ECX/EDX, the
 * scratch registers the allocator never hands out. LO and HI are written
 * whole, so they are allocated write-only. */
/* Without SSE4.1 a word above 1 comes out through tmp, a temp the op */
/* allocates once (recPDIVtemp); with it, tmp is -1 and PEXTRD is used. */
static void recPDIVload(int gpr, int xmm, int word, int tmp)
{
	if (!word)
		xe_movd_rx(gpr, xmm);
	else if (tmp < 0)
		xe_pextrd_rxi(gpr, xmm, word);
	else if (word == 1)
	{
		xe_movq_rx(gpr, xmm);
		xe_shr64_ri(gpr, 32);
	}
	else
	{
		xe_pshufd_xxi(tmp, xmm, word);
		xe_movd_rx(gpr, tmp);
	}
}

static int recPDIVtemp(void)
{
	return CPU_HAS_SSE41 ? -1 : _allocTempXMMreg(XMMT_INT);
}

static void recPDIVtempfree(int tmp)
{
	if (tmp >= 0)
		_freeXMMreg(tmp);
}

/* LO/HI hold 64-bit lanes; quotient and remainder are sign-extended in. */
/* LO and HI are write-only and lane 0 is written first, so lane 0 is a */
/* plain movq (one uop where pinsrq is two) that clears lane 1 for the */
/* second half to fill. */
static void recPDIVstore64(int info, int hilo, int tmp)
{
	xe_movsxd_rr(XE_AX, XE_AX);
	xe_movsxd_rr(XE_DX, XE_DX);
	if (!hilo)
	{
		xe_movq_xr(EEREC_LO, XE_AX);
		xe_movq_xr(EEREC_HI, XE_DX);
	}
	else if (tmp < 0)
	{
		xe_pinsrq(EEREC_LO, XE_AX, 1);
		xe_pinsrq(EEREC_HI, XE_DX, 1);
	}
	else
	{
		xe_movq_xr(tmp, XE_AX);
		xe_punpcklqdq_xx(EEREC_LO, tmp);
		xe_movq_xr(tmp, XE_DX);
		xe_punpcklqdq_xx(EEREC_HI, tmp);
	}
}

/* PDIVW divides the signed words 0 and 2 of Rs by those of Rt, putting the */
/* quotients in LO.SD[0..1] and the remainders in HI.SD[0..1], sign-extended. */
/* Rd is not written. */

/* The three cases are exactly the ones scalar DIV already handles (see */
/* recDIVsuper in iR5900MultDiv.c), because _PDIVW is the same algorithm run */
/* twice: INT_MIN / -1 is defined to give INT_MIN remainder 0 rather than */
/* trapping, and division by zero gives quotient (dividend < 0) ? 1 : -1 with */
/* the dividend as remainder. */
static void recPDIVW_half(int info, int hilo, int word, int tmp)
{
	u8* end1 = NULL;
	u8* end2;
	u8* cont1;
	u8* cont2;
	u8* cont3;

	recPDIVload(XE_CX, EEREC_T, word, tmp);
	recPDIVload(XE_AX, EEREC_S, word, tmp);

	/* INT_MIN / -1: quotient stays 0x80000000, remainder 0. x86 would raise */
	/* #DE here, so the case has to be branched around rather than divided. */
	xe_cmp32_ri(XE_AX, 0x80000000);
	xe_fwd_jcc8(Jcc_NotEqual, cont1);
	xe_cmp32_ri(XE_CX, 0xffffffff);
	xe_fwd_jcc8(Jcc_NotEqual, cont2);
	xe_xor32_rr(XE_DX, XE_DX);
	xe_fwd_jcc8(Jcc_Unconditional, end1);

	xe_fwd_set8(cont1);
	xe_fwd_set8(cont2);

	xe_cmp32_ri(XE_CX, 0);
	xe_fwd_jcc8(Jcc_NotEqual, cont3);
	/* Divide by zero: remainder is the dividend, quotient is its sign */
	/* mapped to 1 / -1. SAR+SHL+NOT turns (x<0) into 1 and (x>=0) into -1 */
	/* without a branch. */
	xe_mov32_rr(XE_DX, XE_AX);
	xe_sar32_ri(XE_AX, 31);
	xe_shl32_ri(XE_AX, 1);
	xe_not32_r(XE_AX);
	xe_fwd_jcc8(Jcc_Unconditional, end2);

	xe_fwd_set8(cont3);
	xe_cdq();
	xe_idiv32_r(XE_CX);

	xe_fwd_set8(end1);
	xe_fwd_set8(end2);

	recPDIVstore64(info, hilo, tmp);
}

void recPDIVW(void)
{
	const int info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	const int tmp = recPDIVtemp();
	recPDIVW_half(info, 0, 0, tmp);
	recPDIVW_half(info, 1, 2, tmp);
	recPDIVtempfree(tmp);
	_clearNeededXMMregs();
}

/* PDIVBW divides all four words of Rs by a single divisor: halfword 0 of Rt, */
/* sign-extended to 32 bits. Unlike PDIVW the results are 32-bit lanes of */
/* LO/HI, so nothing is sign-extended on the way out. */

/* Both interpreter tests fall out of the sign-extended divisor in ECX: */
/* Rt.US[0] == 0xffff is ECX == -1, and Rt.US[0] == 0 is ECX == 0. IDIV does */
/* not clobber ECX, so the divisor is loaded once for all four lanes. */
static void recPDIVBW_lane(int info, int n, int tmp)
{
	u8* end1;
	u8* end2;
	u8* cont1;
	u8* cont2;
	u8* cont3;

	recPDIVload(XE_AX, EEREC_S, n, tmp);

	xe_cmp32_ri(XE_AX, 0x80000000);
	xe_fwd_jcc8(Jcc_NotEqual, cont1);
	xe_cmp32_ri(XE_CX, 0xffffffff);
	xe_fwd_jcc8(Jcc_NotEqual, cont2);
	xe_xor32_rr(XE_DX, XE_DX);
	xe_fwd_jcc8(Jcc_Unconditional, end1);

	xe_fwd_set8(cont1);
	xe_fwd_set8(cont2);

	xe_cmp32_ri(XE_CX, 0);
	xe_fwd_jcc8(Jcc_NotEqual, cont3);
	xe_mov32_rr(XE_DX, XE_AX);
	xe_sar32_ri(XE_AX, 31);
	xe_shl32_ri(XE_AX, 1);
	xe_not32_r(XE_AX);
	xe_fwd_jcc8(Jcc_Unconditional, end2);

	xe_fwd_set8(cont3);
	xe_cdq();
	xe_idiv32_r(XE_CX);

	xe_fwd_set8(end1);
	xe_fwd_set8(end2);

	if (!n)
	{
		/* write-only, lane 0 first: movd clears the rest */
		xe_movd_xr(EEREC_LO, XE_AX);
		xe_movd_xr(EEREC_HI, XE_DX);
	}
	else if (tmp < 0)
	{
		xe_pinsrd(EEREC_LO, XE_AX, (u8)n);
		xe_pinsrd(EEREC_HI, XE_DX, (u8)n);
	}
	else
	{
		/* SSE2: two pinsrw per word */
		xe_pinsrw(EEREC_LO, XE_AX, (u8)(n * 2));
		xe_pinsrw(EEREC_HI, XE_DX, (u8)(n * 2));
		xe_shr32_ri(XE_AX, 16);
		xe_shr32_ri(XE_DX, 16);
		xe_pinsrw(EEREC_LO, XE_AX, (u8)(n * 2 + 1));
		xe_pinsrw(EEREC_HI, XE_DX, (u8)(n * 2 + 1));
	}
}

void recPDIVBW(void)
{
	const int info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	const int tmp = recPDIVtemp();
	int n;

	xe_movd_rx(XE_CX, EEREC_T);
	xe_movsx32_r16(XE_CX, XE_CX);
	for (n = 0; n < 4; n++)
		recPDIVBW_lane(info, n, tmp);
	recPDIVtempfree(tmp);
	_clearNeededXMMregs();
}

/* upper word of each doubleword in LO and HI is undocumented/undefined */
/* contains the upper multiplication result (before the addition with the lower multiplication result) */
/* PMULTH/PMADDH/PMSUBH: the eight halfword products of rs and rt, as */
/* 32-bit words, lo = {p0, p1, p4, p5} and hi = {p2, p3, p6, p7}. rs and rt */
/* are shuffled to that order before multiplying, so one unpack each puts */
/* the product halves together. hi is also the shuffled-rt scratch, and h */
/* is written only after rs and rt are read, so it may be rd. */
static void recPMULH_halves(int info, int lo, int hi, int h)
{
	xe_pshufd_xxi(lo, EEREC_S, 0xd8); /* S0, S1, S4, S5, S2, S3, S6, S7 */
	xe_pshufd_xxi(hi, EEREC_T, 0xd8); /* T0, T1, T4, T5, T2, T3, T6, T7 */
	xe_movdqa_xx(h, lo);
	xe_pmulhw_xx(h, hi);
	xe_pmullw_xx(lo, hi);
	xe_movdqa_xx(hi, lo);
	xe_punpcklwd_xx(lo, h); /* 0,1,4,5 */
	xe_punpckhwd_xx(hi, h); /* 2,3,6,7 */
}

/* rd = {LO[0], HI[0], LO[2], HI[2]} */
static void recPMULH_rd(int info, int tmp)
{
	xe_pshufd_xxi(EEREC_D, EEREC_LO, 0x88);
	xe_pshufd_xxi(tmp, EEREC_HI, 0x88);
	xe_punpckldq_xx(EEREC_D, tmp);
}

static void recPMADDH_sub(int sub)
{
	int info = eeRecompileCodeXMM((_Rd_ ? XMMINFO_WRITED : 0) | XMMINFO_READS | XMMINFO_READT | XMMINFO_READLO | XMMINFO_READHI | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	int t0reg = _allocTempXMMreg(XMMT_INT);
	int t1reg = _allocTempXMMreg(XMMT_INT);
	int t2reg = _Rd_ ? -1 : _allocTempXMMreg(XMMT_INT);

	recPMULH_halves(info, t0reg, t1reg, _Rd_ ? EEREC_D : t2reg);
	if (sub)
	{
		xe_psubd_xx(EEREC_LO, t0reg);
		xe_psubd_xx(EEREC_HI, t1reg);
	}
	else
	{
		xe_paddd_xx(EEREC_LO, t0reg);
		xe_paddd_xx(EEREC_HI, t1reg);
	}
	if (_Rd_)
		recPMULH_rd(info, t0reg);

	if (t2reg >= 0)
		_freeXMMreg(t2reg);
	_freeXMMreg(t0reg);
	_freeXMMreg(t1reg);
	_clearNeededXMMregs();
}

/* PHMADH/PHMSBH: sums (or differences) in src, upper-halfword products */
/* (or their NOT) in prod. LO = {r0, p0, r2, p2}, HI = {r1, p1, r3, p3}, */
/* both read straight from src, which may be LO or HI. */
static void recPHMxxH_split(int info, int src, int prod)
{
	xe_pshufd_xxi(prod, prod, 0xd8);
	if (src == EEREC_LO)
	{
		xe_pshufd_xxi(EEREC_HI, src, 0xd8);
		xe_pshufd_xxi(EEREC_LO, src, 0xd8);
	}
	else
	{
		xe_pshufd_xxi(EEREC_LO, src, 0xd8);
		xe_pshufd_xxi(EEREC_HI, src, 0xd8);
	}
	xe_punpckldq_xx(EEREC_LO, prod);
	xe_punpckhdq_xx(EEREC_HI, prod);
}

void recPHMADH(void)
{
	int info = eeRecompileCodeXMM((_Rd_ ? XMMINFO_WRITED : 0) | XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	int t0reg = _allocTempXMMreg(XMMT_INT);
	int sums = _Rd_ ? EEREC_D : EEREC_HI;

	/* upper halfword products */
	xe_movdqa_xx(t0reg, EEREC_S);
	xe_psrld_xi(t0reg, 16);
	xe_pslld_xi(t0reg, 16);
	xe_pmaddwd_xx(t0reg, EEREC_T);

	/* sums of both products; rd gets them as they are */
	if (sums == EEREC_S)
		xe_pmaddwd_xx(sums, EEREC_T);
	else if (sums == EEREC_T)
		xe_pmaddwd_xx(sums, EEREC_S);
	else
	{
		xe_movdqa_xx(sums, EEREC_T);
		xe_pmaddwd_xx(sums, EEREC_S);
	}

	recPHMxxH_split(info, sums, t0reg);

	_freeXMMreg(t0reg);
	_clearNeededXMMregs();
}

void recPMSUBH(void)
{
	recPMADDH_sub(1);
}

/* upper word of each doubleword in LO and HI is undocumented/undefined */
/* it contains the NOT of the upper multiplication result (before the substraction of the lower multiplication result) */
void recPHMSBH(void)
{
	int info = eeRecompileCodeXMM((_Rd_ ? XMMINFO_WRITED : 0) | XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	int t0reg = _allocTempXMMreg(XMMT_INT);
	/* LO = upper, HI = lower halfword products */
	xe_pcmpeqd_xx(EEREC_LO, EEREC_LO);
	xe_psrld_xi(EEREC_LO, 16);
	xe_movdqa_xx(EEREC_HI, EEREC_S);
	xe_pand_xx(EEREC_HI, EEREC_LO);
	xe_pmaddwd_xx(EEREC_HI, EEREC_T);
	xe_pslld_xi(EEREC_LO, 16);
	xe_pand_xx(EEREC_LO, EEREC_S);
	xe_pmaddwd_xx(EEREC_LO, EEREC_T);

	/* the upper words hold the NOT of the upper product (undocumented) */
	xe_pcmpeqd_xx(t0reg, t0reg);
	xe_pxor_xx(t0reg, EEREC_LO);
	xe_psubd_xx(EEREC_LO, EEREC_HI);
	if (_Rd_)
		xe_movdqa_xx(EEREC_D, EEREC_LO);
	recPHMxxH_split(info, EEREC_LO, t0reg);

	_freeXMMreg(t0reg);
	_clearNeededXMMregs();
}

void recPEXEH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	xe_pshuflw_xxi(EEREC_D, EEREC_T, 0xc6);
	xe_pshufhw_xxi(EEREC_D, EEREC_D, 0xc6);
	_clearNeededXMMregs();
}

void recPREVH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	xe_pshuflw_xxi(EEREC_D, EEREC_T, 0x1B);
	xe_pshufhw_xxi(EEREC_D, EEREC_D, 0x1B);
	_clearNeededXMMregs();
}

void recPINTH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITED);
	if (EEREC_D == EEREC_S)
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		xe_movhlps_xx(t0reg, EEREC_S);
		if (EEREC_D != EEREC_T)
			xe_movqzx_xx(EEREC_D, EEREC_T);
		xe_punpcklwd_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	else
	{
		xe_movlhps_xx(EEREC_D, EEREC_T);
		xe_punpckhwd_xx(EEREC_D, EEREC_S);
	}
	_clearNeededXMMregs();
}

void recPEXEW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	xe_pshufd_xxi(EEREC_D, EEREC_T, 0xc6);
	_clearNeededXMMregs();
}

void recPROT3W(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	xe_pshufd_xxi(EEREC_D, EEREC_T, 0xc9);
	_clearNeededXMMregs();
}

void recPMULTH(void)
{
	int info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0) | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	int t0reg = _allocTempXMMreg(XMMT_INT);

	recPMULH_halves(info, EEREC_LO, EEREC_HI, t0reg);
	if (_Rd_)
		recPMULH_rd(info, t0reg);

	_freeXMMreg(t0reg);
	_clearNeededXMMregs();
}

void recPMFHI(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_WRITED | XMMINFO_READHI);
	xe_movdqa_xx(EEREC_D, EEREC_HI);
	_clearNeededXMMregs();
}

void recPMFLO(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_WRITED | XMMINFO_READLO);
	xe_movdqa_xx(EEREC_D, EEREC_LO);
	_clearNeededXMMregs();
}

void recPAND(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_WRITED | XMMINFO_READS | XMMINFO_READT);
	if (EEREC_D == EEREC_T)
	{
		xe_pand_xx(EEREC_D, EEREC_S);
	}
	else if (EEREC_D == EEREC_S)
	{
		xe_pand_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pand_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPXOR(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_WRITED | XMMINFO_READS | XMMINFO_READT);
	if (EEREC_D == EEREC_T)
	{
		xe_pxor_xx(EEREC_D, EEREC_S);
	}
	else if (EEREC_D == EEREC_S)
	{
		xe_pxor_xx(EEREC_D, EEREC_T);
	}
	else
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pxor_xx(EEREC_D, EEREC_T);
	}
	_clearNeededXMMregs();
}

void recPCPYLD(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_WRITED | ((_Rs_ == 0) ? 0 : XMMINFO_READS) | XMMINFO_READT);
	if (_Rs_ == 0)
	{
		xe_movqzx_xx(EEREC_D, EEREC_T);
	}
	else
	{
		if (EEREC_D == EEREC_T)
			xe_punpcklqdq_xx(EEREC_D, EEREC_S);
		else if (EEREC_S == EEREC_T)
			xe_pshufd_xxi(EEREC_D, EEREC_S, 0x44);
		else if (EEREC_D == EEREC_S)
		{
			xe_punpcklqdq_xx(EEREC_D, EEREC_T);
			xe_pshufd_xxi(EEREC_D, EEREC_D, 0x4e);
		}
		else
		{
			xe_movqzx_xx(EEREC_D, EEREC_T);
			xe_punpcklqdq_xx(EEREC_D, EEREC_S);
		}
	}
	_clearNeededXMMregs();
}

void recPMADDH(void)
{
	recPMADDH_sub(0);
}

/*********************************************************
*   MMI3 opcodes                                         *
*                                                        *
*********************************************************/

/* REC_FUNC( PSRAVW, _Rd_ ); */

void recPSRAVW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ ? XMMINFO_READS : 0) | (_Rt_ ? XMMINFO_READT : 0) | XMMINFO_WRITED);
	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
		{
			xe_pxor_xx(EEREC_D, EEREC_D);
		}
		else
		{
			xe_pshufd_xxi(EEREC_D, EEREC_T, 0x88);
			recSextLowDQ(EEREC_D);
		}
	}
	else if (_Rt_ == 0)
	{
		xe_pxor_xx(EEREC_D, EEREC_D);
	}
	else if (CPU_HAS_AVX2)
		recPSxxVW_avx2(info, 2);
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);
		int t1reg = _allocTempXMMreg(XMMT_INT);

		/* shamt is 5-bit */
		xe_movdqa_xx(t0reg, EEREC_S);
		xe_psllq_xi(t0reg, 27 + 32);
		xe_psrlq_xi(t0reg, 27 + 32);

		/* EEREC_D[0] <- Rt[0], t1reg[0] <- Rt[2] */
		xe_movhlps_xx(t1reg, EEREC_T);
		if (EEREC_D != EEREC_T)
			xe_movdqa_xx(EEREC_D, EEREC_T);

		/* shift (right arithmetic) Rt[0] */
		xe_psrad_xx(EEREC_D, t0reg);

		/* shift (right arithmetic) Rt[2] */
		xe_movhlps_xx(t0reg, t0reg);
		xe_psrad_xx(t1reg, t0reg);

		/* merge & sign extend */
		xe_punpckldq_xx(EEREC_D, t1reg);
		if (CPU_HAS_SSE41)
		{
			xe_pmovsxdq_xx(EEREC_D, EEREC_D);
		}
		else
		{
			xe_movdqa_xx(t0reg, EEREC_D);
			xe_psrad_xi(t0reg, 31); /* get the signs */
			xe_punpckldq_xx(EEREC_D, t0reg);
		}

		_freeXMMreg(t0reg);
		_freeXMMreg(t1reg);
	}

	_clearNeededXMMregs();
}

PCSX2_ALIGN(16) static const u32 s_tempPINTEH[4] = {0x0000ffff, 0x0000ffff, 0x0000ffff, 0x0000ffff};

void recPINTEH(void)
{
	int info;
	int t0reg;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ ? XMMINFO_READS : 0) | (_Rt_ ? XMMINFO_READT : 0) | XMMINFO_WRITED);

	t0reg = -1;

	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
		{
			xe_pxor_xx(EEREC_D, EEREC_D);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			xe_pand_xm(EEREC_D, s_tempPINTEH);
		}
	}
	else if (_Rt_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
		xe_pslld_xi(EEREC_D, 16);
	}
	else
	{
		if (EEREC_S == EEREC_T)
		{
			xe_pshuflw_xxi(EEREC_D, EEREC_S, 0xa0);
			xe_pshufhw_xxi(EEREC_D, EEREC_D, 0xa0);
		}
		else if (EEREC_D == EEREC_T)
		{
			t0reg = _allocTempXMMreg(XMMT_INT);
			xe_pslld_xi(EEREC_D, 16);
			xe_movdqa_xx(t0reg, EEREC_S);
			xe_psrld_xi(EEREC_D, 16);
			xe_pslld_xi(t0reg, 16);
			xe_por_xx(EEREC_D, t0reg);
		}
		else
		{
			t0reg = _allocTempXMMreg(XMMT_INT);
			xe_movdqa_xx(EEREC_D, EEREC_S);
			xe_movdqa_xx(t0reg, EEREC_T);
			xe_pslld_xi(t0reg, 16);
			xe_pslld_xi(EEREC_D, 16);
			xe_psrld_xi(t0reg, 16);
			xe_por_xx(EEREC_D, t0reg);
		}
	}

	if (t0reg >= 0)
		_freeXMMreg(t0reg);
	_clearNeededXMMregs();
}

void recPMULTUW(void)
{
	recPMULT_words(0);
}

void recPMADDUW(void)
{
	recPMADD_words(0, 0);
}

/* PDIVUW: unsigned divide of words 0 and 2. No INT_MIN/-1 case exists -- */
/* with EDX zeroed a 32-bit unsigned divide can only fault on a zero divisor */
/* -- so only that one branch is needed. The interpreter casts each result to */
/* s32 before storing into the 64-bit LO/HI lane, so both sign-extend. */
static void recPDIVUW_half(int info, int hilo, int word, int tmp)
{
	u8* cont;
	u8* end;

	recPDIVload(XE_CX, EEREC_T, word, tmp);
	recPDIVload(XE_AX, EEREC_S, word, tmp);

	xe_cmp32_ri(XE_CX, 0);
	xe_fwd_jcc8(Jcc_NotEqual, cont);
	/* Divide by zero: quotient -1, remainder the dividend. */
	xe_mov32_rr(XE_DX, XE_AX);
	xe_mov32_ri(XE_AX, 0xffffffff);
	xe_fwd_jcc8(Jcc_Unconditional, end);

	xe_fwd_set8(cont);
	xe_xor32_rr(XE_DX, XE_DX);
	xe_udiv32_r(XE_CX);

	xe_fwd_set8(end);

	recPDIVstore64(info, hilo, tmp);
}

void recPDIVUW(void)
{
	const int info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_READT | XMMINFO_WRITELO | XMMINFO_WRITEHI);
	const int tmp = recPDIVtemp();
	recPDIVUW_half(info, 0, 0, tmp);
	recPDIVUW_half(info, 1, 2, tmp);
	recPDIVtempfree(tmp);
	_clearNeededXMMregs();
}

void recPEXCW(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	xe_pshufd_xxi(EEREC_D, EEREC_T, 0xd8);
	_clearNeededXMMregs();
}

void recPEXCH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	xe_pshuflw_xxi(EEREC_D, EEREC_T, 0xd8);
	xe_pshufhw_xxi(EEREC_D, EEREC_D, 0xd8);
	_clearNeededXMMregs();
}

void recPNOR(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | (_Rt_ != 0 ? XMMINFO_READT : 0) | XMMINFO_WRITED);

	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
		{
			xe_pcmpeqd_xx(EEREC_D, EEREC_D);
		}
		else
		{
			if (EEREC_D == EEREC_T)
			{
				int t0reg = _allocTempXMMreg(XMMT_INT);
				xe_pcmpeqd_xx(t0reg, t0reg);
				xe_pxor_xx(EEREC_D, t0reg);
				_freeXMMreg(t0reg);
			}
			else
			{
				xe_pcmpeqd_xx(EEREC_D, EEREC_D);
				if (_Rt_ != 0)
					xe_pxor_xx(EEREC_D, EEREC_T);
			}
		}
	}
	else if (_Rt_ == 0)
	{
		if (EEREC_D == EEREC_S)
		{
			int t0reg = _allocTempXMMreg(XMMT_INT);
			xe_pcmpeqd_xx(t0reg, t0reg);
			xe_pxor_xx(EEREC_D, t0reg);
			_freeXMMreg(t0reg);
		}
		else
		{
			xe_pcmpeqd_xx(EEREC_D, EEREC_D);
			xe_pxor_xx(EEREC_D, EEREC_S);
		}
	}
	else
	{
		int t0reg = _allocTempXMMreg(XMMT_INT);

		if (EEREC_D == EEREC_S)
			xe_por_xx(EEREC_D, EEREC_T);
		else if (EEREC_D == EEREC_T)
			xe_por_xx(EEREC_D, EEREC_S);
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_S);
			if (EEREC_S != EEREC_T)
				xe_por_xx(EEREC_D, EEREC_T);
		}

		xe_pcmpeqd_xx(t0reg, t0reg);
		xe_pxor_xx(EEREC_D, t0reg);
		_freeXMMreg(t0reg);
	}
	_clearNeededXMMregs();
}

void recPMTHI(void)
{
	int info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_WRITEHI);
	xe_movdqa_xx(EEREC_HI, EEREC_S);
	_clearNeededXMMregs();
}

void recPMTLO(void)
{
	int info = eeRecompileCodeXMM(XMMINFO_READS | XMMINFO_WRITELO);
	xe_movdqa_xx(EEREC_LO, EEREC_S);
	_clearNeededXMMregs();
}

void recPCPYUD(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READS | ((_Rt_ == 0) ? 0 : XMMINFO_READT) | XMMINFO_WRITED);

	if (_Rt_ == 0)
	{
		if (EEREC_D == EEREC_S)
		{
			xe_punpckhqdq_xx(EEREC_D, EEREC_S);
			xe_movqzx_xx(EEREC_D, EEREC_D);
		}
		else
		{
			xe_movhlps_xx(EEREC_D, EEREC_S);
			xe_movqzx_xx(EEREC_D, EEREC_D);
		}
	}
	else
	{
		if (EEREC_D == EEREC_S)
			xe_punpckhqdq_xx(EEREC_D, EEREC_T);
		else if (EEREC_D == EEREC_T)
		{
			/* TODO */
			xe_punpckhqdq_xx(EEREC_D, EEREC_S);
			xe_pshufd_xxi(EEREC_D, EEREC_D, 0x4e);
		}
		else
		{
			if (EEREC_S == EEREC_T)
			{
				xe_pshufd_xxi(EEREC_D, EEREC_S, 0xee);
			}
			else
			{
				xe_movdqa_xx(EEREC_D, EEREC_S);
				xe_punpckhqdq_xx(EEREC_D, EEREC_T);
			}
		}
	}
	_clearNeededXMMregs();
}

void recPOR(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM((_Rs_ != 0 ? XMMINFO_READS : 0) | (_Rt_ != 0 ? XMMINFO_READT : 0) | XMMINFO_WRITED);

	if (_Rs_ == 0)
	{
		if (_Rt_ == 0)
		{
			xe_pxor_xx(EEREC_D, EEREC_D);
		}
		else
			xe_movdqa_xx(EEREC_D, EEREC_T);
	}
	else if (_Rt_ == 0)
	{
		xe_movdqa_xx(EEREC_D, EEREC_S);
	}
	else
	{
		if (EEREC_D == EEREC_S)
		{
			xe_por_xx(EEREC_D, EEREC_T);
		}
		else if (EEREC_D == EEREC_T)
		{
			xe_por_xx(EEREC_D, EEREC_S);
		}
		else
		{
			xe_movdqa_xx(EEREC_D, EEREC_T);
			if (EEREC_S != EEREC_T)
			{
				xe_por_xx(EEREC_D, EEREC_S);
			}
		}
	}
	_clearNeededXMMregs();
}

void recPCPYH(void)
{
	int info;
	if (!_Rd_)
		return;

	info = eeRecompileCodeXMM(XMMINFO_READT | XMMINFO_WRITED);
	xe_pshuflw_xxi(EEREC_D, EEREC_T, 0);
	xe_pshufhw_xxi(EEREC_D, EEREC_D, 0);
	_clearNeededXMMregs();
}

