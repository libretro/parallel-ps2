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

#include "Common.h"
#include "COP0.h"

/* Protect the read-only ICacheSize (IC) and DataCacheSize (DC) bits */
#define _WriteCP0Config(value) (cpuRegs.CP0.n.Config = (((value) & ~0xFC0) | 0x440))

static __fi void COP0_UpdatePCCR_inl(void);

#define _WriteCP0Status(value) \
{ \
       COP0_UpdatePCCR_inl(); \
       cpuRegs.CP0.n.Status.val = (value); \
       if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > 4) cpuRegs.nextEventCycle = cpuRegs.cycle + 4; \
}

void WriteCP0Status(u32 value)
{
	_WriteCP0Status(value);
}

void WriteCP0Config(u32 value)
{
	_WriteCP0Config(value);
}

/* Performance Counters Update Stuff! */

/* Note regarding updates of PERF and TIMR registers: never allow increment to be 0. */
/* That happens when a game loads the MFC0 twice in the same recompiled block (before the */
/* cpuRegs.cycles update), and can cause games to lock up since it's an unexpected result. */

/* PERF Overflow exceptions:  The exception is raised when the MSB of the Performance */
/* Counter Register is set.  I'm assuming the exception continues to re-raise until the */
/* app clears the bit manually (needs testing). */

/* PERF Events: */
/* * Event 0 on PCR 0 is unused (counter disable) */
/* * Event 16 is usable as a specific counter disable bit (since CTE affects both counters) */
/* * Events 17-31 are reserved (act as counter disable) */

/* Most event mode aren't supported, and issue a warning and do a standard instruction */
/* count.  But only mode 1 (instruction counter) has been found to be used by games thus far. */

/* This is a rough table of actions for various PCR modes.  Some of these */
/* can be implemented more accurately later.  Others (WBBs in particular) */
/* probably cannot without some severe complications. */

/* left sides are PCR0 / right sides are PCR1 */
/* ( 1) cpu cycle counter. */
/* ( 2) single/dual instruction issued */
/* ( 3) Branch issued / Branch mispredicated */
/* ( 4) BTAC/TLB miss */
/* ( 5) ITLB/DTLB miss */
/* ( 6) Data/Instruction cache miss */
/* ( 7) Access to DTLB / WBB single request fail */
/* ( 8) Non-blocking load / WBB burst request fail */
/* ( 9) */
/* (10) */
/* (11) CPU address bus busy / CPU data bus busy */
/* (12) Instruction completed */
/* (13) non-delayslot instruction completed */
/* (14) COP2/COP1 instruction complete */
/* (15) Load/Store completed */

#define PERF_ShouldCountEvent(evt) ((evt >= 1  && evt <= 3) || (evt >= 12 && evt <= 15))

static __fi void COP0_UpdatePCCR_inl(void)
{
	/* Counting and counter exceptions are not performed if we are */
	/* currently executing a Level 2 exception (ERL) */
	/* or the counting function is not enabled (CTE) */
	if (cpuRegs.CP0.n.Status.b.ERL || !cpuRegs.PERF.n.pccr.b.CTE)
	{
		cpuRegs.lastPERFCycle[0] = cpuRegs.cycle;
		cpuRegs.lastPERFCycle[1] = cpuRegs.lastPERFCycle[0];
		return;
	}

	/* Implemented memory mode check (kernel/super/user) */
	if (cpuRegs.PERF.n.pccr.val & ((1 << (cpuRegs.CP0.n.Status.b.KSU + 2)) | (cpuRegs.CP0.n.Status.b.EXL << 1)))
	{
		/* ---------------------------------- */
		/* Update Performance Counter 0 */
		/* ---------------------------------- */
		uint evt = cpuRegs.PERF.n.pccr.b.Event0;

		if (PERF_ShouldCountEvent(evt))
		{
			u32 incr = cpuRegs.cycle - cpuRegs.lastPERFCycle[0];
			if (incr == 0)
				incr++;

			/* use prev/XOR method for one-time exceptions (but likely less correct) */
			cpuRegs.PERF.n.pcr0 += incr;
		}
	}

	if (cpuRegs.PERF.n.pccr.val & ((1 << (cpuRegs.CP0.n.Status.b.KSU + 12)) | (cpuRegs.CP0.n.Status.b.EXL << 11)))
	{
		/* ---------------------------------- */
		/* Update Performance Counter 1 */
		/* ---------------------------------- */
		uint evt = cpuRegs.PERF.n.pccr.b.Event1;

		if (PERF_ShouldCountEvent(evt))
		{
			u32 incr = cpuRegs.cycle - cpuRegs.lastPERFCycle[1];
			if (incr == 0)
				incr++;

			cpuRegs.PERF.n.pcr1 += incr;
		}
	}
	cpuRegs.lastPERFCycle[0] = cpuRegs.cycle;
	cpuRegs.lastPERFCycle[1] = cpuRegs.cycle;
}

void COP0_UpdatePCCR(void)
{
	COP0_UpdatePCCR_inl();
}

/* ---- TLB entries and the vtlb ----
 *
 * An entry takes part in translation when it is global or its ASID matches
 * the one in EntryHi; only those are mapped. Changing an entry, or the
 * ASID, is incremental: pages an entry stops mapping are unmapped unless an
 * active entry still maps them, pages it keeps are rewritten in place, and
 * the vtlb drops compiled code and host mappings only on pages whose
 * translation changes (see vtlb_VMapTLB). Rewriting an entry with what it
 * already holds costs a pass over its pages and nothing else. */

static __fi u32 cop0_tlb_asid(void)
{
	return cpuRegs.CP0.n.EntryHi & 0xff;
}

static __fi int cop0_tlb_active(const tlbs *t, u32 asid)
{
	return t->G || (t->ASID & 0xff) == asid;
}

static __fi int cop0_tlb_maps_any(const tlbs *t)
{
	return t->S || ((t->EntryLo0 | t->EntryLo1) & 0x2);
}

/* Virtual pages (4K units) the entry spans. */
static __fi void cop0_tlb_span(const tlbs *t, u32 *first, u32 *count)
{
	*first = t->VPN2 >> 12;
	*count = t->S ? (PS2MEM_SCRATCH >> 12) : ((t->Mask + 1) << 1);
}

/* Whether t maps virtual page `page`: 1 with *paddr set for a RAM half
 * whose V bit is set, 2 for a scratchpad entry, 0 otherwise. The page
 * match test only matters for a malformed PageMask; for the valid ones
 * every page of the span matches. */
static int cop0_tlb_maps_page(const tlbs *t, u32 page, u32 *paddr)
{
	const u32 base = t->VPN2 >> 12;
	const u32 n    = t->Mask + 1;
	const u32 mask = ((~t->Mask) << 1) & 0xfffff;

	if (t->S)
		return (page - base) < (PS2MEM_SCRATCH >> 12) ? 2 : 0;
	if ((page & mask) != (base & mask))
		return 0;
	if (page - base < n)
	{
		if (!(t->EntryLo0 & 0x2))
			return 0;
		*paddr = t->PFN0 + ((page - base) << 12);
		return 1;
	}
	if (page - base - n < n)
	{
		if (!(t->EntryLo1 & 0x2))
			return 0;
		*paddr = t->PFN1 + ((page - base - n) << 12);
		return 1;
	}
	return 0;
}

/* Maps every page the entry maps, one vtlb call per contiguous run (one
 * per valid half for a well-formed entry, instead of one per 4K page). */
static void cop0_tlb_map_entry(const tlbs *t)
{
	u32 first, count, page;
	u32 run_v = 0, run_p = 0, run_n = 0;
	int run_ro = 0;

	if (t->S)
	{
		vtlb_VMapBuffer(t->VPN2, eeMem->Scratch, PS2MEM_SCRATCH);
		return;
	}
	if (!cop0_tlb_maps_any(t))
		return;

	cop0_tlb_span(t, &first, &count);
	for (page = first; page != first + count; page++)
	{
		u32 paddr;
		/* D clear: readable, and a store raises TLB Modified. */
		const int ro = !(((page - first) <= t->Mask ? t->EntryLo0 : t->EntryLo1) & 0x4);
		if (cop0_tlb_maps_page(t, page, &paddr) && run_n && ro == run_ro &&
			page == run_v + run_n && paddr == run_p + (run_n << 12))
		{
			run_n++;
			continue;
		}
		if (run_n)
			vtlb_VMapTLB(run_v << 12, run_p, run_n << 12, run_ro);
		run_n = 0;
		if (cop0_tlb_maps_page(t, page, &paddr))
		{
			run_v  = page;
			run_p  = paddr;
			run_ro = ro;
			run_n  = 1;
		}
	}
	if (run_n)
		vtlb_VMapTLB(run_v << 12, run_p, run_n << 12, run_ro);
}

/* Takes away the mappings of an entry that no longer translates (rewritten,
 * or its ASID switched out). Pages an active entry still maps are left for
 * that entry, which is then mapped again over them; all others unmap. The
 * active entries overlapping t are found once, so the per-page test only
 * looks at those (almost always none or one). `skip` is the index the
 * caller maps itself right after, or -1: pages it maps are left to it, so
 * rewriting an entry with what it holds remaps nothing else. */
static void cop0_tlb_release(const tlbs *t, int skip)
{
	u8  cover[48];
	u8  needed[48];
	int ncover = 0;
	int i, k;
	const u32 asid = cop0_tlb_asid();
	u32 first, count, page;
	u32 run_v = 0, run_n = 0;

	if (!cop0_tlb_maps_any(t))
		return;

	cop0_tlb_span(t, &first, &count);
	for (i = 0; i < 48; i++)
	{
		u32 f, c;
		if (!cop0_tlb_active(&tlb[i], asid) || !cop0_tlb_maps_any(&tlb[i]))
			continue;
		cop0_tlb_span(&tlb[i], &f, &c);
		if (f - first < count || first - f < c)
		{
			needed[ncover] = 0;
			cover[ncover++] = (u8)i;
		}
	}

	for (page = first; page != first + count; page++)
	{
		u32 paddr;
		int covered = 0;
		if (!cop0_tlb_maps_page(t, page, &paddr))
			continue;
		/* The entry the caller maps next takes the pages it maps; another
		 * active entry is mapped again only for pages that one leaves. */
		if (skip >= 0 && cop0_tlb_maps_page(&tlb[skip], page, &paddr))
			covered = 1;
		else
			for (k = 0; k < ncover; k++)
				if (cop0_tlb_maps_page(&tlb[cover[k]], page, &paddr))
					covered = needed[k] = 1;
		if (!covered && run_n && page == run_v + run_n)
		{
			run_n++;
			continue;
		}
		if (run_n)
			vtlb_VUnmapTLB(run_v << 12, run_n << 12);
		run_n = 0;
		if (!covered)
		{
			run_v = page;
			run_n = 1;
		}
	}
	if (run_n)
		vtlb_VUnmapTLB(run_v << 12, run_n << 12);

	for (k = 0; k < ncover; k++)
		if (needed[k] && cover[k] != skip)
			cop0_tlb_map_entry(&tlb[cover[k]]);
}

void MapTLB(const tlbs *t, int i)
{
	(void)i;
	if (cop0_tlb_active(t, cop0_tlb_asid()))
		cop0_tlb_map_entry(t);
}

/* Unmaps everything the entry can map, active or not (reset). */
void UnmapTLB(const tlbs *t, int i)
{
	u32 first, count;
	(void)i;
	if (!cop0_tlb_maps_any(t))
		return;
	if (t->S)
	{
		vtlb_VUnmapTLB(t->VPN2, PS2MEM_SCRATCH);
		return;
	}
	cop0_tlb_span(t, &first, &count);
	{
		u32 page, paddr;
		for (page = first; page != first + count; page++)
			if (cop0_tlb_maps_page(t, page, &paddr))
				vtlb_VUnmapTLB(page << 12, 0x1000);
	}
}

/* TLBWI/TLBWR: entry i takes PageMask/EntryHi/EntryLo0/EntryLo1. */
void WriteTLB(int i)
{
	const u32 asid = cop0_tlb_asid();
	/* The old fields are overwritten below; the release needs them. */
	const tlbs old = tlb[i];

	tlb[i].PageMask = cpuRegs.CP0.n.PageMask;
	tlb[i].EntryHi = cpuRegs.CP0.n.EntryHi;
	tlb[i].EntryLo0 = cpuRegs.CP0.n.EntryLo0;
	tlb[i].EntryLo1 = cpuRegs.CP0.n.EntryLo1;

	tlb[i].Mask = (cpuRegs.CP0.n.PageMask >> 13) & 0xfff;
	tlb[i].nMask = (~tlb[i].Mask) & 0xfff;
	tlb[i].VPN2 = ((cpuRegs.CP0.n.EntryHi >> 13) & (~tlb[i].Mask)) << 13;
	tlb[i].ASID = cpuRegs.CP0.n.EntryHi & 0xfff;
	tlb[i].G = cpuRegs.CP0.n.EntryLo0 & cpuRegs.CP0.n.EntryLo1 & 0x1;
	tlb[i].PFN0 = (((cpuRegs.CP0.n.EntryLo0 >> 6) & 0xFFFFF) & (~tlb[i].Mask)) << 12;
	tlb[i].PFN1 = (((cpuRegs.CP0.n.EntryLo1 >> 6) & 0xFFFFF) & (~tlb[i].Mask)) << 12;
	tlb[i].S = cpuRegs.CP0.n.EntryLo0 & 0x80000000;

	if (cop0_tlb_active(&old, asid))
		cop0_tlb_release(&old, i);
	if (cop0_tlb_active(&tlb[i], asid))
		cop0_tlb_map_entry(&tlb[i]);
}

/* Moves the mappings from the entries old_asid selected to the ones the
 * current EntryHi selects. Global entries are untouched. */
static void cop0_tlb_switch_asid(u32 old_asid)
{
	const u32 asid = cop0_tlb_asid();
	int i;

	for (i = 0; i < 48; i++)
		if (!tlb[i].G && (tlb[i].ASID & 0xff) == old_asid)
			cop0_tlb_release(&tlb[i], -1);
	for (i = 0; i < 48; i++)
		if (!tlb[i].G && (tlb[i].ASID & 0xff) == asid)
			cop0_tlb_map_entry(&tlb[i]);
}

/* Every EntryHi write goes through here (MTC0, TLBR); refills only touch
 * VPN2 and keep the ASID. */
void WriteCP0EntryHi(u32 value)
{
	const u32 old_asid = cop0_tlb_asid();
	cpuRegs.CP0.n.EntryHi = value;
	if ((value & 0xff) != old_asid)
		cop0_tlb_switch_asid(old_asid);
}

/* After a state load: `before` and before_asid are the TLB and ASID the
 * vtlb was built from; tlb[] and EntryHi are the loaded ones. */
void COP0_TLBRemap(const tlbs *before, u32 before_asid)
{
	const u32 asid = cop0_tlb_asid();
	int i;

	for (i = 0; i < 48; i++)
	{
		const int changed = memcmp(&before[i], &tlb[i], sizeof(tlbs)) != 0;
		if (cop0_tlb_active(&before[i], before_asid) &&
			(changed || !cop0_tlb_active(&tlb[i], asid)))
			cop0_tlb_release(&before[i], -1);
	}
	for (i = 0; i < 48; i++)
	{
		const int changed = memcmp(&before[i], &tlb[i], sizeof(tlbs)) != 0;
		if (cop0_tlb_active(&tlb[i], asid) &&
			(changed || !cop0_tlb_active(&before[i], before_asid)))
			cop0_tlb_map_entry(&tlb[i]);
	}
}

void intTLBR(void)
{
	int i = cpuRegs.CP0.n.Index & 0x3f;

	cpuRegs.CP0.n.PageMask = tlb[i].PageMask;
	cpuRegs.CP0.n.EntryLo0 = (tlb[i].EntryLo0 & ~1) | ((tlb[i].EntryHi >> 12) & 1);
	cpuRegs.CP0.n.EntryLo1 = (tlb[i].EntryLo1 & ~1) | ((tlb[i].EntryHi >> 12) & 1);
	WriteCP0EntryHi(tlb[i].EntryHi & ~(tlb[i].PageMask | 0x1f00));
}

void intTLBWI(void)
{
	WriteTLB(cpuRegs.CP0.n.Index & 0x3f);
}

void intTLBWR(void)
{
	WriteTLB(cpuRegs.CP0.n.Random & 0x3f);
}

/* TLBP looks EntryHi up in the 48 entries: VPN2 is bits 13..31 and ASID
 * bits 0..7, and an entry's PageMask widens what VPN2 has to match. Index
 * is the matching entry, or 0x80000000 when none does. */
void intTLBP(void)
{
	const u32 hi   = cpuRegs.CP0.n.EntryHi;
	const u32 asid = hi & 0xff;
	int i;

	cpuRegs.CP0.n.Index = 0x80000000;
	for (i = 0; i < 48; i++)
	{
		if (tlb[i].VPN2 == (hi & ~((tlb[i].Mask << 13) | 0x1FFFu)) &&
			((tlb[i].G & 1) || (tlb[i].ASID & 0xff) == asid))
		{
			cpuRegs.CP0.n.Index = i;
			break;
		}
	}
}

void intMFC0(void)
{
	/* Note on _Rd_ Condition 9: CP0.Count should be updated even if _Rt_ is 0. */
	if ((_Rd_ != 9) && !_Rt_)
		return;

	switch (_Rd_)
	{
		case 12:
			cpuRegs.GPR.r[_Rt_].SD[0] = (s32)(cpuRegs.CP0.r[_Rd_] & 0xf0c79c1f);
			break;

		case 25:
			if (0 == (_Imm_ & 1)) /* MFPS, register value ignored */
				cpuRegs.GPR.r[_Rt_].SD[0] = (s32)cpuRegs.PERF.n.pccr.val;
			else if (0 == (_Imm_ & 2)) /* MFPC 0, only LSB of register matters */
			{
				COP0_UpdatePCCR_inl();
				cpuRegs.GPR.r[_Rt_].SD[0] = (s32)cpuRegs.PERF.n.pcr0;
			}
			else /* MFPC 1 */
			{
				COP0_UpdatePCCR_inl();
				cpuRegs.GPR.r[_Rt_].SD[0] = (s32)cpuRegs.PERF.n.pcr1;
			}
			break;

		case 24:
			break;

		case 9:
		{
			s64 incr = cpuRegs.cycle - cpuRegs.lastCOP0Cycle;
			if (incr == 0)
				incr++;
			cpuRegs.CP0.n.Count += incr;
			cpuRegs.lastCOP0Cycle = cpuRegs.cycle;
			if (!_Rt_)
				break;
		}
			PCSX2_FALLTHROUGH;

		default:
			cpuRegs.GPR.r[_Rt_].SD[0] = (s32)cpuRegs.CP0.r[_Rd_];
	}
}

void intMTC0(void)
{
	switch (_Rd_)
	{
		case 9:
			cpuRegs.lastCOP0Cycle = cpuRegs.cycle;
			cpuRegs.CP0.r[9] = cpuRegs.GPR.r[_Rt_].UL[0];
			break;

		case 12: /* Write CP0 Status */
			_WriteCP0Status(cpuRegs.GPR.r[_Rt_].UL[0]);
			break;

		case 10: /* Write CP0 EntryHi: an ASID change switches entries */
			WriteCP0EntryHi(cpuRegs.GPR.r[_Rt_].UL[0]);
			break;

		case 16: /* Write CP0 Config */
			_WriteCP0Config(cpuRegs.GPR.r[_Rt_].UL[0]);
			break;

		case 24:
			break;

		case 25:
			if (0 == (_Imm_ & 1)) /* MTPS */
			{
				if (0 != (_Imm_ & 0x3E)) /* only effective when the register is 0 */
					break;
				/* Updates PCRs and sets the PCCR. */
				COP0_UpdatePCCR_inl();
				/* PCCR has implemented bits 1-9 and 11-19 (the two
				 * counters' mode and event fields) plus CTE at 31; the
				 * rest read back as zero. ps2autotests
				 * tests/cpu/ee_cop0/performance.expected writes
				 * 0x7fffffff and reads 0x000ffbfe, which is exactly
				 * those two field runs with CTE left clear. Bit 31 is
				 * kept on the strength of the PERFregs bitfield rather
				 * than that capture, which never sets it. */
				cpuRegs.PERF.n.pccr.val = cpuRegs.GPR.r[_Rt_].UL[0] & 0x800ffbfeu;
			}
			else if (0 == (_Imm_ & 2)) /* MTPC 0, only LSB of register matters */
			{
				cpuRegs.PERF.n.pcr0 = cpuRegs.GPR.r[_Rt_].UL[0];
				cpuRegs.lastPERFCycle[0] = cpuRegs.cycle;
			}
			else /* MTPC 1 */
			{
				cpuRegs.PERF.n.pcr1 = cpuRegs.GPR.r[_Rt_].UL[0];
				cpuRegs.lastPERFCycle[1] = cpuRegs.cycle;
			}
			break;

		default:
			cpuRegs.CP0.r[_Rd_] = cpuRegs.GPR.r[_Rt_].UL[0];
			break;
	}
}

int intCPCOND0(void)
{
	return (((dmacRegs.stat.CIS | ~dmacRegs.pcr.CPC) & 0x3FF) == 0x3ff);
}

void intBC0F(void)
{
	if (intCPCOND0() == 0)
		intDoBranch(_BranchTarget_);
}

void intBC0T(void)
{
	if (intCPCOND0() == 1)
		intDoBranch(_BranchTarget_);
}

void intBC0FL(void)
{
	if (intCPCOND0() == 0)
		intDoBranch(_BranchTarget_);
	else
		cpuRegs.pc += 4;
}

void intBC0TL(void)
{
	if (intCPCOND0() == 1)
		intDoBranch(_BranchTarget_);
	else
		cpuRegs.pc += 4;
}

void intERET(void)
{
	if (cpuRegs.CP0.n.Status.b.ERL)
	{
		cpuRegs.pc = cpuRegs.CP0.n.ErrorEPC;
		cpuRegs.CP0.n.Status.b.ERL = 0;
	}
	else
	{
		cpuRegs.pc = cpuRegs.CP0.n.EPC;
		cpuRegs.CP0.n.Status.b.EXL = 0;
	}
	if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > 4)
		cpuRegs.nextEventCycle = cpuRegs.cycle + 4;
	intSetBranch();
}

void intDI(void)
{
	if (cpuRegs.CP0.n.Status.b._EDI || cpuRegs.CP0.n.Status.b.EXL ||
		cpuRegs.CP0.n.Status.b.ERL || (cpuRegs.CP0.n.Status.b.KSU == 0))
		cpuRegs.CP0.n.Status.b.EIE = 0;
}

void intEI(void)
{
	if (cpuRegs.CP0.n.Status.b._EDI || cpuRegs.CP0.n.Status.b.EXL ||
		cpuRegs.CP0.n.Status.b.ERL || (cpuRegs.CP0.n.Status.b.KSU == 0))
	{
		cpuRegs.CP0.n.Status.b.EIE = 1;
		/* schedule an event test, which will check for and raise pending IRQs. */
		if ((int)(cpuRegs.nextEventCycle - cpuRegs.cycle) > 4)
			cpuRegs.nextEventCycle = cpuRegs.cycle + 4;
	}
}
