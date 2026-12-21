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

#include "MemoryTypes.h"
#include "VirtualMemory.h"

#include "../common/SingleRegisterTypes.h"

/* Specialized function pointers for each read type */
typedef  mem8_t vtlbMemR8FP(u32 addr);
typedef  mem16_t vtlbMemR16FP(u32 addr);
typedef  mem32_t vtlbMemR32FP(u32 addr);
typedef  mem64_t vtlbMemR64FP(u32 addr);
typedef  RETURNS_R128 vtlbMemR128FP(u32 addr);

/* Specialized function pointers for each write type */
typedef  void vtlbMemW8FP(u32 addr,mem8_t data);
typedef  void vtlbMemW16FP(u32 addr,mem16_t data);
typedef  void vtlbMemW32FP(u32 addr,mem32_t data);
typedef  void vtlbMemW64FP(u32 addr,mem64_t data);
#if PCSX2_MINGW_R128_BY_PTR
typedef  void vtlbMemW128FP(u32 addr, const r128* data);
#else
typedef  void TAKES_R128 vtlbMemW128FP(u32 addr,r128 data);
#endif

/* vtlbMemFP<Width, Write> mapped a width and direction onto a handler
 * typedef and an RWFT row index at compile time. The read/write paths name
 * the row and the function-pointer type directly now, so it has no users. */

typedef u32 vtlbHandler;

#ifdef __cplusplus
extern "C" {
#endif

extern bool vtlb_Core_Alloc(void);
extern void vtlb_Core_Free(void);
extern void vtlb_Alloc_Ppmap(void);
extern void vtlb_Init(void);
extern void vtlb_Shutdown(void);
extern void vtlb_Reset(void);
extern void vtlb_ResetFastmem(void);

/* Set when the fastmem area could not be made: fastmem stays off whatever
 * the options ask for, as nothing is mapped for it. */
extern bool vtlb_fastmem_unavailable;

extern vtlbHandler vtlb_NewHandler(void);

extern vtlbHandler vtlb_RegisterHandler(
	vtlbMemR8FP* r8,vtlbMemR16FP* r16,vtlbMemR32FP* r32,vtlbMemR64FP* r64,vtlbMemR128FP* r128,
	vtlbMemW8FP* w8,vtlbMemW16FP* w16,vtlbMemW32FP* w32,vtlbMemW64FP* w64,vtlbMemW128FP* w128
);

extern void vtlb_ReassignHandler( vtlbHandler rv,
	vtlbMemR8FP* r8,vtlbMemR16FP* r16,vtlbMemR32FP* r32,vtlbMemR64FP* r64,vtlbMemR128FP* r128,
	vtlbMemW8FP* w8,vtlbMemW16FP* w16,vtlbMemW32FP* w32,vtlbMemW64FP* w64,vtlbMemW128FP* w128
);


extern void vtlb_MapHandler(vtlbHandler handler,u32 start,u32 size);
extern void vtlb_MapBlock(void* base,u32 start,u32 size,u32 blocksize);
extern void* vtlb_GetPhyPtr(u32 paddr);
extern u32  vtlb_V2P(u32 vaddr);
extern void vtlb_DynV2P(void);

/* virtual mappings */
extern void vtlb_VMap(u32 vaddr,u32 paddr,u32 sz);
extern void vtlb_VMapBuffer(u32 vaddr,void* buffer,u32 sz);
extern void vtlb_VMapUnmap(u32 vaddr,u32 sz);
extern void vtlb_VMapTLB(u32 vaddr,u32 paddr,u32 sz,int read_only);
extern void vtlb_VUnmapTLB(u32 vaddr,u32 sz);

/* A TLB exception raised by a load or store in recompiled code. The x86
 * recompiler's indirect dispatcher sets rec_access (and rec_vaddr, the
 * virtual address) around the handler call; a handler that finds the
 * access must fault records it here, and the code after the call leaves
 * the block through the exception exit (see recTlbRaise). Accesses the
 * emulator makes itself never set rec_access, and keep their old
 * behaviour. */
typedef struct vtlb_rec_exception
{
	u32 rec_access; /* in a dispatcher call from recompiled code */
	u32 rec_vaddr;  /* its virtual address */
	u32 pending;    /* an exception is to be taken */
	u32 vaddr;      /* BadVAddr */
	u32 code;       /* EXC_CODE_TLBL, _TLBS or _Mod */
	u32 site;       /* the recompiler's record of where it happened */
	u32 interp;     /* the arm64 recompiler is interpreting (its block
	                 * tails, the boot): raise as the interpreter does */
} vtlb_rec_exception;
extern vtlb_rec_exception vtlb_rec_exc;

/* Whether a vmap entry is the unmapped (TLB miss) handler, or the handler
 * of a page mapped with D clear. */
extern int vtlb_virt_is_unmapped(uptr v, u32 vaddr);   /* v: a vtlb_virt_t */
extern int vtlb_virt_is_read_only(uptr v, u32 vaddr);

/* What a recompiler needs to know of the virtual map to run code from it.
 * Whether every page of [vaddr, vaddr + size) maps straight onto the
 * memory at paddr (no handler, not read-only), and whether every one is
 * unmapped. Pages, 4K aligned. */
extern int vtlb_VRangeIsPhys(u32 vaddr, u32 paddr, u32 size);
extern int vtlb_VRangeIsUnmapped(u32 vaddr, u32 size);
/* The physical address the 4K page at vaddr maps, mapped straight onto
 * RAM or a ROM or read-only (D clear) onto anything: 1 and *paddr, else 0
 * (unmapped, a handler, the scratchpad). */
extern int vtlb_VPagePhys(u32 vaddr, u32* paddr);
/* Called with each run of pages whose translation a TLB write changed,
 * after the change; never across a 64K boundary. Set by a recompiler
 * whose code lookup goes by virtual address, NULL otherwise; while it is
 * set, a TLB write does not call Cpu->Clear on the pages it changes (the
 * recompiler routes them itself, and their old code is still the code at
 * its physical address). */
extern void (*vtlb_VMapChanged)(u32 vaddr, u32 size);

extern void vtlb_ClearLoadStoreInfo(void);
/* The fastmem backpatch table, sized with the recompiler's code cache
 * for max_sites fastmem sites and freed with it. False when the pages
 * cannot be had, which leaves every access on the slow path. */
extern bool vtlb_ReserveLoadStoreInfo(size_t max_sites);
extern void vtlb_ReleaseLoadStoreInfo(void);
/* True when fewer than room more sites fit: the recompiler resets its
 * cache then, as it does when the code buffer is nearly full. */
extern bool vtlb_LoadStoreInfoNearlyFull(size_t room);
extern void vtlb_AddLoadStoreInfo(uptr code_address, u32 code_size, u32 guest_pc, u32 gpr_bitmask, u32 fpr_bitmask, u8 address_register, u8 data_register, u8 size_in_bits, bool is_signed, bool is_load, bool is_fpr, u32 exc_site);
extern void vtlb_DynBackpatchLoadStore(uptr code_address, u32 code_size, u32 guest_pc, u32 guest_addr, u32 gpr_bitmask, u32 fpr_bitmask, u8 address_register, u8 data_register, u8 size_in_bits, int is_signed, int is_load, int is_fpr, u32 exc_site);
extern bool vtlb_IsFaultingPC(u32 guest_pc);

/* Memory functions */

extern mem8_t  vtlb_memRead8 (u32 mem);
extern mem16_t vtlb_memRead16(u32 mem);
extern mem32_t vtlb_memRead32(u32 mem);
extern mem64_t vtlb_memRead64(u32 mem);
extern RETURNS_R128 vtlb_memRead128(u32 mem);

extern void vtlb_memWrite8 (u32 mem, mem8_t  value);
extern void vtlb_memWrite16(u32 mem, mem16_t value);
extern void vtlb_memWrite32(u32 mem, mem32_t value);
extern void vtlb_memWrite64(u32 mem, mem64_t value);
#if PCSX2_MINGW_R128_BY_PTR
extern void vtlb_memWrite128(u32 mem, const r128* value);
#else
extern void TAKES_R128 vtlb_memWrite128(u32 mem, r128 value);
#endif

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* The recompilers' memory accesses. dest_reg_alloc, where not NULL, picks
 * the register the value is read into. */
typedef int (*vtlb_ReadRegAllocCallback)(void);
extern int vtlb_DynGenReadNonQuad(u32 bits, int sign, int xmm, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc);
extern int vtlb_DynGenReadNonQuad_Const(u32 bits, int sign, int xmm, u32 addr_const, vtlb_ReadRegAllocCallback dest_reg_alloc);
extern int vtlb_DynGenReadQuad(u32 bits, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc);
extern int vtlb_DynGenReadQuad_Const(u32 bits, u32 addr_const, vtlb_ReadRegAllocCallback dest_reg_alloc);

extern void vtlb_DynGenWrite(u32 sz, int xmm, int addr_reg, int value_reg);
extern void vtlb_DynGenWrite_Const(u32 bits, int xmm, u32 addr_const, int value_reg);

extern void vtlb_DynGenDispatchers(void);

#ifdef __cplusplus
}
#endif

/* vtlb constants and lookup machinery. C89-shaped: the wrapper classes
 * that used to live in namespace vtlb_private are plain integer typedefs
 * with inline accessor functions; the packed representation is unchanged.
 *
 * A physical entry is a host pointer when non-negative, or a handler ID
 * in the low byte with the pointer sign bit set. A virtual entry is the
 * physical entry biased by -vaddr, so entry + vaddr recovers either the
 * host pointer or the sign-set handler cookie, whose low byte is the
 * handler ID as long as paddr and vaddr share page alignment. */

#define VTLB_PAGE_BITS     12
#define VTLB_PAGE_MASK     4095
#define VTLB_PAGE_SIZE     4096

#define VTLB_PMAP_SZ       (_1mb * 512)
#define VTLB_PMAP_ITEMS    (VTLB_PMAP_SZ / VTLB_PAGE_SIZE)
#define VTLB_VMAP_ITEMS    (_4gb / VTLB_PAGE_SIZE)

#define VTLB_HANDLER_ITEMS 128

#define POINTER_SIGN_BIT   (1ULL << (sizeof(uptr) * 8 - 1))

#if defined(_MSC_VER)
#define VTLB_INLINE __forceinline
#elif defined(__GNUC__)
#define VTLB_INLINE __inline__ __attribute__((always_inline))
#else
#define VTLB_INLINE
#endif

typedef sptr vtlb_phys_t; /* host pointer, or (handler | POINTER_SIGN_BIT) */
typedef uptr vtlb_virt_t; /* physical entry biased by -vaddr */

typedef struct
{
	/* first indexer  -- 8/16/32/64/128 bit tables [values 0-4]
	 * second indexer -- read/write [0 or 1]
	 * third indexer  -- 128 possible handlers */
	void* RWFT[5][2][VTLB_HANDLER_ITEMS];

	vtlb_phys_t pmap[VTLB_PMAP_ITEMS]; /* 512KB, PS2 physical to x86 physical */

	vtlb_virt_t* vmap; /* 4MB (allocated by vtlb_init), PS2 virtual to x86 physical */

	u32* ppmap; /* 4MB (allocated by vtlb_init), PS2 virtual to PS2 physical */

	uptr fastmem_base;

	/* What stores look their page up in: vmap itself, or with software
	 * code protection (vtlb_soft_protect) a copy of it VTLB_VMAPW_OFFSET
	 * bytes on, in which the pages of RAM holding compiled code go to a
	 * handler that drops that code before it stores */
	vtlb_virt_t* vmapW;
} vtlb_map_t;

#ifdef __cplusplus
extern "C" {
#endif
PCSX2_ALIGN(64) extern vtlb_map_t vtlbdata;
#ifdef __cplusplus
}
#endif

static VTLB_INLINE vtlb_phys_t vtlb_phys_from_ptr(sptr ptr) { return ptr; }
static VTLB_INLINE vtlb_phys_t vtlb_phys_from_handler(vtlbHandler handler) { return (vtlb_phys_t)(handler | POINTER_SIGN_BIT); }
static VTLB_INLINE int  vtlb_phys_is_handler(vtlb_phys_t v) { return v < 0; }
static VTLB_INLINE uptr vtlb_phys_ptr(vtlb_phys_t v) { return (uptr)v; }

static VTLB_INLINE vtlb_virt_t vtlb_virt_make(vtlb_phys_t phys, u32 paddr, u32 vaddr)
{
	if (vtlb_phys_is_handler(phys))
		return (vtlb_virt_t)phys + paddr - vaddr;
	return (vtlb_virt_t)phys - vaddr;
}
static VTLB_INLINE vtlb_virt_t vtlb_virt_from_ptr(uptr ptr, u32 vaddr) { return ptr - vaddr; }
static VTLB_INLINE int  vtlb_virt_is_handler(vtlb_virt_t v, u32 vaddr) { return (sptr)(v + vaddr) < 0; }
static VTLB_INLINE uptr vtlb_virt_ptr(vtlb_virt_t v, u32 vaddr) { return v + vaddr; }
static VTLB_INLINE u32  vtlb_virt_id(vtlb_virt_t v) { return (u8)v; }
static VTLB_INLINE u32  vtlb_virt_paddr(vtlb_virt_t v, u32 vaddr) { return (u32)((v + vaddr - (u8)v) & ~POINTER_SIGN_BIT); }
static VTLB_INLINE void* vtlb_virt_handler_raw(vtlb_virt_t v, int index, int write)
{
	return vtlbdata.RWFT[index][write][(u8)v];
}


typedef enum vtlb_ProtectionMode
{
	ProtMode_None = 0, 	/* page is 'unaccounted' -- neither protected nor unprotected */
	ProtMode_Write, 	/* page is under write protection (exception handler) */
	ProtMode_Manual, 	/* page is under manual protection (self-checked at execution) */
	ProtMode_NotRequired 	/* page doesn't require any protection */
} vtlb_ProtectionMode;

/* vtlb.c's EE RAM page protection, which the recompilers drive.
 *
 * A page holding compiled code is protected so that a write to it drops
 * that code first. With the host's page protection that is a write fault;
 * where there is none, or no fault delivery (the Switch 2), it is software
 * protection: stores take their page from vmapW, where such a page goes
 * to a handler. Either way the emulator's own writes into EE RAM (DMA,
 * the boot's argument strings) say so first, through mmap_NoteHostWrite:
 * with page protection that saves the fault (and one on a thread with no
 * fault handler would be fatal), and with software protection nothing
 * else would see them. */
#define VTLB_VMAPW_OFFSET (sizeof(vtlb_virt_t) * VTLB_VMAP_ITEMS)
#ifdef __cplusplus
extern "C" {
#endif
/* Software protection, decided when the vtlb's memory is first allocated:
 * on the Switch 2, and where vtlb_SoftProtectRequest asked for it first.
 * It needs fastmem off (a fastmem store has no page lookup). */
extern int vtlb_soft_protect;
extern void vtlb_SoftProtectRequest(void);
extern vtlb_ProtectionMode mmap_GetRamPageInfo(u32 paddr);
extern void mmap_MarkCountedRamPage(u32 paddr);
extern void mmap_ResetBlockTracking(void);
/* About to write size bytes at host, which may be in EE RAM: any code
 * compiled from there goes (and the page's protection with it) */
extern void mmap_NoteHostWrite(const void* host, size_t size);
/* The same for size bytes at physical address paddr */
extern void mmap_UnprotectRamRange(u32 paddr, u32 size);
#ifdef __cplusplus
}
#endif

/* Goemon game fix: the game's own TLB cache table entry. */
typedef struct GoemonTlb {
	u32 valid;
	u32 unk1; /* could be physical address also */
	u32 unk2;
	u32 low_add;
	u32 physical_add;
	u32 unk3; /* likely the size */
	u32 high_add;
	u32 key; /* uniq number attached to an allocation */
	u32 unk5;
} GoemonTlb;
