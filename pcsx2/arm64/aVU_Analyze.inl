/* SPDX-FileCopyrightText: 2026 isztld <https://isztld.com/>
 * SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
 * SPDX-License-Identifier: GPL-3.0+ */

#pragma once

/* ARM64 microVU — pass-1 analysis (Phase 7, task 7.3).
 *
 * Parallel clone of pcsx2/x86/microVU_Analyze.inl. This pass is fully arch-neutral:
 * it operates only on the IR (microOp/microIR/microVFreg/microVIreg) and the
 * pipeline-state key (microRegInfo) via the macro layer in aVU_Misc.h — it makes NO
 * emitter calls — so it ports unchanged from x86. Included by aVU.c. */

/* ------------------------------------------------------------------
 * Micro VU - Pass 1 Functions
 * ------------------------------------------------------------------ */

/* ------------------------------------------------------------------
 * Helper Functions
 * ------------------------------------------------------------------ */

/* Read a VF reg */
static __ri void analyzeReg1(mV, int xReg, microVFreg* vfRead) {
	if (xReg) {
		if (VU_FX) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].x); vfRead->reg = xReg; vfRead->x = 1; }
		if (VU_FY) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].y); vfRead->reg = xReg; vfRead->y = 1; }
		if (VU_FZ) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].z); vfRead->reg = xReg; vfRead->z = 1; }
		if (VU_FW) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].w); vfRead->reg = xReg; vfRead->w = 1; }
	}
}

/* Write to a VF reg */
static __ri void analyzeReg2(mV, int xReg, microVFreg* vfWrite, bool isLowOp)
{
	if (xReg)
	{
		#define bReg(x, y) mVUregsTemp.VFreg[y] = x; mVUregsTemp.VF[y]
		if (VU_FX) { bReg(xReg, isLowOp).x = 4; vfWrite->reg = xReg; vfWrite->x = 4; }
		if (VU_FY) { bReg(xReg, isLowOp).y = 4; vfWrite->reg = xReg; vfWrite->y = 4; }
		if (VU_FZ) { bReg(xReg, isLowOp).z = 4; vfWrite->reg = xReg; vfWrite->z = 4; }
		if (VU_FW) { bReg(xReg, isLowOp).w = 4; vfWrite->reg = xReg; vfWrite->w = 4; }
	}
}

/* Read a VF reg (BC opcodes) */
static __ri void analyzeReg3(mV, int xReg, microVFreg* vfRead)
{
	if (xReg)
	{
		if (_bc_x)
		{
			mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].x);
			vfRead->reg = xReg;
			vfRead->x = 1;
		}
		else if (_bc_y)
		{
			mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].y);
			vfRead->reg = xReg;
			vfRead->y = 1;
		}
		else if (_bc_z)
		{
			mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].z);
			vfRead->reg = xReg;
			vfRead->z = 1;
		}
		else
		{
			mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].w);
			vfRead->reg = xReg;
			vfRead->w = 1;
		}
	}
}

/* For Clip Opcode */
static __ri void analyzeReg4(mV, int xReg, microVFreg* vfRead)
{
	if (xReg)
	{
		mVUstall   = mVUmax(mVUstall, mVUregs.VF[xReg].w);
		vfRead->reg = xReg;
		vfRead->w   = 1;
	}
}

/* Read VF reg (FsF/FtF) */
static __ri void analyzeReg5(mV, int xReg, int fxf, microVFreg* vfRead)
{
	if (xReg)
	{
		switch (fxf)
		{
			case 0: mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].x); vfRead->reg = xReg; vfRead->x = 1; break;
			case 1: mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].y); vfRead->reg = xReg; vfRead->y = 1; break;
			case 2: mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].z); vfRead->reg = xReg; vfRead->z = 1; break;
			case 3: mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].w); vfRead->reg = xReg; vfRead->w = 1; break;
		}
	}
}

/* Flips xyzw stalls to yzwx (MR32 Opcode) */
static __ri void analyzeReg6(mV, int xReg, microVFreg* vfRead)
{
	if (xReg)
	{
		if (VU_FX) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].y); vfRead->reg = xReg; vfRead->y = 1; }
		if (VU_FY) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].z); vfRead->reg = xReg; vfRead->z = 1; }
		if (VU_FZ) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].w); vfRead->reg = xReg; vfRead->w = 1; }
		if (VU_FW) { mVUstall = mVUmax(mVUstall, mVUregs.VF[xReg].x); vfRead->reg = xReg; vfRead->x = 1; }
	}
}

/* Reading a VI reg */
static __ri void analyzeVIreg1(mV, int xReg, microVIreg* viRead)
{
	if (xReg)
	{
		mVUstall    = mVUmax(mVUstall, mVUregs.VI[xReg]);
		viRead->reg  = xReg;
		viRead->used = 1;
	}
}

/* Writing to a VI reg */
static __ri void analyzeVIreg2(mV, int xReg, microVIreg* viWrite, int aCycles)
{
	if (xReg)
	{
		mVUconstReg[xReg].isValid = 0;
		mVUregsTemp.VIreg = xReg;
		mVUregsTemp.VI    = aCycles;
		viWrite->reg  = xReg;
		viWrite->used = aCycles;
	}
}

#define analyzeQreg(x) \
	{ \
		mVUregsTemp.q = x; \
		mVUstall = mVUmax(mVUstall, mVUregs.q); \
	}
#define analyzePreg(x) \
	{ \
		mVUregsTemp.p = x; \
		mVUstall = mVUmax(mVUstall, (u8)((mVUregs.p) ? (mVUregs.p - 1) : 0)); \
	}
#define analyzeRreg() \
	{ \
		mVUregsTemp.r = 1; \
	}
#define analyzeXGkick1() \
	{ \
		mVUstall = mVUmax(mVUstall, mVUregs.xgkick); \
	}
#define analyzeXGkick2(x) \
	{ \
		mVUregsTemp.xgkick = x; \
	}
/* COP2 macro mode never records constants: the tracker is micro-program
 * compile state, and the macro pipeline runs these same analysis
 * functions. The arm64 twin of the x86 guard in
 * microVU/microVU_Analyze.inl (45d5dca0e). */
#define setConstReg(x, v) \
	{ \
		if ((x) && !mVU->cop2) \
		{ \
			mVUconstReg[x].isValid = 1; \
			mVUconstReg[x].regValue = v; \
		} \
	}

/* ------------------------------------------------------------------
 * FMAC1 - Normal FMAC Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeFMAC1(mV, int Fd, int Fs, int Ft)
{
	sFLAG.doFlag = 1;
	analyzeReg1(mVU, Fs, &mVUup.VF_read[0]);
	analyzeReg1(mVU, Ft, &mVUup.VF_read[1]);
	analyzeReg2(mVU, Fd, &mVUup.VF_write, 0);
}

/* ------------------------------------------------------------------
 * FMAC2 - ABS/FTOI/ITOF Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeFMAC2(mV, int Fs, int Ft)
{
	analyzeReg1(mVU, Fs, &mVUup.VF_read[0]);
	analyzeReg2(mVU, Ft, &mVUup.VF_write, 0);
}

/* ------------------------------------------------------------------
 * FMAC3 - BC(xyzw) FMAC Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeFMAC3(mV, int Fd, int Fs, int Ft)
{
	sFLAG.doFlag = 1;
	analyzeReg1(mVU, Fs, &mVUup.VF_read[0]);
	analyzeReg3(mVU, Ft, &mVUup.VF_read[1]);
	analyzeReg2(mVU, Fd, &mVUup.VF_write, 0);
}

/* ------------------------------------------------------------------
 * FMAC4 - Clip FMAC Opcode
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeFMAC4(mV, int Fs, int Ft)
{
	cFLAG.doFlag = 1;
	/* CLIP compares fs.xyz against ft.w whatever its dest field holds
	 * (VUops.c _vuRegsCLIP): a CLIP encoded with another dest still
	 * waits on fs.x, y and z, as the interpreter has it */
	if (Fs)
	{
		mVUstall = pcsx2_max_i(mVUstall, mVUregs.VF[Fs].x);
		mVUstall = pcsx2_max_i(mVUstall, mVUregs.VF[Fs].y);
		mVUstall = pcsx2_max_i(mVUstall, mVUregs.VF[Fs].z);
		mVUup.VF_read[0].reg = Fs;
		mVUup.VF_read[0].x = 1;
		mVUup.VF_read[0].y = 1;
		mVUup.VF_read[0].z = 1;
	}
	analyzeReg4(mVU, Ft, &mVUup.VF_read[1]);
}

/* ------------------------------------------------------------------
 * IALU - IALU Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeIALU1(mV, int Id, int Is, int It)
{
	if (!Id)
		mVUlow.isNOP = 1;
	analyzeVIreg1(mVU, Is, &mVUlow.VI_read[0]);
	analyzeVIreg1(mVU, It, &mVUlow.VI_read[1]);
	analyzeVIreg2(mVU, Id, &mVUlow.VI_write, 1);
}

static __fi void mVUanalyzeIALU2(mV, int Is, int It)
{
	if (!It)
		mVUlow.isNOP = 1;
	analyzeVIreg1(mVU, Is, &mVUlow.VI_read[0]);
	analyzeVIreg2(mVU, It, &mVUlow.VI_write, 1);
}

static __fi void mVUanalyzeIADDI(mV, int Is, int It, s16 imm)
{
	mVUanalyzeIALU2(mVU, Is, It);
	if (!Is && !EmuConfig.Gamefixes.IbitHack)
	{
		setConstReg(It, imm);
	}
}

/* ------------------------------------------------------------------
 * MR32 - MR32 Opcode
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeMR32(mV, int Fs, int Ft)
{
	if (!Ft)
	{
		mVUlow.isNOP = 1;
	}
	analyzeReg6(mVU, Fs, &mVUlow.VF_read[0]);
	analyzeReg2(mVU, Ft, &mVUlow.VF_write, 1);
}

/* ------------------------------------------------------------------
 * FDIV - DIV/SQRT/RSQRT Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeFDIV(mV, int Fs, int Fsf, int Ft, int Ftf, u8 xCycles)
{
	analyzeReg5(mVU, Fs, Fsf, &mVUlow.VF_read[0]);
	analyzeReg5(mVU, Ft, Ftf, &mVUlow.VF_read[1]);
	analyzeQreg(xCycles);
}

/* ------------------------------------------------------------------
 * EFU - EFU Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeEFU1(mV, int Fs, int Fsf, u8 xCycles)
{
	analyzeReg5(mVU, Fs, Fsf, &mVUlow.VF_read[0]);
	analyzePreg(xCycles);
}

/* The multi-lane EFU ops read fixed lanes of fs (ESADD/ERSADD/ELENG/
 * ERLENG xyz, ESUM xyzw, EATANxy xy, EATANxz xz) whatever the dest field
 * holds, as the interpreter has it: lanes is that mask (x = 8) */
static __fi void mVUanalyzeEFU2(mV, int Fs, int lanes, u8 xCycles)
{
	if (Fs)
	{
		if (lanes & 8) { mVUstall = pcsx2_max_i(mVUstall, mVUregs.VF[Fs].x); mVUlow.VF_read[0].x = 1; }
		if (lanes & 4) { mVUstall = pcsx2_max_i(mVUstall, mVUregs.VF[Fs].y); mVUlow.VF_read[0].y = 1; }
		if (lanes & 2) { mVUstall = pcsx2_max_i(mVUstall, mVUregs.VF[Fs].z); mVUlow.VF_read[0].z = 1; }
		if (lanes & 1) { mVUstall = pcsx2_max_i(mVUstall, mVUregs.VF[Fs].w); mVUlow.VF_read[0].w = 1; }
		mVUlow.VF_read[0].reg = Fs;
	}
	analyzePreg(xCycles);
}

/* ------------------------------------------------------------------
 * MFP - MFP Opcode
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeMFP(mV, int Ft)
{
	if (!Ft)
		mVUlow.isNOP = 1;
	analyzeReg2(mVU, Ft, &mVUlow.VF_write, 1);
}

/* ------------------------------------------------------------------
 * MOVE - MOVE Opcode
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeMOVE(mV, int Fs, int Ft)
{
	if (!Ft || (Ft == Fs))
		mVUlow.isNOP = 1;
	analyzeReg1(mVU, Fs, &mVUlow.VF_read[0]);
	analyzeReg2(mVU, Ft, &mVUlow.VF_write, 1);
}

/* ------------------------------------------------------------------
 * LQx - LQ/LQD/LQI Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeLQ(mV, int Ft, int Is, bool writeIs)
{
	analyzeVIreg1(mVU, Is, &mVUlow.VI_read[0]);
	analyzeReg2(mVU, Ft, &mVUlow.VF_write, 1);
	if (!Ft)
	{
		if (writeIs && Is)
		{
			mVUlow.noWriteVF = 1;
		}
		else
		{
			mVUlow.isNOP = 1;
		}
	}
	if (writeIs)
	{
		analyzeVIreg2(mVU, Is, &mVUlow.VI_write, 1);
	}
}

/* ------------------------------------------------------------------
 * SQx - SQ/SQD/SQI Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeSQ(mV, int Fs, int It, bool writeIt)
{
	mVUlow.isMemWrite = true;
	analyzeReg1(mVU, Fs, &mVUlow.VF_read[0]);
	analyzeVIreg1(mVU, It, &mVUlow.VI_read[0]);
	if (writeIt)
	{
		analyzeVIreg2(mVU, It, &mVUlow.VI_write, 1);
	}
}

/* ------------------------------------------------------------------
 * R*** - R Reg Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeR1(mV, int Fs, int Fsf)
{
	analyzeReg5(mVU, Fs, Fsf, &mVUlow.VF_read[0]);
	analyzeRreg();
}

static __fi void mVUanalyzeR2(mV, int Ft, bool canBeNOP)
{
	if (!Ft)
	{
		if (canBeNOP)
			mVUlow.isNOP = 1;
		else
			mVUlow.noWriteVF = 1;
	}
	analyzeReg2(mVU, Ft, &mVUlow.VF_write, 1);
	analyzeRreg();
}

/* ------------------------------------------------------------------
 * Sflag - Status Flag Opcodes
 * ------------------------------------------------------------------ */
#include "../microVU/microVU_FlagDeps.inl"

static __ri void mVUanalyzeSflag(mV, int It)
{
	mVUlow.readFlags = true;
	analyzeVIreg2(mVU, It, &mVUlow.VI_write, 1);
	if (!It)
	{
		mVUlow.isNOP = 1;
	}
	else
	{
		/* mVUsFlagHack = 0; // Don't Optimize Out Status Flags for this block */
		mVUinfo.swapOps = 1;
		flagSet(mVU, 0);
		if (mVUcount < 4)
		{
			if (!(mVUpBlock->pState.needExactMatch & 1)) /* The only time this should happen is on the first program block */
				log_cb(RETRO_LOG_DEBUG, "microVU%d: pState's sFlag Info was expected to be set [%04x]\n", getIndex, xPC);
		}
	}
}

static __ri void mVUanalyzeFSSET(mV)
{
	mVUlow.isFSSET = 1;
	mVUlow.readFlags = true;
}

/* ------------------------------------------------------------------
 * Mflag - Mac Flag Opcodes
 * ------------------------------------------------------------------ */

static __ri void mVUanalyzeMflag(mV, int Is, int It)
{
	mVUlow.readFlags = true;
	analyzeVIreg1(mVU, Is, &mVUlow.VI_read[0]);
	analyzeVIreg2(mVU, It, &mVUlow.VI_write, 1);
	if (!It)
	{
		mVUlow.isNOP = 1;
	}
	else
	{
		mVUinfo.swapOps = 1;
		flagSet(mVU, 1);
		if (mVUcount < 4)
		{
			if (!(mVUpBlock->pState.needExactMatch & 2)) /* The only time this should happen is on the first program block */
				log_cb(RETRO_LOG_DEBUG, "microVU%d: pState's mFlag Info was expected to be set [%04x]\n", getIndex, xPC);
		}
	}
}

/* ------------------------------------------------------------------
 * Cflag - Clip Flag Opcodes
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeCflag(mV, int It)
{
	mVUinfo.swapOps = 1;
	mVUlow.readFlags = true;
	if (mVUcount < 4)
	{
		if (!(mVUpBlock->pState.needExactMatch & 4)) /* The only time this should happen is on the first program block */
			log_cb(RETRO_LOG_DEBUG, "microVU%d: pState's cFlag Info was expected to be set [%04x]\n", getIndex, xPC);
	}
	analyzeVIreg2(mVU, It, &mVUlow.VI_write, 1);
}

/* ------------------------------------------------------------------
 * XGkick
 * ------------------------------------------------------------------ */

static __fi void mVUanalyzeXGkick(mV, int Fs, int xCycles)
{
	mVUlow.isKick = true;
	mVUregs.xgkickcycles = 0;
	mVUlow.kickcycles = 0;
	analyzeVIreg1(mVU, Fs, &mVUlow.VI_read[0]);
	if (!CHECK_XGKICKHACK)
	{
		analyzeXGkick1(); /* Stall will cause mVUincCycles() to trigger pending xgkick */
		analyzeXGkick2(xCycles);
	}
	/* Note: Technically XGKICK should stall on the next instruction,
	 * this code stalls on the same instruction. The only case where this
	 * will be a problem with, is if you have very-specifically placed
	 * FMxxx or FSxxx opcodes checking flags near this instruction AND
	 * the XGKICK instruction stalls. No-game should be effected by
	 * this minor difference. */
}

/* ------------------------------------------------------------------
 * Branches - Branch Opcodes
 * ------------------------------------------------------------------ */

/* If the VI reg is modified directly before the branch, then the VI
 * value read by the branch is the value the VI reg had at the start
 * of the instruction 4 instructions ago (assuming no stalls).
 * See: https://forums.pcsx2.net/Thread-blog-PS2-VU-Vector-Unit-Documentation-Part-1 */
static void analyzeBranchVI(mV, int xReg, bool* infoVar)
{
	int cyc = 0;
	int iEnd = 4;
	int bPC;
	int i, j;
	if (!xReg)
		return;
	if (mVUstall) /* I assume a stall on branch means the vi reg is not modified directly b4 the branch... */
	{
		log_cb(RETRO_LOG_WARN, "microVU%d: %d cycle stall on branch instruction [%04x]\n", getIndex, mVUstall, xPC);
		return;
	}
	j = 0;
	bPC = iPC;
	incPC2(-2);
	for (i = 0; i < iEnd && cyc < iEnd; i++)
	{
		if (i && mVUstall)
		{
			log_cb(RETRO_LOG_WARN, "microVU%d: Branch VI-Delay with %d cycle stall (%d) [%04x]\n", getIndex, mVUstall, i, xPC);
		}
		if (i == (int)mVUcount)
		{
			bool warn = false;

			if (i == 1)
				warn = true;

			if (mVUpBlock->pState.viBackUp == xReg)
			{
				log_cb(RETRO_LOG_DEBUG, "microVU%d: Loading Branch VI value from previous block\n", getIndex);

				if (i == 0)
					warn = true;

				(*infoVar) = true;
				j = i;
				i++;
			}
			if (warn)
				log_cb(RETRO_LOG_WARN, "microVU%d: Branch VI-Delay with small block (%d) [%04x]\n", getIndex, i, xPC);
			break; /* if (warn), we don't have enough information to always guarantee the correct result. */
		}
		if ((mVUlow.VI_write.reg == xReg) && mVUlow.VI_write.used)
		{
			if (mVUlow.readFlags)
			{
				if (i)
					log_cb(RETRO_LOG_WARN, "microVU%d: Branch VI-Delay with Read Flags Set (%d) [%04x]\n", getIndex, i, xPC);
				break; /* Not sure if on the above "if (i)" case, if we need to "continue" or if we should "break" */
			}
			j = i;
		}
		else if (i == 0)
		{
			break;
		}
		cyc += mVUstall + 1;
		incPC2(-2);
	}

	if (i)
	{
		if (!(*infoVar))
		{
			iPC = bPC;
			incPC2(-2 * (j + 1));
			mVUlow.backupVI = true;
			(*infoVar) = true;
		}
		iPC = bPC;
		log_cb(RETRO_LOG_DEBUG, "microVU%d: Branch VI-Delay (%d) [%04x][%03d]\n", getIndex, j + 1, xPC, mVU->prog.cur->idx);
	}
	else
	{
		iPC = bPC;
	}
}

/* Branch in Branch Delay-Slots */
static __ri int mVUbranchCheck(mV)
{
	if (!mVUcount && !isEvilBlock)
		return 0;

	/* This means we have jumped from an evil branch situation, so this is another branch in delay slot */
	if (isEvilBlock)
	{
		mVUlow.evilBranch = true;
		mVUregs.blockType = 2;
		mVUregs.needExactMatch |= 7; /* This might not be necessary, but w/e... */
		mVUregs.flagInfo = 0;

		if (mVUlow.branch == 2 || mVUlow.branch == 10)
		{
			log_cb(RETRO_LOG_ERROR, "microVU%d: %s in branch, branch delay slot requires link [%04x] - If game broken report to PCSX2 Team\n", mVU->index,
				branchSTR[mVUlow.branch & 0xf], xPC);
		}
		else
		{
			log_cb(RETRO_LOG_WARN, "microVU%d: %s in branch, branch delay slot! [%04x] - If game broken report to PCSX2 Team\n", mVU->index,
				branchSTR[mVUlow.branch & 0xf], xPC);
		}
		return 1;
	}

	incPC(-2);

	if (mVUlow.branch)
	{
		u32 branchType = mVUlow.branch;
		if (doBranchInDelaySlot)
		{
			mVUlow.badBranch = true;
			incPC(2);
			mVUlow.evilBranch = true;

			mVUregs.blockType = 2; /* Second branch doesn't need linking, so can let it run its evil block course (MGS2 for testing) */

			mVUregs.needExactMatch |= 7; /* This might not be necessary, but w/e... */
			mVUregs.flagInfo = 0;
			log_cb(RETRO_LOG_WARN, "microVU%d: %s in %s delay slot! [%04x]  - If game broken report to PCSX2 Team\n", mVU->index,
				branchSTR[mVUlow.branch & 0xf], branchSTR[branchType & 0xf], xPC);
			return 1;
		}
		else
		{
			incPC(2);
			mVUlow.isNOP = true;
			log_cb(RETRO_LOG_WARN, "microVU%d: %s in %s delay slot! [%04x]\n", mVU->index,
				branchSTR[mVUlow.branch & 0xf], branchSTR[branchType & 0xf], xPC);
			return 0;
		}
	}
	incPC(2);
	return 0;
}

static __fi void mVUanalyzeCondBranch1(mV, int Is)
{
	analyzeVIreg1(mVU, Is, &mVUlow.VI_read[0]);
	if (!mVUbranchCheck(mVU))
	{
		analyzeBranchVI(mVU, Is, &mVUlow.memReadIs);
	}
}

static __fi void mVUanalyzeCondBranch2(mV, int Is, int It)
{
	analyzeVIreg1(mVU, Is, &mVUlow.VI_read[0]);
	analyzeVIreg1(mVU, It, &mVUlow.VI_read[1]);
	if (!mVUbranchCheck(mVU))
	{
		analyzeBranchVI(mVU, Is, &mVUlow.memReadIs);
		analyzeBranchVI(mVU, It, &mVUlow.memReadIt);
	}
}

static __fi void mVUanalyzeNormBranch(mV, int It, bool isBAL)
{
	mVUbranchCheck(mVU);
	if (isBAL)
	{
		analyzeVIreg2(mVU, It, &mVUlow.VI_write, 1);
		if(!mVUlow.evilBranch)
			setConstReg(It, bSaveAddr);
	}
}

static __ri void mVUanalyzeJump(mV, int Is, int It, bool isJALR)
{
	mVUlow.branch = (isJALR) ? 10 : 9;
	mVUbranchCheck(mVU);
	if (mVUconstReg[Is].isValid && doConstProp)
	{
		mVUlow.constJump.isValid  = 1;
		mVUlow.constJump.regValue = mVUconstReg[Is].regValue;
	}
	analyzeVIreg1(mVU, Is, &mVUlow.VI_read[0]);
	if (isJALR)
	{
		analyzeVIreg2(mVU, It, &mVUlow.VI_write, 1);
		if (!mVUlow.evilBranch)
			setConstReg(It, bSaveAddr);
	}
}
