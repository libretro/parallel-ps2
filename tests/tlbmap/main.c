/*  TLB entries to vtlb mappings (pcsx2/COP0.c over pcsx2/vtlb.c).
 *
 *  An entry translates when it is global or its ASID matches the one in
 *  EntryHi, and a page it covers is mapped through the half whose V bit
 *  is set. TLBWI/TLBWR, TLBR, MTC0 EntryHi and a state load change the
 *  mapping incrementally rather than rebuilding it, so this drives random
 *  sequences of them and checks, after every step, each page of a window
 *  of the address space against a from-scratch model of the TLB:
 *    - no active entry maps it: the page is unmapped;
 *    - exactly one does: the page shows that entry's RAM or scratchpad;
 *    - more than one does: undefined on hardware, not checked.
 *  And, from counters on the stubs:
 *    - every page whose translation changed had its compiled code
 *      cleared, and no clear crosses a 64K boundary (recClear looks up and
 *      translates only the first address it is given);
 *    - rewriting an entry with what it already holds, and switching the
 *      ASID with only global entries, clears nothing and makes no host
 *      mapping calls.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common.h"
#include "vtlb.h"
#include "COP0.h"
#include "HotConfig.h"
#include "R5900OpcodeTables.h"

extern int tlbmap_host_maps, tlbmap_host_unmaps;

/* The window: kuseg's first 8MB. */
#define WIN_PAGES 2048u

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL: " __VA_ARGS__); printf("\n"); s_fail = 1; } } while (0)

static int s_clears;
static int s_lone, s_overlapping;
static int s_ro_id = -1;
static int s_clear_cross;
static unsigned char s_cleared[WIN_PAGES];
static void tlbmap_clear(u32 addr, u32 size)
{
	u32 a;
	s_clears++;
	if ((addr >> 16) != ((addr + size * 4 - 1) >> 16))
		s_clear_cross++;
	for (a = addr; a < addr + size * 4; a += VTLB_PAGE_SIZE)
		if ((a >> 12) < WIN_PAGES)
			s_cleared[a >> 12] = 1;
}

R5900cpu intCpu;
R5900cpu* Cpu = &intCpu;
void intSetBranch(void) { abort(); }
void intDoBranch(u32 target) { (void)target; abort(); }

/* The interpreter side of a read-only store: which store is executing,
 * and what it raised. */
static u32 s_store_addr;
static int s_mods;
static u32 s_mod_addr;
static int s_cancels;
u32 cpuStoreAddress(void) { return s_store_addr; }
int cpuInsnIsStore(u32 code) { (void)code; return 0; }
void cpuTlbMod(u32 addr, u32 bd) { (void)bd; s_mods++; s_mod_addr = addr; }
static void tlbmap_cancel(void) { s_cancels++; }
R5900cpu recCpu;
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];

static vtlb_virt_t s_unmapped[WIN_PAGES];
static vtlb_virt_t s_before[WIN_PAGES];

static u32 rnd_state = 12345;
static u32 rnd(void)
{
	rnd_state ^= rnd_state << 13;
	rnd_state ^= rnd_state >> 17;
	rnd_state ^= rnd_state << 5;
	return rnd_state;
}

/* The model: what an entry maps a page to, written from the R5900 manual
 * rather than from COP0.c. 1 with *paddr for RAM, 2 with *off for the
 * scratchpad, 0 when it does not map the page. */
static int s_model_ro;
static int model_maps(const tlbs* t, u32 page, u32* paddr, u32* off)
{
	const u32 pagesize = (t->Mask + 1) << 12;   /* one half */
	const u32 vpn2     = t->VPN2;
	const u32 va       = page << 12;
	if (t->S)
	{
		if (va - vpn2 < 0x4000)
		{
			*off = va - vpn2;
			return 2;
		}
		return 0;
	}
	if (va - vpn2 >= 2 * pagesize)
		return 0;
	if (va - vpn2 < pagesize)
	{
		if (!(t->EntryLo0 & 2))
			return 0;
		*paddr = t->PFN0 + (va - vpn2);
		s_model_ro = !(t->EntryLo0 & 4);
		return 1;
	}
	if (!(t->EntryLo1 & 2))
		return 0;
	*paddr = t->PFN1 + (va - vpn2 - pagesize);
	s_model_ro = !(t->EntryLo1 & 4);
	return 1;
}

static void check_window(const char* what, int step)
{
	const u32 asid = cpuRegs.CP0.n.EntryHi & 0xff;
	u32 page;
	int bad = 0;
	for (page = 0; page < WIN_PAGES && bad < 4; page++)
	{
		int i, n = 0, kind = 0, ro = 0;
		u32 paddr = 0, off = 0;
		vtlb_virt_t want;
		for (i = 0; i < 48; i++)
		{
			u32 p2, o2;
			int k;
			if (!(tlb[i].G || (tlb[i].ASID & 0xff) == asid))
				continue;
			k = model_maps(&tlb[i], page, &p2, &o2);
			if (k)
			{
				n++;
				kind = k;
				paddr = p2;
				off = o2;
				ro = k == 1 && s_model_ro;
			}
		}
		if (n > 1)
			continue;
		if (n == 0)
			want = s_unmapped[page];
		else if (kind == 2)
			want = vtlb_virt_from_ptr((uptr)eeMem->Scratch + off, page << 12);
		else if (ro)
		{
			/* D clear: the read-only handler, given the physical page. */
			const vtlb_virt_t v = vtlbdata.vmap[page];
			const u32 va = page << 12;
			if (!vtlb_virt_is_handler(v, va) || vtlb_virt_paddr(v, va) != paddr ||
				vtlb_virt_id(v) == vtlb_virt_id(s_unmapped[0]))
			{
				CHECK(0, "%s step %d: page %08X is not read-only onto %08X", what, step, va, paddr);
				bad++;
			}
			else if (s_ro_id < 0)
				s_ro_id = (int)vtlb_virt_id(v);
			else if ((int)vtlb_virt_id(v) != s_ro_id)
			{
				CHECK(0, "%s step %d: page %08X has another handler", what, step, va);
				bad++;
			}
			want = v;
		}
		else
			want = vtlb_virt_make(vtlbdata.pmap[paddr >> 12], paddr, page << 12);
		if (vtlbdata.vmap[page] != want)
		{
			CHECK(0, "%s step %d: page %08X maps wrong (%d active entries)", what, step, page << 12, n);
			bad++;
		}
		/* Mapping the scratchpad clears nothing: the EE cannot fetch
		 * instructions from it, and whatever replaces it is a change. */
		if (vtlbdata.vmap[page] != s_before[page] && !s_cleared[page] && !(n == 1 && kind == 2))
		{
			CHECK(0, "%s step %d: page %08X changed without a clear", what, step, page << 12);
			bad++;
		}
	}
}

static void begin_step(void)
{
	memcpy(s_before, vtlbdata.vmap, sizeof(s_before));
	memset(s_cleared, 0, sizeof(s_cleared));
}

static const u32 s_pagemasks[3] = { 0x0000, 0x6000, 0x1E000 }; /* 4K, 16K, 64K */

static void random_entry_regs(void)
{
	const u32 pm   = s_pagemasks[rnd() % 3];
	const u32 span = (pm | 0x1fff) + 1;           /* both halves */
	const u32 vpn2 = (rnd() % (WIN_PAGES * 4096u - span)) & ~(span - 1);
	const u32 g    = (rnd() % 3) == 0;
	const u32 asid = 1 + rnd() % 3;
	const u32 pfn0 = (rnd() % 0x2000) & ~(pm >> 12);   /* within 32MB */
	const u32 pfn1 = (rnd() % 0x2000) & ~(pm >> 12);
	const u32 v0   = (rnd() % 4) != 0;
	const u32 v1   = (rnd() % 4) != 0;
	const u32 d0   = (rnd() % 3) != 0;
	const u32 d1   = (rnd() % 3) != 0;
	const int scratch = (rnd() % 16) == 0;

	cpuRegs.CP0.n.PageMask = scratch ? 0 : pm;
	cpuRegs.CP0.n.EntryHi  = (scratch ? (vpn2 & ~0x3fffu) : vpn2) | asid;
	cpuRegs.CP0.n.EntryLo0 = (pfn0 << 6) | (d0 << 2) | (v0 << 1) | g | (scratch ? 0x80000000u : 0);
	cpuRegs.CP0.n.EntryLo1 = (pfn1 << 6) | (d1 << 2) | (v1 << 1) | g;
}

static void set_asid(u32 asid)
{
	WriteCP0EntryHi((cpuRegs.CP0.n.EntryHi & ~0xffu) | asid);
}

int main(void)
{
	int step, i;

	eeMem  = (EEVM_MemoryAllocMess*)calloc(1, sizeof(*eeMem));
	iopMem = (IopVM_MemoryAllocMess*)calloc(1, sizeof(*iopMem));
	if (!eeMem || !iopMem)
		return 2;
	emu_hot = EMU_HOT_FASTMEM | EMU_HOT_EEREC;
	intCpu.Clear = tlbmap_clear;
	intCpu.CancelInstruction = tlbmap_cancel;
	recCpu.Clear = tlbmap_clear;

	if (!vtlb_Core_Alloc())
	{
		printf("  FAIL: vtlb_Core_Alloc\n");
		return 1;
	}
	vtlb_Init();
	vtlb_MapBlock(eeMem->Main, 0, PS2MEM_MAIN_RAM, 0);
	/* kseg1, as memMapKernelMem sets it up: read-only pages read through it */
	vtlb_VMap(0xA0000000, 0x00000000, PS2MEM_MAIN_RAM);
	memcpy(s_unmapped, vtlbdata.vmap, sizeof(s_unmapped));
	cpuRegs.CP0.n.EntryHi = 1;

	/* Random TLBWI, TLBWR, TLBR and ASID switches. */
	for (step = 0; step < 20000; step++)
	{
		const u32 op = rnd() % 8;
		begin_step();
		if (op < 5)
		{
			/* MTC0 the new EntryHi (its ASID may differ), then write. */
			const u32 old_hi = cpuRegs.CP0.n.EntryHi;
			u32 hi;
			random_entry_regs();
			hi = cpuRegs.CP0.n.EntryHi;
			cpuRegs.CP0.n.EntryHi = old_hi;
			WriteCP0EntryHi(hi);
			check_window("mtc0", step);
			begin_step();
			if (op < 4)
			{
				cpuRegs.CP0.n.Index = rnd() % 48;
				intTLBWI();
				check_window("tlbwi", step);
			}
			else
			{
				cpuRegs.CP0.n.Random = rnd() % 48;
				intTLBWR();
				check_window("tlbwr", step);
			}
		}
		else if (op == 5)
		{
			cpuRegs.CP0.n.Index = rnd() % 48;
			intTLBR();
			check_window("tlbr", step);
		}
		else
		{
			set_asid(1 + rnd() % 3);
			check_window("asid", step);
		}
	}

	/* TLBP against the model: the first entry whose VPN2 matches under its
	 * PageMask and that is global or of EntryHi's ASID. */
	{
	const u32 saved_hi = cpuRegs.CP0.n.EntryHi;
	for (step = 0; step < 20000; step++)
	{
		const u32 hi = ((rnd() % (WIN_PAGES * 4096u)) & ~0x1FFFu) | (1 + rnd() % 3);
		u32 want = 0x80000000u;
		for (i = 0; i < 48; i++)
		{
			const u32 span_mask = ((tlb[i].Mask << 13) | 0x1FFFu);
			if ((tlb[i].VPN2 & ~span_mask) == (hi & ~span_mask) &&
				((tlb[i].G & 1) || (tlb[i].ASID & 0xff) == (hi & 0xff)))
			{
				want = (u32)i;
				break;
			}
		}
		cpuRegs.CP0.n.EntryHi = hi; /* TLBP reads it; the vtlb is not involved */
		intTLBP();
		CHECK(cpuRegs.CP0.n.Index == want, "TLBP of %08X gave %08X, not %08X", hi, cpuRegs.CP0.n.Index, want);
		if (cpuRegs.CP0.n.Index != want)
			break;
	}
	cpuRegs.CP0.n.EntryHi = saved_hi;
	}

	/* Rewriting entries with what they hold: no clear, no host call. */
	{
		int clears = s_clears, maps = tlbmap_host_maps, unmaps = tlbmap_host_unmaps;
		for (i = 0; i < 48; i++)
		{
			cpuRegs.CP0.n.Index = i;
			intTLBR();
			cpuRegs.CP0.n.EntryLo0 = tlb[i].EntryLo0;  /* TLBR folds G into bit 0 */
			cpuRegs.CP0.n.EntryLo1 = tlb[i].EntryLo1;
			cpuRegs.CP0.n.EntryHi  = (tlb[i].EntryHi & ~0xffu) | (cpuRegs.CP0.n.EntryHi & 0xff);
			if ((tlb[i].ASID & 0xff) != (cpuRegs.CP0.n.EntryHi & 0xff) && !tlb[i].G)
				continue; /* rewriting it would change its ASID */
			{
				/* Another active entry mapping one of its pages: which one
				 * shows is undefined on hardware, and the rewrite (last
				 * write) takes them back, so it may change pages. */
				const u32 asid = cpuRegs.CP0.n.EntryHi & 0xff;
				u32 page, pa, of;
				int k, overlap = 0;
				for (page = 0; page < WIN_PAGES && !overlap; page++)
					if (model_maps(&tlb[i], page, &pa, &of))
						for (k = 0; k < 48; k++)
							if (k != i && (tlb[k].G || (tlb[k].ASID & 0xff) == asid) &&
								model_maps(&tlb[k], page, &pa, &of))
								overlap = 1;
				if (overlap)
				{
					s_overlapping++;
					begin_step();
					intTLBWI();
					check_window("rewrite", i);
					continue;
				}
			}
			s_lone++;
			clears = s_clears; maps = tlbmap_host_maps; unmaps = tlbmap_host_unmaps;
			begin_step();
			intTLBWI();
			CHECK(s_clears == clears, "identical rewrite of entry %d cleared code", i);
			CHECK(tlbmap_host_maps == maps && tlbmap_host_unmaps == unmaps,
				"identical rewrite of entry %d made host mapping calls", i);
			check_window("rewrite", i);
		}
	}

	/* Only global entries: switching the ASID changes nothing. */
	{
		int clears;
		WriteCP0EntryHi(1);
		for (i = 0; i < 48; i++)
		{
			cpuRegs.CP0.n.Index = i;
			cpuRegs.CP0.n.PageMask = 0;
			cpuRegs.CP0.n.EntryHi = ((u32)i * 0x2000u + 0x100000u) | 1;
			cpuRegs.CP0.n.EntryLo0 = ((0x100u + i * 2) << 6) | 3;
			cpuRegs.CP0.n.EntryLo1 = ((0x101u + i * 2) << 6) | 3;
			intTLBWI();
		}
		clears = s_clears;
		for (i = 0; i < 100; i++)
			set_asid(1 + i % 3);
		CHECK(s_clears == clears, "ASID switches with only global entries cleared code");
		begin_step();
		check_window("global", 0);
	}

	/* A state load: rebuild from arbitrary before/after TLBs and ASIDs. */
	{
		static tlbs before[48];
		for (step = 0; step < 300; step++)
		{
			u32 before_asid;
			memcpy(before, tlb, sizeof(before));
			before_asid = cpuRegs.CP0.n.EntryHi & 0xff;
			/* change some entries and maybe the ASID without mapping */
			for (i = 0; i < 6; i++)
			{
				const int j = rnd() % 48;
				const u32 asid_keep = cpuRegs.CP0.n.EntryHi & 0xff;
				tlbs saved;
				random_entry_regs();
				/* build the entry's fields the way TLBWI does, then put the
				 * vtlb back: only tlb[] should have moved */
				memcpy(&saved, &tlb[j], sizeof(saved));
				cpuRegs.CP0.n.EntryHi = (cpuRegs.CP0.n.EntryHi & ~0xffu) | asid_keep;
				{
					static vtlb_virt_t keep[WIN_PAGES];
					memcpy(keep, vtlbdata.vmap, sizeof(keep));
					WriteTLB(j);
					memcpy(vtlbdata.vmap, keep, sizeof(keep));
				}
				tlb[j].ASID = 1 + rnd() % 3;
			}
			if (rnd() & 1)
				cpuRegs.CP0.n.EntryHi = (cpuRegs.CP0.n.EntryHi & ~0xffu) | (1 + rnd() % 3);
			begin_step();
			COP0_TLBRemap(before, before_asid);
			check_window("load", step);
		}
	}

	/* Stores to a page with D clear. */
	{
		const u32 va = 0x00700000u, pa = 0x00123000u;
		u32* ram = (u32*)(eeMem->Main + pa);
		for (i = 0; i < 48; i++)
		{
			memset(&tlb[i], 0, sizeof(tlb[i]));
		}
		vtlb_VUnmapTLB(0, WIN_PAGES << 12);
		WriteCP0EntryHi(va | 1);
		cpuRegs.CP0.n.Index = 0;
		cpuRegs.CP0.n.PageMask = 0;
		cpuRegs.CP0.n.EntryLo0 = ((pa >> 12) << 6) | 0x3;  /* V, G, D clear */
		cpuRegs.CP0.n.EntryLo1 = 0x1;
		intTLBWI();
		ram[1] = 0x11111111u;

		CHECK(vtlb_memRead32(va + 4) == 0x11111111u, "a read-only page reads its RAM");

		s_store_addr = va + 4; s_mods = 0; s_cancels = 0;
		vtlb_memWrite32(va + 4, 0x22222222u);
		CHECK(s_mods == 1 && s_mod_addr == va + 4 && s_cancels == 1,
			"the interpreted store raises TLB Modified at its address");
		CHECK(ram[1] == 0x11111111u, "the faulting store does not write");

		s_store_addr = 0x00100000u; s_mods = 0;
		vtlb_memWrite32(va + 4, 0x33333333u);
		CHECK(s_mods == 0 && ram[1] == 0x33333333u, "a write from the emulator itself goes through");

		Cpu = &recCpu;
		s_store_addr = va + 4; s_mods = 0;
		vtlb_memWrite32(va + 4, 0x44444444u);
		CHECK(s_mods == 0 && ram[1] == 0x44444444u, "under a recompiler the store goes through");
		Cpu = &intCpu;

		/* Setting D makes it a plain RAM page again. */
		cpuRegs.CP0.n.EntryLo0 |= 0x4;
		intTLBWI();
		s_store_addr = va + 4; s_mods = 0;
		vtlb_memWrite32(va + 4, 0x55555555u);
		CHECK(s_mods == 0 && ram[1] == 0x55555555u, "with D set the store writes");
		CHECK(!vtlb_virt_is_handler(vtlbdata.vmap[va >> 12], va), "with D set the page is RAM again");
	}

	CHECK(s_clear_cross == 0, "%d clears crossed a 64K boundary", s_clear_cross);
	CHECK(s_lone >= 10, "only %d entries rewritten without overlap", s_lone);
	printf("tlbmap: %s (%d clears; %d lone and %d overlapping identical rewrites)\n",
		s_fail ? "FAIL" : "ok", s_clears, s_lone, s_overlapping);
	return s_fail;
}
