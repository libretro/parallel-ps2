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

#include "common/CpuFeatures.h"
#include "Common.h"
#include "R5900OpcodeTables.h"
#include "x86/iR5900.h"
#include "common/emitter/c89ops.h"
/*********************************************************
* Register mult/div & Register trap logic                *
* Format:  OP rs, rt                                     *
*********************************************************/

static void recWritebackHILO(int info, int writed, int upper)
{
	/* writeback low 32 bits, sign extended to 64 bits */
	int eax_sign_extended = 0;

	/* case 1: LO is already in an XMM - use the xmm */
	/* case 2: LO is used as an XMM later in the block - use or allocate the XMM */
	/* case 3: LO is used as a GPR later in the block - use XMM if upper, otherwise use GPR, so it can be renamed */
	/* case 4: LO is already in a GPR - write to the GPR, or write to memory if upper */
	/* case 4: LO is not used - writeback to memory */

	{
		const int loused = !!(EEINST_USEDTEST(XMMGPR_LO));
		const int lousedxmm = loused && (upper || EEINST_XMMUSEDTEST(XMMGPR_LO));
		const int xmmlo = lousedxmm ? _allocGPRtoXMMreg(XMMGPR_LO, MODE_READ | MODE_WRITE) : _checkXMMreg(XMMTYPE_GPRREG, XMMGPR_LO, MODE_WRITE);
		if (xmmlo >= 0)
		{
			/* we use CDQE over MOVSX because it's shorter. */
			xe_cdqe();
			_eeInsertXMMQFromGPR(xmmlo, XE_AX, upper);
		}
		else
		{
			const int gprlo = upper ? -1 : (loused ? _allocX86reg(X86TYPE_GPR, XMMGPR_LO, MODE_WRITE) : _checkX86reg(X86TYPE_GPR, XMMGPR_LO, MODE_WRITE));
			if (gprlo >= 0)
			{
				xe_movsxd_rr(gprlo, XE_AX);
			}
			else
			{
				xe_cdqe();
				eax_sign_extended = 1;
				xe_mov64_mr(&cpuRegs.LO.UD[upper], XE_AX);
			}
		}
	}
	{
		const int hiused = !!(EEINST_USEDTEST(XMMGPR_HI));
		const int hiusedxmm = hiused && (upper || EEINST_XMMUSEDTEST(XMMGPR_HI));
		const int xmmhi = hiusedxmm ? _allocGPRtoXMMreg(XMMGPR_HI, MODE_READ | MODE_WRITE) : _checkXMMreg(XMMTYPE_GPRREG, XMMGPR_HI, MODE_WRITE);
		if (xmmhi >= 0)
		{
			xe_movsxd_rr(XE_DX, XE_DX);
			_eeInsertXMMQFromGPR(xmmhi, XE_DX, upper);
		}
		else
		{
			const int gprhi = upper ? -1 : (hiused ? _allocX86reg(X86TYPE_GPR, XMMGPR_HI, MODE_WRITE) : _checkX86reg(X86TYPE_GPR, XMMGPR_HI, MODE_WRITE));
			if (gprhi >= 0)
			{
				xe_movsxd_rr(gprhi, XE_DX);
			}
			else
			{
				xe_movsxd_rr(XE_DX, XE_DX);
				xe_mov64_mr(&cpuRegs.HI.UD[upper], XE_DX);
			}
		}
	}

	/* writeback lo to Rd if present */
	if (writed && _Rd_)
	{
		/* TODO: This can be made optimal by keeping it in an xmm. */
		/* But currently the templates aren't hooked up for that - we'd need a "allow xmm" flag. */
		if (info & PROCESS_EE_D)
		{
			if (eax_sign_extended)
				xe_mov64_rr(EEREC_D, XE_AX);
			else
				xe_movsxd_rr(EEREC_D, XE_AX);
		}
		else
		{
			if (!eax_sign_extended)
				xe_cdqe();
			xe_mov64_mr(&cpuRegs.GPR.r[_Rd_].UD[0], XE_AX);
		}
	}
}

static void recWritebackConstHILO(u64 res, int writed, int upper)
{
	/* It's not often that MULT/DIV are entirely constant. So while the MOV64s here are not optimal */
	/* by any means, it's not something that's going to be hit often enough to worry about a cache. */
	/* Except for apparently when it's getting set to all-zeros, but that'll be fine with immediates. */
	const s64 loval = (s64)((s32)((u32)(res)));
	const s64 hival = (s64)((s32)((u32)(res >> 32)));

	{
		const int lolive = !!(EEINST_USEDTEST(XMMGPR_LO));
		const int lolivexmm = lolive && (upper || EEINST_XMMUSEDTEST(XMMGPR_LO));
		const int xmmlo = lolivexmm ? _allocGPRtoXMMreg(XMMGPR_LO, MODE_READ | MODE_WRITE) : _checkXMMreg(XMMTYPE_GPRREG, XMMGPR_LO, MODE_WRITE);
		if (xmmlo >= 0)
		{
			xe_mov64_ri(XE_AX, loval);
			_eeInsertXMMQFromGPR(xmmlo, XE_AX, upper);
		}
		else
		{
			const int gprlo = upper ? -1 : (lolive ? _allocX86reg(X86TYPE_GPR, XMMGPR_LO, MODE_WRITE) : _checkX86reg(X86TYPE_GPR, XMMGPR_LO, MODE_WRITE));
			if (gprlo >= 0)
				xe_imm64op_mov_rr(gprlo, XE_AX, loval);
			else
				xe_mov64_mi(&cpuRegs.LO.UD[upper], XE_AX, loval);
		}
	}

	{
		const int hilive = !!(EEINST_USEDTEST(XMMGPR_HI));
		const int hilivexmm = hilive && (upper || EEINST_XMMUSEDTEST(XMMGPR_HI));
		const int xmmhi = hilivexmm ? _allocGPRtoXMMreg(XMMGPR_HI, MODE_READ | MODE_WRITE) : _checkXMMreg(XMMTYPE_GPRREG, XMMGPR_HI, MODE_WRITE);
		if (xmmhi >= 0)
		{
			xe_mov64_ri(XE_AX, hival);
			_eeInsertXMMQFromGPR(xmmhi, XE_AX, upper);
		}
		else
		{
			const int gprhi = upper ? -1 : (hilive ? _allocX86reg(X86TYPE_GPR, XMMGPR_HI, MODE_WRITE) : _checkX86reg(X86TYPE_GPR, XMMGPR_HI, MODE_WRITE));
			if (gprhi >= 0)
				xe_imm64op_mov_rr(gprhi, XE_AX, hival);
			else
				xe_mov64_mi(&cpuRegs.HI.UD[upper], XE_AX, hival);
		}
	}

	/* writeback lo to Rd if present */
	if (writed && _Rd_)
	{
		int regd;
		_eeOnWriteReg(_Rd_, 0);

		regd = _checkX86reg(X86TYPE_GPR, _Rd_, MODE_WRITE);
		if (regd >= 0)
			xe_imm64op_mov_rr(regd, XE_AX, loval);
		else
			xe_mov64_mi(&cpuRegs.GPR.r[_Rd_].UD[0], XE_AX, loval);
	}
}

/* // MULT */
static void recMULT_const(void)
{
	s64 res = (s64)g_cpuConstRegs[_Rs_].SL[0] * (s64)g_cpuConstRegs[_Rt_].SL[0];

	recWritebackConstHILO(res, 1, 0);
}

/* EDX:EAX = rs * rt, operands from their registers, immediates or memory. */
static void recMULTemit(int info, int sign, int process)
{
	/* TODO(Stenzek): Use MULX where available. */
	if (process & PROCESS_CONSTS)
	{
		xe_mov32_ri(XE_AX, g_cpuConstRegs[_Rs_].UL[0]);
		if (info & PROCESS_EE_T)
			if (sign) xe_imul32_r(EEREC_T); else xe_mul32_r(EEREC_T);
		else
			if (sign) xe_imul32_m(&cpuRegs.GPR.r[_Rt_].UL[0]); else xe_mul32_m(&cpuRegs.GPR.r[_Rt_].UL[0]);
	}
	else if (process & PROCESS_CONSTT)
	{
		xe_mov32_ri(XE_AX, g_cpuConstRegs[_Rt_].UL[0]);
		if (info & PROCESS_EE_S)
			if (sign) xe_imul32_r(EEREC_S); else xe_mul32_r(EEREC_S);
		else
			if (sign) xe_imul32_m(&cpuRegs.GPR.r[_Rs_].UL[0]); else xe_mul32_m(&cpuRegs.GPR.r[_Rs_].UL[0]);
	}
	else
	{
		/* S is more likely to be in a register than T (so put T in eax). */
		if (info & PROCESS_EE_T)
			xe_mov32_rr(XE_AX, EEREC_T);
		else
			xe_mov32_rm(XE_AX, &cpuRegs.GPR.r[_Rt_].UL[0]);

		if (info & PROCESS_EE_S)
			if (sign) xe_imul32_r(EEREC_S); else xe_mul32_r(EEREC_S);
		else
			if (sign) xe_imul32_m(&cpuRegs.GPR.r[_Rs_].UL[0]); else xe_mul32_m(&cpuRegs.GPR.r[_Rs_].UL[0]);
	}
}

static void recMULTsuper(int info, int sign, int upper, int process)
{
	recMULTemit(info, sign, process);
	recWritebackHILO(info, 1, upper);
}

static void recMULT_(int info)
{
	recMULTsuper(info, 1, 0, 0);
}

static void recMULT_consts(int info)
{
	recMULTsuper(info, 1, 0, PROCESS_CONSTS);
}

static void recMULT_constt(int info)
{
	recMULTsuper(info, 1, 0, PROCESS_CONSTT);
}

/* lo/hi allocation are taken care of in recWritebackHILO(). */
EERECOMPILE_CODERC0(MULT, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));

/* // MULTU */
static void recMULTU_const(void)
{
	const u64 res = (u64)g_cpuConstRegs[_Rs_].UL[0] * (u64)g_cpuConstRegs[_Rt_].UL[0];

	recWritebackConstHILO(res, 1, 0);
}

static void recMULTU_(int info)
{
	recMULTsuper(info, 0, 0, 0);
}

static void recMULTU_consts(int info)
{
	recMULTsuper(info, 0, 0, PROCESS_CONSTS);
}

static void recMULTU_constt(int info)
{
	recMULTsuper(info, 0, 0, PROCESS_CONSTT);
}

/* don't specify XMMINFO_WRITELO or XMMINFO_WRITEHI, that is taken care of */
EERECOMPILE_CODERC0(MULTU, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));

static void recMULT1_const(void)
{
	s64 res = (s64)g_cpuConstRegs[_Rs_].SL[0] * (s64)g_cpuConstRegs[_Rt_].SL[0];

	recWritebackConstHILO((u64)res, 1, 1);
}

static void recMULT1_(int info)
{
	recMULTsuper(info, 1, 1, 0);
}

static void recMULT1_consts(int info)
{
	recMULTsuper(info, 1, 1, PROCESS_CONSTS);
}

static void recMULT1_constt(int info)
{
	recMULTsuper(info, 1, 1, PROCESS_CONSTT);
}

EERECOMPILE_CODERC0(MULT1, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));

static void recMULTU1_const(void)
{
	u64 res = (u64)g_cpuConstRegs[_Rs_].UL[0] * (u64)g_cpuConstRegs[_Rt_].UL[0];

	recWritebackConstHILO(res, 1, 1);
}

static void recMULTU1_(int info)
{
	recMULTsuper(info, 0, 1, 0);
}

static void recMULTU1_consts(int info)
{
	recMULTsuper(info, 0, 1, PROCESS_CONSTS);
}

static void recMULTU1_constt(int info)
{
	recMULTsuper(info, 0, 1, PROCESS_CONSTT);
}

EERECOMPILE_CODERC0(MULTU1, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));

/* // DIV */

static void recDIVconst(int upper)
{
	s32 quot, rem = 0;
	if (g_cpuConstRegs[_Rs_].UL[0] == 0x80000000 && g_cpuConstRegs[_Rt_].SL[0] == -1)
		quot = (s32)0x80000000;
	else if (g_cpuConstRegs[_Rt_].SL[0] != 0)
	{
		quot = g_cpuConstRegs[_Rs_].SL[0] / g_cpuConstRegs[_Rt_].SL[0];
		rem  = g_cpuConstRegs[_Rs_].SL[0] % g_cpuConstRegs[_Rt_].SL[0];
	}
	else
	{
		quot = (g_cpuConstRegs[_Rs_].SL[0] < 0) ? 1 : -1;
		rem  = g_cpuConstRegs[_Rs_].SL[0];
	}
	/* Widen through u32: a negative quot sign-extends over rem (#15252). */
	recWritebackConstHILO((u64)(u32)quot | ((u64)(u32)rem << 32), 0, upper);
}

static void recDIV_const(void)
{
	recDIVconst(0);
}

static void recDIVsuper(int info, int sign, int upper, int process)
{
	const int divisor = (info & PROCESS_EE_T) ? EEREC_T : XE_CX;
	u8* end1;
	uint8_t* cont3;
	uint8_t* end2;
	if (!(info & PROCESS_EE_T))
	{
		if (process & PROCESS_CONSTT)
			xe_mov32_ri(divisor, g_cpuConstRegs[_Rt_].UL[0]);
		else
			xe_mov32_rm(divisor, &cpuRegs.GPR.r[_Rt_].UL[0]);
	}

	if (process & PROCESS_CONSTS)
		xe_mov32_ri(XE_AX, g_cpuConstRegs[_Rs_].UL[0]);
	else
		_eeMoveGPRtoR64(XE_AX, _Rs_, 1);

	if (sign) /* test for overflow (x86 will just throw an exception) */
	{
		uint8_t* cont1;
		uint8_t* cont2;
		xe_cmp32_ri(XE_AX, 0x80000000);
		 xe_fwd_jcc8(Jcc_NotEqual, cont1);
		xe_cmp32_ri(divisor, 0xffffffff);
		 xe_fwd_jcc8(Jcc_NotEqual, cont2);
		/* overflow case: */
		xe_xor32_rr(XE_DX, XE_DX); /* EAX remains 0x80000000 */
		xe_fwd_jcc8(Jcc_Unconditional, end1);

		xe_fwd_set8(cont1);
		xe_fwd_set8(cont2);
	}

	xe_cmp32_ri(divisor, 0);
	 xe_fwd_jcc8(Jcc_NotEqual, cont3);
	/* divide by zero */
	xe_mov32_rr(XE_DX, XE_AX);
	if (sign) /* set EAX to (EAX < 0)?1:-1 */
	{
		xe_sar32_ri(XE_AX, 31); /* (EAX < 0)?-1:0 */
		xe_shl32_ri(XE_AX, 1); /* (EAX < 0)?-2:0 */
		xe_not32_r(XE_AX); /* (EAX < 0)?1:-1 */
	}
	else
		xe_mov32_ri(XE_AX, 0xffffffff);
	 xe_fwd_jcc8(Jcc_Unconditional, end2);

	xe_fwd_set8(cont3);
	if (sign)
	{
		xe_cdq();
		xe_idiv32_r(divisor);
	}
	else
	{
		xe_xor32_rr(XE_DX, XE_DX);
		xe_div32_r(divisor);
	}

	if (sign)
		xe_fwd_set8(end1);
	xe_fwd_set8(end2);

	/* need to execute regardless of bad divide */
	recWritebackHILO(info, 0, upper);
}

static void recDIV_(int info)
{
	recDIVsuper(info, 1, 0, 0);
}

static void recDIV_consts(int info)
{
	recDIVsuper(info, 1, 0, PROCESS_CONSTS);
}

static void recDIV_constt(int info)
{
	recDIVsuper(info, 1, 0, PROCESS_CONSTT);
}

/* We handle S reading in the routine itself, since it needs to go into eax. */
EERECOMPILE_CODERC0(DIV, /*XMMINFO_READS |*/ XMMINFO_READT);

/* // DIVU */
static void recDIVUconst(int upper)
{
	u32 quot, rem;
	if (g_cpuConstRegs[_Rt_].UL[0] != 0)
	{
		quot = g_cpuConstRegs[_Rs_].UL[0] / g_cpuConstRegs[_Rt_].UL[0];
		rem = g_cpuConstRegs[_Rs_].UL[0] % g_cpuConstRegs[_Rt_].UL[0];
	}
	else
	{
		quot = 0xffffffff;
		rem = g_cpuConstRegs[_Rs_].UL[0];
	}

	recWritebackConstHILO((u64)quot | ((u64)rem << 32), 0, upper);
}

static void recDIVU_const(void)
{
	recDIVUconst(0);
}

static void recDIVU_(int info)
{
	recDIVsuper(info, 0, 0, 0);
}

static void recDIVU_consts(int info)
{
	recDIVsuper(info, 0, 0, PROCESS_CONSTS);
}

static void recDIVU_constt(int info)
{
	recDIVsuper(info, 0, 0, PROCESS_CONSTT);
}

EERECOMPILE_CODERC0(DIVU, /*XMMINFO_READS |*/ XMMINFO_READT);

static void recDIV1_const(void)
{
	recDIVconst(1);
}

static void recDIV1_(int info)
{
	recDIVsuper(info, 1, 1, 0);
}

static void recDIV1_consts(int info)
{
	recDIVsuper(info, 1, 1, PROCESS_CONSTS);
}

static void recDIV1_constt(int info)
{
	recDIVsuper(info, 1, 1, PROCESS_CONSTT);
}

EERECOMPILE_CODERC0(DIV1, /*XMMINFO_READS |*/ XMMINFO_READT);

static void recDIVU1_const(void)
{
	recDIVUconst(1);
}

static void recDIVU1_(int info)
{
	recDIVsuper(info, 0, 1, 0);
}

static void recDIVU1_consts(int info)
{
	recDIVsuper(info, 0, 1, PROCESS_CONSTS);
}

static void recDIVU1_constt(int info)
{
	recDIVsuper(info, 0, 1, PROCESS_CONSTT);
}

EERECOMPILE_CODERC0(DIVU1, /*XMMINFO_READS |*/ XMMINFO_READT);

/* // MADD */

/* EDX:EAX += HI:LO of one pipeline, read where the allocator holds it.
 * An x86 register only ever caches pipeline 0. ECX is scratch, and
 * neither MOVD nor PEXTRD touches the carry between the ADD and ADC. */
static void recMADDaccumulate(int upper)
{
	const int xlo = upper ? -1 : _checkX86reg(X86TYPE_GPR, XMMGPR_LO, MODE_READ);
	const int xhi = upper ? -1 : _checkX86reg(X86TYPE_GPR, XMMGPR_HI, MODE_READ);
	const int mlo = (xlo < 0) ? _checkXMMreg(XMMTYPE_GPRREG, XMMGPR_LO, MODE_READ) : -1;
	const int mhi = (xhi < 0) ? _checkXMMreg(XMMTYPE_GPRREG, XMMGPR_HI, MODE_READ) : -1;
	/* SSE2 has no pextrd: pipeline 1's word comes out through a temp, */
	/* allocated here so nothing is spilled between the ADD and the ADC. */
	const int t0reg = (upper && !CPU_HAS_SSE41 && (mlo >= 0 || mhi >= 0)) ? _allocTempXMMreg(XMMT_INT) : -1;

	if (xlo >= 0)
		xe_add32_rr(XE_AX, xlo);
	else if (mlo >= 0)
	{
		if (t0reg >= 0)
		{
			xe_pshufd_xxi(t0reg, mlo, 0x02);
			xe_movd_rx(XE_CX, t0reg);
		}
		else if (upper)
			xe_pextrd_rxi(XE_CX, mlo, 2);
		else
			xe_movd_rx(XE_CX, mlo);
		xe_add32_rr(XE_AX, XE_CX);
	}
	else
		xe_add32_rm(XE_AX, &cpuRegs.LO.UL[upper * 2]);

	if (xhi >= 0)
		xe_adc32_rr(XE_DX, xhi);
	else if (mhi >= 0)
	{
		if (t0reg >= 0)
		{
			xe_pshufd_xxi(t0reg, mhi, 0x02);
			xe_movd_rx(XE_CX, t0reg);
		}
		else if (upper)
			xe_pextrd_rxi(XE_CX, mhi, 2);
		else
			xe_movd_rx(XE_CX, mhi);
		xe_adc32_rr(XE_DX, XE_CX);
	}
	else
		xe_adc32_rm(XE_DX, &cpuRegs.HI.UL[upper * 2]);

	if (t0reg >= 0)
		_freeXMMreg(t0reg);
}

/* Both operands constant. Rd is not: it takes LO, which is not known. */
static void recMADDconst(int sign, int upper)
{
	const u64 res = sign
		? (u64)((s64)g_cpuConstRegs[_Rs_].SL[0] * (s64)g_cpuConstRegs[_Rt_].SL[0])
		: (u64)g_cpuConstRegs[_Rs_].UL[0] * (u64)g_cpuConstRegs[_Rt_].UL[0];

	if (_Rd_)
		GPR_DEL_CONST(_Rd_);
	xe_mov32_ri(XE_AX, (u32)res);
	xe_mov32_ri(XE_DX, (u32)(res >> 32));
	recMADDaccumulate(upper);
	recWritebackHILO(0, 1, upper);
}

static void recMADDsuper(int info, int sign, int upper, int process)
{
	recMULTemit(info, sign, process);
	recMADDaccumulate(upper);
	recWritebackHILO(info, 1, upper);
}

static void recMADD_const(void) { recMADDconst(1, 0); }
static void recMADD_(int info) { recMADDsuper(info, 1, 0, 0); }
static void recMADD_consts(int info) { recMADDsuper(info, 1, 0, PROCESS_CONSTS); }
static void recMADD_constt(int info) { recMADDsuper(info, 1, 0, PROCESS_CONSTT); }
EERECOMPILE_CODERC0(MADD, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));

static void recMADDU_const(void) { recMADDconst(0, 0); }
static void recMADDU_(int info) { recMADDsuper(info, 0, 0, 0); }
static void recMADDU_consts(int info) { recMADDsuper(info, 0, 0, PROCESS_CONSTS); }
static void recMADDU_constt(int info) { recMADDsuper(info, 0, 0, PROCESS_CONSTT); }
EERECOMPILE_CODERC0(MADDU, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));

static void recMADD1_const(void) { recMADDconst(1, 1); }
static void recMADD1_(int info) { recMADDsuper(info, 1, 1, 0); }
static void recMADD1_consts(int info) { recMADDsuper(info, 1, 1, PROCESS_CONSTS); }
static void recMADD1_constt(int info) { recMADDsuper(info, 1, 1, PROCESS_CONSTT); }
EERECOMPILE_CODERC0(MADD1, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));

static void recMADDU1_const(void) { recMADDconst(0, 1); }
static void recMADDU1_(int info) { recMADDsuper(info, 0, 1, 0); }
static void recMADDU1_consts(int info) { recMADDsuper(info, 0, 1, PROCESS_CONSTS); }
static void recMADDU1_constt(int info) { recMADDsuper(info, 0, 1, PROCESS_CONSTT); }
EERECOMPILE_CODERC0(MADDU1, XMMINFO_READS | XMMINFO_READT | (_Rd_ ? XMMINFO_WRITED : 0));
