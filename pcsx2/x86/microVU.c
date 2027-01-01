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

/* Micro VU recompiler! - author: cottonvibes(@gmail.com) */

#include <stdio.h>  /* fprintf: dispatcher-cache bound check */
#include <memalign.h>
#include <stdlib.h> /* abort */
#include <string.h> /* memset */

#include "microVU.h"
#include "../HostMem.h"
#include "ps2float.h"


/* ------------------------------------------------------------------ */
/* Micro VU - Main Functions */
/* ------------------------------------------------------------------ */
PCSX2_ALIGN(__pagesize) static u8 vu0_RecDispatchers[mVUdispCacheSize];
PCSX2_ALIGN(__pagesize) static u8 vu1_RecDispatchers[mVUdispCacheSize];

static void mVUreserveCache(microVU* mVU)
{
	size_t alloc_offset;
	/* Micro VU Recompiler Cache */
	mVU->cache_reserve = (struct CodeReserve*)malloc(sizeof(struct CodeReserve));
	code_reserve_init(mVU->cache_reserve);

	alloc_offset = mVU->index ? HOSTMEM_MVU0REC_OFFSET : HOSTMEM_MVU1REC_OFFSET;
	code_reserve_assign(mVU->cache_reserve, &GetVmMemory()->code, alloc_offset, mVU->cacheSize * _1mb);
	mVU->cache = mVU->cache_reserve->baseptr;
}

/* Only run this once per VU! ;) */
void mVUinit(microVU* mVU, uint vuIndex)
{
	memset(&mVU->prog, 0, sizeof(mVU->prog));

	mVU->index        =  vuIndex;
	mVU->cop2         =  0;
	mVU->vuMemSize    = (mVU->index ? 0x4000 : 0x1000);
	mVU->microMemSize = (mVU->index ? 0x4000 : 0x1000);
	mVU->progSize     = (mVU->index ? 0x4000 : 0x1000) / 4;
	mVU->progMemMask  =  mVU->progSize-1;
	mVU->cacheSize    =  mVUcacheReserve;
	mVU->cache        = NULL;
	mVU->dispCache    = NULL;
	mVU->startFunct   = NULL;
	mVU->exitFunct    = NULL;
	mVU->mscalMemo    = (microMscalMemo*)calloc(mVU->progSize / 2, sizeof(microMscalMemo));
	mVU->arena.size   = (mVU->index ? 32 : 16) * _1mb;
	if (!(mVU->arena.base = (u8*)malloc(mVU->arena.size)))
		mVU->arena.size = 0; /* every take spills, and each clean-up resets */
	mVU->arena.used   = 0;
	mVU->arena.spill  = NULL;

	mVUreserveCache(mVU);

	if (vuIndex)
		mVU->dispCache = vu1_RecDispatchers;
	else
		mVU->dispCache = vu0_RecDispatchers;

	if (!mVU->regAlloc)
		mVU->regAlloc = (struct microRegAlloc*)malloc(sizeof(struct microRegAlloc));
	mVUra_init(mVU->regAlloc, mVU->index);
}

/* Resets Rec Data */
void mVUreset(microVU* mVU, int resetReserve)
{
	PageProtectionMode mode;
	u8* z;
	u32 i;
	if (THREAD_VU1)
	{
		/* If MTVU is toggled on during gameplay we need */
		/* to flush the running VU1 program, else it gets in a mess */
		if (vuRegs[0].VI[REG_VPU_STAT].UL & 0x100)
			CpuVU1->Execute(vu1RunCycles);
		vuRegs[0].VI[REG_VPU_STAT].UL &= ~0x100;
	}
	/* Code reserves have no reset state since the reserve rework; the
	 * parameter stays for the call sites. The comment that used to sit
	 * under the old condition had swallowed the first MemProtect field
	 * as the if body, leaving mode.m_read uninitialized on the
	 * resetReserve == 0 path (the mid-game cache-full reset). */
	(void)resetReserve;

	mode.m_read  = 1;
	mode.m_write = 1;
	mode.m_exec  = 0;
	mprotect(mVU->dispCache, mVUdispCacheSize, host_prot(mode));
	memset(mVU->dispCache, 0xcc, mVUdispCacheSize);

	x86Ptr = (u8*)(mVU->dispCache);
	mVUdispatcherAB(mVU);
	mVUdispatcherCD(mVU);
	if (CPU_HAS_AVX512)     mVUemitExactMulStubAVX512(mVU);
	else if (CPU_HAS_SSE41) mVUemitExactMulStub(mVU);
	else                    mVUemitExactMulThunkC(mVU);
	if (CPU_HAS_SSE41)      mVUemitExactMulFullStub(mVU);
	else                    mVUemitExactMulFullThunkC(mVU);
	mVUGenerateWaitMTVU(mVU);
	mVUGenerateCopyPipelineState(mVU);
	mVUGenerateCompareState(mVU);

	if ((uptr)(x86Ptr - (u8*)mVU->dispCache) > (uptr)mVUdispCacheSize)
	{
		/* Emitted helpers overflowed the dispatcher cache: silent
		 * corruption of whatever follows. Fail loudly instead. */
		fprintf(stderr, "microVU%d: dispatcher cache overflow (%u > %u)\n",
			mVU->index, (u32)(x86Ptr - (u8*)mVU->dispCache), (u32)mVUdispCacheSize);
		abort();
	}

	vuRegs[mVU->index].nextBlockCycles = 0;
	memset(&mVU->prog.lpState, 0, sizeof(mVU->prog.lpState));

	/* Program Variables */
	mVU->prog.cleared  =  1;
	mVU->prog.isSame   = -1;
	mVU->prog.cur      = NULL;
	mVU->prog.total    =  0;
	mVU->prog.curFrame =  0;

	/* Setup Dynarec Cache Limits for Each Program */
	z = mVU->cache;
	memset(mVU->mscalMemo, 0, (mVU->progSize / 2) * sizeof(microMscalMemo)); /* dispatch cache resets: every memoized entry pointer dies */
	mVU->prog.codeStart = z;
	mVU->prog.codePtr   = z;
	mVU->prog.codeEnd   = z + ((mVU->cacheSize - mVUcacheSafeZone) * _1mb);

	/* Every program, block and list goes with the arena */
	for (i = 0; i < (mVU->progSize / 2); i++)
	{
		mvu_proglist_clear(&mVU->prog.prog[i]);
		mVU->prog.quick[i].block = NULL;
		mVU->prog.quick[i].prog = NULL;
	}
	mvu_arena_reset(&mVU->arena);

	mode.m_write = 0;
	mode.m_exec  = 1;
	mprotect(mVU->dispCache, mVUdispCacheSize, host_prot(mode));
}

/* Free Allocated Resources */
void mVUclose(microVU* mVU)
{
	u32 i;

	code_reserve_release(mVU->cache_reserve);
	free(mVU->cache_reserve);
	mVU->cache_reserve = NULL;
	mVU->cache_reserve = NULL;

	/* Programs and block managers go with the arena */
	for (i = 0; i < (mVU->progSize / 2); i++)
		mvu_proglist_clear(&mVU->prog.prog[i]);
	mvu_arena_reset(&mVU->arena);
	free(mVU->arena.base);
	mVU->arena.base = NULL;
	mVU->arena.size = 0;
	free(mVU->mscalMemo);
	mVU->mscalMemo = NULL;
}

/* Clears Block Data in specified range */
static __fi void mVUclear(mV, u32 addr, u32 size)
{
	if (!mVU->prog.cleared)
	{
		u32 i;
		mVU->prog.cleared = 1; /* Next execution searches/creates a new microprogram */
		memset(&mVU->prog.lpState, 0, sizeof(mVU->prog.lpState)); /* Clear pipeline state */
		for (i = 0; i < (mVU->progSize / 2); i++)
		{
			mVU->prog.quick[i].block = NULL; /* Clear current quick-reference block */
			mVU->prog.quick[i].prog = NULL; /* Clear current quick-reference prog */
		}
	}
}

/* ------------------------------------------------------------------ */
/* Micro VU - Private Functions */
/* ------------------------------------------------------------------ */

/* Creates a new Micro Program */
static __ri microProgram* mVUcreateProg(microVU* mVU, int startPC)
{
	microProgram* prog = (microProgram*)mvu_arena_take(&mVU->arena, sizeof(microProgram), 64);
	memset(prog, 0, sizeof(microProgram));
	prog->idx = mVU->prog.total++;
	prog->startPC = startPC;
	if(doWholeProgCompare)
		mVUcacheProg(mVU, prog); /* Cache Micro Program */
	return prog;
}

/* Caches Micro Program */
static __ri void mVUcacheProg(microVU* mVU, microProgram* prog)
{
	u32 pos = doWholeProgCompare ? 0 : mVUrange.start;
	const u32 end = doWholeProgCompare ? mVU->microMemSize : mVUrange.end;
	while (pos < end)
	{
		microProgramPage* page = mvu_page(prog, &mVU->arena, pos / 8);
		const u32 offset = pos % MVU_PAGE_BYTES;
		const u32 room = MVU_PAGE_BYTES - offset;
		const u32 n = end - pos < room ? end - pos : room;
		memcpy((u8*)page->data + offset, (u8*)vuRegs[mVU->index].Micro + pos, n);
		pos += n;
	}
}

static int mVUmatchRange(const microProgram* prog, const u8* mem, u32 pos, u32 end)
{
	while (pos < end)
	{
		const microProgramPage* page = prog->pages[pos / MVU_PAGE_BYTES];
		const u32 offset = pos % MVU_PAGE_BYTES;
		const u32 room = MVU_PAGE_BYTES - offset;
		const u32 n = end - pos < room ? end - pos : room;
		if (!page || memcmp((const u8*)page->data + offset, mem + pos, n))
			return 0;
		pos += n;
	}
	return 1;
}

/* Generate Hash for partial program based on compiled ranges... */
u64 mVUrangesHash(microVU* mVU, microProgram* prog)
{
	union
	{
		u64 v64;
		u32 v32[2];
	} hash = {0};
	u32 r;

	for (r = 0; r < prog->ranges.count; r++)
	{
		const microRange* range = &prog->ranges.data[r];
		int i;
		for (i = range->start / 4; i < range->end / 4; i++)
		{
			const microProgramPage* page = prog->pages[i / (2 * MVU_PAGE_PAIRS)];
			const u32 word = page ? page->data[i % (2 * MVU_PAGE_PAIRS)] : 0;
			hash.v32[0] -= word;
			hash.v32[1] ^= word;
		}
	}
	return hash.v64;
}

/* Compare Cached microProgram to vuRegs[mVU->index].Micro */
static __fi int mVUcmpProg(microVU* mVU, microProgram* prog)
{
	if (doWholeProgCompare)
	{
		if (!mVUmatchRange(prog, vuRegs[mVU->index].Micro, 0, mVU->microMemSize))
			return 0;
	}
	else
	{
		u32 r;
		for (r = 0; r < prog->ranges.count; r++)
		{
			const microRange* range = &prog->ranges.data[r];
			if (!mVUmatchRange(prog, vuRegs[mVU->index].Micro, range->start, range->end))
				return 0;
		}
	}
	mVU->prog.cleared = 0;
	mVU->prog.cur = prog;
	mVU->prog.isSame = doWholeProgCompare ? 1 : -1;
	return 1;
}

/* Searches for Cached Micro Program and sets prog.cur to it (returns entry-point to program) */
static __fi void* mVUsearchProgUncached(int vuIndex, u32 startPC, uptr pState)
{
	microVU* mVU = mVUx;
	microProgramQuick* quick = &mVU->prog.quick[vuRegs[mVU->index].start_pc / 8];
	microProgramList*  list  = &mVU->prog.prog[vuRegs[mVU->index].start_pc / 8];

	if (!quick->prog) /* If null, we need to search for new program */
	{
		u32 i;
		for (i = 0; i < list->count; i++)
		{
			microProgram* p = list->data[i];
			int b = !!(mVUcmpProg(mVU, p));

			if (b)
			{
				quick->block = mvu_block(p, startPC / 8);
				quick->prog  = p;
				mvu_proglist_erase(list, i);
				mvu_proglist_push_front(list, quick->prog, &mVU->arena);

				/* Sanity check, in case for some reason the program compilation aborted half way through (JALR for example) */
				if (quick->block == NULL)
				{
					void* entryPoint = mVUblockFetch(mVU, startPC, pState);
					return entryPoint;
				}
				return mVUentryGet(mVU, quick->block, startPC, pState);
			}
		}

		/* If cleared and program not found, make a new program instance */
		mVU->prog.cleared = 0;
		mVU->prog.isSame  = 1;
		mVU->prog.cur     = mVUcreateProg(mVU, vuRegs[mVU->index].start_pc/8);
		{
		void* entryPoint = mVUblockFetch(mVU,  startPC, pState);
		quick->block      = mvu_block(mVU->prog.cur, startPC / 8);
		quick->prog       = mVU->prog.cur;
		mvu_proglist_push_front(list, mVU->prog.cur, &mVU->arena);
		return entryPoint;
		}
	}

	/* If list.quick, then we've already found and recompiled the program ;) */
	mVU->prog.isSame = -1;
	mVU->prog.cur = quick->prog;
	/* Because the VU's can now run in sections and not whole programs at once */
	/* we need to set the current block so it gets the right program back */
	quick->block = mvu_block(mVU->prog.cur, startPC / 8);

	/* Sanity check, in case for some reason the program compilation aborted half way through */
	if (quick->block == NULL)
	{
		void* entryPoint = mVUblockFetch(mVU, startPC, pState);
		return entryPoint;
	}
	return mVUentryGet(mVU, quick->block, startPC, pState);
}

/* The census priced this path: hundreds of thousands of program
 * invocations a second on microprogram-spraying titles, each paying
 * the search plus the block-manager state walk to resolve an answer
 * that rarely changes. The memo resolves a repeat invocation in one
 * pointer compare and one emitted state compare, replicating the
 * quick-hit path's side effects exactly; any miss - program change,
 * state change, cleared quick - falls through to the full search and
 * refills. Entries die with the dispatch cache at reset. */
static __fi void* mVUsearchProg(int vuIndex, u32 startPC, uptr pState)
{
	microVU* mVU = mVUx;
	const u32 idx = vuRegs[mVU->index].start_pc / 8;
	microMscalMemo* slot = &mVU->mscalMemo[idx];
	if (slot->prog && slot->prog == mVU->prog.quick[idx].prog
	 && slot->startPC == startPC
	 && ((u32(*)(void*, void*))mVU->compareStateF)((void*)pState, &slot->state) == 0)
	{
		mVU->prog.isSame = -1;
		mVU->prog.cur = slot->prog;
		mVU->prog.quick[idx].block = mvu_block(slot->prog, startPC / 8);
		return slot->entry;
	}
	{
		/* The query state must be captured before the search runs:
		 * lpState - which pState aliases on the execute path - is a
		 * live variable, overwritten by nested compiles during the
		 * call and by emitted state saves at section exits. The
		 * original fill snapshotted it afterwards, so a nested
		 * compile poisoned the stored key and a later query whose
		 * live state matched the poisoned value received an entry
		 * resolved for a different state - wrong-state execution,
		 * a hang on any title that sync-loops on VU results. The
		 * fill also requires the quick index and the block PC to
		 * agree, captured on both sides of the call, since the
		 * entry depends on both. */
		microRegInfo queryState;
		void* entry;
		microProgram* p;
		memcpy(&queryState, (void*)pState, sizeof(microRegInfo));
		entry = mVUsearchProgUncached(vuIndex, startPC, pState);
		p = mVU->prog.quick[idx].prog;
		if (p && vuRegs[mVU->index].start_pc / 8 == idx)
		{
			slot->prog    = p;
			slot->entry   = entry;
			slot->startPC = startPC;
			memcpy(&slot->state, &queryState, sizeof(microRegInfo));
		}
		return entry;
	}
}

/* ------------------------------------------------------------------ */
/* VU0 / VU1 recompiler providers */
/* ------------------------------------------------------------------ */



void vucpu_rec_vu0_reserve(void)
{
	mVUinit(&microVU0, 0);
}
void vucpu_rec_vu1_reserve(void)
{
	mVUinit(&microVU1, 1);
	mtvu_open();
}

static void rec_vu0_shutdown(void)
{
	mVUclose(&microVU0);
}
static void rec_vu1_shutdown(void)
{
	if (mtvu_is_open())
		mtvu_wait_vu();
	mVUclose(&microVU1);
}

static void rec_vu0_reset(void)
{
	mVUreset(&microVU0, 1);
}

static void rec_vu1_reset(void)
{
	mtvu_wait_vu();
	mtvu_get_changes();
	mVUreset(&microVU1, 1);
}

static void rec_vu0_set_start_pc(u32 startPC)
{
	vuRegs[0].start_pc = startPC;
}

static void rec_vu0_execute(u32 cycles)
{
	vuRegs[0].flags &= ~VUFLAG_MFLAGSET;

	if (!(vuRegs[0].VI[REG_VPU_STAT].UL & 1))
		return;
	vuRegs[0].VI[REG_TPC].UL <<= 3;

	((mVUrecCall)microVU0.startFunct)(vuRegs[0].VI[REG_TPC].UL, cycles);
	vuRegs[0].VI[REG_TPC].UL >>= 3;
	if (vuRegs[microVU0.index].flags & 0x4)
	{
		vuRegs[microVU0.index].flags &= ~0x4;
		hwIntcIrq(6);
	}
}

static void rec_vu1_set_start_pc(u32 startPC)
{
	vuRegs[1].start_pc = startPC;
}

static void rec_vu1_execute(u32 cycles)
{
	if (!THREAD_VU1)
	{
		if (!(vuRegs[0].VI[REG_VPU_STAT].UL & 0x100))
			return;
	}
	vuRegs[1].VI[REG_TPC].UL <<= 3;
	((mVUrecCall)microVU1.startFunct)(vuRegs[1].VI[REG_TPC].UL, cycles);
	vuRegs[1].VI[REG_TPC].UL >>= 3;
	if (vuRegs[microVU1.index].flags & 0x4 && !THREAD_VU1)
	{
		vuRegs[microVU1.index].flags &= ~0x4;
		hwIntcIrq(7);
	}
}

static void rec_vu0_clear(u32 addr, u32 size)
{
	mVUclear(&microVU0, addr, size);
}
static void rec_vu1_clear(u32 addr, u32 size)
{
	mVUclear(&microVU1, addr, size);
}

static void rec_vu1_resume_xgkick(void)
{
	if (!(vuRegs[0].VI[REG_VPU_STAT].UL & 0x100))
		return;
	((mVUrecCallXG)microVU1.startFunctXG)();
}

bool vuJITFreeze(SaveStateBase *s)
{
	if (SaveState_IsSaving(s))
		mtvu_wait_vu();

	SaveState_Freeze(s, microVU0.prog.lpState);
	SaveState_Freeze(s, microVU1.prog.lpState);

	return SaveState_IsOkay(s);
}

const struct VUmicroCpu vucpu_rec_vu0 =
{
	0, 0,
	rec_vu0_shutdown, rec_vu0_reset, rec_vu0_set_start_pc,
	rec_vu0_execute,  rec_vu0_clear, NULL
};

const struct VUmicroCpu vucpu_rec_vu1 =
{
	1, 0,
	rec_vu1_shutdown, rec_vu1_reset, rec_vu1_set_start_pc,
	rec_vu1_execute,  rec_vu1_clear, rec_vu1_resume_xgkick
};

/* Counter readout for the JIT hash dump, kept as a tiny C-shaped
 * accessor so JitHash.c does not need the microVU headers. */
void mvu_addsub_counters(u32* out4)
{
	out4[0] = microVU0.addsubRecElided;
	out4[1] = microVU0.addsubRecTotal;
	out4[2] = microVU1.addsubRecElided;
	out4[3] = microVU1.addsubRecTotal;
}

/* Complete a recognized native program through the same provider boundary.
 * VU memory/registers and retired cycles have already been published by its
 * owner. Non-MTVU cycle stealing must keep EE and VU0 clocks together. */
void lrps2_vu1_native_complete(u32 used_cycles)
{
	mVU1clearlpStateJIT();
	if (EmuConfig.Gamefixes.VUSyncHack || EmuConfig.Gamefixes.FullVU0SyncHack)
		vuRegs[1].nextBlockCycles = 0;
	if (THREAD_VU1)
		mVUEBit();
	else
	{
		u32 skipped = C89_MIN(used_cycles, 3000u) * EmuConfig.Speedhacks.EECycleSkip;
		vuRegs[0].VI[REG_VPU_STAT].UL &= ~0x100u;
		cpuRegs.cycle += skipped;
		vuRegs[0].cycle += skipped;
		if (vuRegs[1].flags & VUFLAG_INTCINTERRUPT)
		{
			vuRegs[1].flags &= ~VUFLAG_INTCINTERRUPT;
			hwIntcIrq(7);
		}
	}
}

/* A fresh complete-program boundary has no pending pipeline hazards.
 * An interrupted/continued program retains the normal recompiler. */
int lrps2_vu1_native_ready(void)
{
	static const microRegInfo idle = {0};
	return memcmp(&microVU1.prog.lpState, &idle, sizeof(idle)) == 0;
}
