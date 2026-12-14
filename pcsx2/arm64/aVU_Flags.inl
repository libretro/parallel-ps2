/* SPDX-FileCopyrightText: 2026 isztld <https://isztld.com/>
 * SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
 * SPDX-License-Identifier: GPL-3.0+ */

#pragma once

/* ARM64 microVU recompiler — Status/Mac/Clip flag pipeline (Phase 7, task 7.5/7.6).
 *
 * ARM64 counterpart to pcsx2/x86/microVU_Flags.inl. Two kinds of code live here:
 * * Pure *analysis* (emitter-free): findFlagInst/sortFlag/sortFullFlag/
 * mVUstatusFlagOp/mVUsetFlags — these compute which of the 4 live flag
 * instances each instruction reads/writes for accurate block linking. They
 * operate only on the IR (microFlagCycles / mVUinfo) so they port verbatim.
 * * Emit helpers: mVUdivSet (FDIV flag merge into Status) and
 * mVUsetupFlags (shuffle the 4 Status instances into gprF0-3 + permute the
 * mac/clip flag arrays for the next block). x86 emit translations:
 * - xMOV(gpr, gpr)         -> armAsm->Mov  (W regs; same-reg movs are no-ops)
 * - xAND/xOR(gpr, imm/mem) -> And/Orr (+ armMoveAddressToReg+Ldr for memory)
 * - xMOVAPS(xmm, ptr128)   -> Ldr/Str of the .Q() view via armMoveAddressToReg
 * - xSHUF.PS(xmm,xmm,imm)  -> mVUshufflePS (aVU_IR.h; copy+Ins lane permute)
 *
 * DEFERRED to the Branch/Compile slice (they call mVUopU/mVUopL, i.e. the opcode
 * dispatch tables, which don't exist until the Upper/Lower emit task): the flag
 * read-scan _mVUflagPass / mVUflagPass / mVUsetFlagInfo and the shortBranch macro. */

/* Sets FDIV Flags at the proper time, from src: mVU->divFlag, or the
 * copy doSwapOp keeps when the pair's lower op is a new FDIV that ran
 * first (x86 likewise). */
static __fi void mVUdivSetFrom(mV, const u32* src)
{
	if (mVUinfo.doDivFlag)
	{
		a64_ldr(armAsm, gprT1, mvuAbsMem(mVU, src, 4));
		if (sFLAG.doFlag && !mVUinfo.divFlagDelay)
		{
			/* Q landed on this instruction after a stall, which also
			 * writes FMAC flags seen only four cycles on: every
			 * instance takes D/I now (x86 likewise) */
			int i;
			for (i = 0; i < 4; i++)
			{
				a64_and_imm(armAsm, getFlagReg(i), getFlagReg(i), 0xfff3ffff);
				a64_orr(armAsm, getFlagReg(i), getFlagReg(i), gprT1);
			}
			return;
		}
		if (!sFLAG.doFlag)
			a64_mov(armAsm, getFlagReg(sFLAG.write), getFlagReg(sFLAG.lastWrite));
		a64_and_imm(armAsm, getFlagReg(sFLAG.write), getFlagReg(sFLAG.write), 0xfff3ffff);
		a64_orr(armAsm, getFlagReg(sFLAG.write), getFlagReg(sFLAG.write), gprT1);
		if (sFLAG.doFlag && mVUinfo.divFlagDelay < 4)
		{
			/* Q lands before this instance is seen: the pair it lands
			 * by takes D/I into every instance (x86 likewise) */
			a64_str(armAsm, gprT1, mvuAbsMem(mVU, &mVU->divFlagLate, 4));
		}
	}
}

/* An earlier pair's D/I, whose Q lands by this one: into every status
 * instance, before this pair's reads (x86 likewise) */
static __fi void mVUdivSetLate(mV)
{
	if (mVUinfo.doDivFlagLate)
	{
		int i;
		a64_ldr(armAsm, gprT1, mvuAbsMem(mVU, &mVU->divFlagLate, 4));
		for (i = 0; i < 4; i++)
		{
			a64_and_imm(armAsm, getFlagReg(i), getFlagReg(i), 0xfff3ffff);
			a64_orr(armAsm, getFlagReg(i), getFlagReg(i), gprT1);
		}
	}
}
#define mVUdivSet(mV) mVUdivSetFrom(mVU, &mVU->divFlag)

/* Optimizes out unneeded status flag updates
 * This can safely be done when there is an FSSET opcode */
static __fi void mVUstatusFlagOp(mV)
{
	int curPC = iPC;
	int i = mVUcount;
	bool runLoop = true;

	if (sFLAG.doFlag)
	{
		sFLAG.doNonSticky = true;
	}
	else
	{
		for (; i > 0; i--)
		{
			incPC2(-2);
			if (sFLAG.doNonSticky)
			{
				runLoop = false;
				break;
			}
			else if (sFLAG.doFlag)
			{
				sFLAG.doNonSticky = true;
				break;
			}
		}
	}
	if (runLoop)
	{
		for (; i > 0; i--)
		{
			incPC2(-2);

			if (sFLAG.doNonSticky)
				break;

			sFLAG.doFlag = false;
		}
	}
	iPC = curPC;
	log_cb(RETRO_LOG_DEBUG, "microVU%d: FSSET Optimization\n", getIndex);
}

static int findFlagInst(int* fFlag, int cycles)
{
	int i;
	int j = 0, jValue = -1;
	for (i = 0; i < 4; i++)
	{
		if ((fFlag[i] <= cycles) && (fFlag[i] > jValue))
		{
			j = i;
			jValue = fFlag[i];
		}
	}
	return j;
}

/* Setup Last 4 instances of Status/Mac/Clip flags (needed for accurate block linking) */
static int sortFlag(int* fFlag, int* bFlag, int cycles)
{
	int i;
	int lFlag = -5;
	int x = 0;
	for (i = 0; i < 4; i++)
	{
		bFlag[i] = findFlagInst(fFlag, cycles);
		if (lFlag != bFlag[i])
			x++;
		lFlag = bFlag[i];
		cycles++;
	}
	return x; /* Returns the number of Valid Flag Instances */
}

static void sortFullFlag(int* fFlag, int* bFlag)
{
	int i;
	int m = mVUmax(mVUmax(fFlag[0], fFlag[1]), mVUmax(fFlag[2], fFlag[3]));
	for (i = 0; i < 4; i++)
	{
		int t = 3 - (m - fFlag[i]);
		bFlag[i] = (t < 0) ? 0 : t + 1;
	}
}

#define sFlagCond (sFLAG.doFlag || mVUlow.isFSSET || mVUinfo.doDivFlag)
#define sHackCond (mVUsFlagHack && !sFLAG.doNonSticky)

/* Note: Flag handling is 'very' complex, it requires full knowledge of how microVU recs work, so don't touch! */
static __fi void mVUsetFlags(mV, microFlagCycles* mFC)
{
	int i;
	int xS = 0, xM = 0, xC = 0;
	int lateCycle; /* when the last FMAC-and-div pair's Q lands, or -1 */
	u32 xCount;
	int endPC = iPC;
	u32 aCount = 0; /* Amount of instructions needed to get valid mac flag instances for block linking */
	/* bool writeProtect = false; */

	/* Ensure last ~4+ instructions update mac/status flags (if next block's first 4 instructions will read them) */
	for (i = mVUcount; i > 0; i--, aCount++)
	{
		if (sFLAG.doFlag)
		{

			if (__Mac)
			{
				mFLAG.doFlag = true;
				/* writeProtect = true; */
			}

			if (__Status)
			{
				sFLAG.doNonSticky = true;
				/* writeProtect = true; */
			}

			if (aCount >= 3)
			{
				break;
			}
		}
		incPC2(-2);
	}

	/* Status/Mac Flags Setup Code */

	for (i = 0; i < 4; i++)
	{
		mFC->xStatus[i] = i;
		mFC->xMac   [i] = i;
		mFC->xClip  [i] = i;
	}

	if (!(mVUpBlock->pState.needExactMatch & 1))
	{
		xS = (mVUpBlock->pState.flagInfo >> 2) & 3;
		mFC->xStatus[0] = -1;
		mFC->xStatus[1] = -1;
		mFC->xStatus[2] = -1;
		mFC->xStatus[3] = -1;
		mFC->xStatus[(xS - 1) & 3] = 0;
	}

	if (!(mVUpBlock->pState.needExactMatch & 2))
	{
		mFC->xMac[0] = -1;
		mFC->xMac[1] = -1;
		mFC->xMac[2] = -1;
		mFC->xMac[3] = -1;
	}

	if (!(mVUpBlock->pState.needExactMatch & 4))
	{
		xC = (mVUpBlock->pState.flagInfo >> 6) & 3;
		mFC->xClip[0] = -1;
		mFC->xClip[1] = -1;
		mFC->xClip[2] = -1;
		mFC->xClip[3] = -1;
		mFC->xClip[(xC - 1) & 3] = 0;
	}

	mFC->cycles = 0;
	lateCycle = -1;
	xCount = mVUcount; /* Backup count */
	iPC = mVUstartPC;
	for (mVUcount = 0; mVUcount < xCount; mVUcount++)
	{
		if (mVUlow.isFSSET && !noFlagOpts)
		{
			if (__Status) /* Don't Optimize out on the last ~4+ instructions */
			{
				if ((xCount - mVUcount) > aCount)
					mVUstatusFlagOp(mVU);
			}
			else
				mVUstatusFlagOp(mVU);
		}
		mFC->cycles += mVUstall;
		if (lateCycle >= 0 && mFC->cycles >= lateCycle)
		{
			mVUinfo.doDivFlagLate = 1;
			lateCycle = -1;
		}

		sFLAG.read = doSFlagInsts ? findFlagInst(mFC->xStatus, mFC->cycles) : 0;
		mFLAG.read = doMFlagInsts ? findFlagInst(mFC->xMac,    mFC->cycles) : 0;
		cFLAG.read = doCFlagInsts ? findFlagInst(mFC->xClip,   mFC->cycles) : 0;

		sFLAG.write = doSFlagInsts ? xS : 0;
		mFLAG.write = doMFlagInsts ? xM : 0;
		cFLAG.write = doCFlagInsts ? xC : 0;

		sFLAG.lastWrite = doSFlagInsts ? (xS - 1) & 3 : 0;
		mFLAG.lastWrite = doMFlagInsts ? (xM - 1) & 3 : 0;
		cFLAG.lastWrite = doCFlagInsts ? (xC - 1) & 3 : 0;

		if (sHackCond)
		{
			sFLAG.doFlag = false;
		}

		if (sFLAG.doFlag)
		{
			if (noFlagOpts)
			{
				sFLAG.doNonSticky = true;
				mFLAG.doFlag = true;
			}
		}

		if (sFlagCond)
		{
			/* an instance that only carries the div flag is seen
			 * when Q is: divFlagDelay cycles on */
			mFC->xStatus[xS] = mFC->cycles + ((mVUinfo.doDivFlag && !sFLAG.doFlag && !mVUlow.isFSSET) ? mVUinfo.divFlagDelay : 4);
			/* carrying FMAC flags too: the pair Q lands by takes D/I (x86 likewise) */
			if (mVUinfo.doDivFlag && sFLAG.doFlag && mVUinfo.divFlagDelay > 0 && mVUinfo.divFlagDelay < 4)
				lateCycle = mFC->cycles + mVUinfo.divFlagDelay;
			xS = (xS + 1) & 3;
		}

		if (mFLAG.doFlag)
		{
			mFC->xMac[xM] = mFC->cycles + 4;
			xM = (xM + 1) & 3;
		}

		if (cFLAG.doFlag)
		{
			mFC->xClip[xC] = mFC->cycles + 4;
			xC = (xC + 1) & 3;
		}

		mFC->cycles++;
		incPC2(2);
	}

	mVUregs.flagInfo |= ((__Status) ? 0 : (xS << 2));
	mVUregs.flagInfo |= /*((__Mac||1) ? 0 :*/ (xM << 4)/*)*/; /* TODO: Optimise this? Might help with number of blocks. */
	mVUregs.flagInfo |= ((__Clip)   ? 0 : (xC << 6));
	iPC = endPC;
}

#define getFlagReg2(x) ((bStatus[0] == x) ? getFlagReg(x) : gprT1)
#define getFlagReg3(x) ((gFlag == x) ? gprT1 : getFlagReg(x))
#define getFlagReg4(x) ((gFlag == x) ? gprT1 : gprT2)
#define shuffleMac     ((bMac[3] << 6) | (bMac[2] << 4) | (bMac[1] << 2) | bMac[0])
#define shuffleClip    ((bClip[3] << 6) | (bClip[2] << 4) | (bClip[1] << 2) | bClip[0])

/* Recompiles Code for Proper Flags on Block Linkings */
static __fi void mVUsetupFlags(mV, microFlagCycles* mFC)
{
	bool pf;

	if (mVUregs.flagInfo & 1)
	{
		if (mVUregs.needExactMatch)
			log_cb(RETRO_LOG_ERROR, "mVU ERROR!!!\n");
	}

	pf = false; /* Print Flag Info */
	if (pf)
		log_cb(RETRO_LOG_DEBUG, "mVU%d - [#%d][sPC=%04x][bPC=%04x][mVUBranch=%d][branch=%d]\n",
			mVU->index, mVU->prog.cur->idx, mVUstartPC / 2 * 8, xPC, mVUbranch, mVUlow.branch);

	if (doSFlagInsts && __Status)
	{
		int bStatus[4];
		int sortRegs;
		if (pf)
			log_cb(RETRO_LOG_DEBUG, "mVU%d - Status Flag\n", mVU->index);
		sortRegs = sortFlag(mFC->xStatus, bStatus, mFC->cycles);
		/* DevCon::Status("sortRegs = %d", params sortRegs);
		 * Note: Emitter will optimize out mov(reg1, reg1) cases... */
		if (sortRegs == 1)
		{
			a64_mov(armAsm, gprF0, getFlagReg(bStatus[0]));
			a64_mov(armAsm, gprF1, getFlagReg(bStatus[1]));
			a64_mov(armAsm, gprF2, getFlagReg(bStatus[2]));
			a64_mov(armAsm, gprF3, getFlagReg(bStatus[3]));
		}
		else if (sortRegs == 2)
		{
			a64_mov(armAsm, gprT1, getFlagReg (bStatus[3]));
			a64_mov(armAsm, gprF0, getFlagReg (bStatus[0]));
			a64_mov(armAsm, gprF1, getFlagReg2(bStatus[1]));
			a64_mov(armAsm, gprF2, getFlagReg2(bStatus[2]));
			a64_mov(armAsm, gprF3, gprT1);
		}
		else if (sortRegs == 3)
		{
			int gFlag = (bStatus[0] == bStatus[1]) ? bStatus[2] : bStatus[1];
			a64_mov(armAsm, gprT1, getFlagReg (gFlag));
			a64_mov(armAsm, gprT2, getFlagReg (bStatus[3]));
			a64_mov(armAsm, gprF0, getFlagReg (bStatus[0]));
			a64_mov(armAsm, gprF1, getFlagReg3(bStatus[1]));
			a64_mov(armAsm, gprF2, getFlagReg4(bStatus[2]));
			a64_mov(armAsm, gprF3, gprT2);
		}
		else
		{
			const a64r temp3 = mVUra_allocGPR(mVU->regAlloc, -1, -1, false, false);
			a64_mov(armAsm, gprT1, getFlagReg(bStatus[0]));
			a64_mov(armAsm, gprT2, getFlagReg(bStatus[1]));
			a64_mov(armAsm, temp3, getFlagReg(bStatus[2]));
			a64_mov(armAsm, gprF3, getFlagReg(bStatus[3]));
			a64_mov(armAsm, gprF0, gprT1);
			a64_mov(armAsm, gprF1, gprT2);
			a64_mov(armAsm, gprF2, temp3);
			mVUra_clearNeeded(mVU->regAlloc, temp3);
		}
	}

	if (doMFlagInsts && __Mac)
	{
		int bMac[4];
		a64_mem mac_mem;
		if (pf)
			log_cb(RETRO_LOG_DEBUG, "mVU%d - Mac Flag\n", mVU->index);
		sortFlag(mFC->xMac, bMac, mFC->cycles);
		mac_mem = mvuAbsMem(mVU, &mVU->macFlag[0], 16);
		a64_ldr(armAsm, a64_as(xmmT1, A64K_Q), mac_mem);
		mVUshufflePS(xmmT1, xmmT1, shuffleMac);
		a64_str(armAsm, a64_as(xmmT1, A64K_Q), mac_mem);
	}

	if (doCFlagInsts && __Clip)
	{
		int bClip[4];
		a64_mem clip_mem;
		if (pf)
			log_cb(RETRO_LOG_DEBUG, "mVU%d - Clip Flag\n", mVU->index);
		sortFlag(mFC->xClip, bClip, mFC->cycles);
		clip_mem = mvuAbsMem(mVU, &mVU->clipFlag[0], 16);
		a64_ldr(armAsm, a64_as(xmmT2, A64K_Q), clip_mem);
		mVUshufflePS(xmmT2, xmmT2, shuffleClip);
		a64_str(armAsm, a64_as(xmmT2, A64K_Q), clip_mem);
	}
}

/* ------------------------------------------------------------------
 * Flag read-scan (arch-neutral — calls mVUopU/mVUopL in pass4 flag mode)
 * ------------------------------------------------------------------
 * Ported verbatim from microVU_Flags.inl. These scan the *next* block's first ~4
 * instructions to decide whether the current block must produce exact flag values.
 * They make no emitter calls; mVUopU(mVU,3)/mVUopL(mVU,3) run the pass4 analysis on
 * the opcode tables (aVU_Tables.inl), so they could only port once those existed. */

#define shortBranch() \
	{ \
		if ((branch == 3) || (branch == 4)) /*Branches*/ \
		{ \
			_mVUflagPass(mVU, aBranchAddr, sCount + found, found, v); \
			if (branch == 3) /*Non-conditional Branch*/ \
				break; \
			branch = 0; \
		} \
		else if (branch == 5) /*JR/JARL*/ \
		{ \
			if (sCount + found < 4) \
				mVUregs.needExactMatch |= 7; \
			break; \
		} \
		else /*E-Bit End*/ \
			break; \
	}

/* Visited-PC set for the _mVUflagPass recursion guard, as the x86 rec's:
 * one buffer per VU, one u32 per 8-byte instruction slot, so it never
 * allocates. VU0 and VU1 may compile at once on different threads. */
static u32 mVUflagVisitedPC[2][0x4000 / 8];

typedef struct mVUflagVisited
{
	u32* pc;
	u32  count;
} mVUflagVisited;

/* Scan through instructions and check if flags are read (FSxxx, FMxxx, FCxxx opcodes) */
static void _mVUflagPass(mV, u32 startPC, u32 sCount, u32 found, mVUflagVisited* v)
{
	u32 i;
	int oldPC;
	int oldBranch;
	int aBranchAddr = 0;
	int branch;

	for (i = 0; i < v->count; i++)
	{
		if (v->pc[i] == startPC)
			return; /* Prevent infinite recursion */
	}
	v->pc[v->count++] = startPC;

	oldPC = iPC;
	oldBranch = mVUbranch;
	iPC = startPC / 4;
	mVUbranch = 0;
	for (branch = 0; sCount < 4; sCount += found)
	{
		mVUregs.needExactMatch &= 7;
		incPC(1);
		mVUopU(mVU, 3);
		found |= (mVUregs.needExactMatch & 8) >> 3;
		mVUregs.needExactMatch &= 7;
		if (curI & _Ebit_)
		{
			branch = 1;
		}
		if (curI & _Tbit_)
		{
			branch = 6;
		}
		if ((curI & _Dbit_) && doDBitHandling)
		{
			branch = 6;
		}
		if (!(curI & _Ibit_))
		{
			incPC(-1);
			mVUopL(mVU, 3);
			incPC(1);
		}

		if (branch >= 2)
		{
			shortBranch();
		}
		else if (branch == 1)
		{
			branch = 2;
		}
		if (mVUbranch)
		{
			branch = ((mVUbranch > 8) ? (5) : ((mVUbranch < 3) ? 3 : 4));
			incPC(-1);
			aBranchAddr = branchAddr(mVU);
			incPC(1);
			mVUbranch = 0;
		}
		incPC(1);
		if ((mVUregs.needExactMatch & 7) == 7)
			break;
	}
	iPC = oldPC;
	mVUbranch = oldBranch;
	mVUregs.needExactMatch &= 7;
	setCode();
}

static void mVUflagPass(mV, u32 startPC, u32 sCount, u32 found)
{
	mVUflagVisited v;
	v.pc    = mVUflagVisitedPC[mVU->index & 1];
	v.count = 0;
	_mVUflagPass(mVU, startPC, sCount, found, &v);
}

/* Checks if the first ~4 instructions of a block will read flags */
static void mVUsetFlagInfo(mV)
{
	if (noFlagOpts)
	{
		mVUregs.needExactMatch = 0x7;
		mVUregs.flagInfo = 0x0;
		return;
	}
	if (mVUbranch <= 2) /* B/BAL */
	{
		incPC(-1);
		mVUflagPass(mVU, branchAddr(mVU), 0, 0);
		incPC(1);

		mVUregs.needExactMatch &= 0x7;
	}
	else if (mVUbranch <= 8) /* Conditional Branch */
	{
		int backupFlagInfo;
		incPC(-1); /* Branch Taken */
		mVUflagPass(mVU, branchAddr(mVU), 0, 0);
		backupFlagInfo = mVUregs.needExactMatch;
		mVUregs.needExactMatch = 0;

		incPC(4); /* Branch Not Taken */
		mVUflagPass(mVU, xPC, 0, 0);
		incPC(-3);

		mVUregs.needExactMatch |= backupFlagInfo;
		mVUregs.needExactMatch &= 0x7;
	}
	else /* JR/JALR */
	{
		if (!doConstProp || !mVUlow.constJump.isValid)
		{
			mVUregs.needExactMatch |= 0x7;
		}
		else
		{
			mVUflagPass(mVU, (mVUlow.constJump.regValue * 8) & (mVU->microMemSize - 8), 0, 0);
		}
		mVUregs.needExactMatch &= 0x7;
	}
}
