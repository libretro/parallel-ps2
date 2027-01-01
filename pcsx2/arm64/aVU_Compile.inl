/* SPDX-FileCopyrightText: 2026 isztld <https://isztld.com/>
 * SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
 * SPDX-License-Identifier: GPL-3.0+ */

#pragma once

/* ARM64 microVU — emit-coupled compile-driver helpers (Phase 7, Tables/Compile
 * big-bang). AArch64 port of the emit half of pcsx2/x86/microVU_Compile.inl.
 *
 * The arch-neutral helpers from microVU_Compile.inl (mVUsetupRange/mVUincCycles/
 * mVUsetCycles/mVUoptimizePipeState/cmpVFregs/startLoop/mVUinitFirstPass/
 * mVUcheckBadOp/branchWarning/eBitPass1/eBitWarning/mVUcheckIsSame) are already in
 * aVU.c (tasks 7.3/7.4). This file holds the pieces that emit code:
 * * the per-instruction executors (doUpperOp/doLowerOp/doSwapOp/doIbit/
 * mVUexecuteInstruction);
 * * D/T-bit early-exit emitters (mVUDoDBit/mVUDoTBit);
 * * cycle-test early exit (mVUtestCycles);
 * * the register preloader (mvuPreloadRegisters) + debug/bad-op emitters.
 *
 * mVUcompile itself + the block entry points (mVUentryGet/mVUblockFetch/
 * mVUcompileJIT) and the branch drivers (aVU_Branch.inl) are the cross-referencing
 * core and come in the next slice. Until then mVUcompileEmitCheck (in aVU.c)
 * odr-uses the static helpers here so their emitter bodies compile. */

/* ------------------------------------------------------------------
 * Messages Called at Execution Time...
 * ------------------------------------------------------------------ */
static INLINE void mVUbadOp0  (u32 prog, u32 pc) { log_cb(RETRO_LOG_ERROR, "microVU0 Warning: Exiting... Block contains an illegal opcode. [%04x] [%03d]\n", pc, prog); }
static INLINE void mVUbadOp1  (u32 prog, u32 pc) { log_cb(RETRO_LOG_ERROR, "microVU1 Warning: Exiting... Block contains an illegal opcode. [%04x] [%03d]\n", pc, prog); }
static INLINE void mVUprintPC1(u32 pc) { log_cb(RETRO_LOG_INFO, "Block Start PC = 0x%04x\n", pc); }
static INLINE void mVUprintPC2(u32 pc) { log_cb(RETRO_LOG_INFO, "Block End PC   = 0x%04x\n", pc); }

/* ------------------------------------------------------------------
 * Execute VU Opcode/Instruction (Upper and Lower)
 * ------------------------------------------------------------------ */

static __ri void doUpperOp(mV)
{
	mVUopU(mVU, 1);
	mVUdivSet(mVU);
}
/* Block-local VI constant tracking, the arm64 twin of the x86
 * tracker: rooted at vi00 and immediates only, so compiled blocks
 * stay correct across executions with different entry registers;
 * any VI writer outside the whitelist invalidates its destination
 * via the analysis field. Runs right after each lower op emits. */
static void mVUtrackVIConst(microVU* mVU)
{
	const u32 wreg = mVUlow.VI_write.reg;
	u32 op, valid = 0, value = 0;
	if (!doViConstProp || !wreg || wreg >= 16)
		return;
	#define vicKnown(r) ((r) == 0 || mVUconstReg[r].isValid)
	#define vicVal(r)   ((r) == 0 ? 0u : mVUconstReg[r].regValue)
	op = (mVU->code >> 25) & 0x7f;
	if (op == 0x08 && vicKnown(_Is_))      { valid = 1; value = (u16)(vicVal(_Is_) + _Imm15_); } /* IADDIU */
	else if (op == 0x09 && vicKnown(_Is_)) { valid = 1; value = (u16)(vicVal(_Is_) - _Imm15_); } /* ISUBIU */
	else if (op == 0x40)
	{
		const u32 l = mVU->code & 0x3f;
		if      (l == 0x32 && vicKnown(_Is_))                   { valid = 1; value = (u16)(vicVal(_Is_) + _Imm5_); }       /* IADDI */
		else if (l == 0x30 && vicKnown(_Is_) && vicKnown(_It_)) { valid = 1; value = (u16)(vicVal(_Is_) + vicVal(_It_)); } /* IADD  */
		else if (l == 0x31 && vicKnown(_Is_) && vicKnown(_It_)) { valid = 1; value = (u16)(vicVal(_Is_) - vicVal(_It_)); } /* ISUB  */
		else if (l == 0x34 && vicKnown(_Is_) && vicKnown(_It_)) { valid = 1; value = (u16)(vicVal(_Is_) & vicVal(_It_)); } /* IAND  */
		else if (l == 0x35 && vicKnown(_Is_) && vicKnown(_It_)) { valid = 1; value = (u16)(vicVal(_Is_) | vicVal(_It_)); } /* IOR   */
		else if (l >= 0x3c && ((mVU->code >> 6) & 0x1f) == 0x0d && vicKnown(wreg))
		{
			/* LQI/SQI post-increment, LQD/SQD pre-decrement: a known
			 * register stays known through the adjustment, folding
			 * every link of an unrolled streaming chain. */
			valid = 1;
			value = (u16)(vicVal(wreg) + ((l <= 0x3d) ? 1 : -1));
		}
	}
	mVUconstReg[wreg].isValid  = valid;
	mVUconstReg[wreg].regValue = value;
	#undef vicKnown
	#undef vicVal
}

static __ri void doLowerOp(mV)
{
	incPC(-1);
	mVUopL(mVU, 1);
	mVUtrackVIConst(mVU);
	incPC(1);
}
static __ri void flushRegs(mV)
{
	if (!doRegAlloc)
		mVUra_flushAll(mVU->regAlloc, true);
}

static void doIbit(mV)
{
	if (mVUup.iBit)
	{
		incPC(-1);
		mVUra_clearRegVF(mVU->regAlloc, 33);
		if (EmuConfig.Gamefixes.IbitHack)
		{
			mvuLdr32(mVU, gprT1, &curI);
			mvuStr32(mVU, &vuRegs[mVU->index].VI[REG_I], gprT1);
		}
		else
		{
			u32 tempI;
			/* Clamped for the default path's host float, where an
			 * exponent-255 I would be an infinity or a NaN. Under exact
			 * multiply and accurate add/sub every op reading I takes it
			 * as the console does, so I is stored as loaded there, as
			 * the interpreter has it and the EE reads it (CFC2 vi21). */
			if (CHECK_VU_OVERFLOW(mVU->index) && ((curI & 0x7fffffff) >= 0x7f800000)
				&& !(CHECK_VU_EXACTMUL && CHECK_VU_ACC_ADDSUB))
			{
				log_cb(RETRO_LOG_DEBUG, "microVU%d: Clamping I Reg\n", mVU->index);
				tempI = (0x80000000 & curI) | 0x7f7fffff; /* Clamp I Reg */
			}
			else
				tempI = curI;

			mvuStrImm32(mVU, &vuRegs[mVU->index].VI[REG_I], tempI, gprT1);
		}
		incPC(1);
	}
}

/* A swapped pair runs its lower op first: if that is a new FDIV, it
 * replaces divFlag before the pair's flag transfer reads it; keep the
 * landing one aside (x86 likewise). */
static __fi void mVUdivHold(mV)
{
	if (mVUinfo.doDivFlag)
	{
		a64_ldr(armAsm, gprT1, mvuAbsMem(mVU, &mVU->divFlag, 4));
		a64_str(armAsm, gprT1, mvuAbsMem(mVU, &mVU->divFlagHeld, 4));
	}
}

static void doSwapOp(mV)
{
	if (mVUinfo.backupVF && !mVUlow.noWriteVF)
	{
		a64r t1;
		a64r t2;
		a64r t3;
		a64r t4;
		log_cb(RETRO_LOG_DEBUG, "microVU%d: Backing Up VF Reg [%04x]\n", getIndex, xPC);

		/* Allocate t1 first for better chance of reg-alloc */
		t1 = mVUra_allocReg(mVU->regAlloc, mVUlow.VF_write.reg, -1, 0, true);
		t2 = mVUra_allocReg(mVU->regAlloc, -1, -1, 0, true);
		a64_mov(armAsm, a64_as(t2, A64K_16B), a64_as(t1, A64K_16B)); /* Backup VF reg */
		mVUra_clearNeeded(mVU->regAlloc, t1);

		mVUdivHold(mVU);
		mVUopL(mVU, 1);
		mVUtrackVIConst(mVU);

		t3 = mVUra_allocReg(mVU->regAlloc, mVUlow.VF_write.reg, mVUlow.VF_write.reg, 0xf, false);
		a64_eor(armAsm, a64_as(t2, A64K_16B), a64_as(t2, A64K_16B), a64_as(t3, A64K_16B)); /* Swap new and old values of the register */
		a64_eor(armAsm, a64_as(t3, A64K_16B), a64_as(t3, A64K_16B), a64_as(t2, A64K_16B)); /* Uses xor swap trick... */
		a64_eor(armAsm, a64_as(t2, A64K_16B), a64_as(t2, A64K_16B), a64_as(t3, A64K_16B));
		mVUra_clearNeeded(mVU->regAlloc, t3);

		incPC(1);
		mVUopU(mVU, 1);
		mVUdivSetFrom(mVU, &mVU->divFlagHeld);

		t4 = mVUra_allocReg(mVU->regAlloc, -1, mVUlow.VF_write.reg, 0xf, true);
		a64_mov(armAsm, a64_as(t4, A64K_16B), a64_as(t2, A64K_16B));
		mVUra_clearNeeded(mVU->regAlloc, t4);
		mVUra_clearNeeded(mVU->regAlloc, t2);
	}
	else
	{
		mVUdivHold(mVU);
		mVUopL(mVU, 1);
		mVUtrackVIConst(mVU);
		incPC(1);
		flushRegs(mVU);
		mVUopU(mVU, 1);
		mVUdivSetFrom(mVU, &mVU->divFlagHeld);
	}
}

static void mVUexecuteInstruction(mV)
{
	mVUdivSetLate(mVU);
	if (mVUlow.isNOP)
	{
		incPC(1);
		doUpperOp(mVU);
		flushRegs(mVU);
		doIbit(mVU);
	}
	else if (!mVUinfo.swapOps)
	{
		incPC(1);
		doUpperOp(mVU);
		flushRegs(mVU);
		doLowerOp(mVU);
	}
	else
	{
		doSwapOp(mVU);
	}

	flushRegs(mVU);
}

/* ------------------------------------------------------------------
 * Warnings / Errors / Illegal Instructions
 * ------------------------------------------------------------------ */

/* Prints msg when exiting block early if 1st op was a bad opcode (Dawn of Mana Level 2) */
static __fi void handleBadOp(mV, int count)
{
#ifdef PCSX2_DEVBUILD
	if (mVUinfo.isBadOp)
	{
		mVUbackupRegs(mVU, true, false);
		a64_mov_imm(armAsm, RWARG1, mVU->prog.cur->idx);
		a64_mov_imm(armAsm, RWARG2, xPC);
		armEmitCall(((const void*)(isVU1 ? mVUbadOp1 : mVUbadOp0)));
		mVUrestoreRegs(mVU, true, false);
	}
#endif
	(void)count;
}

/* Prints Start/End PC of blocks executed, for debugging... */
static void mVUdebugPrintBlocks(microVU* mVU, bool isEndPC)
{
	if (mVUdebugNow)
	{
		mVUbackupRegs(mVU, true, false);
		a64_mov_imm(armAsm, RWARG1, xPC);
		armEmitCall(((const void*)(isEndPC ? mVUprintPC2 : mVUprintPC1)));
		mVUrestoreRegs(mVU, true, false);
	}
}

/* ------------------------------------------------------------------
 * Cycle test / D-bit / T-bit early exits
 * ------------------------------------------------------------------ */

static void mVUDoDBit(microVU* mVU, microFlagCycles* mFC)
{
	a64_label eJMP = A64_LABEL_INIT;
	if (mVU->index && THREAD_VU1)
		mvuLdr32(mVU, gprT1, &vu1Thread.vuFBRST);
	else
		mvuLdr32(mVU, gprT1, &vuRegs[0].VI[REG_FBRST].UL);
	a64_tst_imm(armAsm, gprT1, (isVU1 ? 0x400 : 0x4));
	a64_b_cond(armAsm, &eJMP, A64_EQ);
	if (!isVU1 || !THREAD_VU1)
	{
		mvuMemOrImm32(mVU, &vuRegs[0].VI[REG_VPU_STAT].UL, (isVU1 ? 0x200 : 0x2), gprT1);
		mvuMemOrImm32(mVU, &vuRegs[mVU->index].flags, VUFLAG_INTCINTERRUPT, gprT1);
	}
	incPC(1);
	mVUDTendProgram(mVU, mFC, 1);
	incPC(-1);
	a64_bind(armAsm, &eJMP);
}

static void mVUDoTBit(microVU* mVU, microFlagCycles* mFC)
{
	a64_label eJMP = A64_LABEL_INIT;
	if (mVU->index && THREAD_VU1)
		mvuLdr32(mVU, gprT1, &vu1Thread.vuFBRST);
	else
		mvuLdr32(mVU, gprT1, &vuRegs[0].VI[REG_FBRST].UL);
	a64_tst_imm(armAsm, gprT1, (isVU1 ? 0x800 : 0x8));
	a64_b_cond(armAsm, &eJMP, A64_EQ);
	if (!isVU1 || !THREAD_VU1)
	{
		mvuMemOrImm32(mVU, &vuRegs[0].VI[REG_VPU_STAT].UL, (isVU1 ? 0x400 : 0x4), gprT1);
		mvuMemOrImm32(mVU, &vuRegs[mVU->index].flags, VUFLAG_INTCINTERRUPT, gprT1);
	}
	incPC(1);
	mVUDTendProgram(mVU, mFC, 1);
	incPC(-1);

	a64_bind(armAsm, &eJMP);
}

static void mVUSaveFlags(microVU* mVU, microFlagCycles* mFC, microFlagCycles* mFCBackup)
{
	memcpy(mFCBackup, mFC, sizeof(microFlagCycles));
	mVUsetFlags(mVU, mFCBackup); /* Sets Up Flag instances */
}

/* Test cycles to see if we need to exit-early... */
static void mVUtestCycles(microVU* mVU, microFlagCycles* mFC)
{
	a64_label skip = A64_LABEL_INIT;
	a64_mem cycles_mem;
	iPC = mVUstartPC;

	/* If the VUSyncHack is on, we want the VU to run behind, to avoid conditions where the VU is sped up. */
	if (isVU0 && EmuConfig.Speedhacks.EECycleRate != 0 && (!EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Speedhacks.EECycleRate < 0))
	{
		switch (mVUmin(((int)(EmuConfig.Speedhacks.EECycleRate)), ((int)(mVUcycles))))
		{
			case -3: /* 50% */
				mVUcycles *= 2.0f;
				break;
			case -2: /* 60% */
				mVUcycles *= 1.6666667f;
				break;
			case -1: /* 75% */
				mVUcycles *= 1.3333333f;
				break;
			case 1: /* 130% */
				mVUcycles /= 1.3f;
				break;
			case 2: /* 180% */
				mVUcycles /= 1.8f;
				break;
			case 3: /* 300% */
				mVUcycles /= 3.0f;
				break;
			default:
				break;
		}
	}

	mvuLdr32(mVU, gprT1, &mVU->cycles);
	if (EmuConfig.Gamefixes.VUSyncHack)
		a64_subs_imm(armAsm, a64_asw(gprT1), a64_asw(gprT1), mVUcycles); /* Running behind, make sure we have time to run the block */
	else
		a64_subs_imm(armAsm, a64_asw(gprT1), a64_asw(gprT1), 1); /* Running ahead, make sure cycles left are above 0 */

	a64_b_cond(armAsm, &skip, A64_PL); /* jump if result >= 0 (x86 xForwardJNS32) */

	armMoveAddressToReg(RXARG1, &mVUpBlock->pState);
	armEmitCall(mVU->copyPLState);

	if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
		mvuStrImm32(mVU, &vuRegs[mVU->index].nextBlockCycles, mVUcycles, gprT1);
	mVUendProgram(mVU, mFC, 0);

	a64_bind(armAsm, &skip);

	/* xSUB(ptr32[&mVU->cycles], mVUcycles) */
	cycles_mem = mvuAbsMem(mVU, &mVU->cycles, 4);
	a64_ldr(armAsm, a64_asw(gprT1), cycles_mem);
	a64_sub_imm(armAsm, a64_asw(gprT1), a64_asw(gprT1), mVUcycles);
	a64_str(armAsm, a64_asw(gprT1), cycles_mem);
}

/* ------------------------------------------------------------------
 * Register preloader (front-loads VF/VI regs likely used in the block)
 * ------------------------------------------------------------------ */
/* the preloader's running state, which its two loaders update */
typedef struct mvuPreloadState
{
	u32 vfs_loaded;
	u32 vis_loaded;
	int free_regs;
	int free_gprs;
	microVU* mVU;
} mvuPreloadState;

#define REQUIRED_FREE_XMMS 3 /* some space for temps */
#define REQUIRED_FREE_GPRS 1 /* some space for temps */

static void mvuPreloadVF(mvuPreloadState* p, u8 reg)
{
	if (p->free_regs <= REQUIRED_FREE_XMMS || reg == 0 || (p->vfs_loaded & (1u << reg)) != 0)
		return;

	mVUra_clearNeeded(p->mVU->regAlloc, mVUra_allocReg(p->mVU->regAlloc, reg, -1, 0, true));
	p->vfs_loaded |= (1u << reg);
	p->free_regs--;
}

static void mvuPreloadVI(mvuPreloadState* p, u8 reg)
{
	if (p->free_gprs <= REQUIRED_FREE_GPRS || reg == 0 || (p->vis_loaded & (1u << reg)) != 0)
		return;

	mVUra_clearNeeded(p->mVU->regAlloc, mVUra_allocGPR(p->mVU->regAlloc, reg, -1, false, false));
	p->vis_loaded |= (1u << reg);
	p->free_gprs--;
}

static void mvuPreloadRegisters(microVU* mVU, u32 endCount)
{
	int reg;
	u32 x;
	u32 orig_pc, orig_code;
	mvuPreloadState ps;

	ps.mVU = mVU;
	ps.vfs_loaded = 0;
	ps.vis_loaded = 0;

	for (reg = 0; reg < mVUra_getXmmCount(mVU->regAlloc); reg++)
	{
		const int vf = mVUra_getRegVF(mVU->regAlloc, reg);
		if (vf >= 0)
			ps.vfs_loaded |= (1u << vf);
	}

	for (reg = 0; reg < mVUra_getGPRCount(mVU->regAlloc); reg++)
	{
		const int vi = mVUra_getRegVI(mVU->regAlloc, reg);
		if (vi >= 0)
			ps.vis_loaded |= (1u << vi);
	}

	orig_pc = iPC;
	orig_code = mVU->code;
	ps.free_regs = mVUra_getFreeXmmCount(mVU->regAlloc);
	ps.free_gprs = mVUra_getFreeGPRCount(mVU->regAlloc);

	for (x = 0; x < endCount && (ps.free_regs >= REQUIRED_FREE_XMMS || ps.free_gprs >= REQUIRED_FREE_GPRS); x++)
	{
		const microOp* info;
		const microVFreg* uvfr;
		const microVFreg* lvfr;
		u32 i;
		incPC(1);

		info = &mVUinfo;
		if (info->doXGKICK)
			break;

		for (i = 0; i < 2; i++)
		{
			mvuPreloadVF(&ps, info->uOp.VF_read[i].reg);
			mvuPreloadVF(&ps, info->lOp.VF_read[i].reg);
			if (info->lOp.VI_read[i].used)
				mvuPreloadVI(&ps, info->lOp.VI_read[i].reg);
		}

		uvfr = &(info->uOp.VF_write);
		if (uvfr->reg != 0 && (!uvfr->x || !uvfr->y || !uvfr->z || !uvfr->w))
		{
			/* not writing entire vector */
			mvuPreloadVF(&ps, uvfr->reg);
		}

		lvfr = &(info->lOp.VF_write);
		if (lvfr->reg != 0 && (!lvfr->x || !lvfr->y || !lvfr->z || !lvfr->w))
		{
			/* not writing entire vector */
			mvuPreloadVF(&ps, lvfr->reg);
		}

		if (info->lOp.branch)
			break;
	}

	iPC = orig_pc;
	mVU->code = orig_code;
}

/* ------------------------------------------------------------------
 * Recompiler core (mVUcompile + block entry points)
 * ------------------------------------------------------------------
 * NOTE: mVUcompile does NOT open its own armAsm session — the per-block emit
 * session (armSetAsmPtr/armStartBlock/armEndBlock + icache flush) is owned by the
 * outermost callers (mVUexecute / mVUcompileJIT), so the recursive mVUcompile /
 * normBranchCompile / condBranch calls all append into the one open stream, just
 * like x86's single global x86Ptr cursor. x86 `x86Ptr` -> armGetCurrentCodePointer(). */

#include "../microVU/microVU_Kick.inl"

static void* mVUcompile(microVU* mVU, u32 startPC, uptr pState)
{
	int has_kick = 0;
	u8* thisPtr;
	u32 endCount;
	int branch;
	u32 x = 0;
	microFlagCycles mFC;
	thisPtr = armGetCurrentCodePointer();
	endCount = (((microRegInfo*)pState)->blockType) ? 1 : (mVU->microMemSize / 8);

	/* First Pass */
	iPC = startPC / 4;
	mVUsetupRange(mVU, startPC, 1); /* Setup Program Bounds/Range */
	mVUra_reset(mVU->regAlloc); /* Reset regAlloc */
	mVUinitFirstPass(mVU, pState, thisPtr);
	mVUbranch = 0;
	for (branch = 0; mVUcount < endCount;)
	{
		incPC(1);
		startLoop(mVU);
		mVUincCycles(mVU, 1);
		mVUopU(mVU, 0);
		mVUcheckBadOp(mVU);
		if (curI & _Ebit_)
		{
			eBitPass1(mVU, &branch);
			/* vuRegs[0] end of program MAC results can be read by COP2, so best to make sure the last instance is valid */
			if (isVU0)
				mVUregs.needExactMatch |= 7;
		}

		if ((curI & _Mbit_) && isVU0)
		{
			if (xPC > 0)
			{
				incPC(-2);
				if (!(curI & _Mbit_)) /* If the last instruction was also M-Bit we don't need to sync again */
				{
					incPC(2);
					mVUup.mBit = true;
				}
				else
					incPC(2);
			}
			else
				mVUup.mBit = true;
		}

		if (curI & _Ibit_)
		{
			mVUlow.isNOP = true;
			mVUup.iBit = true;
			if (EmuConfig.Gamefixes.IbitHack)
			{
				mVUsetupRange(mVU, xPC, false);
				if (branch < 2)
					mVUsetupRange(mVU, xPC + 4, true);
			}
		}
		else
		{
			incPC(-1);
			if (EmuConfig.Gamefixes.IbitHack)
			{
				/* Ignore IADDI, IADDIU and ISUBU, ILW, ISW, LQ, SQ. */
				const u32 upper = (mVU->code >> 25);
				if (upper == 0x1 || upper == 0x0 || upper == 0x4 || upper == 0x5 || upper == 0x8 || upper == 0x9 || (upper == 0x40 && (mVU->code & 0x3F) == 0x32))
				{
					incPC(1);
					mVUsetupRange(mVU, xPC, false);
					if (branch < 2)
						mVUsetupRange(mVU, xPC + 2, true);
					incPC(-1);
				}
			}
			mVUopL(mVU, 0);
			incPC(1);
		}
		if (curI & _Dbit_)
		{
			mVUup.dBit = true;
		}
		if (curI & _Tbit_)
		{
			mVUup.tBit = true;
		}
		mVUsetCycles(mVU);
		/* Update XGKick information */
		if (!mVUlow.isKick)
		{
			mVUregs.xgkickcycles += 1 + mVUstall;
			if (mVUlow.isMemWrite)
			{
				mVUlow.kickcycles = mVUregs.xgkickcycles;
				mVUregs.xgkickcycles = 0;
			}
		}
		else
		{
			has_kick = 1;
			mVUregs.xgkickcycles = 1;
			mVUlow.kickcycles = 0;
		}

		mVUinfo.readQ = mVU->q;
		mVUinfo.writeQ = !mVU->q;
		mVUinfo.readP = mVU->p && isVU1;
		mVUinfo.writeP = !mVU->p && isVU1;
		mVUcount++;

		if (branch >= 2)
		{
			mVUinfo.isEOB = true;

			if (branch == 3)
			{
				mVUinfo.isBdelay = true;
			}

			branchWarning(mVU);
			if (mVUregs.xgkickcycles)
			{
				mVUlow.kickcycles = mVUregs.xgkickcycles;
				mVUregs.xgkickcycles = 0;
			}
			break;
		}
		else if (branch == 1)
		{
			branch = 2;
		}

		if (mVUbranch)
		{
			mVUsetFlagInfo(mVU);
			eBitWarning(mVU);
			branch = 3;
			mVUbranch = 0;
		}

		if (mVUup.mBit && !branch && !mVUup.eBit)
		{
			mVUregs.needExactMatch |= 7;
			if (mVUregs.xgkickcycles)
			{
				mVUlow.kickcycles = mVUregs.xgkickcycles;
				mVUregs.xgkickcycles = 0;
			}
			break;
		}

		if (mVUinfo.isEOB)
		{
			if (mVUregs.xgkickcycles)
			{
				mVUlow.kickcycles = mVUregs.xgkickcycles;
				mVUregs.xgkickcycles = 0;
			}
			break;
		}

		incPC(1);
	}

	/* Fix up vi15 const info for propagation through blocks */
	mVUregs.vi15 = (doConstProp && mVUconstReg[15].isValid) ? (u16)mVUconstReg[15].regValue : 0;
	mVUregs.vi15v = (doConstProp && mVUconstReg[15].isValid) ? 1 : 0;
	mVUsetFlags(mVU, &mFC); /* Sets Up Flag instances */
	mVUoptimizePipeState(mVU); /* Optimize the End Pipeline State for nicer Block Linking */
	mVUdebugPrintBlocks(mVU, false); /* Prints Start/End PC of blocks executed, for debugging... */
	mVUtestCycles(mVU, &mFC); /* Update VU Cycles and Exit Early if Necessary */

	if (has_kick && isVU1 && !CHECK_XGKICKHACK)
		mVUscheduleKickStores(mVU);

	/* Second Pass */
	memset(mVUconstReg, 0, sizeof(mVU->prog.IRinfo.constReg)); /* block entry: no VI constants known */
	iPC = mVUstartPC;
	setCode();
	mVUbranch = 0;

	mvuPreloadRegisters(mVU, endCount);

	for (; x < endCount; x++)
	{
		if (mVUinfo.isEOB)
		{
			handleBadOp(mVU, x);
			x = 0xffff;
		} /* handleBadOp currently just prints a warning */
		if (mVUup.mBit)
		{
			mvuMemOrImm32(mVU, &vuRegs[mVU->index].flags, VUFLAG_MFLAGSET, gprT1);
		}

		if (isVU1 && mVUlow.kickcycles && CHECK_XGKICKHACK)
		{
			mVU_XGKICK_SYNC(mVU, false);
		}

		if (mVUinfo.guardKick)
			mVUguardKick(mVU, 1);
		mVUexecuteInstruction(mVU);
		if (mVUinfo.guardKick && !mVUinfo.kickContinues)
			mVUguardKick(mVU, 0);

		if (!mVUinfo.isBdelay && !mVUlow.branch) /* T/D Bit on branch is handled after the branch, branch delay slots are executed. */
		{
			if (mVUup.tBit)
			{
				mVUDoTBit(mVU, &mFC);
			}
			else if (mVUup.dBit && doDBitHandling)
			{
				mVUDoDBit(mVU, &mFC);
			}
			else if (mVUup.mBit && !mVUup.eBit && !mVUinfo.isEOB)
			{
				u32* cpS;
				u32* lpS;
				size_t i;
				/* Need to make sure the flags are exact; also call setupBranch to sort flag instances */
				mVUsetupBranch(mVU, &mFC);
				/* Make sure we save the current state so it can come back to it */
				cpS = (u32*)&mVUregs;
				lpS = (u32*)&mVU->prog.lpState;
				for (i = 0; i < (sizeof(microRegInfo) - 4) / 4; i++, lpS++, cpS++)
				{
					mvuStrImm32(mVU, lpS, cpS[0], gprT1);
				}
				incPC(2);
				mVUsetupRange(mVU, xPC, false);
				if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
					mvuStrImm32(mVU, &vuRegs[mVU->index].nextBlockCycles, 0, gprT1);
				mVUendProgram(mVU, &mFC, 0);
				normBranchCompile(mVU, xPC);
				incPC(-2);
				goto perf_and_return;
			}
		}

		if (mVUinfo.doXGKICK)
		{
			mVU_XGKICK_DELAY(mVU);
		}

		if (isEvilBlock)
		{
			mVUsetupRange(mVU, xPC + 8, false);
			normJumpCompile(mVU, &mFC, true);
			goto perf_and_return;
		}
		else if (!mVUinfo.isBdelay)
		{
			/* Handle range wrapping */
			if ((xPC + 8) == mVU->microMemSize)
			{
				mVUsetupRange(mVU, xPC + 8, false);
				mVUsetupRange(mVU, 0, 1);
			}
			incPC(1);
		}
		else
		{
			incPC(1);
			mVUsetupRange(mVU, xPC, false);
			mVUdebugPrintBlocks(mVU, true);
			incPC(-4); /* Go back to branch opcode */

			switch (mVUlow.branch)
			{
				case 1: /* B/BAL */
				case 2:
					normBranch(mVU, &mFC);
					goto perf_and_return;
				case 9: /* JR/JALR */
				case 10:
					normJump(mVU, &mFC);
					goto perf_and_return;
				case 3: /* IBEQ */
					condBranch(mVU, &mFC, A64_EQ);
					goto perf_and_return;
				case 4: /* IBGEZ */
					condBranch(mVU, &mFC, A64_GE);
					goto perf_and_return;
				case 5: /* IBGTZ */
					condBranch(mVU, &mFC, A64_GT);
					goto perf_and_return;
				case 6: /* IBLEQ */
					condBranch(mVU, &mFC, A64_LE);
					goto perf_and_return;
				case 7: /* IBLTZ */
					condBranch(mVU, &mFC, A64_LT);
					goto perf_and_return;
				case 8: /* IBNEQ */
					condBranch(mVU, &mFC, A64_NE);
					goto perf_and_return;
			}
		}
	}
	if ((x == endCount) && (x != 1))
	{
		log_cb(RETRO_LOG_ERROR, "microVU%d: Possible infinite compiling loop!\n", mVU->index);
	}

	/* E-bit End */
	mVUsetupRange(mVU, xPC, false);
	mVUendProgram(mVU, &mFC, 1);

perf_and_return:
	return thisPtr;
}

/* Returns the entry point of the block (compiles it if not found) */
static __fi void* mVUentryGet(microVU* mVU, microBlockManager* block, u32 startPC, uptr pState)
{
	microBlock* pBlock = mVUbm_search(block, mVU, (microRegInfo*)pState);
	if (pBlock)
		return pBlock->codeStart;
	else
		return mVUcompile(mVU, startPC, pState);
}

/* Search for Existing Compiled Block (if found, return codePtr; else, compile) */
static __fi void* mVUblockFetch(microVU* mVU, u32 startPC, uptr pState)
{
	pxAssert((startPC & 7) == 0);
	pxAssert(startPC <= mVU->microMemSize - 8);
	startPC &= mVU->microMemSize - 8;

	blockCreate(startPC / 8);
	return mVUentryGet(mVU, mVUblocks[startPC / 8], startPC, pState);
}

/* mVUcompileJIT() - Called By JR/JALR during execution. Opens its own emit session
 * (it runs from inside a compiled block, where none is open) so the compiled target
 * is flushed before the caller branches into it. */
static void* mVUcompileJIT(int vuIndex, u32 startPC, uptr ptr)
{
	void* result;
	microVU* mVU = mVUx;

	if (!doJumpAsSameProgram)
		vuRegs[mVU->index].start_pc = startPC;

	if (doJumpCaching)
	{
		microBlock* pBlock = (microBlock*)ptr;
		microJumpCache* jc = &(pBlock->jumpCache[startPC / 8]);
		if (jc->prog && jc->prog == mVU->prog.quick[startPC / 8].prog)
			return jc->codeStart;
	}

	armSetAsmPtr(mVU->prog.codePtr, mVU->prog.codeReserveEnd - mVU->prog.codePtr);
	armStartBlock();

	if (doJumpAsSameProgram) /* Treat jump as part of same microProgram */
	{
		if (doJumpCaching) /* When doJumpCaching, ptr is a microBlock pointer */
		{
			microBlock* pBlock = (microBlock*)ptr;
			microJumpCache* jc = &(pBlock->jumpCache[startPC / 8]);
			void* v = mVUblockFetch(mVUx, startPC, (uptr)&pBlock->pStateEnd);
			jc->prog = mVU->prog.quick[startPC / 8].prog;
			jc->codeStart = v;
			result = v;
		}
		else
			result = mVUblockFetch(mVUx, startPC, ptr);
	}
	else
	{
		if (doJumpCaching) /* When doJumpCaching, ptr is a microBlock pointer */
		{
			microBlock* pBlock = (microBlock*)ptr;
			microJumpCache* jc = &(pBlock->jumpCache[startPC / 8]);
			void* v = mVUsearchProg(vuIndex, startPC, (uptr)&pBlock->pStateEnd);
			jc->prog = mVU->prog.quick[startPC / 8].prog;
			jc->codeStart = v;
			result = v;
		}
		else /* When !doJumpCaching, pBlock param is really a microRegInfo pointer */
		{
			result = mVUsearchProg(vuIndex, startPC, ptr); /* Find and set correct program */
		}
	}

	mVU->prog.codePtr = armEndBlock();
	return result;
}

static void* mVUcompileJIT0(u32 startPC, uptr ptr) { return mVUcompileJIT(0, startPC, ptr); }
static void* mVUcompileJIT1(u32 startPC, uptr ptr) { return mVUcompileJIT(1, startPC, ptr); }
