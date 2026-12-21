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


#include <retro_atomic.h>
#include <faulthandler.h>
#include <stdio.h>
#include <string.h>
#include <compat/strl.h>

#include "Common.h"
#include "Profiler.h"


#include "ps2/BiosTools.h"
#include "R5900.h"
#include "R3000A.h"
#include "ps2/pgifio.h"
#include "VUmicro.h"
#include "COP0.h"
#include "VMHost.h"
#include "HotConfig.h"
#include "ps2/HwInternal.h"

#include "Counters.h"
#include "Hw.h"
#include "SPR.h"
#include "Gif.h"
#include "Sif.h"
#include "Vif.h"
#include "Vif_Dma.h"
#include "IPU/IPU_hw.h"

#include "Elfheader.h"
#include "CDVD/CDVD.h"

#include "R5900OpcodeTables.h"

s32 EEsCycle;		/* used to sync the IOP to the EE */
u64 EEoCycle;

PCSX2_ALIGN(16) tlbs tlb[48];
R5900cpu *Cpu = NULL;

bool g_SkipBiosHack; /* set at boot if the skip bios hack is on, reset before the game has started */
bool g_GameStarted; /* set when we reach the game's entry point or earlier if the entry point cannot be determined */
bool g_GameLoading; /* EELOAD has been called to load the game */

#define EE_WAIT_CYCLES 3072

retro_atomic_int_t eeEventTestIsActive = RETRO_ATOMIC_INT_INITIALIZER(0);
static enum EE_intProcessStatus eeRunInterruptScan = INT_NOT_RUNNING;

u32 g_eeloadMain = 0, g_eeloadExec = 0, g_osdsys_str = 0;

/* I don't know how much space for args there is in the memory block used for args in full boot mode,
but in fast boot mode, the block we use can fit at least 16 argv pointers (varies with BIOS version).
The second EELOAD call during full boot has three built-in arguments ("EELOAD rom0:PS2LOGO <ELF>"),
meaning that only the first 13 game arguments supplied by the user can be added on and passed through.
In fast boot mode, 15 arguments can fit because the only call to EELOAD is "<ELF> <<args>>". */
#define KMAXARGS 16
static uptr g_argPtrs[KMAXARGS];

void cpuReset(void)
{
	sys_memory_reset(GetVmMemory());

	memset(&cpuRegs, 0, sizeof(cpuRegs));
	memset(&fpuRegs, 0, sizeof(fpuRegs));
	memset(&tlb, 0, sizeof(tlb));

	cpuRegs.pc				= 0xbfc00000; /* set pc reg to stack */
	cpuRegs.CP0.n.Config	= 0x440;
	cpuRegs.CP0.n.Status.val= 0x70400004; /* 0x10900000 <-- wrong; // COP0 enabled | BEV = 1 | TS = 1 */
	cpuRegs.CP0.n.PRid		= 0x00002e20; /* PRevID = Revision ID, same as R5900 */
	fpuRegs.fprc[0]			= 0x00002e30; /* fpu Revision.. */
	fpuRegs.fprc[31]		= 0x01000001; /* fpu Status/Control */

	cpuRegs.nextEventCycle = cpuRegs.cycle + 4;
	EEsCycle = 0;
	EEoCycle = cpuRegs.cycle;

	psxReset();
	pgifInit();

	Deci2Reset();

	g_SkipBiosHack = emu_config_boot2_injection();
	AllowParams1 = !g_SkipBiosHack;
	AllowParams2 = !g_SkipBiosHack;

	ElfCRC = 0;
	DiscSerial[0] = '\0';
	ElfEntry = -1;
	g_GameStarted = false;
	g_GameLoading = false;

	/* FIXME: LastELF should be reset on media changes as well as on CPU resets, in */
	/* the very unlikely case that a user swaps to another media source that "looks" */
	/* the same (identical ELF names) but is actually different (devs actually could */
	/* run into this while testing minor binary hacked changes to ISO images, which */
	/* is why I found out about this) --air */
	LastELF[0] = '\0';

	g_eeloadMain = 0, g_eeloadExec = 0, g_osdsys_str = 0;
}

void cpuException(u32 code, u32 bd)
{
	bool checkStatus;
	u32 offset          = 0;

	cpuRegs.branch      = 0; /* Tells the interpreter that an exception occurred during a branch. */
	cpuRegs.CP0.n.Cause = code & 0xffff;

	if(cpuRegs.CP0.n.Status.b.ERL == 0)
	{
		/* Error Level 0-1 */
		checkStatus = (cpuRegs.CP0.n.Status.b.BEV == 0); /* for TLB/general exceptions */

		if (((code & 0x7C) >= 0x8) && ((code & 0x7C) <= 0xC))
			offset = 0x0; /* TLB Refill */
		else if ((code & 0x7C) == 0x0)
			offset = 0x200; /* Interrupt */
		else
			offset = 0x180; /* Everything else */
	}
	else
	{
		/* Error Level 2 */
		checkStatus = (cpuRegs.CP0.n.Status.b.DEV == 0); /* for perf/debug exceptions */

		if ((code & 0x38000) <= 0x8000 )
		{
			/* Reset / NMI */
			cpuRegs.pc = 0xBFC00000;
			return;
		}
		else if((code & 0x38000) == 0x10000)
			offset = 0x80; /* Performance Counter */
		else if((code & 0x38000) == 0x18000)
			offset = 0x100; /* Debug */
	}

	if (cpuRegs.CP0.n.Status.b.EXL == 0)
	{
		cpuRegs.CP0.n.Status.b.EXL = 1;
		cpuRegs.CP0.n.EPC          = cpuRegs.pc;
		if (bd)
		{
			cpuRegs.CP0.n.EPC   -= 4;
			cpuRegs.CP0.n.Cause |= 0x80000000;
		}
		else
			cpuRegs.CP0.n.Cause &= ~0x80000000;
	}
	else
		offset = 0x180; /* Override the cause */

	if (checkStatus)
		cpuRegs.pc = 0x80000000 + offset;
	else
		cpuRegs.pc = 0xBFC00200 + offset;
}

/* An access misses the vtlb either because no TLB entry matches the
 * address (TLB Refill, vector 0x000) or because an entry matches but the
 * V bit of the half it selects is clear (TLB Invalid, vector 0x180). Both
 * carry the same ExcCode; only the vector differs. MapTLB never maps a
 * page whose V bit is clear, so both cases land here and the entry has to
 * be looked up to tell them apart. Linux relies on the second one: its
 * refill handler installs not-present PTEs, and do_page_fault() is only
 * reached through the general vector. Only the miss path pays for this. */
static int cpuTlbMissMatchesInvalid(u32 addr)
{
	const u32 asid = cpuRegs.CP0.n.EntryHi & 0xff;
	int i;

	for (i = 0; i < 48; i++)
	{
		const tlbs *t = &tlb[i];

		if (t->S)
			continue;
		if ((((addr >> 13) & ~t->Mask) << 13) != t->VPN2)
			continue;
		if (!t->G && (t->ASID & 0xff) != asid)
			continue;

		/* The bit above the page offset picks EntryLo0 or EntryLo1:
		 * bit 12 for 4K pages, bit 14 for 16K, and so on. */
		if (addr & ((t->Mask + 1) << 12))
			return !(t->EntryLo1 & 0x2);
		return !(t->EntryLo0 & 0x2);
	}

	return 0;
}

/* BadVAddr, Context and EntryHi's VPN2 for a TLB exception at addr; the
 * ASID stays. */
static void cpuTlbExceptionRegs(u32 addr)
{
	cpuRegs.CP0.n.BadVAddr = addr;
	cpuRegs.CP0.n.Context &= 0xFF80000F;
	cpuRegs.CP0.n.Context |= (addr >> 9) & 0x007FFFF0;
	cpuRegs.CP0.n.EntryHi = (addr & 0xFFFFE000) | (cpuRegs.CP0.n.EntryHi & 0x1FFF);
}

/* TLB Modified: a store to a page whose entry has V set and D clear. It
 * goes to the general vector like any exception other than a refill. */
void cpuTlbMod(u32 addr, u32 bd)
{
	cpuTlbExceptionRegs(addr);
	cpuRegs.pc -= 4;
	cpuException(EXC_CODE_Mod, bd);
}

/* Whether an EE instruction stores: SB SH SWL SW SDL SDR SWR SD SQ, SC and
 * SCD, SWC1 and SQC2. The unaligned ones read before they write, and a
 * miss on that read is still a store miss (TLBS) on hardware. */
int cpuInsnIsStore(u32 code)
{
	switch (code >> 26)
	{
		case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E:
		case 0x1F: case 0x3F: case 0x38: case 0x3C: case 0x39: case 0x3E:
			return 1;
		default:
			return 0;
	}
}

/* The virtual address the instruction being interpreted stores to: every
 * EE store (SB..SQ, SWL/SWR/SDL/SDR, SC, SWC1, SQC2) is base + offset. */
u32 cpuStoreAddress(void)
{
	return cpuRegs.GPR.r[_Rs_].UL[0] + (s32)(s16)_Imm_;
}

void cpuTlbMiss(u32 addr, u32 bd, u32 excode)
{
	const int invalid = cpuTlbMissMatchesInvalid(addr);

	cpuTlbExceptionRegs(addr);

	cpuRegs.pc -= 4;
	cpuException(excode, bd);

	/* cpuException picked the refill vector for ExcCode 2/3 (or already
	 * moved to 0x180 because EXL was set). A matching entry with V clear
	 * is TLB Invalid: same ExcCode, general vector. With ERL set the
	 * exception went to the reset vector instead; leave that alone. */
	if (invalid && cpuRegs.CP0.n.Status.b.ERL == 0)
		cpuRegs.pc = (cpuRegs.pc & ~0x1ffu) | 0x180;
}

int cpuGetCycles(void)
{
	const int cycles = (cpuRegs.sCycle[VU_MTVU_BUSY] + cpuRegs.eCycle[VU_MTVU_BUSY]) - cpuRegs.cycle;
	return ((!EMU_THREAD_VU1 || EMU_INSTANT_VU1)) ? 1 : pcsx2_max_i(1, cycles);
}

/* tests the cpu cycle against the given start and delta values. */
/* Returns true if the delta time has passed. */
int cpuTestCycle(u64 startCycle, s32 delta)
{
	/* typecast the conditional to signed so that things don't explode */
	/* if the startCycle is ahead of our current cpu cycle. */
	return (int)(cpuRegs.cycle - startCycle) >= delta;
}

static __fi void TESTINT(u8 n, void (*callback)(void))
{
	if (!g_GameStarted || (emu_hot & EMU_HOT_INSTANT_DMA) || cpuTestCycle(cpuRegs.sCycle[n], cpuRegs.eCycle[n]))
	{
		cpuRegs.interrupt &= ~(1 << n);
		cpuRegs.dmastall  &= ~(1 << n);
		callback();
	}
	else
	{
		if ((int)(cpuRegs.nextEventCycle - cpuRegs.sCycle[n]) > (int)cpuRegs.eCycle[n])
			cpuRegs.nextEventCycle = cpuRegs.sCycle[n] + cpuRegs.eCycle[n];
	}
}

/* [TODO] move this function to Dmac.cpp, and remove most of the DMAC-related headers from */
/* being included into R5900.c. */
static __fi bool _cpuTestInterrupts(void)
{
	if (!dmacRegs.ctrl.DMAE || (psHu8(DMAC_ENABLER+2) & 1))
		return false;

	eeRunInterruptScan = INT_RUNNING;

	while (eeRunInterruptScan == INT_RUNNING)
	{
		/* These are 'pcsx2 interrupts', they handle asynchronous stuff
		   that depends on the cycle timings */
		if ((cpuRegs.interrupt & (1 << VU_MTVU_BUSY)))
		{
			if (!g_GameStarted || (emu_hot & EMU_HOT_INSTANT_DMA) || cpuTestCycle(cpuRegs.sCycle[VU_MTVU_BUSY], cpuRegs.eCycle[VU_MTVU_BUSY]))
			{
				cpuRegs.interrupt             &= ~(1 << VU_MTVU_BUSY);
				cpuRegs.dmastall              &= ~(1 << VU_MTVU_BUSY);
				vuRegs[0].VI[REG_VPU_STAT].UL &= ~0xFF00;
			}
			else
			{
				if ((int)(cpuRegs.nextEventCycle - cpuRegs.sCycle[VU_MTVU_BUSY]) > (int)cpuRegs.eCycle[VU_MTVU_BUSY])
					cpuRegs.nextEventCycle = cpuRegs.sCycle[VU_MTVU_BUSY] + cpuRegs.eCycle[VU_MTVU_BUSY];
			}
		}

		if ((cpuRegs.interrupt & (1 << DMAC_VIF1)))
			TESTINT(DMAC_VIF1, vif1Interrupt);
		if ((cpuRegs.interrupt & (1 << DMAC_GIF)))
			TESTINT(DMAC_GIF, gifInterrupt);
		if ((cpuRegs.interrupt & (1 << DMAC_SIF0)))
			TESTINT(DMAC_SIF0, EEsif0Interrupt);
		if ((cpuRegs.interrupt & (1 << DMAC_SIF1)))
			TESTINT(DMAC_SIF1, EEsif1Interrupt);
		/* Profile-guided Optimization (sorta) */
		/* The following ints are rarely called.  Encasing them in a conditional */
		/* as follows helps speed up most games. */

		if (cpuRegs.interrupt & (
			  (1 << DMAC_VIF0)
			| (1 << DMAC_FROM_IPU)
			| (1 << DMAC_TO_IPU)
			| (1 << DMAC_FROM_SPR)
			| (1 << DMAC_TO_SPR)
			| (1 << DMAC_MFIFO_VIF)
			| (1 << DMAC_MFIFO_GIF)
			| (1 << VIF_VU0_FINISH)
			| (1 << VIF_VU1_FINISH)
			| (1 << IPU_PROCESS)))
		{
			if ((cpuRegs.interrupt & (1 << DMAC_VIF0)))
				TESTINT(DMAC_VIF0, vif0Interrupt);

			if ((cpuRegs.interrupt & (1 << DMAC_FROM_IPU)))
				TESTINT(DMAC_FROM_IPU, ipu0Interrupt);
			if ((cpuRegs.interrupt & (1 << DMAC_TO_IPU)))
				TESTINT(DMAC_TO_IPU, ipu1Interrupt);
			if ((cpuRegs.interrupt & (1 << IPU_PROCESS)))
				TESTINT(IPU_PROCESS, IPUProcessInterrupt);

			if ((cpuRegs.interrupt & (1 << DMAC_FROM_SPR)))
				TESTINT(DMAC_FROM_SPR, SPRFROMinterrupt);
			if ((cpuRegs.interrupt & (1 << DMAC_TO_SPR)))
				TESTINT(DMAC_TO_SPR, SPRTOinterrupt);

			if ((cpuRegs.interrupt & (1 << DMAC_MFIFO_VIF)))
				TESTINT(DMAC_MFIFO_VIF, vifMFIFOInterrupt);
			if ((cpuRegs.interrupt & (1 << DMAC_MFIFO_GIF)))
				TESTINT(DMAC_MFIFO_GIF, gifMFIFOInterrupt);

			if ((cpuRegs.interrupt & (1 << VIF_VU0_FINISH)))
				TESTINT(VIF_VU0_FINISH, vif0VUFinish);
			if ((cpuRegs.interrupt & (1 << VIF_VU1_FINISH)))
				TESTINT(VIF_VU1_FINISH, vif1VUFinish);
		}

		if (eeRunInterruptScan == INT_REQ_LOOP)
			eeRunInterruptScan = INT_RUNNING;
		else
			break;
	}

	eeRunInterruptScan = INT_NOT_RUNNING;

	if ((cpuRegs.interrupt & 0x1FFFF) & ~cpuRegs.dmastall)
		return true;
	return false;
}

/* Checks the COP0.Status for exception enablings. */
/* Exception handling for certain modes is *not* currently supported, this function filters */
/* them out.  Exceptions while the exception handler is active (EIE), or exceptions of any */
/* level other than 0 are ignored here. */
static bool cpuIntsEnabled(int Interrupt)
{
	bool IntType = !!(cpuRegs.CP0.n.Status.val & Interrupt); /* Choose either INTC or DMAC, depending on what called it */
	return IntType && cpuRegs.CP0.n.Status.b.EIE && cpuRegs.CP0.n.Status.b.IE &&
		!cpuRegs.CP0.n.Status.b.EXL && (cpuRegs.CP0.n.Status.b.ERL == 0);
}

/* Shared portion of the branch test, called from both the Interpreter */
/* and the recompiler.  (moved here to help alleviate redundant code) */
void _cpuEventTest_Shared(void)
{
	uint mask;
	int nextIopEventDeta;
	retro_atomic_store_release_int(&eeEventTestIsActive, 1);
	cpuRegs.nextEventCycle = cpuRegs.cycle + EE_WAIT_CYCLES;
	cpuRegs.lastEventCycle = cpuRegs.cycle;
	/* ---- INTC / DMAC (CPU-level Exceptions) ----------------- */
	/* Done first because exceptions raised during event tests need to be postponed a few */
	/* cycles (fixes Grandia II [PAL], which does a spin loop on a vsync and expects to */
	/* be able to read the value before the exception handler clears it). */

	mask = intcInterrupt() | dmacInterrupt();
	if (cpuIntsEnabled(mask))
	{
		cpuException(mask, cpuRegs.branch);
	}


	/* ---- Counters ------------- */
	/* Important: the vsync counter must be the first to be checked.  It includes emulation */
	/* escape/suspend hooks, and it's really a good idea to suspend/resume emulation before */
	/* doing any actual meaningful branchtest logic. */

	if (cpuTestCycle(nextStartCounter, nextDeltaCounter))
	{
		rcntUpdate();
		/* Perfs are updated when read by games (COP0's MFC0/MTC0 instructions), so we need */
		/* only update them at semi-regular intervals to keep cpuRegs.cycle from wrapping */
		/* around twice on us btween updates.  Hence this function is called from the cpu's */
		/* Counters update. */
		COP0_UpdatePCCR();
	}

	cpuRegs.CP0.n.Count += cpuRegs.cycle - cpuRegs.lastCOP0Cycle;
	cpuRegs.lastCOP0Cycle = cpuRegs.cycle;

	/* fixme: this looks like a hack to make up for the fact that the TIMR */
	/* doesn't yet have a proper mechanism for setting itself up on a nextEventCycle. */
	/* A proper fix would schedule the TIMR to trigger at a specific cycle anytime */
	/* the Count or Compare registers are modified. */

	if (       (cpuRegs.CP0.n.Status.val & 0x8000)
		&& (cpuRegs.CP0.n.Count >= cpuRegs.CP0.n.Compare)
		&& (cpuRegs.CP0.n.Count  < cpuRegs.CP0.n.Compare+1000))
		cpuException(0x808000, cpuRegs.branch);

	/* ---- Interrupts ------------- */
	/* These are basically just DMAC-related events, which also piggy-back the same bits as */
	/* the PS2's own DMA channel IRQs and IRQ Masks. */

	if (cpuRegs.interrupt)
	{
		/* This is a BIOS hack because the coding in the BIOS is terrible but the bug is masked by Data Cache */
		/* where a DMA buffer is overwritten without waiting for the transfer to end, which causes the fonts to get all messed up */
		/* so to fix it, we run all the DMA's instantly when in the BIOS. */
		/* Only use the lower 17 bits of the cpuRegs.interrupt as the upper bits are for VU0/1 sync which can't be done in a tight loop */
		if ((!g_GameStarted || (emu_hot & EMU_HOT_INSTANT_DMA)) && dmacRegs.ctrl.DMAE && !(psHu8(DMAC_ENABLER + 2) & 1) && (cpuRegs.interrupt & 0x1FFFF))
		{
			while ((cpuRegs.interrupt & 0x1FFFF) && _cpuTestInterrupts())
				;
		}
		else
			_cpuTestInterrupts();
	}


	/* ---- IOP ------------- */
	/* It's important to run a iopEventTest before calling ExecuteBlock. This */
	/* is because the IOP does not always perform branch tests before returning */
	/* (during the prev branch) and also so it can act on the state the EE has */
	/* given it before executing any code. */

	/* The IOP cannot always be run.  If we run IOP code every time through the */
	/* cpuEventTest, the IOP generally starts to run way ahead of the EE. */

	EEsCycle += cpuRegs.cycle - EEoCycle;
	EEoCycle = cpuRegs.cycle;

	if (EEsCycle > 0)
		iopEventAction = true;

	if (iopEventAction)
	{
		const int prof = PROFILE_ZONE_BEGIN(ZONE_IOP_EXEC);
		EEsCycle = psxCpu->ExecuteBlock(EEsCycle);
		PROFILE_ZONE_END(ZONE_IOP_EXEC, prof);

		iopEventAction = false;
	}

	iopEventTest();

	/* ---- VU Sync ------------- */
	/* We're in a EventTest.  All dynarec registers are flushed */
	/* so there is no need to freeze registers here. */
	vucpu_execute_block(CpuVU0, 0);
	vucpu_execute_block(CpuVU1, 0);

	/* ---- Schedule Next Event Test -------------- */

	/* EE's running way ahead of the IOP still, so we should branch quickly to give the */
	/* IOP extra timeslices in short order. */
	nextIopEventDeta = ((psxRegs.iopNextEventCycle - psxRegs.cycle) * 8);
	/* 8 or more cycles behind and there's an event scheduled */
	if (EEsCycle >= nextIopEventDeta)
	{
		if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > 48)
			cpuRegs.nextEventCycle = cpuRegs.cycle + 48;
	}
	else /* Otherwise IOP is caught up/not doing anything so we can wait for the next event. */
	{
		s32 delta = ((psxRegs.iopNextEventCycle - psxRegs.cycle) * 8) - EEsCycle;
		if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > delta)
			cpuRegs.nextEventCycle = cpuRegs.cycle + delta;
	}

	/* Apply vsync and other counter nextDeltaCycles */
	if ((int)(cpuRegs.nextEventCycle - nextStartCounter) > nextDeltaCounter)
		cpuRegs.nextEventCycle = nextStartCounter + nextDeltaCounter;

	retro_atomic_store_release_int(&eeEventTestIsActive, 0);
}

void cpuTestINTCInts(void)
{
	/* Check the COP0's Status register for general interrupt disables, and the 0x400 */
	/* bit (which is INTC master toggle). */
	if (!cpuIntsEnabled(0x400))
		return;

	if ((psHu32(INTC_STAT) & psHu32(INTC_MASK)) == 0)
		return;

	if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > 4)
		cpuRegs.nextEventCycle = cpuRegs.cycle + 4;

	if (retro_atomic_load_acquire_int(&eeEventTestIsActive) && (psxRegs.iopCycleEE > 0))
	{
		psxRegs.iopBreak   += psxRegs.iopCycleEE; /* record the number of cycles the IOP didn't run. */
		psxRegs.iopCycleEE  = 0;
	}
}

void cpuTestDMACInts(void)
{
	/* Check the COP0's Status register for general interrupt disables, and the 0x800 */
	/* bit (which is the DMAC master toggle). */
	if (!cpuIntsEnabled(0x800))
		return;

	if (((psHu16(0xe012) & psHu16(0xe010)) == 0) &&
		((psHu16(0xe010) & 0x8000) == 0))
		return;

	if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > 4)
		cpuRegs.nextEventCycle = cpuRegs.cycle + 4;

	if (retro_atomic_load_acquire_int(&eeEventTestIsActive) && (psxRegs.iopCycleEE > 0))
	{
		psxRegs.iopBreak += psxRegs.iopCycleEE; /* record the number of cycles the IOP didn't run. */
		psxRegs.iopCycleEE = 0;
	}
}

void CPU_INT( EE_EventType n, s32 ecycle)
{
	/* If it's retunning too quick, just rerun the DMA, there's no point in running the EE for < 4 cycles. */
	/* This causes a huge uplift in performance for ONI FMV's. */
	if (ecycle < 4 && !(cpuRegs.dmastall & (1 << n)) && eeRunInterruptScan != INT_NOT_RUNNING)
	{
		eeRunInterruptScan = INT_REQ_LOOP;
		cpuRegs.interrupt |= 1 << n;
		cpuRegs.sCycle[n]  = cpuRegs.cycle;
		cpuRegs.eCycle[n]  = 0;
		return;
	}

	/* EE events happen 8 cycles in the future instead of whatever was requested. */
	/* This can be used on games with PATH3 masking issues for example, or when */
	/* some FMV look bad. */
	if ((emu_hot & EMU_HOT_EE_TIMING) && n < VIF_VU0_FINISH)
		ecycle = 8;

	cpuRegs.interrupt |= 1 << n;
	cpuRegs.sCycle[n]  = cpuRegs.cycle;
	cpuRegs.eCycle[n]  = ecycle;

	/* Interrupt is happening soon: make sure both EE and IOP are aware. */

	if (ecycle <= 28 && psxRegs.iopCycleEE > 0)
	{
		/* If running in the IOP, force it to break immediately into the EE. */
		/* the EE's branch test is due to run. */

		psxRegs.iopBreak   += psxRegs.iopCycleEE; /* record the number of cycles the IOP didn't run. */
		psxRegs.iopCycleEE  = 0;
	}

	if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > (int)cpuRegs.eCycle[n])
		cpuRegs.nextEventCycle = cpuRegs.cycle + cpuRegs.eCycle[n];
}

/* Called from recompilers; define is mandatory. */
void eeGameStarting(void)
{
	if (!g_GameStarted)
	{
		g_GameStarted = true;
		g_GameLoading = false;

		/* GameStartingInThread may issue a reset of the cpu and/or recompilers.  Check for and */
		/* handle such things here: */
		vm_game_starting_on_cpu_thread();
		if (vm_execution_interrupted())
			Cpu->ExitExecution();
	}
}

/* Count arguments, save their starting locations, and replace the space separators with null terminators so they're separate strings */
static int ParseArgumentString(u32 arg_block)
{
	int argc         = 0;
	bool wasSpace    = true; /* status of last char. scanned */
	size_t args_len;
	int i;

	if (!arg_block)
		return 0;

	args_len = strlen((char *)PSM(arg_block));
	for (i = 0; i < (int)args_len; i++)
	{
		const char curchar = *(char *)PSM(arg_block + i);
		bool isSpace;
		if (curchar == '\0')
			break; /* should never reach this */

		isSpace = (curchar == ' ');
		if (isSpace)
		{
			mmap_NoteHostWrite(PSM(arg_block + i), 1);
			memset(PSM(arg_block + i), 0, 1);
		}
		else if (wasSpace) /* then we're at a new arg */
		{
			if (argc < KMAXARGS)
			{
				g_argPtrs[argc] = arg_block + i;
				argc++;
			}
			else
				break;
		}
		wasSpace = isSpace;
	}
	return argc;
}

/* Called from recompilers; define is mandatory. */
/* The disc's boot ELF, and the ELF EELOAD was asked to run. Static: the
 * hook runs on the EE thread only, and two paths would not fit a frame. */
static char s_discelf[PCSX2_PATH_MAX];
static char s_elfname[PCSX2_PATH_MAX];

void eeloadHook(void)
{
	const char* elf_override = vm_elf_override();
	const char* game_args    = emu_config_game_args();
	int disctype, argc, a;

	if (elf_override[0])
	{
		snprintf(s_elfname, sizeof(s_elfname), "host:%s", elf_override);
		cdvdReloadElfInfo(s_elfname);
	}
	else
		cdvdReloadElfInfo(NULL);

	disctype     = GetPS2ElfName(s_discelf, sizeof(s_discelf));
	s_elfname[0] = '\0';
	argc         = cpuRegs.GPR.n.a0.SD[0];
	if (argc) /* calls to EELOAD *after* the first one during the startup process will come here */
	{
		if (argc > 1) /* argv[1] in OSDSYS's invocation "EELOAD <game ELF>" */
			strlcpy(s_elfname, (char*)PSM(memRead32(cpuRegs.GPR.n.a1.UD[0] + 4)), sizeof(s_elfname));

		/* This code fires if the user chooses "full boot". First the Sony Computer Entertainment screen appears. This is the result
		 * of an EELOAD call that does not want to accept launch arguments (but we patch it to do so in eeloadHook2() in fast boot
		 * mode). Then EELOAD is called with the argument "rom0:PS2LOGO". At this point, we do not need any additional tricks
		 * because EELOAD is now ready to accept launch arguments. So in full-boot mode, we simply wait for PS2LOGO to be called,
		 * then we add the desired launch arguments. PS2LOGO passes those on to the game itself as it calls EELOAD a third time. */
		if (game_args[0] && !strcmp(s_elfname, "rom0:PS2LOGO"))
		{
			/* Join all arguments by space characters so they can be processed as one string by ParseArgumentString(), then add the
			 * user's launch arguments onto the end */
			u32    arg_ptr = 0;
			size_t arg_len = 0;
			u32    first_arg_ptr;
			for (a = 0; a < argc; a++)
			{
				arg_ptr = memRead32(cpuRegs.GPR.n.a1.UD[0] + (a * 4));
				arg_len = strlen((char *)PSM(arg_ptr));
				mmap_NoteHostWrite(PSM(arg_ptr + arg_len), 1);
				memset(PSM(arg_ptr + arg_len), 0x20, 1);
			}
			mmap_NoteHostWrite(PSM(arg_ptr + arg_len + 1), 512);
			strlcpy((char *)PSM(arg_ptr + arg_len + 1), game_args, 512);
			first_arg_ptr = memRead32(cpuRegs.GPR.n.a1.UD[0]);
			argc = ParseArgumentString(first_arg_ptr);

			/* Write pointer to next slot in $a1 */
			for (a = 0; a < argc; a++)
				memWrite32(cpuRegs.GPR.n.a1.UD[0] + (a * 4), g_argPtrs[a]);
			cpuRegs.GPR.n.a0.SD[0] = argc;
		}
		/* else it's presumed that the invocation is "EELOAD <game ELF> <<launch args>>", coming from PS2LOGO, and we needn't do
		 * anything more */
	}

	/* If "fast boot" was chosen, then on EELOAD's first call we won't yet know what the game's ELF is. Find the name and write it
	 * into EELOAD's memory. */
	if (g_SkipBiosHack && !s_elfname[0])
	{
		/* The ELF to run instead of the default "rom0:OSDSYS": the
		 * override, else the disc's when it is a PS2 disc. */
		const char* prefix = "";
		const char* elftoload = NULL;
		if (elf_override[0])
		{
			prefix    = "host:";
			elftoload = elf_override;
		}
		else if (disctype == 2)
			elftoload = s_discelf;
		else
			g_SkipBiosHack = false; /* We're not fast booting, so disable it (Fixes some weirdness with the BIOS) */

		/* When fast-booting, we insert the game's ELF name into EELOAD so that the game is called instead of the default call of
		 * "rom0:OSDSYS"; any launch arguments supplied by the user will be inserted into EELOAD later by eeloadHook2() */
		if (elftoload && elftoload[0])
		{
			/* Find and save location of default/fallback call "rom0:OSDSYS"; to be used later by eeloadHook2() */
			for (g_osdsys_str = EELOAD_START; g_osdsys_str < EELOAD_START + EELOAD_SIZE; g_osdsys_str += 8) /* strings are 64-bit aligned */
			{
				if (!strcmp((char*)PSM(g_osdsys_str), "rom0:OSDSYS"))
				{
					/* Overwrite OSDSYS with game's ELF name */
					mmap_NoteHostWrite(PSM(g_osdsys_str), EELOAD_START + EELOAD_SIZE - g_osdsys_str);
					snprintf((char*)PSM(g_osdsys_str), EELOAD_START + EELOAD_SIZE - g_osdsys_str, "%s%s", prefix, elftoload);
					g_GameLoading = true;
					return;
				}
			}
		}
	}

	if (!g_GameStarted && ((disctype == 2 && !strcmp(s_elfname, s_discelf)) || disctype == 1))
		g_GameLoading = true;
}

/* Called from recompilers; define is mandatory. */
/* Only called if g_SkipBiosHack is true */
void eeloadHook2(void)
{
	const char* game_args = emu_config_game_args();
	size_t game_len;
	int argc, a;
	uptr block_start;

	if (game_args[0] == '\0')
		return;

	if (!g_osdsys_str)
		return;

	/* Add args string after game's ELF name that was written over "rom0:OSDSYS" by eeloadHook(). In between the ELF name and args */
	/* string we insert a space character so that ParseArgumentString() has one continuous string to process. */
	game_len = strlen((char *)PSM(g_osdsys_str));
	mmap_NoteHostWrite(PSM(g_osdsys_str + game_len), EELOAD_START + EELOAD_SIZE - g_osdsys_str - game_len);
	memset(PSM(g_osdsys_str + game_len), 0x20, 1);
	strlcpy((char *)PSM(g_osdsys_str + game_len + 1), game_args, EELOAD_START + EELOAD_SIZE - g_osdsys_str - game_len - 1);
	argc = ParseArgumentString(g_osdsys_str);

	/* Back up 4 bytes from start of args block for every arg + 4 bytes for start of argv pointer block, write pointers */
	block_start = g_osdsys_str - (argc * 4);
	for (a = 0; a < argc; a++)
		memWrite32(block_start + (a * 4), g_argPtrs[a]);

	/* Save argc and argv as incoming arguments for EELOAD function which calls ExecPS2() */
	cpuRegs.GPR.n.a0.SD[0] = argc;
	cpuRegs.GPR.n.a1.UD[0] = block_start;
}

/* --------------------------------------------------------------------------
 * EE COP1 audit exports (fpaudit differential rig, EE front).
 * Design: tests/fpaudit/EE-COP1-DESIGN.txt. The scratch program lives
 * in high EE RAM, written through the memory system so both engines
 * fetch identically. The recompiler runs it via the public provider
 * interface with the exit pre-armed (ExitExecution sets the flag;
 * a near nextEventCycle forces the first block boundary to test it),
 * so the block executes once and the fastjmp returns Execute. The
 * interpreter is stepped a bounded instruction count through its own
 * export (Interpreter.c). regs_io layout:
 *   fpr[0..31] 4 bytes each | ACC 4 | FCR31 4 | ACCflag 4  (= 140)
 * -------------------------------------------------------------------------- */
/* kseg0: kuseg is mapped only by the TLB, which the audit never sets up. */
#define PS2_AUDIT_EE_SCRATCH 0x81000000u

/* Write-protects the RAM page under vaddr as a recompiler does once it has
 * compiled code from it. swdraw puts it on by hand: in its BIOS-only run
 * the arm64 EE is still interpreted, and a CPU reset must take it off. */
PS2_AUDIT_EXPORT
void ps2_audit_ee_protect(unsigned vaddr)
{
	mmap_MarkCountedRamPage(vaddr);
}

/* Software code protection (vtlb.h) for the machine about to be made,
 * as the Switch 2 has: before retro_load_game. tests/smcprot. */
PS2_AUDIT_EXPORT
void ps2_audit_soft_protect(void)
{
	vtlb_SoftProtectRequest();
}

/* Puts the EE past the game's entry point, the state a save state of a
 * running game restores. The arm64 provider runs its JIT only there (see
 * eeExecuteLoop) and interprets the boot, so a test on a synthetic BIOS,
 * which has no game to start, calls this to run its program on the JIT
 * (tests/tlbexc). */
PS2_AUDIT_EXPORT
void ps2_audit_ee_game_started(void)
{
	g_GameStarted = true;
}

extern void ps2_audit_ee_stepn(unsigned n); /* Interpreter.c */
#ifdef ARCH_ARM64
extern void eeJitAuditReset_arm64(void); /* arm64/recR5900_arm64.c */
#endif

PS2_AUDIT_EXPORT
void ps2_audit_ee_prep(const unsigned* words, unsigned nwords)
{
	/* The EE memory system's fault machinery (fastmem, vtlb page
	 * protection) only services faults from threads registered with
	 * the fault filter; unregistered threads' faults abort. The
	 * audit runs on the harness thread, so register for the scope
	 * of every export that can fault. */
	unsigned i;
	retro_faulthandler_register_thread();
	/* Same discipline as the VU prep: full recompiler reset per
	 * program, so no block-cache or branch state leaks between audit
	 * programs (its absence produced ordering-dependent takenness on
	 * branch batteries). */
#ifdef ARCH_ARM64
	if (Cpu == &recCpu)
		eeJitAuditReset_arm64();
	else
#endif
		Cpu->Reset();
	for (i = 0; i < nwords; i++)
		memWrite32(PS2_AUDIT_EE_SCRATCH + i * 4, words[i]);
	Cpu->Clear(PS2_AUDIT_EE_SCRATCH, nwords);
	retro_faulthandler_unregister_thread();
}

PS2_AUDIT_EXPORT
void ps2_audit_ee_exec(int use_interp, unsigned char* regs_io, unsigned ninstr)
{
	unsigned char* p = regs_io;
	const u32 old_pc = cpuRegs.pc;
	const u32 old_cycle_target = cpuRegs.nextEventCycle;
	int i;
	retro_faulthandler_register_thread();
	for (i = 0; i < 32; i++) { memcpy(&fpuRegs.fpr[i].UL, p, 4); p += 4; }
	memcpy(&fpuRegs.ACC.UL, p, 4); p += 4;
	memcpy(&fpuRegs.fprc[31], p, 4); p += 4;
	memcpy(&fpuRegs.ACCflag, p, 4); p += 4;
	/* Four GPRs (r8..r11, 64-bit views) travel with the case so
	 * memory ops have seedable bases and branch batteries have
	 * integer marker targets. */
	for (i = 8; i < 12; i++) { memcpy(&cpuRegs.GPR.r[i].UD[0], p, 8); p += 8; }
	cpuRegs.pc = PS2_AUDIT_EE_SCRATCH;
	if (use_interp)
	{
		ps2_audit_ee_stepn(ninstr);
	}
	else
	{
		const u64 host_fpcr = emu_fpcr_set_fpu();
		/* The exit fires at the first block-boundary event test at or
		 * beyond nextEventCycle; multi-block programs (branches jump
		 * between blocks with event tests in between) need a cycle
		 * budget covering the whole path, not the first block. */
		Cpu->ExitExecution();
		cpuRegs.nextEventCycle = cpuRegs.cycle + ninstr * 2 + 64;
		Cpu->Execute();
		emu_fpcr_restore(host_fpcr);
	}
	cpuRegs.pc = old_pc;
	cpuRegs.nextEventCycle = old_cycle_target;
	p = regs_io;
	for (i = 0; i < 32; i++) { memcpy(p, &fpuRegs.fpr[i].UL, 4); p += 4; }
	memcpy(p, &fpuRegs.ACC.UL, 4); p += 4;
	memcpy(p, &fpuRegs.fprc[31], 4); p += 4;
	memcpy(p, &fpuRegs.ACCflag, 4); p += 4;
	for (i = 8; i < 12; i++) { memcpy(p, &cpuRegs.GPR.r[i].UD[0], 8); p += 8; }
	retro_faulthandler_unregister_thread();
}
