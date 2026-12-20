/* SPDX-FileCopyrightText: 2026 isztld <https://isztld.com/>
 * SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
 * SPDX-License-Identifier: GPL-3.0+ */

#ifndef ARM64_AVU_MISC_H
#define ARM64_AVU_MISC_H
#include "common/Pcsx2Defs.h"

/* ARM64 microVU — arch-neutral macro layer (Phase 7, task 7.3).
 *
 * This is the parallel clone of the *arch-neutral* part of pcsx2/x86/microVU_Misc.h:
 * the instruction-field extractors, the IR-state accessor macros (mVUregs / iPC /
 * incPC / mVUup / mVUlow / sFLAG / ...), and the optimization-option constexprs that
 * the analysis pass (aVU_Analyze.inl) and the compile driver operate on.
 *
 * Deliberately DROPPED vs the x86 header (all x86emitter-coupled):
 * * `using namespace x86Emitter;` + the xmm/x32 typedefs;
 * * the host-register name macros (xmmT1.., gprT1.., gprF0..) — the ARM64 register
 * map lives in aVU_IR.h (NEON v0-v23 for VF, w-regs for VI, mVU_F0..3=w23-26);
 * * the x86 shuffle-immediate helpers (shufflePQ/shuffleSS) — NEON does lane moves
 * differently (task 7.5);
 * * the `extern mVUmergeRegs/mVUsaveReg/mVUloadReg` decls — the ARM64 NEON versions
 * are members/helpers in aVU_IR.h.
 *
 * `doConstProp` already lives in aVU.h and `doWholeProgCompare` in aVU.c, so they
 * are NOT redefined here (see the options block below). */

#include "aVU.h"
#include "Config.h"

/* ------------------------------------------------------------------
 * Bit flags in the VU instruction word + branch-name table
 * ------------------------------------------------------------------ */

#define _Ibit_ (1u << 31)
#define _Ebit_ (1u << 30)
#define _Mbit_ (1u << 29)
#define _Dbit_ (1u << 28)
#define _Tbit_ (1u << 27)

#define divI 0x1040000u
#define divD 0x2080000u

static const char branchSTR[16][8] = {
	"None",  "B",     "BAL",   "IBEQ",
	"IBGEZ", "IBGTZ", "IBLEZ", "IBLTZ",
	"IBNE",  "JR",    "JALR",  "N/A",
	"N/A",   "N/A",   "N/A",   "N/A"
};

/* ------------------------------------------------------------------
 * Emit-constant table (x86: microVU_Misc.h mVU_Globals / mVUglob)
 * ------------------------------------------------------------------
 * Arch-neutral constant data consumed by the emit layer (clamp range
 * bounds, FTOI/ITOF scales, the polynomial coefficients for the EFU estimates).
 * Loaded into NEON regs via armMoveAddressToReg + Ldr(.Q()). `static constexpr`
 * gives each including TU its own copy, exactly like x86. */


PCSX2_ALIGN(32) static const mVU_Globals mVUglob = {
	{ 0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff },
	{ 0, 0, 0x00080008, 0x00080008 },
	{ 0x00010001, 0x00010001, 0xfff9fff9, 0xfff9fff9 },
	{ 0xffffffff, 0xffffffff, 0xfff7fff7, 0xfff7fff7 },
	{ 0xfffdfffd, 0xfffdfffd, 0xfff5fff5, 0xfff5fff5 },
	{ 0xfffbfffb, 0xfffbfffb, 0xfff3fff3, 0xfff3fff3 },
	{ 0xff000000, 0x000000ff, 0xff000000, 0x000000ff },
	{ 0x00000000, 0x00ffffff, 0x00000000, 0x00ffffff },
	{ 0xffffff00, 0x00ffffff, 0xffffff00, 0x00ffffff },
	{ 0xffffffff, 0xffffffff, 0xff00ff00, 0xff00ff00 },
	{ 0x00010001, 0x00010001, 0x01000100, 0x01000100 },
	{ 0xf800f800, 0xf800f800, 0xf800f800, 0xf800f800 },
	{ 0xf000f000, 0xf000f000, 0xf000f000, 0xf000f000 },
	{ 0x08000800, 0x08000800, 0x08000800, 0x08000800 },
	{ 0x04000400, 0x04000400, 0x04000400, 0x04000400 },
	{ 0x80008000, 0x80008000, 0x80008000, 0x80008000 },
	{ 1, 0, 1, 0 },
	{ 0x80000000, 0x80000000, 0x80000000, 0x80000000 },
	{ 0xff7fffff, 0xff7fffff, 0xff7fffff, 0xff7fffff },
	{ 0x7f7fffff, 0x7f7fffff, 0x7f7fffff, 0x7f7fffff },
	{ 0x7f800000, 0x7f800000, 0x7f800000, 0x7f800000 },
	{ 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000 },
	{ 0x3f490fdb, 0x3f490fdb, 0x3f490fdb, 0x3f490fdb },
	{ 0x3f7ffff5, 0x3f7ffff5, 0x3f7ffff5, 0x3f7ffff5 },
	{ 0xbeaaa61c, 0xbeaaa61c, 0xbeaaa61c, 0xbeaaa61c },
	{ 0x3e4c40a6, 0x3e4c40a6, 0x3e4c40a6, 0x3e4c40a6 },
	{ 0xbe0e6c63, 0xbe0e6c63, 0xbe0e6c63, 0xbe0e6c63 },
	{ 0x3dc577df, 0x3dc577df, 0x3dc577df, 0x3dc577df },
	{ 0xbd6501c4, 0xbd6501c4, 0xbd6501c4, 0xbd6501c4 },
	{ 0x3cb31652, 0x3cb31652, 0x3cb31652, 0x3cb31652 },
	{ 0xbb84d7e7, 0xbb84d7e7, 0xbb84d7e7, 0xbb84d7e7 },
	{ 0xbe2aaaa4, 0xbe2aaaa4, 0xbe2aaaa4, 0xbe2aaaa4 },
	{ 0x3c08873e, 0x3c08873e, 0x3c08873e, 0x3c08873e },
	{ 0xb94fb21f, 0xb94fb21f, 0xb94fb21f, 0xb94fb21f },
	{ 0x362e9c14, 0x362e9c14, 0x362e9c14, 0x362e9c14 },
	{ 0x3e7fffa8, 0x3e7fffa8, 0x3e7fffa8, 0x3e7fffa8 },
	{ 0x3d0007f4, 0x3d0007f4, 0x3d0007f4, 0x3d0007f4 },
	{ 0x3b29d3ff, 0x3b29d3ff, 0x3b29d3ff, 0x3b29d3ff },
	{ 0x3933e553, 0x3933e553, 0x3933e553, 0x3933e553 },
	{ 0x36b63510, 0x36b63510, 0x36b63510, 0x36b63510 },
	{ 0x353961ac, 0x353961ac, 0x353961ac, 0x353961ac },
	{ 0x4effffff, 0x4effffff, 0x4effffff, 0x4effffff },
	{ 16.0, 16.0, 16.0, 16.0 },
	{ 4096.0, 4096.0, 4096.0, 4096.0 },
	{ 32768.0, 32768.0, 32768.0, 32768.0 },
	{ 0.0625f, 0.0625f, 0.0625f, 0.0625f },
	{ 0.000244140625, 0.000244140625, 0.000244140625, 0.000244140625 },
	{ 0.000030517578125, 0.000030517578125, 0.000030517578125, 0.000030517578125 }
};

/* ------------------------------------------------------------------
 * Instruction-field extractor macros (operate on mVU->code)
 * ------------------------------------------------------------------ */

#define _Ft_ ((mVU->code >> 16) & 0x1F) /* The ft part of the instruction register */
#define _Fs_ ((mVU->code >> 11) & 0x1F) /* The fs part of the instruction register */
#define _Fd_ ((mVU->code >>  6) & 0x1F) /* The fd part of the instruction register */

#define _It_ ((mVU->code >> 16) & 0xF) /* The it part of the instruction register */
#define _Is_ ((mVU->code >> 11) & 0xF) /* The is part of the instruction register */
#define _Id_ ((mVU->code >>  6) & 0xF) /* The id part of the instruction register */

/* The field bits, named apart from the C library: newlib's <ctype.h>
 * (Switch 2) has its own _X, a character class, which replaced the lane
 * macro this used to be and sent every single-lane load and store (ILW,
 * LQ.w...) to the x lane. The VU interpreter and the x86 microVU name
 * them the same way. */
#define VU_FX ((mVU->code >> 24) & 0x1)
#define VU_FY ((mVU->code >> 23) & 0x1)
#define VU_FZ ((mVU->code >> 22) & 0x1)
#define VU_FW ((mVU->code >> 21) & 0x1)

#define _X_Y_Z_W   (((mVU->code >> 21) & 0xF))
#define _XYZW_SS   (VU_FX + VU_FY + VU_FZ + VU_FW == 1)
#define _XYZW_SS2  (_XYZW_SS && (_X_Y_Z_W != 8))
#define _XYZW_PS   (_X_Y_Z_W == 0xf)
#define _XYZWss(x) ((x == 8) || (x == 4) || (x == 2) || (x == 1))

#define _bc_   (mVU->code & 0x3)
#define _bc_x ((mVU->code & 0x3) == 0)
#define _bc_y ((mVU->code & 0x3) == 1)
#define _bc_z ((mVU->code & 0x3) == 2)
#define _bc_w ((mVU->code & 0x3) == 3)

#define _Fsf_ ((mVU->code >> 21) & 0x03)
#define _Ftf_ ((mVU->code >> 23) & 0x03)

#define _Imm5_  ((s16) (((mVU->code & 0x400) ? 0xfff0 : 0) | ((mVU->code >> 6) & 0xf)))
#define _Imm11_ ((s32)  ((mVU->code & 0x400) ? (0xfffffc00 |  (mVU->code & 0x3ff)) : (mVU->code & 0x3ff)))
#define _Imm12_ ((u32)((((mVU->code >> 21) & 0x1) << 11)   |  (mVU->code & 0x7ff)))
#define _Imm15_ ((u32) (((mVU->code >> 10) & 0x7800)       |  (mVU->code & 0x7ff)))
#define _Imm24_ ((u32)   (mVU->code & 0xffffff))

#define isCOP2      (mVU->cop2 != 0)
#define isVU1       (mVU->index != 0)
#define isVU0       (mVU->index == 0)
#define getIndex    (isVU1 ? 1 : 0)
#define getVUmem(x) (((isVU1) ? (x & 0x3ff) : ((x >= 0x400) ? (x & 0x43f) : (x & 0xff))) * 16)
#define offsetSS    ((VU_FX) ? (0) : ((VU_FY) ? (4) : ((VU_FZ) ? 8 : 12)))
#define offsetReg   ((VU_FX) ? (0) : ((VU_FY) ? (1) : ((VU_FZ) ? 2 :  3)))

/* ------------------------------------------------------------------
 * Recompiler-pass function-signature macros
 * ------------------------------------------------------------------ */

/* Function Params */
#define mP microVU* mVU, int recPass
#define mV microVU* mVU
#define mF int recPass
#define mX mVU, recPass

typedef void Fntype_mVUrecInst(microVU* mVU, int recPass);
typedef Fntype_mVUrecInst* Fnptr_mVUrecInst;

/* Function/Template Stuff */
#define mVUmax(a, b) ((a) > (b) ? (a) : (b))
#define mVUmin(a, b) ((a) < (b) ? (a) : (b))
#define mVUx (vuIndex ? &microVU1 : &microVU0)
#define mVUop(opName) static void opName(mP)

/* Define Passes */
#define pass1 if (recPass == 0) /* Analyze */
#define pass2 if (recPass == 1) /* Recompile */
#define pass3 if (recPass == 2) /* Logging */
#define pass4 if (recPass == 3) /* Flag stuff */

/* Upper Opcode Cases */
#define opCase1 if (opCase == 1) /* Normal Opcodes */
#define opCase2 if (opCase == 2) /* BC Opcodes */
#define opCase3 if (opCase == 3) /* I  Opcodes */
#define opCase4 if (opCase == 4) /* Q  Opcodes */

/* ------------------------------------------------------------------
 * IR-state accessor macros
 * ------------------------------------------------------------------ */

#define mVUcurProg   mVU->prog.cur[0]
#define mVUblocks    mVU->prog.cur->block
#define mVUir        mVU->prog.IRinfo
#define mVUbranch    mVU->prog.IRinfo.branch
#define mVUcycles    mVU->prog.IRinfo.cycles
#define mVUcount     mVU->prog.IRinfo.count
#define mVUpBlock    mVU->prog.IRinfo.pBlock
#define mVUblock     mVU->prog.IRinfo.block
#define mVUregs      mVU->prog.IRinfo.block.pState
#define mVUregsTemp  mVU->prog.IRinfo.regsTemp
#define iPC          mVU->prog.IRinfo.curPC
#define mVUsFlagHack mVU->prog.IRinfo.sFlagHack
#define mVUconstReg  mVU->prog.IRinfo.constReg
#define mVUstartPC   mVU->prog.IRinfo.startPC
#define mVUinfo      mVU->prog.IRinfo.info[iPC / 2]
#define mVUstall     mVUinfo.stall
#define mVUup        mVUinfo.uOp
#define mVUlow       mVUinfo.lOp
#define sFLAG        mVUinfo.sFlag
#define mFLAG        mVUinfo.mFlag
#define cFLAG        mVUinfo.cFlag
#define mVUrange     (mVUcurProg.ranges.data[0])
#define isEvilBlock  (mVUpBlock->pState.blockType == 2)
#define isBadOrEvil  (mVUlow.badBranch || mVUlow.evilBranch)
#define isConditional (mVUlow.branch > 2 && mVUlow.branch < 9)
#define xPC          ((iPC / 2) * 8)
#define curI         ((u32*)vuRegs[mVU->index].Micro)[iPC] /* mVUcurProg.data[iPC] */
#define setCode()    { mVU->code = curI; }
#define bSaveAddr    (((xPC + 16) & (mVU->microMemSize-8)) / 8)
/* P/Q-pair lane permute immediate (every block starts at P/Q instance #0). Same
 * PSHUFD lane-select semantics as x86 (microVU_Misc.h) — fed to mVUshufflePS. */
#define shufflePQ    (((mVU->p) ? 0xb0 : 0xe0) | ((mVU->q) ? 0x01 : 0x04))
#define Rmem         &vuRegs[mVU->index].VI[REG_R].UL
#define aWrap(x, m)  ((x > m) ? 0 : x)
#define clampE       CHECK_VU_EXTRA_OVERFLOW(mVU->index)
#define varPrint(x)  log_cb(RETRO_LOG_DEBUG, #x " = %d\n", (int)x)
#define islowerOP    ((iPC & 1) == 0)

#define blockCreate(addr) \
	{ \
		if (!mVUblocks[addr]) \
		{ \
			mVUblocks[addr] = mVUbm_new(&mVU->arena); \
		} \
	}

/* Fetches the PC and instruction opcode relative to the current PC.  Used to rewind and
 * fast-forward the IR state while calculating VU pipeline conditions (branches, writebacks, etc) */
#define incPC(x)  { iPC = ((iPC + (x)) & mVU->progMemMask); mVU->code = curI; }
#define incPC2(x) { iPC = ((iPC + (x)) & mVU->progMemMask); }

/* Flag Info (Set if next-block's first 4 ops will read current-block's flags) */
#define __Status (mVUregs.needExactMatch & 1)
#define __Mac    (mVUregs.needExactMatch & 2)
#define __Clip   (mVUregs.needExactMatch & 4)

/* Program logging is compiled out (x86: microVU_Misc.h mVUlogProg path). */


/* x86 PSHUFD immediate that moves a single-subvector (X/Y/Z/W) value into lane0
 * for SS arithmetic (x86: microVU_Misc.h shuffleSS). Consumed by mVUshufflePS,
 * which interprets it with the same per-lane (imm >> 2i) & 3 semantics. */
#define shuffleSS(x) ((x == 1) ? (0x27) : ((x == 2) ? (0xc6) : ((x == 4) ? (0xe1) : (0xe4))))

/* ------------------------------------------------------------------
 * Optimization / Debug Options
 * ------------------------------------------------------------------
 * NOTE: doConstProp lives in aVU.h and doWholeProgCompare in aVU.c (each only has
 * one consumer today); they are intentionally not duplicated here. */

/* Reg Alloc — false flushes every 32-bit instruction (debug only). */
#define doRegAlloc 1

/* No Flag Optimizations — true forces mVU to always update Mac/Status flags (debug). */
#define noFlagOpts 0

/* Multiple Flag Instances (the correct VU behavior — up to 4 live instances each). */
#define doSFlagInsts 1
#define doMFlagInsts 1
#define doCFlagInsts 1

/* Branch in Branch Delay Slots — emulate evil-branches (true) vs treat 2nd as NOP. */
#define doBranchInDelaySlot 1

/* Indirect Jump Caching — remember entry points for previously jumped-to addresses. */
#define doJumpCaching 1

/* Indirect Jumps as part of same cached microProgram (must disable doJumpCaching if on). */
#define doJumpAsSameProgram 0

/* D-Bit handling in micro programs (debug only; released games use the T-Bit). */
#define doDBitHandling 0

/* Block Start/End PC tracing (debug only; x86: microVU.h mVUdebugNow). Compile-time
 * false so mVUdebugPrintBlocks' trace-call emission dead-strips. */
#define mVUdebugNow 0

/* ------------------------------------------------------------------
 * Speed Hacks
 * ------------------------------------------------------------------ */

/* Status Flag Speed Hack — only update the Status Flag on blocks that read it. */
#define CHECK_VU_FLAGHACK (EmuConfig.Speedhacks.vuFlagHack)

#endif
