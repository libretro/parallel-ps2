/* SPDX-FileCopyrightText: 2026 isztld <https://isztld.com/>
 * SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
 * SPDX-License-Identifier: GPL-3.0+ */

#pragma once

/* ARM64 microVU — Upper (FMAC float-vector) opcode handlers (Phase 7, task 7.5a).
 *
 * AArch64 port of pcsx2/x86/microVU_Upper.inl. The Upper pipe is the VU's float
 * vector ALU: ADD/SUB/MUL/MADD/MSUB + ACC variants, MAX/MINI, FTOI/ITOF, ABS,
 * OPMULA/OPMSUB, CLIP, NOP. The arithmetic primitives live in aVU_Misc.inl
 * (SSE_*); this file wires them to the VU register model + the Status/Mac/Clip
 * flag pipeline (mVUupdateFlags) and the per-op operand/dest setup.
 *
 * Key x86->NEON translations:
 * * xMOVMSKPS(gpr, xmm)        -> mVUmovemask (sign-bit gather via Sshr+And+Addv)
 * * xPSHUF.D(d, s, imm)        -> mVUshufflePS (lane permute)
 * * xCMPEQ.PS(z, r)  (z==0)    -> Fcmeq(r, #0.0)
 * * xPCMP.GTD / .EQD           -> Cmgt / Cmeq (signed int compare)
 * * xPANDN(d, s)               -> Bic(d, s, d)   (d = s & ~d)
 * * xPBLEND.W(d, s, 0x55)      -> Bit(d, s, lowHalfMask)
 * * xCVTTPS2DQ                 -> Fcvtzs (NEON saturates pos-overflow to
 * 0x7fffffff natively, so the x86 sign-fixup
 * PCMPGTD/PXOR dance is unnecessary)
 * * xCVTDQ2PS                  -> Scvtf */

/* ------------------------------------------------------------------
 * mVUupdateFlags() - Updates status/mac flags
 * ------------------------------------------------------------------ */

#define AND_XYZW ((_XYZW_SS && modXYZW) ? (1) : (mFLAG.doFlag ? (_X_Y_Z_W) : (flipMask[_X_Y_Z_W])))
#define ADD_XYZW ((_XYZW_SS && modXYZW) ? (VU_FX ? 3 : (VU_FY ? 2 : (VU_FZ ? 1 : 0))) : 0)
#define SHIFT_XYZW(gprReg) \
	do { \
		if (_XYZW_SS && modXYZW && !VU_FW) \
		{ \
			a64_lsl_imm(armAsm, a64_asw(gprReg), a64_asw(gprReg), ADD_XYZW); \
		} \
	} while (0)

PCSX2_ALIGN(16) static const u32 mVU_sse4_compvals[2][4] = {
	{0x7f7fffff, 0x7f7fffff, 0x7f7fffff, 0x7f7fffff}, /* 1111 */
	{0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff}, /* 1111 */
};

/* {1,2,4,8} lane weights — used to gather per-lane sign bits into a 4-bit mask. */
PCSX2_ALIGN(16) static const u32 mVUmovemaskBit[4] = {1, 2, 4, 8};

/* dst.W = 4-bit sign mask of the four float lanes of src (x86: MOVMSKPS).
 * bit i = sign of lane i (lane0 = X = bit0). Clobbers RQSCRATCH/RQSCRATCH2. */
static void mVUmovemask(a64r dst, a64r src)
{
	a64_sshr(armAsm, a64_as(RQSCRATCH, A64K_4S), a64_as(src, A64K_4S), 31); /* lane -> 0xFFFFFFFF if sign set, else 0 */
	a64_ldr(armAsm, a64_as(RQSCRATCH2, A64K_Q), armAbsMemOperand(RSCRATCHADDR, mVUmovemaskBit, 16));
	a64_and(armAsm, a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH2, A64K_16B));
	a64_addv(armAsm, a64_as(RQSCRATCH, A64K_S), a64_as(RQSCRATCH, A64K_4S));
	a64_fmov(armAsm, a64_asw(dst), a64_as(RQSCRATCH, A64K_S));
}

/* Note: If modXYZW is true, then it adjusts XYZW for Single Scalar operations */
static void mVUupdateFlags(mV, a64r reg, a64r regT1in, a64r regT2in, bool modXYZW)
{
	a64r regT1;
	a64r regT2;
	const a64r mReg = gprT1;
	const a64r sReg = getFlagReg(sFLAG.write);
	bool regT1b = !A64_ISREG(regT1in), regT2b = false;
	static const u16 flipMask[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

	if (!sFLAG.doFlag && !mFLAG.doFlag)
		return;

	regT1 = regT1b ? mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true) : regT1in;

	regT2 = reg;
	if ((mFLAG.doFlag && !(_XYZW_SS && modXYZW)))
	{
		regT2 = regT2in;
		if (!A64_ISREG(regT2))
		{
			regT2 = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
			regT2b = true;
		}
		mVUshufflePS(regT2, reg, 0x1B); /* Flip wzyx to xyzw */
	}
	else
		regT2 = reg;

	if (sFLAG.doFlag)
	{
		mVUallocSFLAGa(sReg, sFLAG.lastWrite); /* Get Prev Status Flag */
		if (sFLAG.doNonSticky)
			a64_and_imm(armAsm, sReg, sReg, 0xfffc00ff); /* Clear O,U,S,Z flags */
	}

	/* -------------------------Check for Signed flags------------------------------ */

	mVUmovemask(mReg, regT2); /* Move the Sign Bits of the t2reg */
	a64_eor(armAsm, a64_as(regT1, A64K_16B), a64_as(regT1, A64K_16B), a64_as(regT1, A64K_16B)); /* Clear regT1 */
	a64_fcmeq_zero(armAsm, a64_as(regT1, A64K_4S), a64_as(regT2, A64K_4S)); /* Set all F's if each vector is zero */
	mVUmovemask(gprT2, regT1); /* Used for Zero Flag Calculation */

	a64_and_imm(armAsm, mReg, mReg, AND_XYZW); /* Grab "Is Signed" bits from the previous calculation */
	a64_lsl_imm(armAsm, mReg, mReg, 4);

	/* -------------------------Check for Zero flags------------------------------ */

	a64_and_imm(armAsm, gprT2, gprT2, AND_XYZW); /* Grab "Is Zero" bits from the previous calculation */
	a64_orr(armAsm, mReg, mReg, gprT2);

	/* -------------------------Overflow Flags-----------------------------------
	 * We can't really do this because of the limited range of host floats and the value MIGHT
	 * genuinely be FLT_MAX, so this remains a gamefix (Superman Returns) until soft-float. */
	/* Class-gated as on x86 (see microVU_Upper.inl): the FLT_MAX
	 * result signature is a near-exact overflow proxy for multiply
	 * family finals and wrong by construction for adds, where
	 * FLT_MAX passes through absorbing additions legitimately.
	 * Measured on the per-op differential rig against the ps2float
	 * oracle; numbers in the x86 commit. */
	/* Mirrors the x86 promotion: overflow detection unconditional,
	 * mul-family scoped. arm64 carries the threshold detector only;
	 * the exact pattern/event machinery under the accuracy options
	 * is x86-only for now (arm64 accuracy-parity ledger). */
	if ((sFLAG.doFlag || (mVU->index && mFLAG.doFlag)) && mVU->ovfDetectOK)
	{
		a64_label oJMP = A64_LABEL_INIT;
		/* Calculate overflow */
		if (mVU->ovfUseEventMask)
		{
			/* Accurate add/sub: the exact stage's saturation event,
			 * with the fused blends' lanes ORed in (x86 likewise), in
			 * the result's lane order: reorder it as regT2 was. */
			extern u32 s_vuAddSubOvfEvent[4];
			mvuLdrQ(mVU, regT1, &s_vuAddSubOvfEvent[0]);
			if (A64_CODE(regT2) != A64_CODE(reg))
				mVUshufflePS(regT1, regT1, 0x1B);
		}
		else if (mVU->ovfUseMulEvent)
		{
			/* the exact multiply's own overflow lanes (x86 likewise) */
			extern u32 s_vuMulOvfEvent[4];
			mvuLdrQ(mVU, regT1, &s_vuMulOvfEvent[0]);
			if (A64_CODE(regT2) != A64_CODE(reg))
				mVUshufflePS(regT1, regT1, 0x1B);
		}
		else
		{
		mvuLdrQ(mVU, RQSCRATCH, &mVU_sse4_compvals[1][0]);
		a64_and(armAsm, a64_as(regT1, A64K_16B), a64_as(regT2, A64K_16B), a64_as(RQSCRATCH, A64K_16B)); /* Remove sign flags (we don't care) */
		if (CHECK_VU_ACC_ADDSUB || CHECK_VU_EXACTMUL)
			/* Exact composites: FLT_MAX is a real value, and overflow
			 * is exactly the all-ones exponent-255 pattern (x86). */
			a64_cmeq(armAsm, a64_as(regT1, A64K_4S), a64_as(regT1, A64K_4S), a64_as(RQSCRATCH, A64K_4S));
		else
		{
			mvuLdrQ(mVU, RQSCRATCH, &mVU_sse4_compvals[0][0]);
			a64_fcmge(armAsm, a64_as(regT1, A64K_4S), a64_as(regT1, A64K_4S), a64_as(RQSCRATCH, A64K_4S)); /* Compare if T1 >= FLT_MAX */
		}
		}
		mVUmovemask(gprT2, regT1); /* Grab sign bits for equal results */
		a64_and_imm(armAsm, gprT2, gprT2, AND_XYZW); /* Grab "Is FLT_MAX" bits from the previous calculation */
		a64_cbz(armAsm, gprT2, &oJMP);

		if (sFLAG.doFlag)
			a64_orr_imm(armAsm, sReg, sReg, 0x820000);
		if (mFLAG.doFlag)
		{
			a64_lsl_imm(armAsm, gprT2, gprT2, 12); /* Add the results to the MAC Flag */
			a64_orr(armAsm, mReg, mReg, gprT2);
		}

		a64_bind(armAsm, &oJMP);
	}

	/* -------------------------Write back flags------------------------------ */
	if (mFLAG.doFlag)
	{
		SHIFT_XYZW(mReg); /* If it was Single Scalar, move the flags in to the correct position */
		mVUallocMFLAGb(mVU, mReg, mFLAG.write); /* Set Mac Flag */
	}
	if (sFLAG.doFlag)
	{
		a64_and_imm(armAsm, mReg, mReg, 0xFF); /* Ignore overflow bits, they're handled separately */
		a64_orr(armAsm, sReg, sReg, mReg);
		if (sFLAG.doNonSticky)
		{
			a64_lsl_imm(armAsm, mReg, mReg, 8);
			a64_orr(armAsm, sReg, sReg, mReg);
		}
	}
	if (regT1b)
		mVUra_clearNeeded(mVU->regAlloc, regT1);
	if (regT2b)
		mVUra_clearNeeded(mVU->regAlloc, regT2);
}

/* ------------------------------------------------------------------
 * Helper Macros and Functions
 * ------------------------------------------------------------------ */

static void (*const SSE_PS[])(mV, a64r, a64r, a64r, a64r) = {
	SSE_ADDPS, /* 0 */
	SSE_SUBPS, /* 1 */
	SSE_MULPS, /* 2 */
	SSE_MAXPS, /* 3 */
	SSE_MINPS, /* 4 */
	SSE_ADD2PS /* 5 */
};

static void (*const SSE_SS[])(mV, a64r, a64r, a64r, a64r) = {
	SSE_ADDSS, /* 0 */
	SSE_SUBSS, /* 1 */
	SSE_MULSS, /* 2 */
	SSE_MAXSS, /* 3 */
	SSE_MINSS, /* 4 */
	SSE_ADD2SS /* 5 */
};

enum clampModes
{
	cFt = 0x01, /* Clamp Ft / I-reg / Q-reg */
	cFs = 0x02, /* Clamp Fs */
	cACC = 0x04, /* Clamp ACC */
};

/* Prints Opcode to MicroProgram Logs */
static void mVU_printOP(microVU* mVU, int opCase, microOpcode opEnum, bool isACC)
{

	opCase1 { if (isACC) {  } else {  }  }
	opCase2 { if (isACC) {  } else {  }  }
	opCase3 { if (isACC) {  } else {  }   }
	opCase4 { if (isACC) {  } else {  }   }
}

/* Sets Up Pass1 Info for Normal, BC, I, and Q Cases */
static void setupPass1(microVU* mVU, int opCase, bool isACC, bool noFlagUpdate)
{
	opCase1 { mVUanalyzeFMAC1(mVU, ((isACC) ? 0 : _Fd_), _Fs_, _Ft_); }
	opCase2 { mVUanalyzeFMAC3(mVU, ((isACC) ? 0 : _Fd_), _Fs_, _Ft_); }
	opCase3 { mVUanalyzeFMAC1(mVU, ((isACC) ? 0 : _Fd_), _Fs_, 0); }
	opCase4 { mVUanalyzeFMAC1(mVU, ((isACC) ? 0 : _Fd_), _Fs_, 0); }

	if (noFlagUpdate) /* Max/Min Ops */
		sFLAG.doFlag = false;
}

/* Safer to force 0 as the result for X minus X than to do actual subtraction */
static bool doSafeSub(microVU* mVU, int opCase, int opType, bool isACC)
{
	opCase1
	{
		if ((opType == 1) && (_Ft_ == _Fs_) && (opCase == 1)) /* Don't do this with BC's! */
		{
			const a64r Fs = mVUra_allocReg(mVU->regAlloc, -1, isACC ? 32 : _Fd_, _X_Y_Z_W, true);
			mVU->ovfDetectOK = false; /* zero overflows nothing; the gate is per op */
			mVU->ovfUseEventMask = false;
			mVU->ovfUseMulEvent = false;
			a64_eor(armAsm, a64_as(Fs, A64K_16B), a64_as(Fs, A64K_16B), a64_as(Fs, A64K_16B)); /* Set to Positive 0 */
			mVUupdateFlags(mVU, Fs, xEmptyReg, xEmptyReg, true);
			mVUra_clearNeeded(mVU->regAlloc, Fs);
			return true;
		}
	}
	return false;
}

/* Sets Up Ft Reg for Normal, BC, I, and Q Cases
 * bcLane: out-param for the lane-indexed FMUL broadcast fold (yaps2 06d4ff00d4,
 * idea from ARMSX2's tryEmitFmulLaneBroadcast — Tyler Bochard, GPLv3). -1 = Ft is
 * a materialized full-width operand (the normal path). 0..3 = Ft is the RAW source
 * VF register (read-only allocator mapping, broadcast NOT materialized) and the
 * caller's multiply step must fold the lane select into a by-element FMUL on that
 * lane. Only set when canLaneFold (the sole Ft consumer is the multiply step) and no
 * Ft clamp will be emitted. */
static void setupFtReg(microVU* mVU, a64r* Ft, a64r* tempFt, int opCase, int clampType, int* bcLane, bool canLaneFold)
{
	(*bcLane) = -1;
	opCase1
	{
		/* Based on mVUclamp2 -> mVUclamp1 below. */
		const bool willClamp = (clampE || ((clampType & cFt) && !clampE && (CHECK_VU_OVERFLOW(mVU->index) || CHECK_VU_SIGN_OVERFLOW(mVU->index))));

		if (_XYZW_SS2)      { (*Ft) = mVUra_allocReg(mVU->regAlloc, _Ft_, 0, _X_Y_Z_W, true); (*tempFt) = (*Ft); }
		else if (willClamp) { (*Ft) = mVUra_allocReg(mVU->regAlloc, _Ft_, 0, 0xf, true);      (*tempFt) = (*Ft); }
		else                { (*Ft) = mVUra_allocReg(mVU->regAlloc, _Ft_, -1, 0, true);              (*tempFt) = xEmptyReg;  }
	}
	opCase2
	{
		/* Lane-indexed FMUL fold: when the only consumer is the multiply step and no
		 * Ft clamp will be emitted, skip materializing the broadcast (allocReg + Dup)
		 * and let the consumer emit Fmul Vd.4S, Vn.4S, Vm.S[_bc_] — bit-identical per
		 * lane. willClamp mirrors opCase1: under !willClamp neither the body's
		 * clampType&cFt mVUclamp2 nor SSE_MULPS's clampE-gated mVUclamp3/4 emit, so
		 * bypassing SSE_MULPS loses no clamps and the raw guest reg is never clamped
		 * in place. x86 SSE cannot express this fold. */
		const bool willClamp = (clampE || ((clampType & cFt) && !clampE && (CHECK_VU_OVERFLOW(mVU->index) || CHECK_VU_SIGN_OVERFLOW(mVU->index))));
		/* The raw Fmul bypasses the exact multiplier entirely, so the
		 * fold must not fire when the exact model is on - found in the
		 * vf0 parity port: with the option enabled, every folded
		 * broadcast multiply was a plain host multiply. */
		if (canLaneFold && !willClamp && !_XYZW_SS && !CHECK_VU_EXACTMUL)
		{
			(*Ft)     = mVUra_allocReg(mVU->regAlloc, _Ft_, -1, 0, true); /* read-only mapping, held until the consumer's Fmul */
			(*tempFt) = xEmptyReg;
			(*bcLane) = _bc_;
			return;
		}
		(*tempFt) = mVUra_allocReg(mVU->regAlloc, _Ft_, -1, 0, true);
		(*Ft)     = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
		mVUunpack_xyzw((*Ft), (*tempFt), _bc_);
		mVUra_clearNeeded(mVU->regAlloc, (*tempFt));
		(*tempFt) = (*Ft);
	}
	opCase3
	{
		(*Ft) = mVUra_allocReg(mVU->regAlloc, 33, 0, _X_Y_Z_W, true);
		(*tempFt) = (*Ft);
	}
	opCase4
	{
		if (!clampE && _XYZW_SS && !mVUinfo.readQ)
		{
			(*Ft) = mVU_xmmPQ;
			(*tempFt) = xEmptyReg;
		}
		else
		{
			(*Ft) = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
			(*tempFt) = (*Ft);
			getQreg((*Ft), mVUinfo.readQ);
		}
	}
}

/* Normal FMAC Opcodes */
static void mVU_FMACa(microVU* mVU, int recPass, int opCase, int opType, bool isACC, microOpcode opEnum, int clampType)
{
	pass1 { setupPass1(mVU, opCase, isACC, ((opType == 3) || (opType == 4))); }
	pass2
	{
		int bcLane = -1;
		a64r Fs, Ft, ACC, tempFt;
		if (doSafeSub(mVU, opCase, opType, isACC))
			return;

		/* ADDi is opType 5, the same exact add (x86 likewise) */
		mVU->ovfDetectOK = (opType == 2) || ((opType <= 1 || opType == 5) && CHECK_VU_ACC_ADDSUB);
		mVU->ovfUseEventMask = ((opType <= 1 || opType == 5) && CHECK_VU_ACC_ADDSUB);
		mVU->ovfUseMulEvent = (opType == 2 && CHECK_VU_EXACTMUL);
		setupFtReg(mVU, &Ft, &tempFt, opCase, clampType, &bcLane, opType == 2);

		if (isACC)
		{
			Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, 0, _X_Y_Z_W, true);
			ACC = mVUra_allocReg(mVU->regAlloc, (_X_Y_Z_W == 0xf) ? -1 : 32, 32, 0xf, false);
			if (_XYZW_SS2)
				mVUshufflePS(ACC, ACC, shuffleSS(_X_Y_Z_W));
		}
		else
		{
			Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, _Fd_, _X_Y_Z_W, true);
		}

		/* Operand clamps are elided where an accuracy option's exact
		 * stage owns the operands, as on x86: exact multiply for MUL,
		 * accurate add/sub for ADD and SUB. Clamping only flattens the
		 * exponent-255 values those stages compute with. */
		{
			const bool elide = ((opType == 2) && CHECK_VU_EXACTMUL)
			                || ((opType <= 1) && CHECK_VU_ACC_ADDSUB);
			if ((clampType & cFt) && bcLane < 0 && !elide) mVUclamp2(mVU, Ft, xEmptyReg, _X_Y_Z_W, false);
			if ((clampType & cFs) && !elide)               mVUclamp2(mVU, Fs, xEmptyReg, _X_Y_Z_W, false);
		}

		/* Lane-fold (bcLane>=0) == Dup + SSE_PS[2] under the no-clamp gate; opType==2
		 * (MUL) is the only foldable FMACa op. vm MUST be the scalar S view — the
		 * by-element FMUL keys element size off vm's format.
		 * vf0 identities first, mirroring the x86 dispatch: add/sub of a
		 * broadcast +0.0 and multiply by a vf0 lane skip their pipelines. */
		if ((opType <= 1) && (CHECK_VU_ACC_ADDSUB || CHECK_VUADDSUBHACK) && (opCase == 2) && (_Ft_ == 0) && (_bc_ != 3))
			mVUaddSubVF0(mVU, Fs, opType == 1, _XYZW_SS);
		else if ((opType == 2) && CHECK_VU_EXACTMUL && mVUexactMulVF0(mVU, Fs, opCase, _XYZW_SS))
		{
		}
		else if (bcLane >= 0)   a64_fmul_elem(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S), a64_as(Ft, A64K_S), bcLane);
		else if (_XYZW_SS) SSE_SS[opType](mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		else               SSE_PS[opType](mVU, Fs, Ft, xEmptyReg, xEmptyReg);

		if (isACC)
		{
			if (_XYZW_SS)
				a64_ins_elem(armAsm, a64_as(ACC, A64K_4S), 0, a64_as(Fs, A64K_4S), 0); /* xMOVSS(ACC, Fs) */
			else
				mVUmergeRegs(ACC, Fs, _X_Y_Z_W, false);
			mVUupdateFlags(mVU, ACC, Fs, tempFt, true);
			if (_XYZW_SS2)
				mVUshufflePS(ACC, ACC, shuffleSS(_X_Y_Z_W));
			mVUra_clearNeeded(mVU->regAlloc, ACC);
		}
		else if (opType < 3 || opType == 5) /* Not Min/Max or is ADDi(5) */
			mVUupdateFlags(mVU, Fs, tempFt, xEmptyReg, true);

		mVUra_clearNeeded(mVU->regAlloc, Fs); /* Always Clear Written Reg First */
		mVUra_clearNeeded(mVU->regAlloc, Ft);
	}
	pass3 { mVU_printOP(mVU, opCase, opEnum, isACC); }
	pass4
	{
		if ((opType != 3) && (opType != 4))
			mVUregs.needExactMatch |= 8;
	}
}

/* MADDA/MSUBA Opcodes */
/* Hardware fused-MAC overflow rule (x86: mVUfusedOvfPre/Post): a
 * product that overflowed in the exact multiplier (|p| == 0x7fffffff)
 * makes the fused result the sign-selected saturation pattern whatever
 * the add gives; MSUB flips the sign. Active when both accuracy options
 * own their stages. The pattern rides in an allocated register across
 * the add (whose scratch is all of q25-q31); for ss only lane 0 is the
 * product. */
static a64r mVUfusedOvfPre(mV, a64r prod, bool msub, bool ss)
{
	a64r ovf;
	if (!(CHECK_VU_EXACTMUL && CHECK_VU_ACC_ADDSUB))
		return xEmptyReg;
	ovf = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
	/* which lanes overflowed comes from the exact multiply itself: the
	 * sign|0x7FFFFFFF pattern in the product is also an exact product
	 * (the largest exp-255 value times 1.0), which must not saturate */
	{
		extern u32 s_vuMulOvfEvent[4];
		mvuLdrQ(mVU, ovf, &s_vuMulOvfEvent[0]);
	}
	a64_ushr(armAsm, a64_as(RQSCRATCH, A64K_4S), a64_as(prod, A64K_4S), 31);
	a64_shl(armAsm, a64_as(RQSCRATCH, A64K_4S), a64_as(RQSCRATCH, A64K_4S), 31);
	if (msub)
	{
		a64_movi(armAsm, a64_as(RQSCRATCH2, A64K_4S), 0x80000000u);
		a64_eor(armAsm, a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH2, A64K_16B));
	}
	a64_mvni(armAsm, a64_as(RQSCRATCH2, A64K_4S), 0x80, A64_LSL, 24);
	a64_orr(armAsm, a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH2, A64K_16B));
	a64_and(armAsm, a64_as(ovf, A64K_16B), a64_as(ovf, A64K_16B), a64_as(RQSCRATCH, A64K_16B));
	if (ss)
	{
		a64_movi(armAsm, a64_as(RQSCRATCH, A64K_4S), 0);
		a64_ins_elem(armAsm, a64_as(RQSCRATCH, A64K_4S), 0, a64_as(ovf, A64K_4S), 0);
		a64_mov(armAsm, a64_as(ovf, A64K_16B), a64_as(RQSCRATCH, A64K_16B));
	}
	return ovf;
}

static void mVUfusedOvfPost(mV, a64r dst, a64r ovf)
{
	extern u32 s_vuAddSubOvfEvent[4];
	if (!A64_ISREG(ovf))
		return;
	a64_cmeq_zero(armAsm, a64_as(RQSCRATCH, A64K_4S), a64_as(ovf, A64K_4S));
	/* mac_finish sets O on mul-overflow lanes whatever the add gives:
	 * OR them into the add's event spill (result lane order). */
	a64_mvn(armAsm, a64_as(RQSCRATCH2, A64K_16B), a64_as(RQSCRATCH, A64K_16B));
	mvuLdrQ(mVU, RQSCRATCH3, &s_vuAddSubOvfEvent[0]);
	a64_orr(armAsm, a64_as(RQSCRATCH2, A64K_16B), a64_as(RQSCRATCH2, A64K_16B), a64_as(RQSCRATCH3, A64K_16B));
	mvuStrQ(mVU, &s_vuAddSubOvfEvent[0], RQSCRATCH2);
	a64_and(armAsm, a64_as(dst, A64K_16B), a64_as(dst, A64K_16B), a64_as(RQSCRATCH, A64K_16B));
	a64_orr(armAsm, a64_as(dst, A64K_16B), a64_as(dst, A64K_16B), a64_as(ovf, A64K_16B));
	mVUra_clearNeeded(mVU->regAlloc, ovf);
}

/* MADDA/MSUBA hold ACC on a lane whose MAC O the last flag-setting op
 * left set, unless the product itself overflows (ps2f_mac_finish's
 * acc_of, which the interpreter passes for the ACC forms alone); as on
 * x86, under the accuracy options only: the analysis makes that op
 * compute its MAC, which ACC chains otherwise skip.
 *
 * Analysis: the nearest earlier flag-setting op in the block. */
static void mVUaccOfMarkPrev(mV)
{
	const int curPC = iPC;
	int i;
	for (i = mVUcount; i > 0; i--)
	{
		incPC(-2);
		if (sFLAG.doFlag)
		{
			mFLAG.doFlag = true;
			break;
		}
	}
	iPC = curPC;
	setCode();
}

#define mVUaccOfActive() (CHECK_VU_EXACTMUL && CHECK_VU_ACC_ADDSUB)

/* MAC O nibble bit (x at bit 3) per register lane; ss: lane 0 is the
 * one dest field */
PCSX2_ALIGN(16) static const u32 s_vuAccOfBits[4] = {8, 4, 2, 1};
PCSX2_ALIGN(16) static const u32 s_vuAccOfBitsSS[4][4] = {{8, 0, 0, 0}, {4, 0, 0, 0}, {2, 0, 0, 0}, {1, 0, 0, 0}};

/* Before an add that writes ACC in place: the old ACC in a register
 * held across it, as mVUfusedOvfPre holds its pattern */
static a64r mVUaccOfSave(mV, a64r acc)
{
	a64r old;
	if (!mVUaccOfActive())
		return xEmptyReg;
	old = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
	a64_mov(armAsm, a64_as(old, A64K_16B), a64_as(acc, A64K_16B));
	return old;
}

/* After the add, before the fused blend: held lanes take the old ACC
 * and an overflow event (a held zero reads Z, not O, as in
 * VU_MAC_UPDATE_SOFT); the blend then saturates product overflows.
 * old is mVUaccOfSave's register, or ACC itself where the add went to
 * a copy (owned false: not released here). */
static void mVUaccOfHold(mV, a64r res, a64r old, bool ss, bool owned)
{
	extern u32 s_vuAddSubOvfEvent[4];
	const a64r h = RQSCRATCH, t = RQSCRATCH3, ev = mVU_RQS4;
	if (!A64_ISREG(old))
		return;
	mVUallocMFLAGa(mVU, gprT1, mFLAG.lastWrite);
	a64_lsr_imm(armAsm, a64_asw(gprT1), a64_asw(gprT1), 12);
	a64_dup(armAsm, a64_as(h, A64K_4S), a64_asw(gprT1));
	mvuLdrQ(mVU, t, ss ? &s_vuAccOfBitsSS[VU_FX ? 0 : (VU_FY ? 1 : (VU_FZ ? 2 : 3))][0] : &s_vuAccOfBits[0]);
	a64_and(armAsm, a64_as(h, A64K_16B), a64_as(h, A64K_16B), a64_as(t, A64K_16B));
	a64_cmeq_zero(armAsm, a64_as(h, A64K_4S), a64_as(h, A64K_4S));
	a64_mvn(armAsm, a64_as(h, A64K_16B), a64_as(h, A64K_16B));   /* held lanes */
	a64_shl(armAsm, a64_as(t, A64K_4S), a64_as(old, A64K_4S), 1);
	a64_cmeq_zero(armAsm, a64_as(t, A64K_4S), a64_as(t, A64K_4S)); /* old is +-0 */
	a64_bic(armAsm, a64_as(t, A64K_16B), a64_as(h, A64K_16B), a64_as(t, A64K_16B));
	mvuLdrQ(mVU, ev, &s_vuAddSubOvfEvent[0]);
	a64_orr(armAsm, a64_as(ev, A64K_16B), a64_as(ev, A64K_16B), a64_as(t, A64K_16B));
	mvuStrQ(mVU, &s_vuAddSubOvfEvent[0], ev);
	a64_bit(armAsm, a64_as(res, A64K_16B), a64_as(old, A64K_16B), a64_as(h, A64K_16B));
	if (owned)
		mVUra_clearNeeded(mVU->regAlloc, old);
}

static void mVU_FMACb(microVU* mVU, int recPass, int opCase, int opType, microOpcode opEnum, int clampType)
{
	pass1
	{
		setupPass1(mVU, opCase, true, false);
		if (mVUaccOfActive())
			mVUaccOfMarkPrev(mVU);
	}
	pass2
	{
		int bcLane = -1;
		a64r Fs, Ft, ACC, tempFt;
		mVU->ovfDetectOK = true;
		mVU->ovfUseEventMask = (CHECK_VU_ACC_ADDSUB && CHECK_VU_EXACTMUL);
		mVU->ovfUseMulEvent = false;
		setupFtReg(mVU, &Ft, &tempFt, opCase, clampType, &bcLane, true);

		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, 0, _X_Y_Z_W, true);
		ACC = mVUra_allocReg(mVU->regAlloc, 32, 32, 0xf, false);

		if (_XYZW_SS2)
			mVUshufflePS(ACC, ACC, shuffleSS(_X_Y_Z_W));

		if ((clampType & cFt) && bcLane < 0 && !CHECK_VU_EXACTMUL) mVUclamp2(mVU, Ft, xEmptyReg, _X_Y_Z_W, false);
		if ((clampType & cFs) && !CHECK_VU_EXACTMUL)               mVUclamp2(mVU, Fs, xEmptyReg, _X_Y_Z_W, false);

		/* Step 1: Multiply Fs * Ft (lane-fold when bcLane>=0; see mVU_FMACa). */
		if (CHECK_VU_EXACTMUL && mVUexactMulVF0(mVU, Fs, opCase, _XYZW_SS))
		{
		}
		else if (bcLane >= 0)   a64_fmul_elem(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S), a64_as(Ft, A64K_S), bcLane);
		else if (_XYZW_SS) SSE_SS[2](mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		else               SSE_PS[2](mVU, Fs, Ft, xEmptyReg, xEmptyReg);

		if (_XYZW_SS || _X_Y_Z_W == 0xf)
		{
			const a64r fov = mVUfusedOvfPre(mVU, Fs, opType == 1, _XYZW_SS);
			const a64r accOld = mVUaccOfSave(mVU, ACC);
			if (_XYZW_SS) SSE_SS[opType](mVU, ACC, Fs, tempFt, xEmptyReg);
			else          SSE_PS[opType](mVU, ACC, Fs, tempFt, xEmptyReg);
			mVUaccOfHold(mVU, ACC, accOld, _XYZW_SS, true);
			mVUfusedOvfPost(mVU, ACC, fov);
			mVUupdateFlags(mVU, ACC, Fs, tempFt, true);
			if (_XYZW_SS && _X_Y_Z_W != 8)
				mVUshufflePS(ACC, ACC, shuffleSS(_X_Y_Z_W));
		}
		else
		{
			const a64r tempACC = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
			const a64r fov = mVUfusedOvfPre(mVU, Fs, opType == 1, false);
			a64_mov(armAsm, a64_as(tempACC, A64K_16B), a64_as(ACC, A64K_16B));
			/* the add goes to the copy: ACC is the old value, untouched */
			SSE_PS[opType](mVU, tempACC, Fs, tempFt, xEmptyReg);
			mVUaccOfHold(mVU, tempACC, mVUaccOfActive() ? ACC : xEmptyReg, false, false);
			mVUfusedOvfPost(mVU, tempACC, fov);
			mVUmergeRegs(ACC, tempACC, _X_Y_Z_W, false);
			mVUupdateFlags(mVU, ACC, Fs, tempFt, true);
			mVUra_clearNeeded(mVU->regAlloc, tempACC);
		}

		mVUra_clearNeeded(mVU->regAlloc, ACC);
		mVUra_clearNeeded(mVU->regAlloc, Fs);
		mVUra_clearNeeded(mVU->regAlloc, Ft);
	}
	pass3 { mVU_printOP(mVU, opCase, opEnum, true); }
	pass4
	{
		mVUregs.needExactMatch |= 8;
		/* The hold reads the newest MAC instance (mVUaccOfHold), which
		 * makes this a MAC read too: at a block's start it needs the
		 * previous block's last MAC computed and its instances in
		 * order, as FMAND/FMEQ/FMOR do. Within a block
		 * mVUaccOfMarkPrev covers it. */
		if (mVUaccOfActive())
			mVUregs.needExactMatch |= 2;
	}
}

/* MADD Opcodes */
static void mVU_FMACc(microVU* mVU, int recPass, int opCase, microOpcode opEnum, int clampType)
{
	pass1 { setupPass1(mVU, opCase, false, false); }
	pass2
	{
		int bcLane = -1;
		a64r Fs, Ft, ACC, tempFt;
		bool accClamp;
		setupFtReg(mVU, &Ft, &tempFt, opCase, clampType, &bcLane, true);

		mVU->ovfDetectOK = true;
		mVU->ovfUseEventMask = (CHECK_VU_ACC_ADDSUB && CHECK_VU_EXACTMUL);
		mVU->ovfUseMulEvent = false;
		/* ACC is only read: where a clamp below will run on it (the cACC
		 * clamp, or mVUclampedArith's operand clamp on the add), take a
		 * copy so the guest ACC keeps its bits. */
		accClamp = ((clampType & cACC) && !clampE && (CHECK_VU_OVERFLOW(mVU->index) || CHECK_VU_SIGN_OVERFLOW(mVU->index)))
			|| clampE;
		if (accClamp) ACC = mVUra_allocReg(mVU->regAlloc, 32, 0, 0xf, true);
		else          ACC = mVUra_allocReg(mVU->regAlloc, 32, -1, 0, true);
		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, _Fd_, _X_Y_Z_W, true);

		if (_XYZW_SS2)
			mVUshufflePS(ACC, ACC, shuffleSS(_X_Y_Z_W));

		if ((clampType & cFt) && bcLane < 0 && !CHECK_VU_EXACTMUL) mVUclamp2(mVU, Ft, xEmptyReg, _X_Y_Z_W, false);
		if ((clampType & cFs) && !CHECK_VU_EXACTMUL)               mVUclamp2(mVU, Fs, xEmptyReg, _X_Y_Z_W, false);
		if (clampType & cACC)                mVUclamp2(mVU, ACC, xEmptyReg, _X_Y_Z_W, false);

		/* Step 1: Fs = Fs * Ft (lane-fold when bcLane>=0). Step 2: Fs = Fs + ACC. */
		if (CHECK_VU_EXACTMUL && mVUexactMulVF0(mVU, Fs, opCase, _XYZW_SS))
		{
		}
		else if (_XYZW_SS)  SSE_SS[2](mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		else if (bcLane >= 0) a64_fmul_elem(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S), a64_as(Ft, A64K_S), bcLane);
		else                SSE_PS[2](mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		{
			const a64r fov = mVUfusedOvfPre(mVU, Fs, false, _XYZW_SS);
			if (_XYZW_SS) SSE_SS[0](mVU, Fs, ACC, tempFt, xEmptyReg);
			else          SSE_PS[0](mVU, Fs, ACC, tempFt, xEmptyReg);
			mVUfusedOvfPost(mVU, Fs, fov);
		}

		if (_XYZW_SS2 && !accClamp)
			mVUshufflePS(ACC, ACC, shuffleSS(_X_Y_Z_W));

		mVUupdateFlags(mVU, Fs, tempFt, xEmptyReg, true);

		mVUra_clearNeeded(mVU->regAlloc, Fs); /* Always Clear Written Reg First */
		mVUra_clearNeeded(mVU->regAlloc, Ft);
		mVUra_clearNeeded(mVU->regAlloc, ACC);
	}
	pass3 { mVU_printOP(mVU, opCase, opEnum, false); }
	pass4 { mVUregs.needExactMatch |= 8; }
}

/* MSUB Opcodes */
static void mVU_FMACd(microVU* mVU, int recPass, int opCase, microOpcode opEnum, int clampType)
{
	pass1 { setupPass1(mVU, opCase, false, false); }
	pass2
	{
		int bcLane = -1;
		a64r Fs, Ft, Fd, tempFt;
		setupFtReg(mVU, &Ft, &tempFt, opCase, clampType, &bcLane, true);

		mVU->ovfDetectOK = true;
		mVU->ovfUseEventMask = (CHECK_VU_ACC_ADDSUB && CHECK_VU_EXACTMUL);
		mVU->ovfUseMulEvent = false;
		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, 0, _X_Y_Z_W, true);
		Fd = mVUra_allocReg(mVU->regAlloc, 32, _Fd_, _X_Y_Z_W, true);

		if ((clampType & cFt) && bcLane < 0 && !CHECK_VU_EXACTMUL) mVUclamp2(mVU, Ft, xEmptyReg, _X_Y_Z_W, false);
		if ((clampType & cFs) && !CHECK_VU_EXACTMUL)               mVUclamp2(mVU, Fs, xEmptyReg, _X_Y_Z_W, false);
		if (clampType & cACC)                mVUclamp2(mVU, Fd, xEmptyReg, _X_Y_Z_W, false);

		/* Step 1: Fs = Fs * Ft (lane-fold when bcLane>=0). Step 2: Fd = Fd - Fs. */
		if (CHECK_VU_EXACTMUL && mVUexactMulVF0(mVU, Fs, opCase, _XYZW_SS))
		{
		}
		else if (_XYZW_SS)  SSE_SS[2](mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		else if (bcLane >= 0) a64_fmul_elem(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S), a64_as(Ft, A64K_S), bcLane);
		else                SSE_PS[2](mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		{
			const a64r fov = mVUfusedOvfPre(mVU, Fs, true, _XYZW_SS);
			if (_XYZW_SS) SSE_SS[1](mVU, Fd, Fs, tempFt, xEmptyReg);
			else          SSE_PS[1](mVU, Fd, Fs, tempFt, xEmptyReg);
			mVUfusedOvfPost(mVU, Fd, fov);
		}

		mVUupdateFlags(mVU, Fd, Fs, tempFt, true);

		mVUra_clearNeeded(mVU->regAlloc, Fd); /* Always Clear Written Reg First */
		mVUra_clearNeeded(mVU->regAlloc, Ft);
		mVUra_clearNeeded(mVU->regAlloc, Fs);
	}
	pass3 { mVU_printOP(mVU, opCase, opEnum, false); }
	pass4 { mVUregs.needExactMatch |= 8; }
}

/* ABS Opcode */
mVUop(mVU_ABS)
{
	pass1 { mVUanalyzeFMAC2(mVU, _Fs_, _Ft_); }
	pass2
	{
		a64r Fs;
		if (!_Ft_)
			return;
		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, _Ft_, _X_Y_Z_W, !((_Fs_ == _Ft_) && (_X_Y_Z_W == 0xf)));
		mvuLdrQ(mVU, RQSCRATCH, mVU->glob.absclip);
		a64_and(armAsm, a64_as(Fs, A64K_16B), a64_as(Fs, A64K_16B), a64_as(RQSCRATCH, A64K_16B));
		mVUra_clearNeeded(mVU->regAlloc, Fs);
	}
	pass3
	{


	}
}

/* OPMULA Opcode */
mVUop(mVU_OPMULA)
{
	pass1 { mVUanalyzeFMAC1(mVU, 0, _Fs_, _Ft_); }
	pass2
	{
		a64r Ft;
		a64r Fs;
		mVU->ovfDetectOK = true;
		mVU->ovfUseEventMask = false;
		mVU->ovfUseMulEvent = CHECK_VU_EXACTMUL;
		Ft = mVUra_allocReg(mVU->regAlloc, _Ft_, 0, _X_Y_Z_W, true);
		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, 32, _X_Y_Z_W, true);

		mVUshufflePS(Fs, Fs, 0xC9); /* WXZY */
		mVUshufflePS(Ft, Ft, 0xD2); /* WYXZ */
		SSE_MULPS(mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		mVUra_clearNeeded(mVU->regAlloc, Ft);
		mVUupdateFlags(mVU, Fs, xEmptyReg, xEmptyReg, true);
		mVUra_clearNeeded(mVU->regAlloc, Fs);
	}
	pass3
	{



	}
	pass4 { mVUregs.needExactMatch |= 8; }
}

/* OPMSUB Opcode */
mVUop(mVU_OPMSUB)
{
	pass1 { mVUanalyzeFMAC1(mVU, _Fd_, _Fs_, _Ft_); }
	pass2
	{
		a64r Ft;
		a64r Fs;
		a64r ACC;
		mVU->ovfDetectOK = true;
		mVU->ovfUseEventMask = (CHECK_VU_ACC_ADDSUB && CHECK_VU_EXACTMUL);
		mVU->ovfUseMulEvent = false;
		Ft = mVUra_allocReg(mVU->regAlloc, _Ft_, 0, 0xf, true);
		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, 0, 0xf, true);
		ACC = mVUra_allocReg(mVU->regAlloc, 32, _Fd_, _X_Y_Z_W, true);

		mVUshufflePS(Fs, Fs, 0xC9); /* WXZY */
		mVUshufflePS(Ft, Ft, 0xD2); /* WYXZ */
		SSE_MULPS(mVU, Fs, Ft, xEmptyReg, xEmptyReg);
		{
			const a64r fov = mVUfusedOvfPre(mVU, Fs, true, false);
			SSE_SUBPS(mVU, ACC, Fs, xEmptyReg, xEmptyReg);
			mVUfusedOvfPost(mVU, ACC, fov);
		}
		mVUra_clearNeeded(mVU->regAlloc, Fs);
		mVUra_clearNeeded(mVU->regAlloc, Ft);
		mVUupdateFlags(mVU, ACC, xEmptyReg, xEmptyReg, true);
		mVUra_clearNeeded(mVU->regAlloc, ACC);
	}
	pass3
	{



	}
	pass4 { mVUregs.needExactMatch |= 8; }
}

/* FTOI0/FTIO4/FTIO12/FTIO15 Opcodes */
static void mVU_FTOIx(mP, const float* addr, microOpcode opEnum)
{
	pass1 { mVUanalyzeFMAC2(mVU, _Fs_, _Ft_); }
	pass2
	{
		a64r Fs;
		a64r t1;
		if (!_Ft_)
			return;
		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, _Ft_, _X_Y_Z_W, !((_Fs_ == _Ft_) && (_X_Y_Z_W == 0xf)));
		t1 = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);

		/* NEON Fcvtzs saturates finite/inf overflow correctly (pos -> 0x7fffffff,
		 * neg -> 0x80000000), but converts NaN to 0. The PS2 has no NaNs: an
		 * exponent-255 pattern is a valid huge number and FTOI must saturate it by
		 * sign, which is what x86 gets from cvttps2dq (0x80000000) + the PCMPGTD/
		 * PXOR fixup (-> 0x7fffffff when the input sign is positive). Build the
		 * sign-saturated value and insert it on the unordered (NaN) lanes. */
		if (addr)
		{
			mvuLdrQ(mVU, RQSCRATCH, addr);
			a64_fmul(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S), a64_as(RQSCRATCH, A64K_4S));
		}
		a64_fcmeq(armAsm, a64_as(t1, A64K_4S), a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S)); /* ~0 on non-NaN lanes */
		a64_sshr(armAsm, a64_as(RQSCRATCH, A64K_4S), a64_as(Fs, A64K_4S), 31); /* ~0 on negative lanes */
		a64_mvni(armAsm, a64_as(RQSCRATCH2, A64K_4S), 0x80, A64_LSL, 24); /* 0x7fffffff */
		a64_eor(armAsm, a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH, A64K_16B), a64_as(RQSCRATCH2, A64K_16B)); /* pos -> 0x7fffffff, neg -> 0x80000000 */
		a64_fcvtzs(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S));
		a64_bif(armAsm, a64_as(Fs, A64K_16B), a64_as(RQSCRATCH, A64K_16B), a64_as(t1, A64K_16B)); /* NaN lanes <- sign-saturated */

		mVUra_clearNeeded(mVU->regAlloc, t1);
		mVUra_clearNeeded(mVU->regAlloc, Fs);
	}
	pass3
	{


	}
}

/* ITOF0/ITOF4/ITOF12/ITOF15 Opcodes */
static void mVU_ITOFx(mP, const float* addr, microOpcode opEnum)
{
	pass1 { mVUanalyzeFMAC2(mVU, _Fs_, _Ft_); }
	pass2
	{
		a64r Fs;
		if (!_Ft_)
			return;
		Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, _Ft_, _X_Y_Z_W, !((_Fs_ == _Ft_) && (_X_Y_Z_W == 0xf)));

		a64_scvtf(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S));
		if (addr)
		{
			mvuLdrQ(mVU, RQSCRATCH, addr);
			a64_fmul(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S), a64_as(RQSCRATCH, A64K_4S));
		}
		/* mVUclamp2(Fs, xmmT1, 15); // Clamp (not sure if this is needed) */

		mVUra_clearNeeded(mVU->regAlloc, Fs);
	}
	pass3
	{


	}
}

/* {0x0000ffff} per lane — selects the low halfword of each 32-bit lane (PBLENDW 0x55). */
PCSX2_ALIGN(16) static const u32 mVU_clipLoHalf[4] = {0x0000ffff, 0x0000ffff, 0x0000ffff, 0x0000ffff};
/* Per-halfword weights for collapsing the 8 compare-result halfwords into a 6-bit
 * clip mask (replaces x86 PACKSSWB + PMOVMSKB & 0x3f). */
PCSX2_ALIGN(16) static const u16 mVU_clipWeights[8] = {1, 2, 4, 8, 16, 32, 64, 128};

/* Clip Opcode */
mVUop(mVU_CLIP)
{
	pass1 { mVUanalyzeFMAC4(mVU, _Fs_, _Ft_); }
	pass2
	{
		const a64r Fs = mVUra_allocReg(mVU->regAlloc, _Fs_, 0, 0xf, true);
		const a64r Ft = mVUra_allocReg(mVU->regAlloc, _Ft_, 0, 0x1, true);
		const a64r t1 = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
		const a64r t2 = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);

		mVUunpack_xyzw(Ft, Ft, 0);
		mVUallocCFLAGa(mVU, gprT1, cFLAG.lastWrite);
		a64_lsl_imm(armAsm, gprT1, gprT1, 6);

		mvuLdrQ(mVU, RQSCRATCH, mVU->glob.exponent);
		a64_and(armAsm, a64_as(t1, A64K_16B), a64_as(Fs, A64K_16B), a64_as(RQSCRATCH, A64K_16B));
		a64_eor(armAsm, a64_as(t2, A64K_16B), a64_as(t2, A64K_16B), a64_as(t2, A64K_16B));
		a64_cmeq(armAsm, a64_as(t1, A64K_4S), a64_as(t1, A64K_4S), a64_as(t2, A64K_4S)); /* Denormal check */
		a64_bic(armAsm, a64_as(t1, A64K_16B), a64_as(Fs, A64K_16B), a64_as(t1, A64K_16B)); /* If denormal, set to zero (x86 PANDN) */
		mvuLdrQ(mVU, RQSCRATCH, mVU->glob.absclip);
		a64_and(armAsm, a64_as(Ft, A64K_16B), a64_as(Ft, A64K_16B), a64_as(RQSCRATCH, A64K_16B));

		mvuLdrQ(mVU, RQSCRATCH, mVU->glob.signbit);
		a64_eor(armAsm, a64_as(Fs, A64K_16B), a64_as(t1, A64K_16B), a64_as(RQSCRATCH, A64K_16B)); /* Negate */
		a64_cmgt(armAsm, a64_as(t1, A64K_4S), a64_as(t1, A64K_4S), a64_as(Ft, A64K_4S)); /* +w, +z, +y, +x */
		a64_cmgt(armAsm, a64_as(Fs, A64K_4S), a64_as(Fs, A64K_4S), a64_as(Ft, A64K_4S)); /* -w, -z, -y, -x */

		mvuLdrQ(mVU, RQSCRATCH, mVU_clipLoHalf);
		a64_bit(armAsm, a64_as(Fs, A64K_16B), a64_as(t1, A64K_16B), a64_as(RQSCRATCH, A64K_16B)); /* Squish: lo16<-t1, hi16<-Fs */
		mvuLdrQ(mVU, RQSCRATCH, mVU_clipWeights);
		a64_and(armAsm, a64_as(Fs, A64K_16B), a64_as(Fs, A64K_16B), a64_as(RQSCRATCH, A64K_16B)); /* each halfword -> its weight or 0 */
		a64_addv(armAsm, a64_as(Fs, A64K_H), a64_as(Fs, A64K_8H)); /* horizontal sum -> 8-bit mask */
		a64_umov(armAsm, a64_asw(gprT2), a64_as(Fs, A64K_8H), 0);
		a64_and_imm(armAsm, gprT2, gprT2, 0x3f); /* Mask unused stuff */
		a64_and_imm(armAsm, gprT1, gprT1, 0xffffff);
		a64_orr(armAsm, gprT1, gprT1, gprT2);

		mVUallocCFLAGb(mVU, gprT1, cFLAG.write);
		mVUra_clearNeeded(mVU->regAlloc, Fs);
		mVUra_clearNeeded(mVU->regAlloc, Ft);
		mVUra_clearNeeded(mVU->regAlloc, t1);
		mVUra_clearNeeded(mVU->regAlloc, t2);
	}
	pass3
	{


	}
}

/* ------------------------------------------------------------------
 * Micro VU Micromode Upper instructions
 * ------------------------------------------------------------------ */

mVUop(mVU_ADD)    { mVU_FMACa(mVU, recPass, 1, 0, false, opADD,    0);  }
mVUop(mVU_ADDi)   { mVU_FMACa(mVU, recPass, 3, 5, false, opADDi,   0);  }
mVUop(mVU_ADDq)   { mVU_FMACa(mVU, recPass, 4, 0, false, opADDq,   0);  }
mVUop(mVU_ADDx)   { mVU_FMACa(mVU, recPass, 2, 0, false, opADDx,   0);  }
mVUop(mVU_ADDy)   { mVU_FMACa(mVU, recPass, 2, 0, false, opADDy,   0);  }
mVUop(mVU_ADDz)   { mVU_FMACa(mVU, recPass, 2, 0, false, opADDz,   0);  }
mVUop(mVU_ADDw)   { mVU_FMACa(mVU, recPass, 2, 0, false, opADDw,   0);  }
mVUop(mVU_ADDA)   { mVU_FMACa(mVU, recPass, 1, 0, true,  opADDA,   0);  }
mVUop(mVU_ADDAi)  { mVU_FMACa(mVU, recPass, 3, 0, true,  opADDAi,  0);  }
mVUop(mVU_ADDAq)  { mVU_FMACa(mVU, recPass, 4, 0, true,  opADDAq,  0);  }
mVUop(mVU_ADDAx)  { mVU_FMACa(mVU, recPass, 2, 0, true,  opADDAx,  0);  }
mVUop(mVU_ADDAy)  { mVU_FMACa(mVU, recPass, 2, 0, true,  opADDAy,  0);  }
mVUop(mVU_ADDAz)  { mVU_FMACa(mVU, recPass, 2, 0, true,  opADDAz,  0);  }
mVUop(mVU_ADDAw)  { mVU_FMACa(mVU, recPass, 2, 0, true,  opADDAw,  0);  }
mVUop(mVU_SUB)    { mVU_FMACa(mVU, recPass, 1, 1, false, opSUB,  (_XYZW_PS)?(cFs|cFt):0);   } /* Clamp (Kingdom Hearts I (vuRegs[0])) */
mVUop(mVU_SUBi)   { mVU_FMACa(mVU, recPass, 3, 1, false, opSUBi, (_XYZW_PS)?(cFs|cFt):0);   } /* Clamp (Kingdom Hearts I (vuRegs[0])) */
mVUop(mVU_SUBq)   { mVU_FMACa(mVU, recPass, 4, 1, false, opSUBq, (_XYZW_PS)?(cFs|cFt):0);   } /* Clamp (Kingdom Hearts I (vuRegs[0])) */
mVUop(mVU_SUBx)   { mVU_FMACa(mVU, recPass, 2, 1, false, opSUBx, (_XYZW_PS)?(cFs|cFt):0);   } /* Clamp (Kingdom Hearts I (vuRegs[0])) */
mVUop(mVU_SUBy)   { mVU_FMACa(mVU, recPass, 2, 1, false, opSUBy, (_XYZW_PS)?(cFs|cFt):0);   } /* Clamp (Kingdom Hearts I (vuRegs[0])) */
mVUop(mVU_SUBz)   { mVU_FMACa(mVU, recPass, 2, 1, false, opSUBz, (_XYZW_PS)?(cFs|cFt):0);   } /* Clamp (Kingdom Hearts I (vuRegs[0])) */
mVUop(mVU_SUBw)   { mVU_FMACa(mVU, recPass, 2, 1, false, opSUBw, (_XYZW_PS)?(cFs|cFt):0);   } /* Clamp (Kingdom Hearts I (vuRegs[0])) */
mVUop(mVU_SUBA)   { mVU_FMACa(mVU, recPass, 1, 1, true,  opSUBA,   0);  }
mVUop(mVU_SUBAi)  { mVU_FMACa(mVU, recPass, 3, 1, true,  opSUBAi,  0);  }
mVUop(mVU_SUBAq)  { mVU_FMACa(mVU, recPass, 4, 1, true,  opSUBAq,  0);  }
mVUop(mVU_SUBAx)  { mVU_FMACa(mVU, recPass, 2, 1, true,  opSUBAx,  0);  }
mVUop(mVU_SUBAy)  { mVU_FMACa(mVU, recPass, 2, 1, true,  opSUBAy,  0);  }
mVUop(mVU_SUBAz)  { mVU_FMACa(mVU, recPass, 2, 1, true,  opSUBAz,  0);  }
mVUop(mVU_SUBAw)  { mVU_FMACa(mVU, recPass, 2, 1, true,  opSUBAw,  0);  }
mVUop(mVU_MUL)    { mVU_FMACa(mVU, recPass, 1, 2, false, opMUL,  (_XYZW_PS)?(cFs|cFt):cFs); } /* Clamp (TOTA, DoM, Ice Age (vuRegs[0])) */
mVUop(mVU_MULi)   { mVU_FMACa(mVU, recPass, 3, 2, false, opMULi, (_XYZW_PS)?(cFs|cFt):cFs); } /* Clamp (TOTA, DoM, Ice Age (vuRegs[0])) */
mVUop(mVU_MULq)   { mVU_FMACa(mVU, recPass, 4, 2, false, opMULq, (_XYZW_PS)?(cFs|cFt):cFs); } /* Clamp (TOTA, DoM, Ice Age (vuRegs[0])) */
mVUop(mVU_MULx)   { mVU_FMACa(mVU, recPass, 2, 2, false, opMULx, (_XYZW_PS)?(cFs|cFt):cFs); } /* Clamp (TOTA, DoM, Ice Age (vu0)) */
mVUop(mVU_MULy)   { mVU_FMACa(mVU, recPass, 2, 2, false, opMULy, (_XYZW_PS)?(cFs|cFt):cFs); } /* Clamp (TOTA, DoM, Ice Age (vuRegs[0])) */
mVUop(mVU_MULz)   { mVU_FMACa(mVU, recPass, 2, 2, false, opMULz, (_XYZW_PS)?(cFs|cFt):cFs); } /* Clamp (TOTA, DoM, Ice Age (vuRegs[0])) */
mVUop(mVU_MULw)   { mVU_FMACa(mVU, recPass, 2, 2, false, opMULw, (_XYZW_PS)?(cFs|cFt):cFs); } /* Clamp (TOTA, DoM, Ice Age (vuRegs[0])) */
mVUop(mVU_MULA)   { mVU_FMACa(mVU, recPass, 1, 2, true,  opMULA,   0);  }
mVUop(mVU_MULAi)  { mVU_FMACa(mVU, recPass, 3, 2, true,  opMULAi,  0);  }
mVUop(mVU_MULAq)  { mVU_FMACa(mVU, recPass, 4, 2, true,  opMULAq,  0);  }
mVUop(mVU_MULAx)  { mVU_FMACa(mVU, recPass, 2, 2, true,  opMULAx,  cFs);} /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MULAy)  { mVU_FMACa(mVU, recPass, 2, 2, true,  opMULAy,  cFs);} /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MULAz)  { mVU_FMACa(mVU, recPass, 2, 2, true,  opMULAz,  cFs);} /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MULAw)  { mVU_FMACa(mVU, recPass, 2, 2, true,  opMULAw, (_XYZW_PS) ? (cFs | cFt) : cFs); } /* Clamp (TOTA, DoM, ...)- Ft for Superman - Shadow Of Apokolips */
mVUop(mVU_MADD)   { mVU_FMACc(mVU, recPass, 1,           opMADD,   0); }
mVUop(mVU_MADDi)  { mVU_FMACc(mVU, recPass, 3,           opMADDi,  0); }
mVUop(mVU_MADDq)  { mVU_FMACc(mVU, recPass, 4,           opMADDq,  0); }
mVUop(mVU_MADDx)  { mVU_FMACc(mVU, recPass, 2,           opMADDx,  cFs); } /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MADDy)  { mVU_FMACc(mVU, recPass, 2,           opMADDy,  cFs); } /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MADDz)  { mVU_FMACc(mVU, recPass, 2,           opMADDz,  cFs); } /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MADDw)  { mVU_FMACc(mVU, recPass, 2,           opMADDw, (isCOP2)?(cACC|cFt|cFs):cFs);} /* Clamp (ICO (COP2), TOTA, DoM) */
mVUop(mVU_MADDA)  { mVU_FMACb(mVU, recPass, 1, 0,        opMADDA,  0);  }
mVUop(mVU_MADDAi) { mVU_FMACb(mVU, recPass, 3, 0,        opMADDAi, 0);  }
mVUop(mVU_MADDAq) { mVU_FMACb(mVU, recPass, 4, 0,        opMADDAq, 0);  }
mVUop(mVU_MADDAx) { mVU_FMACb(mVU, recPass, 2, 0,        opMADDAx, cFs);} /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MADDAy) { mVU_FMACb(mVU, recPass, 2, 0,        opMADDAy, cFs);} /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MADDAz) { mVU_FMACb(mVU, recPass, 2, 0,        opMADDAz, cFs);} /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MADDAw) { mVU_FMACb(mVU, recPass, 2, 0,        opMADDAw, cFs);} /* Clamp (TOTA, DoM, ...) */
mVUop(mVU_MSUB)   { mVU_FMACd(mVU, recPass, 1,           opMSUB,  (isCOP2) ? cFs : 0); } /* Clamp ( Superman - Shadow Of Apokolips) */
mVUop(mVU_MSUBi)  { mVU_FMACd(mVU, recPass, 3,           opMSUBi,  0);  }
mVUop(mVU_MSUBq)  { mVU_FMACd(mVU, recPass, 4,           opMSUBq,  0);  }
mVUop(mVU_MSUBx)  { mVU_FMACd(mVU, recPass, 2,           opMSUBx,  0);  }
mVUop(mVU_MSUBy)  { mVU_FMACd(mVU, recPass, 2,           opMSUBy,  0);  }
mVUop(mVU_MSUBz)  { mVU_FMACd(mVU, recPass, 2,           opMSUBz,  0);  }
mVUop(mVU_MSUBw)  { mVU_FMACd(mVU, recPass, 2,           opMSUBw,  0);  }
mVUop(mVU_MSUBA)  { mVU_FMACb(mVU, recPass, 1, 1,        opMSUBA,  0);  }
mVUop(mVU_MSUBAi) { mVU_FMACb(mVU, recPass, 3, 1,        opMSUBAi, 0);  }
mVUop(mVU_MSUBAq) { mVU_FMACb(mVU, recPass, 4, 1,        opMSUBAq, 0);  }
mVUop(mVU_MSUBAx) { mVU_FMACb(mVU, recPass, 2, 1,        opMSUBAx, 0);  }
mVUop(mVU_MSUBAy) { mVU_FMACb(mVU, recPass, 2, 1,        opMSUBAy, 0);  }
mVUop(mVU_MSUBAz) { mVU_FMACb(mVU, recPass, 2, 1,        opMSUBAz, 0);  }
mVUop(mVU_MSUBAw) { mVU_FMACb(mVU, recPass, 2, 1,        opMSUBAw, 0);  }
mVUop(mVU_MAX)    { mVU_FMACa(mVU, recPass, 1, 3, false, opMAX,    0);  }
mVUop(mVU_MAXi)   { mVU_FMACa(mVU, recPass, 3, 3, false, opMAXi,   0);  }
mVUop(mVU_MAXx)   { mVU_FMACa(mVU, recPass, 2, 3, false, opMAXx,   0);  }
mVUop(mVU_MAXy)   { mVU_FMACa(mVU, recPass, 2, 3, false, opMAXy,   0);  }
mVUop(mVU_MAXz)   { mVU_FMACa(mVU, recPass, 2, 3, false, opMAXz,   0);  }
mVUop(mVU_MAXw)   { mVU_FMACa(mVU, recPass, 2, 3, false, opMAXw,   0);  }
mVUop(mVU_MINI)   { mVU_FMACa(mVU, recPass, 1, 4, false, opMINI,   0);  }
mVUop(mVU_MINIi)  { mVU_FMACa(mVU, recPass, 3, 4, false, opMINIi,  0);  }
mVUop(mVU_MINIx)  { mVU_FMACa(mVU, recPass, 2, 4, false, opMINIx,  0);  }
mVUop(mVU_MINIy)  { mVU_FMACa(mVU, recPass, 2, 4, false, opMINIy,  0);  }
mVUop(mVU_MINIz)  { mVU_FMACa(mVU, recPass, 2, 4, false, opMINIz,  0);  }
mVUop(mVU_MINIw)  { mVU_FMACa(mVU, recPass, 2, 4, false, opMINIw,  0);  }
mVUop(mVU_FTOI0)  { mVU_FTOIx(mX, NULL,                  opFTOI0);      }
mVUop(mVU_FTOI4)  { mVU_FTOIx(mX, mVU->glob.FTOI_4,        opFTOI4);      }
mVUop(mVU_FTOI12) { mVU_FTOIx(mX, mVU->glob.FTOI_12,       opFTOI12);     }
mVUop(mVU_FTOI15) { mVU_FTOIx(mX, mVU->glob.FTOI_15,       opFTOI15);     }
mVUop(mVU_ITOF0)  { mVU_ITOFx(mX, NULL,                  opITOF0);      }
mVUop(mVU_ITOF4)  { mVU_ITOFx(mX, mVU->glob.ITOF_4,        opITOF4);      }
mVUop(mVU_ITOF12) { mVU_ITOFx(mX, mVU->glob.ITOF_12,       opITOF12);     }
mVUop(mVU_ITOF15) { mVU_ITOFx(mX, mVU->glob.ITOF_15,       opITOF15);     }
mVUop(mVU_NOP)    { (void)mVU; (void)recPass; }
#undef AND_XYZW
#undef ADD_XYZW
#undef SHIFT_XYZW
