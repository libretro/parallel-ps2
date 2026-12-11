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

#pragma once

#include <retro_atomic.h>

#include "MemoryTypes.h"

/* -------------------------------------------------------------------------------------- */
/*  Recompiler Stuffs */
/* -------------------------------------------------------------------------------------- */
/* This code section contains recompiler vars that are used in "shared" code. Placing */
/* them in iR5900.h would mean having to include that into more files than I care to */
/* right now, so we're sticking them here for now until a better solution comes along. */

/* MSVC decorates C++ data symbols; the ELF ABI does not. A variable a C
 * unit references therefore has to be declared -- and so, through this
 * header, defined -- with C language linkage, or the Windows link fails
 * on an undecorated reference while every other target is fine. */
#ifdef __cplusplus
extern "C" {
#endif
	extern bool g_GameStarted;
	extern bool g_GameLoading;
	extern bool g_SkipBiosHack;
	/* EmuConfig.UseBOOT2Injection, for C units (Pcsx2Config.c) */
	extern bool emu_config_boot2_injection(void);

	extern s32 EEsCycle;
	extern u64 EEoCycle;
#ifdef __cplusplus
}
#endif

typedef union GPR_reg {   /* Declare union type GPR register */
	u128 UQ;
	s128 SQ;
	u64 UD[2];      /* 128 bits */
	s64 SD[2];
	u32 UL[4];
	s32 SL[4];
	u16 US[8];
	s16 SS[8];
	u8  UC[16];
	s8  SC[16];
} GPR_reg;

typedef union GPRregs {
	struct {
		GPR_reg r0, at, v0, v1, a0, a1, a2, a3,
				t0, t1, t2, t3, t4, t5, t6, t7,
				s0, s1, s2, s3, s4, s5, s6, s7,
				t8, t9, k0, k1, gp, sp, s8, ra;
	} n;
	GPR_reg r[32];
} GPRregs;

typedef union PERFregs {
	struct
	{
		union
		{
			struct
			{
				u32 pad0:1;			/* LSB should always be zero (or undefined) */
				u32 EXL0:1;			/* enable PCR0 during Level 1 exception handling */
				u32 K0:1;			/* enable PCR0 during Kernel Mode execution */
				u32 S0:1;			/* enable PCR0 during Supervisor mode execution */
				u32 U0:1;			/* enable PCR0 during User-mode execution */
				u32 Event0:5;		/* PCR0 event counter (all values except 1 ignored at this time) */

				u32 pad1:1;			/* more zero/undefined padding [bit 10] */

				u32 EXL1:1;			/* enable PCR1 during Level 1 exception handling */
				u32 K1:1;			/* enable PCR1 during Kernel Mode execution */
				u32 S1:1;			/* enable PCR1 during Supervisor mode execution */
				u32 U1:1;			/* enable PCR1 during User-mode execution */
				u32 Event1:5;		/* PCR1 event counter (all values except 1 ignored at this time) */

				u32 Reserved:11;
				u32 CTE:1;			/* Counter enable bit, no counting if set to zero. */
			} b;

			u32 val;
		} pccr;

		u32 pcr0, pcr1, pad;
	} n;
	u32 r[4];
} PERFregs;

typedef union CP0regs {
	struct {
		u32	Index,    Random,    EntryLo0,  EntryLo1,
			Context,  PageMask,  Wired,     Reserved0,
			BadVAddr, Count,     EntryHi,   Compare;
		union {
			struct {
				u32 IE:1;		/* Bit 0: Interrupt Enable flag. */
				u32 EXL:1;		/* Bit 1: Exception Level, set on any exception not covered by ERL. */
				u32 ERL:1;		/* Bit 2: Error level, set on Resetm NMI, perf/debug exceptions. */
				u32 KSU:2;		/* Bits 3-4: Kernel [clear] / Supervisor [set] mode */
				u32 unused0:3;
				u32 IM:8;		/* Bits 10-15: Interrupt mask (bits 12,13,14 are unused) */
				u32 EIE:1;		/* Bit 16: IE bit enabler.  When cleared, ints are disabled regardless of IE status. */
				u32 _EDI:1;		/* Bit 17: Interrupt Enable (set enables ints in all modes, clear enables ints in kernel mode only) */
				u32 CH:1;		/* Bit 18: Status of most recent cache instruction (set for hit, clear for miss) */
				u32 unused1:3;
				u32 BEV:1;		/* Bit 22: if set, use bootstrap for TLB/general exceptions */
				u32 DEV:1;		/* Bit 23: if set, use bootstrap for perf/debug exceptions */
				u32 unused2:2;
				u32 FR:1;		/* (?) */
				u32 unused3:1;
				u32 CU:4;		/* Bits 28-31: Co-processor Usable flag */
			} b;
			u32 val;
		} Status;
		u32   Cause,    EPC,       PRid,
			Config,   LLAddr,    WatchLO,   WatchHI,
			XContext, Reserved1, Reserved2, Debug,
			DEPC,     PerfCnt,   ErrCtl,    CacheErr,
			TagLo,    TagHi,     ErrorEPC,  DESAVE;
	} n;
	u32 r[32];
} CP0regs;

typedef struct cpuRegisters {
	GPRregs GPR;		/* GPR regs */
	/* NOTE: don't change order since recompiler uses it */
	GPR_reg HI;
	GPR_reg LO;			/* hi & log 128bit wide */
	CP0regs CP0;		/* is COP0 32bit? */
	u32 sa;				/* shift amount (32bit), needs to be 16 byte aligned */
	u32 pc;				/* Program counter, when changing offset in struct, check iR5900-X.S to make sure offset is correct */
	u32 code;			/* current instruction */
	PERFregs PERF;
	u32 eCycle[32];
	u64 sCycle[32];		/* for internal counters */
	u64 cycle;			/* calculate cpucycles.. */
	u32 interrupt;
	int branch;
	int opmode;			/* operating mode */
	u32 tempcycles;
	u32 dmastall;
	u32 pcWriteback;

	/* if cpuRegs.cycle is greater than this cycle, should check cpuEventTest for updates */
	u64 nextEventCycle;
	u64 lastEventCycle;
	u64 lastCOP0Cycle;
	u64 lastPERFCycle[2];
} cpuRegisters;

/* used for optimization */
typedef union GPR_reg64 {
	u64 UD[1];      /* 64 bits */
	s64 SD[1];
	u32 UL[2];
	s32 SL[2];
	u16 US[4];
	s16 SS[4];
	u8  UC[8];
	s8  SC[8];
} GPR_reg64;

typedef union FPRreg {
	float f;
	u32 UL;
	s32 SL;				/* signed 32bit used for sign extension in interpreters. */
} FPRreg;

typedef struct fpuRegisters {
	FPRreg fpr[32];		/* 32bit floating point registers */
	u32 fprc[32];		/* 32bit floating point control registers */
	FPRreg ACC;			/* 32 bit accumulator */
	u32 ACCflag;        /* an internal accumulator overflow flag */
} fpuRegisters;

typedef struct tlbs
{
	u32 PageMask,EntryHi;
	u32 EntryLo0,EntryLo1;
	u32 Mask, nMask;
	u32 G;
	u32 ASID;
	u32 VPN2;
	u32 PFN0;
	u32 PFN1;
	u32 S;
} tlbs;

#ifndef _PC_

/* ////////////////////////////////////////////////////////////////// */
/* R5900 Instruction Macros */

#define _PC_       cpuRegs.pc       /* The next PC to be executed - only used in this header and R3000A.h */

#define _Funct_          ((cpuRegs.code      ) & 0x3F)  /* The funct part of the instruction register */
#define _Rd_             ((cpuRegs.code >> 11) & 0x1F)  /* The rd part of the instruction register */
#define _Rt_             ((cpuRegs.code >> 16) & 0x1F)  /* The rt part of the instruction register */
#define _Rs_             ((cpuRegs.code >> 21) & 0x1F)  /* The rs part of the instruction register */
#define _Sa_             ((cpuRegs.code >>  6) & 0x1F)  /* The sa part of the instruction register */
#define _Im_             ((u16)cpuRegs.code) /* The immediate part of the instruction register */
#define _InstrucTarget_  (cpuRegs.code & 0x03ffffff)    /* The target part of the instruction register */

#define _Imm_	((s16)cpuRegs.code) /* sign-extended immediate */
#define _ImmU_	(cpuRegs.code&0xffff) /* zero-extended immediate */
#define _ImmSB_	(cpuRegs.code&0x8000) /* gets the sign-bit of the immediate value */

#define _Opcode_ (cpuRegs.code >> 26 )

#define _JumpTarget_     ((_InstrucTarget_ << 2) + (_PC_ & 0xf0000000))   /* Calculates the target during a jump instruction */
#define _BranchTarget_   (((s32)(s16)_Im_ * 4) + _PC_)                 /* Calculates the target during a branch instruction */
#define _TrapCode_       ((u16)cpuRegs.code >> 6)	/* error code for non-immediate trap instructions. */

#define _SetLink(x)     (cpuRegs.GPR.r[x].UD[0] = _PC_ + 4)       /* Sets the return address in the link register */

#endif

#ifdef __cplusplus
extern "C" {
#endif
	PCSX2_ALIGN(16) extern cpuRegisters cpuRegs;
	PCSX2_ALIGN(16) extern fpuRegisters fpuRegs;
	PCSX2_ALIGN(16) extern tlbs tlb[48];
#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif
/* R5900.c; R3000A.c reads it */
extern retro_atomic_int_t eeEventTestIsActive;
#ifdef __cplusplus
}
#endif


/* This is a special form of the interpreter's doBranch that is run from various */
/* parts of the Recs (namely COP0's branch codes and stuff). */
#ifdef __cplusplus
extern "C" {
#endif
void intUpdateCPUCycles(void);
void intSetBranch(void);
void intDoBranch(u32 target);
/* Interpreter.c: a block's worth of instructions interpreted for a
 * recompiler, and its CancelInstruction while one runs */
void eeInterpretBlock(void);
void eeInterpretCancel(void);
#ifdef __cplusplus
}
#endif

/* modules loaded at hardcoded addresses by the kernel.
 *
 * static: a bare `const u32` is internal linkage in C++ but external in C,
 * so without it every C unit including this header defines them again and
 * the link fails on the second one. */
static const u32 EEKERNEL_START	= 0;
static const u32 EENULL_START	= 0x81FC0;
static const u32 EELOAD_START	= 0x82000;
static const u32 EELOAD_SIZE	= 0x20000; /* overestimate for searching */
#ifdef __cplusplus
extern "C" {
#endif
/* R5900.c; the interpreter's boot loop (Interpreter.c) drives them. */
extern u32 g_eeloadMain, g_eeloadExec;

extern void eeGameStarting(void);
extern void eeloadHook(void);
extern void eeloadHook2(void);
#ifdef __cplusplus
}
#endif

/* -------------------------------------------------------------------------------------- */
/*  R5900cpu */
/* -------------------------------------------------------------------------------------- */
typedef struct R5900cpu
{
	/* Memory allocation function, for allocating virtual memory spaces needed by */
	/* the virtual cpu provider.  Allocating additional heap memory from this method is */
	/* NOT recommended.  Heap allocations should be performed by Reset only.  This */
	/* maximizes the likeliness of reservations claiming addresses they prefer. */
	void (*Reserve)(void);

	/* Deallocates ram allocated by Allocate, Reserve, and/or by runtime code execution. */

	void (*Shutdown)(void);

	/* Initializes / Resets code execution states. Typically implementation is only */
	/* needed for recompilers, as interpreters have no internal execution states and */
	/* rely on the CPU/VM states almost entirely. */

	void (*Reset)(void);

	/* Executes code until a break is signaled.  Execution can be paused or suspended */
	/* via thread-style signals that are handled by CheckExecutionState callbacks. */
	/* Execution Breakages are handled the same way, where-by a signal causes the Execute */
	/* call to return at the nearest state check (typically handled internally using */
	/* either C++ exceptions or setjmp/longjmp). */


	void (*Execute)(void);

	/* Immediately exits execution of recompiled code if we are in a state to do so, or */
	/* queues an exit as soon as it is safe. Safe in this case refers to whether we are */
	/* currently executing events or not. */
	void (*ExitExecution)(void);

	/* Cancels the currently-executing instruction, returning to the main loop. */
	/* Currently only works for the interpreter. */
	void (*CancelInstruction)(void);

	/* Manual recompiled code cache clear; typically useful to recompilers only.  Size is */
	/* in MIPS words (32 bits).  Dev note: this callback is nearly obsolete, and might be */
	/* better off replaced with some generic API callbacks from VTLB block protection. */
	/* Also: the calls from COP0's TLB remap code should be replaced with full recompiler */
	/* resets, since TLB remaps affect more than just the code they contain (code that */
	/* may reference the remapped blocks via memory loads/stores, for example). */
	void (*Clear)(u32 Addr, u32 Size);
} R5900cpu;

#ifdef __cplusplus
extern "C" {
#endif
extern R5900cpu *Cpu;
extern R5900cpu intCpu;
extern R5900cpu recCpu;
#ifdef __cplusplus
}
#endif

enum EE_intProcessStatus
{
	INT_NOT_RUNNING = 0,
	INT_RUNNING,
	INT_REQ_LOOP
};

typedef enum EE_EventType
{
	DMAC_VIF0	= 0,
	DMAC_VIF1,
	DMAC_GIF,
	DMAC_FROM_IPU,
	DMAC_TO_IPU,
	DMAC_SIF0,
	DMAC_SIF1,
	DMAC_SIF2,
	DMAC_FROM_SPR,
	DMAC_TO_SPR,

	DMAC_MFIFO_VIF,
	DMAC_MFIFO_GIF,

	/* We're setting error conditions through hwDmacIrq, so these correspond to the conditions above. */
	DMAC_STALL_SIS		= 13, /* SIS */
	DMAC_MFIFO_EMPTY	= 14, /* MEIS */
	DMAC_BUS_ERROR		= 15, /* BEIS */

	DMAC_GIF_UNIT,
	VIF_VU0_FINISH,
	VIF_VU1_FINISH,
	IPU_PROCESS,
	VU_MTVU_BUSY
} EE_EventType;

#ifdef __cplusplus
extern "C" {
#endif
/* R5900.c; the SIF DMA units (Sif0.c, Sif1.c, sif2.c) schedule through it. */
extern void CPU_INT( EE_EventType n, s32 ecycle );
#ifdef __cplusplus
}
#endif
/* Hw.c */
#ifdef __cplusplus
extern "C" {
#endif
extern uint intcInterrupt(void);
extern uint dmacInterrupt(void);
#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif
/* R5900.c */
extern void cpuReset(void);
/* R5900.c; the interpreter ops (R5900OpcodeImpl.c) raise through it. */
extern void cpuException(u32 code, u32 bd);
/* R5900OpcodeImpl.c; cpuReset clears the DECI2 state through it. */
extern void Deci2Reset(void);
#ifdef __cplusplus
}
#endif
/* Memory.c's unmapped-page handlers raise them. */
#ifdef __cplusplus
extern "C" {
#endif
void cpuTlbMiss(u32 addr, u32 bd, u32 excode);
void cpuTlbMod(u32 addr, u32 bd);
u32 cpuStoreAddress(void);
int cpuInsnIsStore(u32 code);
#ifdef __cplusplus
}
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Goemon's TLB cache, hooked from the interpreter's JAL and JR. */
extern void GoemonPreloadTlb(void);
extern void GoemonUnloadTlb(u32 key);
#ifdef __cplusplus
}
#endif

/* R5900.c; the VIF DMA (Vif1_Dma.c, Vif1_MFIFO.c) paces itself on
 * cpuGetCycles. */
#ifdef __cplusplus
extern "C" {
#endif
extern int  cpuTestCycle( u64 startCycle, s32 delta );
extern int cpuGetCycles(void);
#ifdef __cplusplus
}
#endif

/* For the recompilers and the interpreter (Interpreter.c). */
#ifdef __cplusplus
extern "C" {
#endif
extern void _cpuEventTest_Shared(void);
#ifdef __cplusplus
}
#endif

/* R5900.c; Hw.c and Dmac.c raise interrupts through them. */
#ifdef __cplusplus
extern "C" {
#endif
extern void cpuTestINTCInts(void);
extern void cpuTestDMACInts(void);
#ifdef __cplusplus
}
#endif

/* ////////////////////////////////////////////////////////////////// */
/* Exception Codes */

#define EXC_CODE(x)     ((x)<<2)

#define EXC_CODE_Int    EXC_CODE(0)
#define EXC_CODE_Mod    EXC_CODE(1)     /* TLB Modification exception */
#define EXC_CODE_TLBL   EXC_CODE(2)     /* TLB Miss exception (load or instruction fetch) */
#define EXC_CODE_TLBS   EXC_CODE(3)     /* TLB Miss exception (store) */
#define EXC_CODE_AdEL   EXC_CODE(4)
#define EXC_CODE_AdES   EXC_CODE(5)
#define EXC_CODE_IBE    EXC_CODE(6)
#define EXC_CODE_DBE    EXC_CODE(7)
#define EXC_CODE_Sys    EXC_CODE(8)
#define EXC_CODE_Bp     EXC_CODE(9)
#define EXC_CODE_Ri     EXC_CODE(10)
#define EXC_CODE_CpU    EXC_CODE(11)
#define EXC_CODE_Ov     EXC_CODE(12)
#define EXC_CODE_Tr     EXC_CODE(13)
#define EXC_CODE_FPE    EXC_CODE(15)
#define EXC_CODE_WATCH  EXC_CODE(23)
#define EXC_CODE__MASK  0x0000007c
#define EXC_CODE__SHIFT 2
