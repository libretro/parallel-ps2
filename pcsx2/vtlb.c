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

/*
	EE physical map :
	[0000 0000,1000 0000) -> Ram (mirrored ?)
	[1000 0000,1400 0000) -> Registers
	[1400 0000,1fc0 0000) -> Reserved (ingored writes, 'random' reads)
	[1fc0 0000,2000 0000) -> Boot ROM

	[2000 0000,4000 0000) -> Unmapped (BUS ERROR)
	[4000 0000,8000 0000) -> "Extended memory", probably unmapped (BUS ERROR) on retail ps2's :)
	[8000 0000,FFFF FFFF] -> Unmapped (BUS ERROR)

	vtlb/phy only supports the [0000 0000,2000 0000) region, with 4k pages.
	vtlb/vmap supports mapping to either of these locations, or some other (externaly) specified address.
*/

#include "common/Pcsx2Defs.h"
#include <stdlib.h> /* bsearch, malloc, free */
#include <string.h> /* memset */


#include "../common/Align.h"
#include "HostMem.h"
#include <faulthandler.h>

#include "Common.h"
#include "vtlb.h"
#include "COP0.h"
#include "Cache.h"
#include "IopMem.h"
#include "VUmicro.h"
#include "R5900.h"
#include "HotConfig.h"

PCSX2_ALIGN(64) vtlb_map_t vtlbdata;

static bool vtlb_PageFaultHandler(const retro_fault_info_t* info);

static vtlbHandler vtlbHandlerCount = 0;

static vtlbHandler DefaultPhyHandler;
static vtlbHandler UnmappedVirtHandler;
static vtlbHandler UnmappedPhyHandler;
static vtlbHandler ReadOnlyVirtHandler; /* TLB pages with D clear */
static vtlbHandler SoftProtHandler;     /* stores to protected RAM, software protection */

/* Software code protection (below, after the page protection state) */
int vtlb_soft_protect;
static int s_soft_protect_requested;
/* Per 4K page of RAM, the virtual pages last seen mapping it straight
 * (kseg0, kseg1, the TLB's): the vmapW entries to change when its
 * protection does. One may be stale, mapped elsewhere since; it is checked
 * against vmap and dropped. More than fit (overflow): the whole map is
 * searched for that page instead. */
#define SP_ALIASES 7
typedef struct sp_aliases
{
	u32 vpage[SP_ALIASES];
	u8 count;
	u8 overflow;
} sp_aliases;
static sp_aliases s_sp_alias[PS2MEM_TOTAL_RAM >> VTLB_PAGE_BITS];
static void sp_register(void);
static void sp_note(u32 vaddr, vtlb_virt_t vmv);

typedef struct FastmemVirtualMapping
{
	u32 offset;
	u32 size;
} FastmemVirtualMapping;

typedef struct LoadstoreBackpatchInfo
{
	u32 guest_pc;
	u32 gpr_bitmask;
	u32 fpr_bitmask;
	u8 code_size;
	u8 address_register;
	u8 data_register;
	u8 size_in_bits;
	bool is_signed;
	bool is_load;
	bool is_fpr;
	u32 exc_site; /* the recompiler's TLB exception record for this access */
} LoadstoreBackpatchInfo;

#define FASTMEM_AREA_SIZE 0x100000000ULL
#define FASTMEM_PAGE_COUNT ((u32)(FASTMEM_AREA_SIZE / VTLB_PAGE_SIZE))
#define NO_FASTMEM_MAPPING 0xFFFFFFFFu

static memshm_area_t* s_fastmem_area;
bool vtlb_fastmem_unavailable;
static vtlb_virt_t* s_vmap;
static u32* s_ppmap;
static u32* s_fastmem_virtual_mapping; /* maps vaddr page -> mainmem offset; FASTMEM_PAGE_COUNT entries, NULL until fastmem init */

/* A page's view is recorded when the TLB or the memory map makes it, and
 * put in the host window only when compiled code first touches it: the
 * access faults, vtlb_FastmemMapOnFault maps the host page, the access
 * runs again. Boot alone records over a hundred thousand views, most of
 * which nothing ever reads through, and each was a host mapping call.
 * Per guest page: FASTMEM_PAGE_WRITE, whether the view may be written
 * (what the mapping, then SMC protection, last said); on a host page's
 * first guest page, FASTMEM_PAGE_HOSTMAPPED, whether that host page is
 * in the window now; on a 64 KB chunk's first guest page,
 * FASTMEM_PAGE_CHUNK. All zero, nothing recorded, is the empty state. */
#define FASTMEM_PAGE_WRITE      0x01u
#define FASTMEM_PAGE_HOSTMAPPED 0x02u
/* On a chunk's first guest page: the chunk is in the window as one
 * mapping (vtlb_FastmemMapChunk). */
#define FASTMEM_PAGE_CHUNK      0x04u
#define FASTMEM_CHUNK_PAGES     16u /* 64 KB */
static u8* s_fastmem_page_state; /* FASTMEM_PAGE_COUNT entries, with s_fastmem_virtual_mapping */

/* mainmem offset -> vaddr reverse multimap. Head table indexed by mainmem
 * page (all offsets handed out by vtlb_GetMainMemoryOffset* sit below the
 * bump allocator at 0x10000000), chaining index+1 links through a node
 * pool, so an all-zero table is the empty state and clearing is a memset.
 * A virtual page holds one mapping at a time and its node goes with it,
 * so the pool is sized for every page once, with the fastmem window. */
#define FASTMEM_PHYS_PAGES ((u32)(HOSTMEM_BUMP_OFFSET / VTLB_PAGE_SIZE))
typedef struct
{
	u32 vaddr;
	u32 next; /* index+1 into the pool; 0 = end of chain */
} fastmem_phys_node_t;
static u32 s_fastmem_phys_head[FASTMEM_PHYS_PAGES]; /* index+1 into the pool; 0 = empty */
static fastmem_phys_node_t* s_fastmem_phys_pool = NULL;
static u32 s_fastmem_phys_pool_count = 0;
static u32 s_fastmem_phys_pool_cap   = 0;
static u32 s_fastmem_phys_free       = 0; /* freelist, index+1; 0 = empty */

static void fastmem_phys_insert(u32 mainmem_offset, u32 vaddr)
{
	u32 idx = mainmem_offset / VTLB_PAGE_SIZE;
	u32 node;
	if (idx >= FASTMEM_PHYS_PAGES)
		return;
	if (s_fastmem_phys_free)
	{
		node               = s_fastmem_phys_free - 1;
		s_fastmem_phys_free = s_fastmem_phys_pool[node].next;
	}
	else
	{
		if (s_fastmem_phys_pool_count == s_fastmem_phys_pool_cap)
			return; /* more views than pages: cannot happen */
		node = s_fastmem_phys_pool_count++;
	}
	s_fastmem_phys_pool[node].vaddr = vaddr;
	s_fastmem_phys_pool[node].next  = s_fastmem_phys_head[idx];
	s_fastmem_phys_head[idx]        = node + 1;
}

/* Removes every (mainmem_offset, vaddr) pair, like the erase loops over
 * equal_range used to. */
static void fastmem_phys_remove(u32 mainmem_offset, u32 vaddr)
{
	u32 idx = mainmem_offset / VTLB_PAGE_SIZE;
	u32* link;
	if (idx >= FASTMEM_PHYS_PAGES)
		return;
	link = &s_fastmem_phys_head[idx];
	while (*link)
	{
		u32 node = *link - 1;
		if (s_fastmem_phys_pool[node].vaddr == vaddr)
		{
			*link                          = s_fastmem_phys_pool[node].next;
			s_fastmem_phys_pool[node].next = s_fastmem_phys_free;
			s_fastmem_phys_free            = node + 1;
		}
		else
			link = &s_fastmem_phys_pool[node].next;
	}
}

static void fastmem_phys_clear(void)
{
	memset(s_fastmem_phys_head, 0, sizeof(s_fastmem_phys_head));
	s_fastmem_phys_pool_count = 0;
	s_fastmem_phys_free       = 0;
}

static void fastmem_phys_release(void)
{
	fastmem_phys_clear();
	if (s_fastmem_phys_pool)
		host_munmap(s_fastmem_phys_pool, FASTMEM_PAGE_COUNT * sizeof(fastmem_phys_node_t));
	s_fastmem_phys_pool     = NULL;
	s_fastmem_phys_pool_cap = 0;
}
/* Backpatch info for fastmem loadstores, keyed by host code address, and
 * the guest PCs that have faulted out of fastmem. Both are cleared on
 * every recompiler cache reset; code addresses arrive in recompilation
 * order, so a sorted array appends at the end and is searched on a fault.
 *
 * Sized once, by vtlb_ReserveLoadStoreInfo when the recompiler reserves
 * its code cache, and never grown: the recompiler resets its cache while
 * a block's worth of room is left (vtlb_LoadStoreInfoNearlyFull), and
 * vtlb_IsFaultingPC refuses a fastmem site when there is no room at all,
 * so every site it emits is in the table. The pages are mapped up front
 * and committed as they are touched.
 *
 * One thread, no lock: the sites are registered as the EE recompiler
 * compiles, a fault can only reach the table from EE recompiled code
 * (nothing else touches the fastmem window), and both happen on the EE
 * thread. The resets that clear them run there too, or with the EE
 * paused for a settings change. */
typedef struct LoadstoreBackpatchEntry
{
	uptr                  code_address;
	LoadstoreBackpatchInfo info;
} LoadstoreBackpatchEntry;
static LoadstoreBackpatchEntry* s_fastmem_backpatch       = NULL;
static size_t                   s_fastmem_backpatch_count = 0;
static size_t                   s_fastmem_backpatch_cap   = 0;

/* Returns the index of code_address, or the insertion point (== count if it */
/* belongs at the end). *found is set to whether an exact match was present. */
static size_t vtlb_BackpatchLowerBound(uptr code_address, bool* found)
{
	size_t lo = 0;
	size_t hi = s_fastmem_backpatch_count;
	while (lo < hi)
	{
		size_t mid = lo + ((hi - lo) >> 1);
		if (s_fastmem_backpatch[mid].code_address < code_address)
			lo = mid + 1;
		else
			hi = mid;
	}
	*found = (lo < s_fastmem_backpatch_count && s_fastmem_backpatch[lo].code_address == code_address);
	return lo;
}

static void vtlb_BackpatchClear(void)
{
	s_fastmem_backpatch_count = 0;
}

static u32*   s_fastmem_faulting_pcs       = NULL;
static size_t s_fastmem_faulting_pcs_count = 0;

void vtlb_ReleaseLoadStoreInfo(void)
{
	if (s_fastmem_backpatch)
		host_munmap(s_fastmem_backpatch, s_fastmem_backpatch_cap * sizeof(LoadstoreBackpatchEntry));
	if (s_fastmem_faulting_pcs)
		host_munmap(s_fastmem_faulting_pcs, s_fastmem_backpatch_cap * sizeof(u32));
	s_fastmem_backpatch          = NULL;
	s_fastmem_faulting_pcs       = NULL;
	s_fastmem_backpatch_count    = 0;
	s_fastmem_faulting_pcs_count = 0;
	s_fastmem_backpatch_cap      = 0;
}

bool vtlb_ReserveLoadStoreInfo(size_t max_sites)
{
	const PageProtectionMode rw = {true, true, false};
	if (s_fastmem_backpatch_cap >= max_sites)
		return true;
	vtlb_ReleaseLoadStoreInfo();
	s_fastmem_backpatch    = (LoadstoreBackpatchEntry*)host_mmap(NULL, max_sites * sizeof(LoadstoreBackpatchEntry), rw);
	s_fastmem_faulting_pcs = (u32*)host_mmap(NULL, max_sites * sizeof(u32), rw);
	if (!s_fastmem_backpatch || !s_fastmem_faulting_pcs)
	{
		vtlb_ReleaseLoadStoreInfo();
		return false;
	}
	s_fastmem_backpatch_cap = max_sites;
	return true;
}

bool vtlb_LoadStoreInfoNearlyFull(size_t room)
{
	return s_fastmem_backpatch_count + room > s_fastmem_backpatch_cap;
}

static int u32_compare(const void* a, const void* b)
{
	u32 av = *(const u32*)a;
	u32 bv = *(const u32*)b;
	return (av > bv) - (av < bv);
}


/* The TLB entry's PageMask register field is not a usable address mask; the
 * bits above 12 encode the page size as a run of set bits. Convert it into an
 * actual ((1 << (12 + n)) - 1) mask so the cacheable-range check below is
 * correct. */
static __inline int ConvertPageMask(u32 PageMask)
{
	/* Count the set bits in the page-size field portably (MSVC has no
	 * __builtin_popcount). This is only called during TLB setup, so a small
	 * loop is fine. */
	u32 bits = PageMask >> 13;
	u32 mask = 0;
	while (bits)
	{
		mask += bits & 1u;
		bits >>= 1;
	}

	return (1 << (12 + mask)) - 1;
}

static __inline int CheckCache(u32 addr)
{
	int i;
	if (((cpuRegs.CP0.n.Config >> 16) & 0x1) != 0)
	{
		u32 mask;
		for (i = 1; i < 48; i++)
		{
			if (((tlb[i].EntryLo1 & 0x38) >> 3) == 0x3)
			{
				mask = ConvertPageMask(tlb[i].PageMask);

				if ((addr >= tlb[i].PFN1) && (addr <= tlb[i].PFN1 + mask))
					return true;
			}
			if (((tlb[i].EntryLo0 & 0x38) >> 3) == 0x3)
			{
				mask = ConvertPageMask(tlb[i].PageMask);

				if ((addr >= tlb[i].PFN0) && (addr <= tlb[i].PFN0 + mask))
					return true;
			}
		}
	}
	return false;
}
/* -------------------------------------------------------------------------------------- */
/* Interpreter Implementations of VTLB Memory Operations. */
/* -------------------------------------------------------------------------------------- */
/* See recVTLB.c for the dynarec versions. */

/* One concrete function per width. These were a single
 * template<typename DataType> whose body switched on sizeof(DataType) * 8 --
 * every arm of those switches was dead in each instantiation, and
 * assumeHandler<Width, Write> was a compile-time index into RWFT. Both fold
 * away here: the width, the cache accessor and the RWFT row are literals in
 * the macro expansion, so each function is the straight-line path its
 * instantiation always compiled to. */
#define VTLB_DEFINE_MEMREAD(bits, type, rwft_row, cache_read, fp_type)         \
type vtlb_memRead##bits(u32 addr)                                              \
{                                                                              \
	vtlb_virt_t vmv = vtlbdata.vmap[addr >> VTLB_PAGE_BITS];                   \
	uptr p          = vmv + addr;                                              \
                                                                               \
	if ((sptr)p < 0)                                                           \
	{                                                                          \
		/* has to: translate, find function, call function */                  \
		u32 id    = (u8)vmv;                                                   \
		u32 paddr = (u32)((p - id) & ~POINTER_SIGN_BIT);                       \
		return ((fp_type*)vtlbdata.RWFT[rwft_row][0][id])(paddr);              \
	}                                                                          \
	if (!(emu_hot & EMU_HOT_EEREC))                                                          \
	{                                                                          \
		if ((emu_hot & EMU_HOT_EECACHE) && CheckCache(addr))                                   \
			return cache_read(addr);                                           \
	}                                                                          \
	return *(type*)p;                                                          \
}

VTLB_DEFINE_MEMREAD( 8, mem8_t,  0, readCache8,  vtlbMemR8FP)
VTLB_DEFINE_MEMREAD(16, mem16_t, 1, readCache16, vtlbMemR16FP)
VTLB_DEFINE_MEMREAD(32, mem32_t, 2, readCache32, vtlbMemR32FP)
VTLB_DEFINE_MEMREAD(64, mem64_t, 3, readCache64, vtlbMemR64FP)

RETURNS_R128 vtlb_memRead128(u32 mem)
{
	vtlb_virt_t vmv = vtlbdata.vmap[mem >> VTLB_PAGE_BITS];
	uptr p          = vmv + mem;

	if ((sptr)p < 0)
	{
		/* has to: translate, find function, call function */
		u32 id    = (u8)vmv;
		u32 paddr = (u32)((p - id) & ~POINTER_SIGN_BIT);
		return ((vtlbMemR128FP*)vtlbdata.RWFT[4][0][id])(paddr);
	}
	if (!(emu_hot & EMU_HOT_EEREC))
	{
		if ((emu_hot & EMU_HOT_EECACHE) && CheckCache(mem))
			return readCache128(mem);
	}
	return r128_load((const void*)p);
}

#define VTLB_DEFINE_MEMWRITE(bits, type, rwft_row, cache_write, fp_type)       \
void vtlb_memWrite##bits(u32 addr, type data)                                  \
{                                                                              \
	vtlb_virt_t vmv = vtlbdata.vmapW[addr >> VTLB_PAGE_BITS];                  \
	uptr p          = vmv + addr;                                              \
                                                                               \
	if ((sptr)p < 0)                                                           \
	{                                                                          \
		/* has to: translate, find function, call function */                  \
		u32 id    = (u8)vmv;                                                   \
		u32 paddr = (u32)((p - id) & ~POINTER_SIGN_BIT);                       \
		((fp_type*)vtlbdata.RWFT[rwft_row][1][id])(paddr, data);               \
		return;                                                                \
	}                                                                          \
	if (!(emu_hot & EMU_HOT_EEREC))                                                          \
	{                                                                          \
		if ((emu_hot & EMU_HOT_EECACHE) && CheckCache(addr))                                   \
		{                                                                      \
			cache_write(addr, data);                                           \
			return;                                                            \
		}                                                                      \
	}                                                                          \
	*(type*)p = data;                                                          \
}

VTLB_DEFINE_MEMWRITE( 8, mem8_t,  0, writeCache8,  vtlbMemW8FP)
VTLB_DEFINE_MEMWRITE(16, mem16_t, 1, writeCache16, vtlbMemW16FP)
VTLB_DEFINE_MEMWRITE(32, mem32_t, 2, writeCache32, vtlbMemW32FP)
VTLB_DEFINE_MEMWRITE(64, mem64_t, 3, writeCache64, vtlbMemW64FP)

#if PCSX2_MINGW_R128_BY_PTR
void vtlb_memWrite128(u32 mem, const r128* value_ptr)
{
	const r128 value = r128_load(value_ptr);
#else
void TAKES_R128 vtlb_memWrite128(u32 mem, r128 value)
{
#endif
	vtlb_virt_t vmv = vtlbdata.vmapW[mem >> VTLB_PAGE_BITS];
	uptr p          = vmv + mem;

	if ((sptr)p < 0)
	{
		/* has to: translate, find function, call function */
		u32 id    = (u8)vmv;
		u32 paddr = (u32)((p - id) & ~POINTER_SIGN_BIT);
#if PCSX2_MINGW_R128_BY_PTR
		((vtlbMemW128FP*)vtlbdata.RWFT[4][1][id])(paddr, value_ptr);
#else
		((vtlbMemW128FP*)vtlbdata.RWFT[4][1][id])(paddr, value);
#endif
		return;
	}
	if (!(emu_hot & EMU_HOT_EEREC))
	{
		if ((emu_hot & EMU_HOT_EECACHE) && CheckCache(mem))
		{
			PCSX2_ALIGN(16) const u128 r = r128_to_u128(value);
			writeCache128(mem, &r);
			return;
		}
	}
	r128_store_unaligned((void*)p, value);
}


/* RAM-only accessors: they refuse handler pages rather than calling into
 * them, so hardware state cannot change underneath. These were
 * template<typename DataType> with eight explicit instantiations and no
 * callers outside this file at all -- the declaration in vtlb.h had no
 * users either. Dead code with a template on it is still dead code; if a
 * caller ever appears, one concrete function per width is what it wants. */

/* -------------------------------------------------------------------------------------- */
/* TLB Miss / BusError Handlers */
/* -------------------------------------------------------------------------------------- */
/* These are valid VM memory errors that should typically be handled by the VM itself via */
/* its own cpu exception system. */

/* [TODO]  Add first-chance debugging hooks to these exceptions! */

/* Important recompiler note: Mid-block Exception handling isn't reliable *yet* because */
/* memory ops don't flush the PC prior to invoking the indirect handlers. */


/* Generates a tlbMiss Exception */
/* Whether the access comes from interpreted code, which raises a TLB
 * exception on the spot: the interpreter, or the arm64 recompiler's own
 * interpreter stretches (it shares the interpreter's cancel). */
static INLINE int vtlb_Interpreting(void)
{
	return Cpu == &intCpu || vtlb_rec_exc.interp;
}

static __ri void vtlb_Miss(u32 addr, u32 mode)
{
	/* Hack to handle expected tlb miss by some games. */
	if (vtlb_Interpreting())
	{
		if (mode || cpuInsnIsStore(cpuRegs.code))
			cpuTlbMiss(addr, cpuRegs.branch, EXC_CODE_TLBS);
		else
			cpuTlbMiss(addr, cpuRegs.branch, EXC_CODE_TLBL);

		/* Exception handled. Current instruction need to be stopped */
		Cpu->CancelInstruction();
	}
	else if (vtlb_rec_exc.rec_access)
	{
		/* From recompiled code: the code after the call takes it. */
		vtlb_rec_exc.pending = 1;
		vtlb_rec_exc.vaddr   = addr;
		vtlb_rec_exc.code    = mode ? EXC_CODE_TLBS : EXC_CODE_TLBL;
	}
}

vtlb_rec_exception vtlb_rec_exc;

/* clang-format off */
/* One concrete function per width; these were four templates whose
 * instantiations differed only in the operand type. */
static mem8_t  vtlbUnmappedVRead8(u32 addr)  { vtlb_Miss(addr, 0); return 0; }
static mem16_t vtlbUnmappedVRead16(u32 addr) { vtlb_Miss(addr, 0); return 0; }
static mem32_t vtlbUnmappedVRead32(u32 addr) { vtlb_Miss(addr, 0); return 0; }
static mem64_t vtlbUnmappedVRead64(u32 addr) { vtlb_Miss(addr, 0); return 0; }
static RETURNS_R128 vtlbUnmappedVReadLg(u32 addr) { vtlb_Miss(addr, 0); return r128_zero(); }

static void vtlbUnmappedVWrite8(u32 addr, mem8_t data)   { vtlb_Miss(addr, 1); }
static void vtlbUnmappedVWrite16(u32 addr, mem16_t data) { vtlb_Miss(addr, 1); }
static void vtlbUnmappedVWrite32(u32 addr, mem32_t data) { vtlb_Miss(addr, 1); }
static void vtlbUnmappedVWrite64(u32 addr, mem64_t data) { vtlb_Miss(addr, 1); }
#if PCSX2_MINGW_R128_BY_PTR
static void vtlbUnmappedVWriteLg(u32 addr, const r128* data) { vtlb_Miss(addr, 1); (void)data; }
#else
static void TAKES_R128 vtlbUnmappedVWriteLg(u32 addr, r128 data) { vtlb_Miss(addr, 1); }
#endif

static mem8_t  vtlbUnmappedPRead8(u32 addr)  { return 0; }
static mem16_t vtlbUnmappedPRead16(u32 addr) { return 0; }
static mem32_t vtlbUnmappedPRead32(u32 addr) { return 0; }
static mem64_t vtlbUnmappedPRead64(u32 addr) { return 0; }
static RETURNS_R128 vtlbUnmappedPReadLg(u32 addr) { return r128_zero(); }

static void vtlbUnmappedPWrite8(u32 addr, mem8_t data)   { }
static void vtlbUnmappedPWrite16(u32 addr, mem16_t data) { }
static void vtlbUnmappedPWrite32(u32 addr, mem32_t data) { }
static void vtlbUnmappedPWrite64(u32 addr, mem64_t data) { }
#if PCSX2_MINGW_R128_BY_PTR
static void vtlbUnmappedPWriteLg(u32 addr, const r128* data) { (void)addr; (void)data; }
#else
static void TAKES_R128 vtlbUnmappedPWriteLg(u32 addr, r128 data) { }
#endif

/* Pages a TLB entry maps with V set and D clear. Reads go to the physical
 * page through the kseg1 window (RAM or a hardware register handler alike);
 * a store raises TLB Modified in the interpreter. The recompilers cannot
 * raise an exception from a load or store yet (vtlb_Miss is interpreter-
 * only for the same reason), so under them the store goes through as it
 * always did. The handler is given the physical address; the virtual one
 * the exception reports comes from the store being interpreted. */
static int vtlbReadOnlyStoreFault(u32 paddr)
{
	u32 vaddr;
	vtlb_virt_t vmv;
	if (!vtlb_Interpreting())
	{
		/* A recompiled store: the dispatcher marked it and has its
		 * virtual address. Anything else is the emulator's own write. */
		if (!vtlb_rec_exc.rec_access)
			return 0;
		vtlb_rec_exc.pending = 1;
		vtlb_rec_exc.vaddr   = vtlb_rec_exc.rec_vaddr;
		vtlb_rec_exc.code    = EXC_CODE_Mod;
		return 1;
	}
	/* Only the store being interpreted faults. A write from the emulator
	 * itself (a patch or cheat, an HLE helper) lands here too, and is told
	 * apart by the instruction's address not reaching this page. */
	vaddr = cpuStoreAddress();
	vmv   = vtlbdata.vmap[vaddr >> VTLB_PAGE_BITS];
	if (!vtlb_virt_is_handler(vmv, vaddr) || vtlb_virt_id(vmv) != ReadOnlyVirtHandler ||
		((vtlb_virt_paddr(vmv, vaddr) ^ paddr) & ~(u32)VTLB_PAGE_MASK))
		return 0;
	cpuTlbMod(vaddr, cpuRegs.branch);
	Cpu->CancelInstruction();
	return 1;
}

#define VTLB_RO_PHYS(addr) (0xA0000000u | (addr))
#define VTLB_RO_IN_RANGE(addr) ((addr) < 0x20000000u)

static mem8_t  vtlbReadOnlyVRead8(u32 addr)  { return VTLB_RO_IN_RANGE(addr) ? vtlb_memRead8(VTLB_RO_PHYS(addr)) : 0; }
static mem16_t vtlbReadOnlyVRead16(u32 addr) { return VTLB_RO_IN_RANGE(addr) ? vtlb_memRead16(VTLB_RO_PHYS(addr)) : 0; }
static mem32_t vtlbReadOnlyVRead32(u32 addr) { return VTLB_RO_IN_RANGE(addr) ? vtlb_memRead32(VTLB_RO_PHYS(addr)) : 0; }
static mem64_t vtlbReadOnlyVRead64(u32 addr) { return VTLB_RO_IN_RANGE(addr) ? vtlb_memRead64(VTLB_RO_PHYS(addr)) : 0; }
static RETURNS_R128 vtlbReadOnlyVReadLg(u32 addr) { return VTLB_RO_IN_RANGE(addr) ? vtlb_memRead128(VTLB_RO_PHYS(addr)) : r128_zero(); }

static void vtlbReadOnlyVWrite8(u32 addr, mem8_t data)   { if (!vtlbReadOnlyStoreFault(addr) && VTLB_RO_IN_RANGE(addr)) vtlb_memWrite8(VTLB_RO_PHYS(addr), data); }
static void vtlbReadOnlyVWrite16(u32 addr, mem16_t data) { if (!vtlbReadOnlyStoreFault(addr) && VTLB_RO_IN_RANGE(addr)) vtlb_memWrite16(VTLB_RO_PHYS(addr), data); }
static void vtlbReadOnlyVWrite32(u32 addr, mem32_t data) { if (!vtlbReadOnlyStoreFault(addr) && VTLB_RO_IN_RANGE(addr)) vtlb_memWrite32(VTLB_RO_PHYS(addr), data); }
static void vtlbReadOnlyVWrite64(u32 addr, mem64_t data) { if (!vtlbReadOnlyStoreFault(addr) && VTLB_RO_IN_RANGE(addr)) vtlb_memWrite64(VTLB_RO_PHYS(addr), data); }
#if PCSX2_MINGW_R128_BY_PTR
static void vtlbReadOnlyVWriteLg(u32 addr, const r128* data) { if (!vtlbReadOnlyStoreFault(addr) && VTLB_RO_IN_RANGE(addr)) vtlb_memWrite128(VTLB_RO_PHYS(addr), data); }
#else
static void TAKES_R128 vtlbReadOnlyVWriteLg(u32 addr, r128 data) { if (!vtlbReadOnlyStoreFault(addr) && VTLB_RO_IN_RANGE(addr)) vtlb_memWrite128(VTLB_RO_PHYS(addr), data); }
#endif
/* clang-format on */

/* -------------------------------------------------------------------------------------- */
/* VTLB mapping errors */
/* -------------------------------------------------------------------------------------- */
/* These errors are assertion/logic errors that should never occur if PCSX2 has been initialized */
/* properly.  All addressable physical memory should be configured as TLBMiss or Bus Error. */


static mem8_t vtlbDefaultPhyRead8(u32 addr) { return 0; }
static mem16_t vtlbDefaultPhyRead16(u32 addr) { return 0; }
static mem32_t vtlbDefaultPhyRead32(u32 addr) { return 0; }
static mem64_t vtlbDefaultPhyRead64(u32 addr) { return 0; }
static RETURNS_R128 vtlbDefaultPhyRead128(u32 addr) { return r128_zero(); }
static void vtlbDefaultPhyWrite8(u32 addr, mem8_t data) { }
static void vtlbDefaultPhyWrite16(u32 addr, mem16_t data) { }
static void vtlbDefaultPhyWrite32(u32 addr, mem32_t data) { }
static void vtlbDefaultPhyWrite64(u32 addr, mem64_t data) { }
#if PCSX2_MINGW_R128_BY_PTR
static void vtlbDefaultPhyWrite128(u32 addr, const r128* data) { (void)addr; (void)data; }
#else
static void TAKES_R128 vtlbDefaultPhyWrite128(u32 addr, r128 data) { }
#endif

/* =========================================================================================== */
/* VTLB Public API -- Init/Term/RegisterHandler stuff */
/* =========================================================================================== */


/* Assigns or re-assigns the callbacks for a VTLB memory handler.  The handler defines specific behavior */
/* for how memory pages bound to the handler are read from / written to.  If any of the handler pointers */
/* are NULL, the memory operations will be mapped to the BusError handler (thus generating BusError */
/* exceptions if the emulated app attempts to access them). */

/* Note: All handlers persist across calls to vtlb_Reset(), but are wiped/invalidated by calls to vtlb_Init() */

void vtlb_ReassignHandler(vtlbHandler rv,
	vtlbMemR8FP* r8, vtlbMemR16FP* r16, vtlbMemR32FP* r32, vtlbMemR64FP* r64, vtlbMemR128FP* r128,
	vtlbMemW8FP* w8, vtlbMemW16FP* w16, vtlbMemW32FP* w32, vtlbMemW64FP* w64, vtlbMemW128FP* w128)
{
	vtlbdata.RWFT[0][0][rv] = (void*)((r8 != 0) ? r8 : vtlbDefaultPhyRead8);
	vtlbdata.RWFT[1][0][rv] = (void*)((r16 != 0) ? r16 : vtlbDefaultPhyRead16);
	vtlbdata.RWFT[2][0][rv] = (void*)((r32 != 0) ? r32 : vtlbDefaultPhyRead32);
	vtlbdata.RWFT[3][0][rv] = (void*)((r64 != 0) ? r64 : vtlbDefaultPhyRead64);
	vtlbdata.RWFT[4][0][rv] = (void*)((r128 != 0) ? r128 : vtlbDefaultPhyRead128);

	vtlbdata.RWFT[0][1][rv] = (void*)((w8 != 0) ? w8 : vtlbDefaultPhyWrite8);
	vtlbdata.RWFT[1][1][rv] = (void*)((w16 != 0) ? w16 : vtlbDefaultPhyWrite16);
	vtlbdata.RWFT[2][1][rv] = (void*)((w32 != 0) ? w32 : vtlbDefaultPhyWrite32);
	vtlbdata.RWFT[3][1][rv] = (void*)((w64 != 0) ? w64 : vtlbDefaultPhyWrite64);
	vtlbdata.RWFT[4][1][rv] = (void*)((w128 != 0) ? w128 : vtlbDefaultPhyWrite128);
}

vtlbHandler vtlb_NewHandler(void)
{
	return vtlbHandlerCount++;
}

/* Registers a handler into the VTLB's internal handler array.  The handler defines specific behavior */
/* for how memory pages bound to the handler are read from / written to.  If any of the handler pointers */
/* are NULL, the memory operations will be mapped to the BusError handler (thus generating BusError */
/* exceptions if the emulated app attempts to access them). */

/* Note: All handlers persist across calls to vtlb_Reset(), but are wiped/invalidated by calls to vtlb_Init() */

/* Returns a handle for the newly created handler  See vtlb_MapHandler for use of the return value. */

vtlbHandler vtlb_RegisterHandler(vtlbMemR8FP* r8, vtlbMemR16FP* r16, vtlbMemR32FP* r32, vtlbMemR64FP* r64, vtlbMemR128FP* r128,
	vtlbMemW8FP* w8, vtlbMemW16FP* w16, vtlbMemW32FP* w32, vtlbMemW64FP* w64, vtlbMemW128FP* w128)
{
	vtlbHandler rv = vtlb_NewHandler();
	vtlb_ReassignHandler(rv, r8, r16, r32, r64, r128, w8, w16, w32, w64, w128);
	return rv;
}


/* Maps the given hander (created with vtlb_RegisterHandler) to the specified memory region. */
/* New mappings always assume priority over previous mappings, so place "generic" mappings for */
/* large areas of memory first, and then specialize specific small regions of memory afterward. */
/* A single handler can be mapped to many different regions by using multiple calls to this */
/* function. */

/* The memory region start and size parameters must be pagesize aligned. */
void vtlb_MapHandler(vtlbHandler handler, u32 start, u32 size)
{
	u32 end = start + (size - VTLB_PAGE_SIZE);

	while (start <= end)
	{
		vtlbdata.pmap[start >> VTLB_PAGE_BITS] = vtlb_phys_from_handler(handler);
		start += VTLB_PAGE_SIZE;
	}
}

void vtlb_MapBlock(void* base, u32 start, u32 size, u32 blocksize)
{
	const sptr baseint = (sptr)base;
	const u32 end      = start + (size - VTLB_PAGE_SIZE);

	if (!blocksize)
		blocksize = size;

	while (start <= end)
	{
		u32 loopsz = blocksize;
		sptr ptr   = baseint;

		while (loopsz > 0)
		{
			vtlbdata.pmap[start >> VTLB_PAGE_BITS] = vtlb_phys_from_ptr(ptr);

			start  += VTLB_PAGE_SIZE;
			ptr    += VTLB_PAGE_SIZE;
			loopsz -= VTLB_PAGE_SIZE;
		}
	}
}

void* vtlb_GetPhyPtr(u32 paddr)
{
	if (paddr >= VTLB_PMAP_SZ || vtlb_phys_is_handler(vtlbdata.pmap[paddr >> VTLB_PAGE_BITS]))
		return NULL;
	return (void*)(vtlb_phys_ptr(vtlbdata.pmap[paddr >> VTLB_PAGE_BITS]) + (paddr & VTLB_PAGE_MASK));
}

u32 vtlb_V2P(u32 vaddr)
{
	u32 paddr = vtlbdata.ppmap[vaddr >> VTLB_PAGE_BITS];
	paddr    |= vaddr & VTLB_PAGE_MASK;
	return paddr;
}

static bool vtlb_IsHostAligned(u32 paddr)
{
	if (__pagesize == VTLB_PAGE_SIZE)
		return true;
	return ((paddr & __pagemask) == 0);
}

static u32 vtlb_HostPage(u32 page)
{
	if (__pagesize == VTLB_PAGE_SIZE)
		return page;
	return page >> (__pageshift - VTLB_PAGE_BITS);
}

static u32 vtlb_HostAlignOffset(u32 offset)
{
	if (__pagesize == VTLB_PAGE_SIZE)
		return offset;
	return offset & ~__pagemask;
}

static bool vtlb_IsHostCoalesced(u32 page)
{
	u32 i, expected_offset;
	if (__pagesize != VTLB_PAGE_SIZE)
	{
		const u32 shift = __pageshift - VTLB_PAGE_BITS;
		const u32 count = (1u << shift);
		const u32 mask  = count - 1;

		const u32 base = page & ~mask;
		const u32 base_offset = s_fastmem_virtual_mapping[base];
		if ((base_offset & __pagemask) != 0)
			return false;

		for (i = 0, expected_offset = base_offset; i < count; i++, expected_offset += VTLB_PAGE_SIZE)
		{
			if (s_fastmem_virtual_mapping[base + i] != expected_offset)
				return false;
		}
	}
	return true;
}

static bool vtlb_GetMainMemoryOffsetFromPtr(uptr ptr, u32* mainmem_offset, u32* mainmem_size, PageProtectionMode* prot)
{
	const uptr page_end = ptr + VTLB_PAGE_SIZE;
	const uptr vumem    = (uptr)vuRegs[0].Micro;
	const u32 vumem_size = (u32)pcsx2_page_align(VU_MEMORY_RESERVE_SIZE);

	/* EE memory and ROMs. */
	if (ptr >= (uptr)eeMem->Main && page_end <= (uptr)eeMem->ZeroRead)
	{
		const u32 eemem_offset = (u32)(ptr - (uptr)eeMem->Main);
		const bool writeable   = ((eemem_offset < ps2_exposed_ram) ? (mmap_GetRamPageInfo(eemem_offset) != ProtMode_Write) : true);
		*mainmem_offset        = (eemem_offset + HOSTMEM_EEMEM_OFFSET);
		*mainmem_size          = (offsetof(EEVM_MemoryAllocMess, ZeroRead) - eemem_offset);
		prot->m_read           = true;
		prot->m_write          = writeable;
		prot->m_exec           = false;
		return true;
	}

	/* IOP memory. */
	if (ptr >= (uptr)iopMem->Main && page_end <= (uptr)iopMem->P)
	{
		const u32 iopmem_offset = (u32)(ptr - (uptr)iopMem->Main);
		*mainmem_offset = iopmem_offset + HOSTMEM_IOPMEM_OFFSET;
		*mainmem_size = (offsetof(IopVM_MemoryAllocMess, P) - iopmem_offset);
		prot->m_read  = true;
		prot->m_write = true;
		prot->m_exec  = false;
		return true;
	}

	/* VU memory - this includes both data and code for VU0/VU1. */
	/* Practically speaking, this is only data, because the code goes through a handler. */
	if (ptr >= vumem && page_end <= vumem + vumem_size)
	{
		const u32 vumem_offset = (u32)(ptr - vumem);
		*mainmem_offset        = vumem_offset + HOSTMEM_VUMEM_OFFSET;
		*mainmem_size          = vumem_size - vumem_offset;
		prot->m_read  = true;
		prot->m_write = true;
		prot->m_exec  = false;
		return true;
	}

	/* We end up with some unknown mappings here; currently the IOP memory, instead of being physically mapped */
	/* as 2MB, ends up being mapped as 8MB. But this shouldn't be virtual mapped anyway, so fallback to slowmem */
	/* in such cases. */
	return false;
}

static bool vtlb_GetMainMemoryOffset(u32 paddr, u32* mainmem_offset, u32* mainmem_size, PageProtectionMode* prot)
{
	vtlb_phys_t vm;
	if (paddr >= VTLB_PMAP_SZ)
		return false;

	/* Handlers aren't in our shared memory, obviously. */
	vm = vtlbdata.pmap[paddr >> VTLB_PAGE_BITS];
	if (vtlb_phys_is_handler(vm))
		return false;

	return vtlb_GetMainMemoryOffsetFromPtr(vtlb_phys_ptr(vm), mainmem_offset, mainmem_size, prot);
}

/* The first guest page of page's host page. */
static u32 vtlb_HostPageBase(u32 page)
{
	if (__pagesize == VTLB_PAGE_SIZE)
		return page;
	return page & ~((1u << (__pageshift - VTLB_PAGE_BITS)) - 1u);
}

/* Guest pages per host page. */
static u32 vtlb_HostPageCount(void)
{
	if (__pagesize == VTLB_PAGE_SIZE)
		return 1;
	return 1u << (__pageshift - VTLB_PAGE_BITS);
}

/* Whether page's host page is in the window, alone or in a chunk. */
static bool vtlb_FastmemIsHostMapped(u32 page)
{
	return ((s_fastmem_page_state[vtlb_HostPageBase(page)] & FASTMEM_PAGE_HOSTMAPPED)
		|| (s_fastmem_page_state[page & ~(FASTMEM_CHUNK_PAGES - 1)] & FASTMEM_PAGE_CHUNK));
}

/* Takes page's host page out of the window, if it is there: with the
 * rest of its chunk if it went in as one, since a mapping comes out
 * whole. The chunk's other pages fault back in on their next use. */
static void vtlb_FastmemHostUnmap(u32 page)
{
	const u32 group = page & ~(FASTMEM_CHUNK_PAGES - 1);
	const u32 base  = vtlb_HostPageBase(page);
	if (s_fastmem_page_state[group] & FASTMEM_PAGE_CHUNK)
	{
		s_fastmem_page_state[group] &= (u8)~FASTMEM_PAGE_CHUNK;
		if (!memshm_area_unmap(s_fastmem_area, (memshm_area_base(s_fastmem_area) + (uptr)group * VTLB_PAGE_SIZE), FASTMEM_CHUNK_PAGES * VTLB_PAGE_SIZE))
			log_cb(RETRO_LOG_ERROR, "Failed to unmap vaddr %08X\n", group * VTLB_PAGE_SIZE);
		return;
	}
	if (!(s_fastmem_page_state[base] & FASTMEM_PAGE_HOSTMAPPED))
		return;
	s_fastmem_page_state[base] &= (u8)~FASTMEM_PAGE_HOSTMAPPED;
	if (!memshm_area_unmap(s_fastmem_area, (memshm_area_base(s_fastmem_area) + __pagesize * (vtlb_HostPage(page))), __pagesize))
		log_cb(RETRO_LOG_ERROR, "Failed to unmap vaddr %08X\n", base * VTLB_PAGE_SIZE);
}

/* Maps the aligned chunk around page as one view, when all of it shows
 * one stretch of memory and none of it is in the window: one call, one
 * fault, and one placeholder on Windows, where a window cut into many
 * scattered pages runs out of them, instead of sixteen. Pages that may
 * not be written are protected after, on a 4 KB host; on a larger one,
 * where a protection covers several guest pages, the chunk must agree. */
static bool vtlb_FastmemMapChunk(u32 page)
{
	const u32 group  = page & ~(FASTMEM_CHUNK_PAGES - 1);
	const u32 offset = s_fastmem_virtual_mapping[group];
	const u32 hcount = vtlb_HostPageCount();
	u32 i, writable = 0;
	PageProtectionMode mode;
	u8* at;

	if (offset == NO_FASTMEM_MAPPING || (offset & __pagemask))
		return false;
	for (i = 0; i < FASTMEM_CHUNK_PAGES; i++)
	{
		if (s_fastmem_virtual_mapping[group + i] != offset + i * VTLB_PAGE_SIZE)
			return false;
		if ((i % hcount) == 0 && (s_fastmem_page_state[group + i] & FASTMEM_PAGE_HOSTMAPPED))
			return false;
		if (s_fastmem_page_state[group + i] & FASTMEM_PAGE_WRITE)
			writable++;
	}
	if (writable && writable != FASTMEM_CHUNK_PAGES && hcount != 1)
		return false;

	mode.m_read  = true;
	mode.m_write = writable != 0;
	mode.m_exec  = false;
	at = memshm_area_base(s_fastmem_area) + (uptr)group * VTLB_PAGE_SIZE;
	if (!memshm_area_map(s_fastmem_area, GetVmMemory()->main.file_handle, offset,
			at, FASTMEM_CHUNK_PAGES * VTLB_PAGE_SIZE, host_prot(mode)))
		return false;
	s_fastmem_page_state[group] |= FASTMEM_PAGE_CHUNK;
	if (writable && writable != FASTMEM_CHUNK_PAGES)
	{
		mode.m_write = false;
		for (i = 0; i < FASTMEM_CHUNK_PAGES; i++)
			if (!(s_fastmem_page_state[group + i] & FASTMEM_PAGE_WRITE))
				mprotect(at + i * VTLB_PAGE_SIZE, VTLB_PAGE_SIZE, host_prot(mode));
	}
	return true;
}

/* An access through the window at vaddr faulted. If the page holds a
 * recorded view not in the window yet, maps it -- its chunk if it can,
 * otherwise its host page, writable only if every guest page in it may
 * be written -- and the access can run again. False for anything else:
 * no view there (the load or store is backpatched to the slow path), or
 * a mapped page refusing a write. */
static bool vtlb_FastmemMapOnFault(u32 vaddr)
{
	const u32 page  = vaddr / VTLB_PAGE_SIZE;
	const u32 base  = vtlb_HostPageBase(page);
	const u32 count = vtlb_HostPageCount();
	PageProtectionMode mode;
	u32 i;

	if (!s_fastmem_page_state || vtlb_FastmemIsHostMapped(page))
		return false;
	if (s_fastmem_virtual_mapping[page] == NO_FASTMEM_MAPPING || !vtlb_IsHostCoalesced(page))
		return false;
	if (vtlb_FastmemMapChunk(page))
		return true;

	mode.m_read  = true;
	mode.m_write = true;
	mode.m_exec  = false;
	for (i = 0; i < count; i++)
		if (!(s_fastmem_page_state[base + i] & FASTMEM_PAGE_WRITE))
			mode.m_write = false;

	if (!memshm_area_map(s_fastmem_area, GetVmMemory()->main.file_handle,
			vtlb_HostAlignOffset(s_fastmem_virtual_mapping[base]),
			(memshm_area_base(s_fastmem_area) + __pagesize * (vtlb_HostPage(page))), __pagesize, host_prot(mode)))
	{
		log_cb(RETRO_LOG_ERROR, "Failed to map vaddr %08X to mainmem offset %08X\n",
			base * VTLB_PAGE_SIZE, vtlb_HostAlignOffset(s_fastmem_virtual_mapping[base]));
		return false;
	}
	s_fastmem_page_state[base] |= FASTMEM_PAGE_HOSTMAPPED;
	return true;
}

static void vtlb_CreateFastmemMapping(u32 vaddr, u32 mainmem_offset, const PageProtectionMode mode)
{
	const u32 page = vaddr / VTLB_PAGE_SIZE;

	/* no tables (their allocation failed): no views, every access
	 * through the window faults and is sent to the slow path */
	if (!s_fastmem_virtual_mapping || !s_fastmem_page_state)
		return;

	/* current mapping is fine */
	if (s_fastmem_virtual_mapping[page] == mainmem_offset)
		return;

	if (s_fastmem_virtual_mapping[page] != NO_FASTMEM_MAPPING)
	{
		/* current mapping needs to be removed, with its reverse entry,
		 * which is under the offset it showed, not the new one */
		const u32 old_offset = s_fastmem_virtual_mapping[page];

		s_fastmem_virtual_mapping[page] = NO_FASTMEM_MAPPING;
		vtlb_FastmemHostUnmap(page);

		fastmem_phys_remove(old_offset, vaddr);
	}

	/* Recorded only: the host page is mapped on the first access. */
	s_fastmem_virtual_mapping[page] = mainmem_offset;
	if (mode.m_write)
		s_fastmem_page_state[page] |= FASTMEM_PAGE_WRITE;
	else
		s_fastmem_page_state[page] &= (u8)~FASTMEM_PAGE_WRITE;

	fastmem_phys_insert(mainmem_offset, vaddr);
}

static void vtlb_RemoveFastmemMapping(u32 vaddr)
{
	const u32 page = vaddr / VTLB_PAGE_SIZE;
	u32 mainmem_offset;
	/* Fastmem not initialized (allocation failed at init time). The
	 * VMap/VMapUnmap callers do not all gate on fastmem being on, so
	 * defend here against indexing an empty table. */
	if (!s_fastmem_virtual_mapping)
		return;

	if (s_fastmem_virtual_mapping[page] == NO_FASTMEM_MAPPING)
		return;

	mainmem_offset = s_fastmem_virtual_mapping[page];
	s_fastmem_virtual_mapping[page] = NO_FASTMEM_MAPPING;
	vtlb_FastmemHostUnmap(page);

	/* remove from reverse map */
	fastmem_phys_remove(mainmem_offset, vaddr);
}

static void vtlb_RemoveFastmemMappings(u32 vaddr, u32 size)
{
	u32 i;
	const u32 num_pages = size / VTLB_PAGE_SIZE;
	for (i = 0; i < num_pages; i++, vaddr += VTLB_PAGE_SIZE)
		vtlb_RemoveFastmemMapping(vaddr);
}

static void vtlb_RemoveAllFastmemMappings(void)
{
	u32 page;
	/* not initialized yet */
	if (!s_fastmem_virtual_mapping)
		return;

	for (page = 0; page < FASTMEM_PAGE_COUNT; page++)
	{
		if (s_fastmem_virtual_mapping[page] == NO_FASTMEM_MAPPING)
			continue;

		vtlb_FastmemHostUnmap(page);
		s_fastmem_virtual_mapping[page] = NO_FASTMEM_MAPPING;
	}

	fastmem_phys_clear();
}

static bool vtlb_GetGuestAddress(uptr host_addr, u32* guest_addr)
{
	uptr fastmem_start = (uptr)vtlbdata.fastmem_base;
	uptr fastmem_end = fastmem_start + 0xFFFFFFFFu;
	if (host_addr < fastmem_start || host_addr > fastmem_end)
		return false;

	*guest_addr = (u32)(host_addr - fastmem_start);
	return true;
}

static void vtlb_UpdateFastmemProtection(u32 paddr, u32 size, const PageProtectionMode prot)
{
	u32 i;
	u32 mainmem_start, mainmem_size, current_mainmem, num_pages;
	PageProtectionMode old_prot;
	if (!vtlb_GetMainMemoryOffset(paddr, &mainmem_start, &mainmem_size, &old_prot))
		return;

	current_mainmem = mainmem_start;
	num_pages       = pcsx2_min_i(size, mainmem_size) / VTLB_PAGE_SIZE;
	for (i = 0; i < num_pages; i++, current_mainmem += VTLB_PAGE_SIZE)
	{
		/* update virtual mapping mapping */
		u32 link = (current_mainmem / VTLB_PAGE_SIZE < FASTMEM_PHYS_PAGES) ? s_fastmem_phys_head[current_mainmem / VTLB_PAGE_SIZE] : 0;
		while (link)
		{
			const fastmem_phys_node_t* node = &s_fastmem_phys_pool[link - 1];
			const u32 vpage = node->vaddr / VTLB_PAGE_SIZE;
			if (prot.m_write)
				s_fastmem_page_state[vpage] |= FASTMEM_PAGE_WRITE;
			else
				s_fastmem_page_state[vpage] &= (u8)~FASTMEM_PAGE_WRITE;
			/* a view not in the window yet is mapped with this later */
			if (vtlb_IsHostAligned(node->vaddr) && vtlb_FastmemIsHostMapped(vpage))
				mprotect((memshm_area_base(s_fastmem_area) + (node->vaddr)), __pagesize, host_prot(prot));
			link = node->next;
		}
	}
}

void vtlb_ClearLoadStoreInfo(void)
{
	vtlb_BackpatchClear();
	s_fastmem_faulting_pcs_count = 0;
}

void vtlb_AddLoadStoreInfo(uptr code_address, u32 code_size, u32 guest_pc, u32 gpr_bitmask, u32 fpr_bitmask, u8 address_register, u8 data_register, u8 size_in_bits, bool is_signed, bool is_load, bool is_fpr, u32 exc_site)
{
	LoadstoreBackpatchInfo info;
	bool   found;
	size_t pos;

	info.guest_pc         = guest_pc;
	info.gpr_bitmask      = gpr_bitmask;
	info.fpr_bitmask      = fpr_bitmask;
	info.code_size        = (u8)code_size;
	info.address_register = address_register;
	info.data_register    = data_register;
	info.size_in_bits     = size_in_bits;
	info.is_signed        = is_signed;
	info.is_load          = is_load;
	info.is_fpr           = is_fpr;
	info.exc_site         = exc_site;

	pos = vtlb_BackpatchLowerBound(code_address, &found);
	if (found)
	{
		/* Replace existing entry in place. */
		s_fastmem_backpatch[pos].info = info;
		return;
	}

	/* vtlb_IsFaultingPC refused the site when there was no room. */
	if (s_fastmem_backpatch_count == s_fastmem_backpatch_cap)
		return;
	memmove(&s_fastmem_backpatch[pos + 1], &s_fastmem_backpatch[pos],
		(s_fastmem_backpatch_count - pos) * sizeof(LoadstoreBackpatchEntry));
	s_fastmem_backpatch[pos].code_address = code_address;
	s_fastmem_backpatch[pos].info         = info;
	s_fastmem_backpatch_count++;
}

#ifdef ARCH_ARM64
#include "arm64/aR5900Glue.h"
#endif

static bool vtlb_BackpatchLoadStore(uptr code_address, uptr fault_address)
{
	uptr fastmem_start = (uptr)vtlbdata.fastmem_base;
	uptr fastmem_end = fastmem_start + 0xFFFFFFFFu;
#ifndef ARCH_ARM64
	bool   found;
	size_t pos;
	const LoadstoreBackpatchInfo* info;
	u32 info_guest_pc;
#endif
	if (fault_address < fastmem_start || fault_address > fastmem_end)
		return false;

	/* Everything below touches the shared backpatch bookkeeping. */

#ifdef ARCH_ARM64
	/* The arm64 EE rec (C.50) keeps its own site registry and pre-emits the slow */
	/* stub next to every fastmem access, so backpatching is a single instruction */
	/* rewrite over there -- none of the info block below is needed. */
	{
		bool handled = eeFastmemFault_arm64(code_address);
		return handled;
	}
#else
	pos = vtlb_BackpatchLowerBound(code_address, &found);
	if (!found)
	{
		return false;
	}

	info          = &s_fastmem_backpatch[pos].info;
	info_guest_pc = info->guest_pc;
	vtlb_DynBackpatchLoadStore(code_address, info->code_size, info->guest_pc,
		(u32)(fault_address - fastmem_start),
		info->gpr_bitmask, info->fpr_bitmask, info->address_register, info->data_register,
		info->size_in_bits, info->is_signed, info->is_load, info->is_fpr, info->exc_site);

	/* queue block for recompilation later */
	Cpu->Clear(info_guest_pc, 1);

	/* and store the pc in the faulting list, so that we don't emit another fastmem loadstore */
	{
		size_t lo = 0;
		size_t hi = s_fastmem_faulting_pcs_count;
		while (lo < hi)
		{
			size_t mid = lo + ((hi - lo) >> 1);
			if (s_fastmem_faulting_pcs[mid] < info_guest_pc)
				lo = mid + 1;
			else
				hi = mid;
		}
		/* Full only past a table's worth of distinct faulting PCs in one
		 * cache lifetime. Skipping the insert costs a second backpatch of
		 * this PC later, not correctness. */
		if ((lo == s_fastmem_faulting_pcs_count || s_fastmem_faulting_pcs[lo] != info_guest_pc)
			&& s_fastmem_faulting_pcs_count < s_fastmem_backpatch_cap)
		{
			memmove(&s_fastmem_faulting_pcs[lo + 1], &s_fastmem_faulting_pcs[lo],
				(s_fastmem_faulting_pcs_count - lo) * sizeof(u32));
			s_fastmem_faulting_pcs[lo] = info_guest_pc;
			s_fastmem_faulting_pcs_count++;
		}
	}
	memmove(&s_fastmem_backpatch[pos], &s_fastmem_backpatch[pos + 1],
		(s_fastmem_backpatch_count - pos - 1) * sizeof(LoadstoreBackpatchEntry));
	s_fastmem_backpatch_count--;
	return true;
#endif
}

/* True also when the backpatch table has no room for another site, so the
 * recompiler takes the slow path and never emits a site it cannot patch. */
bool vtlb_IsFaultingPC(u32 guest_pc)
{
	if (s_fastmem_backpatch_count >= s_fastmem_backpatch_cap)
		return true;
	return (s_fastmem_faulting_pcs_count != 0) &&
		(bsearch(&guest_pc, s_fastmem_faulting_pcs, s_fastmem_faulting_pcs_count, sizeof(u32), u32_compare) != NULL);
}

void (*vtlb_VMapChanged)(u32 vaddr, u32 size);

/* A store to the virtual map outside the TLB path. The hook hears of the
 * runs of pages whose translation changed, each within one 64K page, as
 * on the TLB path: mapping a range again as it is, as the memory reset
 * does with kuseg after vtlb_Init, reroutes nothing. */
static VTLB_INLINE void vtlb_VMapSet(u32 vaddr, vtlb_virt_t vmv, u32* run_start, u32* run_size)
{
	vtlb_virt_t* slot = &vtlbdata.vmap[vaddr >> VTLB_PAGE_BITS];
	if (*run_size && (*slot == vmv || !(vaddr & 0xFFFF)))
	{
		if (vtlb_VMapChanged)
			vtlb_VMapChanged(*run_start, *run_size);
		*run_size = 0;
	}
	if (*slot != vmv)
	{
		if (!*run_size)
			*run_start = vaddr;
		*run_size += VTLB_PAGE_SIZE;
		*slot = vmv;
		if (vtlb_soft_protect)
			sp_note(vaddr, vmv);
	}
}

static void vtlb_VMapRunEnd(u32 run_start, u32 run_size)
{
	if (run_size && vtlb_VMapChanged)
		vtlb_VMapChanged(run_start, run_size);
}

/* virtual mappings */
/* TODO: Add invalid paddr checks */
void vtlb_VMap(u32 vaddr, u32 paddr, u32 size)
{
	u32 run_start = 0, run_size = 0;
	u32 i;
	if ((emu_hot & EMU_HOT_FASTMEM))
	{
		const u32 num_pages = size / VTLB_PAGE_SIZE;
		u32 current_vaddr = vaddr;
		u32 current_paddr = paddr;

		for (i = 0; i < num_pages; i++, current_vaddr += VTLB_PAGE_SIZE, current_paddr += VTLB_PAGE_SIZE)
		{
			u32 hoffset, hsize;
			PageProtectionMode mode;
			if (vtlb_GetMainMemoryOffset(current_paddr, &hoffset, &hsize, &mode))
				vtlb_CreateFastmemMapping(current_vaddr, hoffset, mode);
			else
				vtlb_RemoveFastmemMapping(current_vaddr);
		}
	}

	while (size > 0)
	{
		vtlb_virt_t vmv;
		if (paddr >= VTLB_PMAP_SZ)
			vmv = vtlb_virt_make(vtlb_phys_from_handler(UnmappedPhyHandler), paddr, vaddr);
		else
			vmv = vtlb_virt_make(vtlbdata.pmap[paddr >> VTLB_PAGE_BITS], paddr, vaddr);

		vtlb_VMapSet(vaddr, vmv, &run_start, &run_size);
		if (vtlbdata.ppmap)
		{
			if (!(vaddr & 0x80000000)) /* those address are already physical don't change them */
				vtlbdata.ppmap[vaddr >> VTLB_PAGE_BITS] = paddr & ~VTLB_PAGE_MASK;
		}

		vaddr += VTLB_PAGE_SIZE;
		paddr += VTLB_PAGE_SIZE;
		size -= VTLB_PAGE_SIZE;
	}
	vtlb_VMapRunEnd(run_start, run_size);
}

void vtlb_VMapBuffer(u32 vaddr, void* buffer, u32 size)
{
	u32 run_start = 0, run_size = 0;
	u32 i;
	uptr bu8 = (uptr)buffer;
	if ((emu_hot & EMU_HOT_FASTMEM))
	{
		if (buffer == eeMem->Scratch && size == PS2MEM_SCRATCH)
		{
			PageProtectionMode mode;
			u32 fm_vaddr      = vaddr;
			u32 fm_hostoffset = HOSTMEM_EEMEM_OFFSET + offsetof(EEVM_MemoryAllocMess, Scratch);
			mode.m_read       = true;
			mode.m_write      = true;
			mode.m_exec       = false;
			for (i = 0; i < (PS2MEM_SCRATCH / VTLB_PAGE_SIZE); i++, fm_vaddr += VTLB_PAGE_SIZE, fm_hostoffset += VTLB_PAGE_SIZE)
				vtlb_CreateFastmemMapping(fm_vaddr, fm_hostoffset, mode);
		}
		else
		{
			vtlb_RemoveFastmemMappings(vaddr, size);
		}
	}

	while (size > 0)
	{
		vtlb_VMapSet(vaddr, vtlb_virt_from_ptr(bu8, vaddr), &run_start, &run_size);
		vaddr += VTLB_PAGE_SIZE;
		bu8 += VTLB_PAGE_SIZE;
		size -= VTLB_PAGE_SIZE;
	}
	vtlb_VMapRunEnd(run_start, run_size);
}

void vtlb_VMapUnmap(u32 vaddr, u32 size)
{
	u32 run_start = 0, run_size = 0;
	vtlb_RemoveFastmemMappings(vaddr, size);

	while (size > 0)
	{
		vtlb_VMapSet(vaddr, vtlb_virt_make(vtlb_phys_from_handler(UnmappedVirtHandler), vaddr, vaddr), &run_start, &run_size);
		vaddr += VTLB_PAGE_SIZE;
		size -= VTLB_PAGE_SIZE;
	}
	vtlb_VMapRunEnd(run_start, run_size);
}

/* TLB writes go through these rather than vtlb_VMap/vtlb_VMapUnmap so that
 * compiled code is dropped only where a page's translation actually changes:
 * rewriting an entry with what it already holds, or with an overlapping
 * one, leaves the code on the pages it keeps. A clear covers a run of
 * changed pages and stops at every 64K boundary, since recClear looks up
 * and translates only the first address of what it is given. */
#define VTLB_RUN_MAP       0
#define VTLB_RUN_UNMAP     1
#define VTLB_RUN_READ_ONLY 2

static void vtlb_VSetTLBRun(u32 vaddr, u32 paddr, u32 size, int run_mode)
{
	const int unmap = run_mode == VTLB_RUN_UNMAP;
	u32 run_start = 0;
	u32 run_size  = 0;

	/* A read-only page has no fastmem view: its stores must reach the
	 * handler, and fastmem's write protection belongs to SMC detection. */
	if (run_mode != VTLB_RUN_MAP)
		vtlb_RemoveFastmemMappings(vaddr, size);
	else if ((emu_hot & EMU_HOT_FASTMEM))
	{
		u32 fm_vaddr = vaddr;
		u32 fm_paddr = paddr;
		u32 fm_size  = size;
		for (; fm_size > 0; fm_vaddr += VTLB_PAGE_SIZE, fm_paddr += VTLB_PAGE_SIZE, fm_size -= VTLB_PAGE_SIZE)
		{
			u32 hoffset, hsize;
			PageProtectionMode mode;
			/* Unchanged pages return early inside: no host remap. */
			if (vtlb_GetMainMemoryOffset(fm_paddr, &hoffset, &hsize, &mode))
				vtlb_CreateFastmemMapping(fm_vaddr, hoffset, mode);
			else
				vtlb_RemoveFastmemMapping(fm_vaddr);
		}
	}

	for (; size > 0; vaddr += VTLB_PAGE_SIZE, paddr += VTLB_PAGE_SIZE, size -= VTLB_PAGE_SIZE)
	{
		vtlb_virt_t vmv;
		vtlb_virt_t* slot = &vtlbdata.vmap[vaddr >> VTLB_PAGE_BITS];

		if (unmap)
			vmv = vtlb_virt_make(vtlb_phys_from_handler(UnmappedVirtHandler), vaddr, vaddr);
		else if (run_mode == VTLB_RUN_READ_ONLY)
		{
			vmv = vtlb_virt_make(vtlb_phys_from_handler(ReadOnlyVirtHandler), paddr, vaddr);
			if (vtlbdata.ppmap && !(vaddr & 0x80000000))
				vtlbdata.ppmap[vaddr >> VTLB_PAGE_BITS] = paddr & ~VTLB_PAGE_MASK;
		}
		else
		{
			if (paddr >= VTLB_PMAP_SZ)
				vmv = vtlb_virt_make(vtlb_phys_from_handler(UnmappedPhyHandler), paddr, vaddr);
			else
				vmv = vtlb_virt_make(vtlbdata.pmap[paddr >> VTLB_PAGE_BITS], paddr, vaddr);
			if (vtlbdata.ppmap && !(vaddr & 0x80000000))
				vtlbdata.ppmap[vaddr >> VTLB_PAGE_BITS] = paddr & ~VTLB_PAGE_MASK;
		}

		if (run_size && (*slot == vmv || !(vaddr & 0xFFFF)))
		{
			if (vtlb_VMapChanged)
				vtlb_VMapChanged(run_start, run_size);
			else
				Cpu->Clear(run_start, run_size / 4);
			run_size = 0;
		}
		if (*slot != vmv)
		{
			if (!run_size)
				run_start = vaddr;
			run_size += VTLB_PAGE_SIZE;
			*slot = vmv;
			if (vtlb_soft_protect)
				sp_note(vaddr, vmv);
		}
	}

	if (run_size)
	{
		if (vtlb_VMapChanged)
			vtlb_VMapChanged(run_start, run_size);
		else
			Cpu->Clear(run_start, run_size / 4);
	}
}

void vtlb_VMapTLB(u32 vaddr, u32 paddr, u32 size, int read_only)
{
	vtlb_VSetTLBRun(vaddr, paddr, size, read_only ? VTLB_RUN_READ_ONLY : VTLB_RUN_MAP);
}

void vtlb_VUnmapTLB(u32 vaddr, u32 size)
{
	vtlb_VSetTLBRun(vaddr, 0, size, VTLB_RUN_UNMAP);
}

int vtlb_VRangeIsPhys(u32 vaddr, u32 paddr, u32 size)
{
	for (; size; vaddr += VTLB_PAGE_SIZE, paddr += VTLB_PAGE_SIZE, size -= VTLB_PAGE_SIZE)
	{
		vtlb_virt_t vmv;
		if (paddr >= VTLB_PMAP_SZ)
			return 0;
		vmv = vtlbdata.vmap[vaddr >> VTLB_PAGE_BITS];
		if (vtlb_virt_is_handler(vmv, vaddr)
			|| vmv != vtlb_virt_make(vtlbdata.pmap[paddr >> VTLB_PAGE_BITS], paddr, vaddr))
			return 0;
	}
	return 1;
}

int vtlb_VPagePhys(u32 vaddr, u32* paddr)
{
	const vtlb_virt_t vmv = vtlbdata.vmap[vaddr >> VTLB_PAGE_BITS];
	uptr off;
	u32 pa;

	vaddr &= ~(u32)VTLB_PAGE_MASK;
	if (vtlb_virt_is_handler(vmv, vaddr))
	{
		if (vtlb_virt_id(vmv) != ReadOnlyVirtHandler)
			return 0;
		*paddr = vtlb_virt_paddr(vmv, vaddr) & ~(u32)VTLB_PAGE_MASK;
		return 1;
	}
	off = (uptr)vmv + vaddr;
	if (off - (uptr)eeMem->Main < sizeof(eeMem->Main))
		pa = (u32)(off - (uptr)eeMem->Main);
	else if (off - (uptr)eeMem->ROM < sizeof(eeMem->ROM))
		pa = 0x1fc00000u + (u32)(off - (uptr)eeMem->ROM);
	else if (off - (uptr)eeMem->ROM1 < sizeof(eeMem->ROM1))
		pa = 0x1e000000u + (u32)(off - (uptr)eeMem->ROM1);
	else if (off - (uptr)eeMem->ROM2 < sizeof(eeMem->ROM2))
		pa = 0x1e400000u + (u32)(off - (uptr)eeMem->ROM2);
	else
		return 0;
	/* the page as pmap maps that physical address, or not at all */
	if (vmv != vtlb_virt_make(vtlbdata.pmap[pa >> VTLB_PAGE_BITS], pa, vaddr))
		return 0;
	*paddr = pa;
	return 1;
}

int vtlb_VRangeIsUnmapped(u32 vaddr, u32 size)
{
	for (; size; vaddr += VTLB_PAGE_SIZE, size -= VTLB_PAGE_SIZE)
		if (!vtlb_virt_is_unmapped(vtlbdata.vmap[vaddr >> VTLB_PAGE_BITS], vaddr))
			return 0;
	return 1;
}

int vtlb_virt_is_unmapped(uptr v, u32 vaddr)
{
	return vtlb_virt_is_handler(v, vaddr) && vtlb_virt_id(v) == UnmappedVirtHandler;
}

int vtlb_virt_is_read_only(uptr v, u32 vaddr)
{
	return vtlb_virt_is_handler(v, vaddr) && vtlb_virt_id(v) == ReadOnlyVirtHandler;
}

/* vtlb_Init -- Clears vtlb handlers and memory mappings. */
void vtlb_Init(void)
{
	vtlbHandlerCount = 0;
	memset(vtlbdata.RWFT, 0, sizeof(vtlbdata.RWFT));

#define VTLB_BuildUnmappedHandler(baseName) \
	baseName##Read8, baseName##Read16, baseName##Read32, \
		baseName##Read64, baseName##ReadLg, \
		baseName##Write8, baseName##Write16, baseName##Write32, \
		baseName##Write64, baseName##WriteLg

	/* Register default handlers */
	/* Unmapped Virt handlers _MUST_ be registered first. */
	/* On address translation the top bit cannot be preserved.This is not normaly a problem since */
	/* the physical address space can be 'compressed' to just 29 bits.However, to properly handle exceptions */
	/* there must be a way to get the full address back.Thats why i use these 2 functions and encode the hi bit directly into em :) */

	UnmappedVirtHandler = vtlb_RegisterHandler(VTLB_BuildUnmappedHandler(vtlbUnmappedV));
	UnmappedPhyHandler = vtlb_RegisterHandler(VTLB_BuildUnmappedHandler(vtlbUnmappedP));
	DefaultPhyHandler = vtlb_RegisterHandler(0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	ReadOnlyVirtHandler = vtlb_RegisterHandler(VTLB_BuildUnmappedHandler(vtlbReadOnlyV));
	sp_register();

	/* done ! */

	/* Setup the initial mappings */
	vtlb_MapHandler(DefaultPhyHandler, 0, VTLB_PMAP_SZ);

	/* Set the V space as unmapped */
	vtlb_VMapUnmap(0, (VTLB_VMAP_ITEMS - 1) * VTLB_PAGE_SIZE);
	/* yeah i know, its stupid .. but this code has to be here for now ;p */
	vtlb_VMapUnmap((VTLB_VMAP_ITEMS - 1) * VTLB_PAGE_SIZE, VTLB_PAGE_SIZE);

	/* The LUT is only used for 1 game so we allocate it only when the gamefix is enabled (save 4MB) */
	if ((emu_hot & EMU_HOT_GOEMON_TLB))
		vtlb_Alloc_Ppmap();
}

/* vtlb_Reset -- Performs a COP0-level reset of the PS2's TLB. */
/* This function should probably be part of the COP0 rather than here in VTLB. */
void vtlb_Reset(void)
{
	int i;
	vtlb_RemoveAllFastmemMappings();
	for (i = 0; i < 48; i++)
		UnmapTLB(&tlb[i], i);
}

void vtlb_Shutdown(void)
{
	vtlb_RemoveAllFastmemMappings();
	/* Kept for the next VM: the recompiler reserved it with its cache. */
	vtlb_BackpatchClear();
	s_fastmem_faulting_pcs_count = 0;
}

void vtlb_ResetFastmem(void)
{
	size_t i;
	vtlb_RemoveAllFastmemMappings();
	vtlb_BackpatchClear();
	s_fastmem_faulting_pcs_count = 0;

	if (!(emu_hot & EMU_HOT_FASTMEM) || !(emu_hot & EMU_HOT_EEREC) || !vtlbdata.vmap)
		return;

	/* we need to go through and look at the vtlb pointers, to remap the host area */
	for (i = 0; i < VTLB_VMAP_ITEMS; i++)
	{
		const vtlb_virt_t vm = vtlbdata.vmap[i];
		const u32 vaddr = (u32)i << VTLB_PAGE_BITS;
		u32 mainmem_offset, mainmem_size;
		PageProtectionMode prot;
		/* Handlers should be unmapped. */
		if (vtlb_virt_is_handler(vm, vaddr))
			continue;

		/* Check if it's a physical mapping to our main memory area. */
		if (vtlb_GetMainMemoryOffsetFromPtr(vtlb_virt_ptr(vm, vaddr), &mainmem_offset, &mainmem_size, &prot))
			vtlb_CreateFastmemMapping(vaddr, mainmem_offset, prot);
	}
}

#define VMAP_SIZE (sizeof(vtlb_virt_t) * VTLB_VMAP_ITEMS)
#define VMAP_ALLOC_SIZE (vtlb_soft_protect ? VMAP_SIZE * 2 : VMAP_SIZE)

/* Reserves the vtlb core allocation used by various emulation components! */
/* [TODO] basemem - request allocating memory at the specified virtual location, which can allow */
/* for easier debugging and/or 3rd party cheat programs.  If 0, the operating system */
/* default is used. */
bool vtlb_Core_Alloc(void)
{
	/* Can't return regions to the bump allocator */
	if (!s_vmap)
	{
		/* Software protection's store map follows vmap at a fixed distance,
		 * which the recompiler adds to the vmap base it keeps */
#if defined(__SWITCH2__)
		vtlb_soft_protect = 1;
#elif defined(ARCH_ARM64)
		vtlb_soft_protect = s_soft_protect_requested;
#else
		/* (the x86 recompiler's own stores look in vmap) */
		vtlb_soft_protect = 0;
#endif
		s_vmap = (vtlb_virt_t*)vmm_bump_alloc(&GetVmMemory()->bump, VMAP_ALLOC_SIZE);
		if (!s_vmap)
		{
			log_cb(RETRO_LOG_ERROR, "Failed to allocate vtlb vmap\n");
			return false;
		}
	}

	if (!vtlbdata.vmap)
	{
		PageProtectionMode mode;
		mode.m_read  = true;
		mode.m_write = true;
		mode.m_exec  = false;
		mprotect(s_vmap, VMAP_ALLOC_SIZE, host_prot(mode));
		vtlbdata.vmap = s_vmap;
		vtlbdata.vmapW = s_vmap;
		if (vtlb_soft_protect)
		{
			u32 v;
			vtlbdata.vmapW = (vtlb_virt_t*)((u8*)s_vmap + VTLB_VMAPW_OFFSET);
			/* (taken from the map as it stands: it may be kept from the
			 * last machine, whose entries the map's setters see as
			 * unchanged) */
			memset(s_sp_alias, 0, sizeof(s_sp_alias));
			for (v = 0; v < VTLB_VMAP_ITEMS; v++)
				sp_note(v << VTLB_PAGE_BITS, vtlbdata.vmap[v]);
			/* (a fastmem store has no page lookup) */
			emu_config_disable_fastmem();
			log_cb(RETRO_LOG_INFO, "EE code protection: software\n");
		}
	}

	if (!vtlbdata.fastmem_base)
	{
		s_fastmem_area = memshm_area_create(FASTMEM_AREA_SIZE);
		/* The window is mapped a host page at a time, at whatever offset
		 * the guest's TLB asks for. memshm_area also has a path for
		 * Windows older than 10 1803 that maps whole 64 KB slots only;
		 * an area from it is created fine and then refuses every page,
		 * one error line each. SharedMemoryMappingArea had no such path
		 * and returned nothing there, which is the case below. Ask the
		 * area the one question that matters -- one page, off a slot
		 * boundary -- and treat a refusal as no area. */
		if (s_fastmem_area)
		{
			u8* const probe = memshm_area_base(s_fastmem_area) + __pagesize;
			if (memshm_area_map(s_fastmem_area, GetVmMemory()->main.file_handle,
					__pagesize, probe, __pagesize, PROT_READ))
				memshm_area_unmap(s_fastmem_area, probe, __pagesize);
			else
			{
				memshm_area_free(s_fastmem_area);
				s_fastmem_area = NULL;
			}
		}
		if (!s_fastmem_area)
		{
			/* Fastmem could not be allocated (Win10 placeholder APIs
			 * missing, or address space too fragmented to place a 4 GB
			 * region above the 4 GB boundary). Don't fail the whole
			 * init - disable fastmem and let the recompiler emit
			 * slowpath load/stores for every memory access. Slower but
			 * functional. */
			log_cb(RETRO_LOG_ERROR, "Failed to allocate fastmem area, disabling fastmem.\n");
			emu_config_disable_fastmem();
			vtlb_fastmem_unavailable = true;
		}
		else
		{
			const PageProtectionMode rw = {true, true, false};
			vtlb_fastmem_unavailable = false;
			s_fastmem_virtual_mapping = (u32*)malloc(FASTMEM_PAGE_COUNT * sizeof(u32));
			if (s_fastmem_virtual_mapping) /* NO_FASTMEM_MAPPING is all-ones */
				memset(s_fastmem_virtual_mapping, 0xFF, FASTMEM_PAGE_COUNT * sizeof(u32));
			if (!s_fastmem_page_state) /* zero-filled: nothing recorded */
				s_fastmem_page_state = (u8*)host_mmap(NULL, FASTMEM_PAGE_COUNT, rw);
			if (!s_fastmem_phys_pool)
			{
				s_fastmem_phys_pool = (fastmem_phys_node_t*)host_mmap(NULL, FASTMEM_PAGE_COUNT * sizeof(fastmem_phys_node_t), rw);
				s_fastmem_phys_pool_cap = s_fastmem_phys_pool ? FASTMEM_PAGE_COUNT : 0;
			}
			vtlbdata.fastmem_base = (uptr)memshm_area_base(s_fastmem_area);
			log_cb(RETRO_LOG_INFO, "Fastmem area: %p - %p\n",
				(void*)vtlbdata.fastmem_base,
				(void*)(vtlbdata.fastmem_base + (FASTMEM_AREA_SIZE - 1)));
		}
	}

	if (!retro_faulthandler_install(&vtlb_PageFaultHandler))
	{
		log_cb(RETRO_LOG_ERROR, "Failed to install page fault handler.\n");
		return false;
	}

	return true;
}

#define PPMAP_SIZE (sizeof(*vtlbdata.ppmap) * VTLB_VMAP_ITEMS)

/* Both come out of the host map's bump block (Memory.h). */
PCSX2_STATIC_ASSERT(VMAP_SIZE * 2 + PPMAP_SIZE <= HOSTMEM_MAIN_SIZE - HOSTMEM_BUMP_OFFSET,
		"the vtlb maps outgrow the bump block");

/* The LUT is only used for 1 game so we allocate it only when the gamefix is enabled (save 4MB) */
/* However automatic gamefix is done after the standard init so a new init function was done. */
void vtlb_Alloc_Ppmap(void)
{
	u32 i;
	PageProtectionMode mode;
	if (vtlbdata.ppmap)
		return;

	if (!s_ppmap)
		s_ppmap = (u32*)vmm_bump_alloc(&GetVmMemory()->bump, PPMAP_SIZE);
	if (!s_ppmap)
	{
		log_cb(RETRO_LOG_ERROR, "Failed to allocate vtlb physical page map.\n");
		return;
	}

	mode.m_read    = true;
	mode.m_write   = true;
	mode.m_exec    = false;
	mprotect(s_ppmap, PPMAP_SIZE, host_prot(mode));
	vtlbdata.ppmap = s_ppmap;

	/* By default a 1:1 virtual to physical mapping */
	for (i = 0; i < VTLB_VMAP_ITEMS; i++)
		vtlbdata.ppmap[i] = i << VTLB_PAGE_BITS;
}

void vtlb_Core_Free(void)
{
	PageProtectionMode mode;
	retro_faulthandler_remove(&vtlb_PageFaultHandler);

	mode.m_read  = false;
	mode.m_write = false;
	mode.m_exec  = false;

	if (vtlbdata.vmap)
	{
		mprotect(vtlbdata.vmap, VMAP_ALLOC_SIZE, host_prot(mode));
		vtlbdata.vmap = NULL;
		vtlbdata.vmapW = NULL;
	}
	if (vtlbdata.ppmap)
	{
		mprotect(vtlbdata.ppmap, PPMAP_SIZE, host_prot(mode));
		vtlbdata.ppmap = NULL;
	}

	vtlb_RemoveAllFastmemMappings();
	vtlb_ClearLoadStoreInfo();

	vtlbdata.fastmem_base = 0;
	fastmem_phys_release();
	free(s_fastmem_virtual_mapping);
	s_fastmem_virtual_mapping = NULL;
	host_munmap(s_fastmem_page_state, FASTMEM_PAGE_COUNT);
	s_fastmem_page_state = NULL;
	memshm_area_free(s_fastmem_area);
	s_fastmem_area = NULL;
	s_vmap = NULL;
	s_ppmap = NULL;
}

/* =========================================================================================== */
/* Memory Protection and Block Checking, vtlb Style! */
/* =========================================================================================== */
/* For the first time code is recompiled (executed), the PS2 ram page for that code is */
/* protected using Virtual Memory (mprotect).  If the game modifies its own code then this */
/* protection causes an *exception* to be raised (signal in Linux), which is handled by */
/* unprotecting the page and switching the recompiled block to "manual" protection. */

/* Manual protection uses a simple brute-force memcmp of the recompiled code to the code */
/* currently in RAM for *each time* the block is executed.  Fool-proof, but slow, which */
/* is why we default to using the exception-based protection scheme described above. */

/* Why manual blocks?  Because many games contain code and data in the same 4k page, so */
/* we *cannot* automatically recompile and reprotect pages, lest we end up recompiling and */
/* reprotecting them constantly (Which would be very slow).  As a counter, the R5900 side */
/* of the block checking code does try to periodically re-protect blocks [going from manual */
/* back to protected], so that blocks which underwent a single invalidation don't need to */
/* incur a permanent performance penalty. */

/* Page Granularity: */
/* Fortunately for us MIPS and x86 use the same page granularity for TLB and memory */
/* protection, so we can use a 1:1 correspondence when protecting pages.  Page granularity */
/* is 4096 (4k), which is why you'll see a lot of 0xfff's, >><< 12's, and 0x1000's in the */
/* code below. */


typedef struct vtlb_PageProtectionInfo
{
	/* Ram De-mapping -- used to convert fully translated/mapped offsets (which reside with */
	/* in the eeMem->Main block) back into their originating ps2 physical ram address. */
	/* Values are assigned when pages are marked for protection.  since pages are automatically */
	/* cleared and reset when TLB-remapped, stale values in this table (due to on-the-fly TLB */
	/* changes) will be re-assigned the next time the page is accessed. */
	u32 ReverseRamMap;

	vtlb_ProtectionMode Mode;
} vtlb_PageProtectionInfo;

static PCSX2_ALIGN(16) vtlb_PageProtectionInfo m_PageProtectInfo[PS2MEM_TOTAL_RAM >> __pageshift];
/* How many pages are in ProtMode_Write: none, and a host write has
 * nothing to look up */
static u32 s_protected_pages;

/* ---- software protection ----
 * Where the host can't protect a page or deliver the fault (the Switch 2),
 * a protected page's stores are routed instead: vmapW, which every store
 * looks its page up in, sends each virtual page of a protected RAM page to
 * SoftProtHandler, which drops the page's code (mmap_ClearCpuBlock, which
 * lets the page go) and then stores. Every other entry is vmap's own, so
 * a store anywhere else costs what it did; loads keep using vmap. */

void vtlb_SoftProtectRequest(void)
{
	s_soft_protect_requested = 1;
}

/* What a store to the 4K page at vaddr finds, straight onto RAM at off */
static VTLB_INLINE vtlb_virt_t sp_store_entry(vtlb_virt_t vmv, u32 vaddr, uptr off)
{
	if (m_PageProtectInfo[off >> __pageshift].Mode == ProtMode_Write)
		return vtlb_virt_make(vtlb_phys_from_handler(SoftProtHandler), (u32)off, vaddr);
	return vmv;
}

/* The RAM offset of the 4K page a vmap entry maps straight, or false */
static VTLB_INLINE int sp_ram_offset(vtlb_virt_t vmv, u32 vaddr, uptr* off)
{
	if (!eeMem || vtlb_virt_is_handler(vmv, vaddr))
		return 0;
	*off = vtlb_virt_ptr(vmv, vaddr) - (uptr)eeMem->Main;
	return *off < sizeof(eeMem->Main);
}

/* The vmap entry for the 4K page at vaddr is now vmv */
static void sp_note(u32 vaddr, vtlb_virt_t vmv)
{
	const u32 v = vaddr >> VTLB_PAGE_BITS;
	uptr off;
	if (sp_ram_offset(vmv, vaddr, &off))
	{
		sp_aliases* a = &s_sp_alias[off >> VTLB_PAGE_BITS];
		u32 i;
		for (i = 0; i < a->count && a->vpage[i] != v; i++)
			;
		if (i == a->count && !a->overflow)
		{
			if (a->count == SP_ALIASES)
			{
				/* the stale ones out */
				u32 k, n = 0;
				uptr o;
				for (k = 0; k < a->count; k++)
					if (sp_ram_offset(vtlbdata.vmap[a->vpage[k]], a->vpage[k] << VTLB_PAGE_BITS, &o) &&
						(o >> VTLB_PAGE_BITS) == (off >> VTLB_PAGE_BITS))
						a->vpage[n++] = a->vpage[k];
				a->count = (u8)n;
			}
			if (a->count < SP_ALIASES)
				a->vpage[a->count++] = v;
			else
				a->overflow = 1;
		}
		vtlbdata.vmapW[v] = sp_store_entry(vmv, vaddr, off);
	}
	else
		vtlbdata.vmapW[v] = vmv;
}

/* The protection of the 4K RAM page at off changed: its stores follow */
static void sp_refresh(uptr off)
{
	sp_aliases* a = &s_sp_alias[off >> VTLB_PAGE_BITS];
	uptr o;
	u32 k, n = 0;
	if (a->overflow)
	{
		u32 v;
		for (v = 0; v < VTLB_VMAP_ITEMS; v++)
			if (sp_ram_offset(vtlbdata.vmap[v], v << VTLB_PAGE_BITS, &o) &&
				(o >> VTLB_PAGE_BITS) == (off >> VTLB_PAGE_BITS))
				vtlbdata.vmapW[v] = sp_store_entry(vtlbdata.vmap[v], v << VTLB_PAGE_BITS, o);
		return;
	}
	for (k = 0; k < a->count; k++)
	{
		const u32 v = a->vpage[k];
		if (sp_ram_offset(vtlbdata.vmap[v], v << VTLB_PAGE_BITS, &o) &&
			(o >> VTLB_PAGE_BITS) == (off >> VTLB_PAGE_BITS))
		{
			vtlbdata.vmapW[v] = sp_store_entry(vtlbdata.vmap[v], v << VTLB_PAGE_BITS, o);
			a->vpage[n++] = v;
		}
	}
	a->count = (u8)n;
}

/* Every 4K page of the protection page rampage */
static void sp_refresh_page(u32 rampage)
{
	uptr off;
	for (off = (uptr)rampage << __pageshift; off < ((uptr)(rampage + 1) << __pageshift); off += VTLB_PAGE_SIZE)
		sp_refresh(off);
}

static void mmap_ClearCpuBlock(uint offset);

/* A store to a protected page: the code compiled from it goes first, as
 * the write fault would have done, and with it the protection */
static VTLB_INLINE void sp_hit(u32 off)
{
	if (m_PageProtectInfo[off >> __pageshift].Mode == ProtMode_Write)
		mmap_ClearCpuBlock(off);
}

/* (Loads never look in vmapW; these serve anything that might.) */
static mem8_t  spRead8(u32 a)  { return *(mem8_t*)&eeMem->Main[a]; }
static mem16_t spRead16(u32 a) { return *(mem16_t*)&eeMem->Main[a]; }
static mem32_t spRead32(u32 a) { return *(mem32_t*)&eeMem->Main[a]; }
static mem64_t spRead64(u32 a) { return *(mem64_t*)&eeMem->Main[a]; }
static RETURNS_R128 spRead128(u32 a) { return r128_load(&eeMem->Main[a]); }
static void spWrite8(u32 a, mem8_t d)   { sp_hit(a); *(mem8_t*)&eeMem->Main[a] = d; }
static void spWrite16(u32 a, mem16_t d) { sp_hit(a); *(mem16_t*)&eeMem->Main[a] = d; }
static void spWrite32(u32 a, mem32_t d) { sp_hit(a); *(mem32_t*)&eeMem->Main[a] = d; }
static void spWrite64(u32 a, mem64_t d) { sp_hit(a); *(mem64_t*)&eeMem->Main[a] = d; }
#if PCSX2_MINGW_R128_BY_PTR
static void spWrite128(u32 a, const r128* d) { sp_hit(a); r128_store(&eeMem->Main[a], r128_load(d)); }
#else
static void TAKES_R128 spWrite128(u32 a, r128 d) { sp_hit(a); r128_store(&eeMem->Main[a], d); }
#endif

static void sp_register(void)
{
	SoftProtHandler = vtlb_RegisterHandler(spRead8, spRead16, spRead32, spRead64, spRead128,
		spWrite8, spWrite16, spWrite32, spWrite64, spWrite128);
}


/* returns: */
/* ProtMode_NotRequired - unchecked block (resides in ROM, thus is integrity is constant) */
/* Or the current mode */

vtlb_ProtectionMode mmap_GetRamPageInfo(u32 paddr)
{
	uptr ptr, rampage;
	paddr &= ~0xfff;

	ptr     = (uptr)PSM(paddr);
	rampage = ptr - (uptr)eeMem->Main;

	if (!ptr || rampage >= ps2_exposed_ram)
		return ProtMode_NotRequired; /* not in ram, no tracking done ... */

	rampage >>= __pageshift;

	return m_PageProtectInfo[rampage].Mode;
}


/* paddr - physically mapped PS2 address */
void mmap_MarkCountedRamPage(u32 paddr)
{
	PageProtectionMode mode;
	uptr ptr;
	int rampage;
	paddr &= ~__pagemask;

	ptr     = (uptr)PSM(paddr);
	rampage = (ptr - (uptr)eeMem->Main) >> __pageshift;

	/* Defensive: PSM() can yield a pointer outside Main (handler-mapped page, */
	/* TLB-remapped, SPR) -- protecting a page outside Main both corrupts */
	/* m_PageProtectInfo (OOB) and mprotects unrelated host memory. */
	if (!ptr || rampage < 0 || rampage >= (int)(ps2_exposed_ram >> __pageshift))
	{
		return;
	}

	/* Important: Update the ReverseRamMap here because TLB changes could alter the paddr */
	/* mapping into eeMem->Main. */

	m_PageProtectInfo[rampage].ReverseRamMap = paddr;

	if (m_PageProtectInfo[rampage].Mode == ProtMode_Write)
		return; /* skip town if we're already protected. */

	m_PageProtectInfo[rampage].Mode = ProtMode_Write;
	s_protected_pages++;
	if (vtlb_soft_protect)
	{
		sp_refresh_page((u32)rampage);
		return;
	}
	mode.m_read  = true;
	mode.m_write = false;
	mode.m_exec  = false;
	mprotect(&eeMem->Main[rampage << __pageshift], __pagesize, host_prot(mode));
	if ((emu_hot & EMU_HOT_FASTMEM))
		vtlb_UpdateFastmemProtection(rampage << __pageshift, __pagesize, mode);
}

/* offset - offset of address relative to psM. */
/* All recompiled blocks belonging to the page are cleared, and any new blocks recompiled */
/* from code residing in this page will use manual protection. */
static void mmap_ClearCpuBlock(uint offset)
{
	int rampage = offset >> __pageshift;

	if (m_PageProtectInfo[rampage].Mode == ProtMode_Write)
		s_protected_pages--;
	m_PageProtectInfo[rampage].Mode = ProtMode_Manual;
	if (vtlb_soft_protect)
		sp_refresh_page((u32)rampage);
	else
	{
		PageProtectionMode mode;
		mode.m_read  = true;
		mode.m_write = true;
		mode.m_exec  = false;
		mprotect(&eeMem->Main[rampage << __pageshift], __pagesize, host_prot(mode));
		if ((emu_hot & EMU_HOT_FASTMEM))
			vtlb_UpdateFastmemProtection(rampage << __pageshift, __pagesize, mode);
	}
	/* Clear takes an instruction count, not a byte count -- every other */
	/* caller passes one (COP0 uses 0x400 for a TLB page, CDVD uses */
	/* BlockSize / 4, IopMem uses 1 for a word). Passing __pagesize here */
	/* asks for four pages' worth of blocks. */
	Cpu->Clear(m_PageProtectInfo[rampage].ReverseRamMap, __pagesize / 4);
}

/* What a write fault would do, for the emulator's own writes into EE RAM:
 * DMA, the reverse VIF1 download (whose GS memcpy runs on the MTGS thread,
 * where a protected page would fault with no handler, so this comes off on
 * the EE thread first), the boot's argument strings. Invalidating the
 * blocks is not enough on its own -- the protection has to come off too,
 * which is what mmap_ClearCpuBlock does. With software protection nothing
 * else sees these writes at all. */
void mmap_NoteHostWrite(const void* host, size_t size)
{
	uptr offset, end;

	if (!s_protected_pages || !eeMem || !size)
		return;
	offset = (uptr)host - (uptr)eeMem->Main;
	if (offset >= ps2_exposed_ram)
		return;
	end = offset + size;
	if (end > ps2_exposed_ram)
		end = ps2_exposed_ram;

	for (offset &= ~(uptr)__pagemask; offset < end; offset += __pagesize)
	{
		if (m_PageProtectInfo[offset >> __pageshift].Mode == ProtMode_Write)
			mmap_ClearCpuBlock((uint)offset);
	}
}

void mmap_UnprotectRamRange(u32 paddr, u32 size)
{
	if (eeMem && paddr < ps2_exposed_ram)
		mmap_NoteHostWrite(&eeMem->Main[paddr], size);
}

static bool vtlb_PageFaultHandler(const retro_fault_info_t* info)
{
	u32 vaddr;
	if ((emu_hot & EMU_HOT_FASTMEM) && vtlb_GetGuestAddress(info->addr, &vaddr))
	{
		uptr ptr, offset;
		/* a recorded view's first touch */
		if (vtlb_FastmemMapOnFault(vaddr))
			return true;
		ptr    = (uptr)PSM(vaddr);
		offset = (ptr - (uptr)eeMem->Main);
		/* Only main RAM has protection state; a direct-mapped pointer
		 * elsewhere (ROM, scratchpad) would index past the table. */
		if (ptr && offset < ps2_exposed_ram && m_PageProtectInfo[offset >> __pageshift].Mode == ProtMode_Write)
		{
			mmap_ClearCpuBlock(offset);
			return true;
		}
		return vtlb_BackpatchLoadStore(info->pc, info->addr);
	}
	else
	{
		/* get bad virtual address */
		uptr offset = info->addr - (uptr)eeMem->Main;
		if (offset >= ps2_exposed_ram)
		{
			return false;
		}

		mmap_ClearCpuBlock(offset);
		return true;
	}
}

/* Clears all block tracking statuses, manual protection flags, and write protection. */
/* This does not clear any recompiler blocks.  It is assumed (and necessary) for the caller */
/* to ensure the EErec is also reset in conjunction with calling this function. */
/* (this function is called by default from the eerecReset). */
void mmap_ResetBlockTracking(void)
{
	u32 page;
	PageProtectionMode mode;
	mode.m_read  = true;
	mode.m_write = true;
	mode.m_exec  = false;
	s_protected_pages = 0;
	if (vtlb_soft_protect)
	{
		for (page = 0; page < (ps2_exposed_ram >> __pageshift); page++)
			if (m_PageProtectInfo[page].Mode == ProtMode_Write)
			{
				m_PageProtectInfo[page].Mode = ProtMode_None;
				sp_refresh_page(page);
			}
		memset(m_PageProtectInfo, 0, sizeof(m_PageProtectInfo));
		return;
	}
	if (eeMem)
		mprotect(eeMem->Main, ps2_exposed_ram, host_prot(mode));
	/* A fastmem view of a page is write-protected only while the page is
	 * in ProtMode_Write: only mmap_MarkCountedRamPage protects one, and a
	 * view mapped later takes its protection from the mode. So only those
	 * pages' views need their protection taken off. */
	if ((emu_hot & EMU_HOT_FASTMEM))
	{
		for (page = 0; page < (ps2_exposed_ram >> __pageshift); page++)
			if (m_PageProtectInfo[page].Mode == ProtMode_Write)
				vtlb_UpdateFastmemProtection(page << __pageshift, __pagesize, mode);
	}
	memset(m_PageProtectInfo, 0, sizeof(m_PageProtectInfo));
}
