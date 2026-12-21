/* SPDX-FileCopyrightText: lrps2 arm64 port
 * SPDX-License-Identifier: LGPL-3.0+
 *
 * arm64 EE (R5900) recompiler -- Phase C.3-2: native integer ALU translation.
 *
 * Builds on the C.3-1 code cache + dispatch. Each block now natively translates
 * the leading run of simple integer ALU instructions to AArch64 (a64emit), then
 * hands the rest of the basic block to the interpreter (eeRunBasicBlock_arm64),
 * which keeps branch-delay-slot, memory, FPU/MMI/VU and exception semantics
 * exact. The EE GPRs are 128-bit; integer ops touch only the low 64 bits
 * (GPR.r[i].UD[0] at byte offset i*16). 32-bit MIPS ops produce a sign-extended
 * 64-bit result; the D* forms are full 64-bit. Cycle accounting mirrors execI
 * (cpuBlockCycles += opcode.cycles * (2 - CP0.Config[18])), summed per block via
 * OpCycles() with the real per-class costs (Default 9, Branch 11, Mult 16, Div
 * 112). Self-modifying code -> granular per-page (mirror-normalised) invalidation,
 * as Cpu->Clear is called on EE writes. */

#include <stddef.h>
#include "arm64/JitMemory.h"
#include "common/Pcsx2Defs.h"
#include "common/Pcsx2Types.h"
#include "R5900.h"
#include "R5900OpcodeTables.h"
#include "Memory.h"
#include "VU.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "arm64/a64emit.h"
#include "arm64/aBlocks.h"

/* C.30-2: native COP2 macro emission -- the vendored aVU_Macro entry points
 * (aVU.c TU) + the AsmHelpers thread-locals its emitters write through, and
 * the analysis-flag plumbing they gate on. */
#include "arm64/AsmHelpers.h"
#include "arm64/aR5900Analysis.h"
#include "arm64/aR5900ShiftPair.h"
#include "VUmicro.h" /* _vu0FinishMicro, _vu0WaitMicro, vu0Sync */
#include "../Config.h"

#include "arm64/aVU_Macro.h"


#include "arm64/aR5900Glue.h" /* the interpreter half: memory paths, loop hooks */

/* Interpreter ops called directly from JIT blocks (C.18): ops with
 * contained side effects (no control flow, no exception, no pc or
 * cpuBlockCycles reads) run as a plain call with cpuRegs.code staged, so
 * the block continues natively instead of handing off its whole tail.
 * Declared in R5900OpcodeTables.h. */

typedef void (*BlockFn)(void);

#define kCodeCacheSize (32 * 1024 * 1024)
#define kMaxInsns (64)
#define kPageShift (12)

static u8*    s_code     = NULL;
static size_t s_code_pos = 0;
static bool   s_ok       = false;

/* Block record with a snapshot of the NATIVE-range source words. The EE's
 * fault-based SMC protection must drop every block on a written page (after
 * the fault unprotects it, further writes to the page don't fault, so any
 * surviving block would go stale silently). That page-granular clear made
 * code/data-sharing pages recompile their blocks on every data write
 * (~8-12% of GT3 attract time inside code emission). Instead of erasing,
 * Clear marks blocks dead; the next dispatch revalidates the snapshot
 * against live memory and, when the code bytes are unchanged (the common
 * case -- the write hit data), reinstalls the existing native code and
 * re-protects the page. Bit-identical: a block is only revived if its
 * baked-in source is byte-identical. */
typedef a64_block BlockRec; /* manual: C.60, validates its source at entry; its pages are unprotected */

/* ---- C.60: manual pages ----
 * A page holding code is write-protected so any store to it faults and
 * invalidates the blocks compiled from it. When a page holds code AND data
 * the game keeps writing, that turns into a ping-pong: fault -> unprotect +
 * drop blocks -> next entry revives them and RE-protects -> next store
 * faults again. On GT3 two pages (0x01000, 0x81000) did this ~23k times each
 * -- 46.7k of the run's 48k protect/clear pairs -- and each cycle costs a
 * SIGSEGV plus four mprotect calls (the RAM page and its alias in the 4 GB
 * fastmem area, protect and unprotect), which is where `mprotect` got to
 * 6.2% of the EE thread.
 *
 * So once a page has been cleared often enough to prove it is not really
 * static code, stop protecting it and pay for correctness at block entry
 * instead: blocks compiled from such a page re-check their source words
 * against live memory each time they are entered, and discard themselves
 * when it changed. (Upstream does the same thing, from the first clear;
 * a threshold keeps the ~240 pages that are cleared exactly once -- overlay
 * loads -- on the cheaper protected path, paying nothing per entry.) */
#define kManualClears (4)
#define kRamPages (PS2MEM_TOTAL_RAM >> 12)
static u32 s_page_clears[kRamPages]; /* per RAM page */

/* C.63 A/B toggles (cached: these are read per compiled instruction). */

static INLINE bool PageIsManual(u32 pg)
{
#if defined(__SWITCH2__)
	/* (nothing to protect a page with but the vtlb's software protection) */
	if (!vtlb_soft_protect)
		return true;
#endif
	return pg < kRamPages && s_page_clears[pg] >= kManualClears;
}
/* Any page the block's source spans having gone manual makes the block manual:
 * none of them are protected any more, so it must validate all of its source. */
static INLINE bool RangeIsManual(u32 ns, u32 ne)
{
	u32 pg;
	if (ne <= ns)
		return false;
	for (pg = ns >> kPageShift; pg <= (ne - 1) >> kPageShift; pg++)
		if (PageIsManual(pg))
			return true;
	return false;
}

/* Direct-mapped block cache for the exposed EE RAM (the hot region): O(1) array
 * index instead of a hash lookup per block. ROM/scratchpad fall back to the
 * hash. (Foundation for cheaper block-ending; full block-linking is future.) */
#define kRamBytes (ps2_exposed_ram)
#define kRamWords (kRamBytes >> 2)
static BlockFn*      s_lut      = NULL;

/* C.40: chained blocks keep the 96-byte frame (and x19/x28) live and jump
 * straight to the successor's body; only the return to the C++ dispatcher
 * pops the frame. The chain entry point skips the prologue, whose size is
 * therefore fixed: Sub + 5*Stp + Str + exactly-4-instruction x19
 * materialization + the 5-instruction x28 (vmap base) load. */
#define kChainEntryOffset ((1 + 5 + 1 + 4 + 5) * 4)

/* C.49: the vtlb vmap array base, pinned for the lifetime of the frame.
 * vtlbdata.vmap is a pointer allocated once from the bump allocator
 * (vtlb_Core_Alloc) and only cleared at vtlb_Core_Free, i.e. it cannot move
 * while blocks are running -- so loading it once per block entry is as
 * correct as re-loading it per access, and every INLINE fastmem lookup
 * saves the 4-instruction address materialization plus the indirection.
 * x28 is free: the microVU allocator only tracks w0..w26 (mVU_GPR_TOTAL),
 * helper calls preserve it (AAPCS64 callee-saved), and the EE block cache
 * owns x21..x27. */
#define vmapbase A64_X(28)

static INLINE u32  Norm(u32 a)  { return a & 0x1fffffff; }

/* Blocks are found by Norm(pc), the physical address in every segment the
 * segments map straight -- but kuseg, kseg2 and kseg3 go through the TLB,
 * and an OS that gives each process its own pages at the same addresses
 * (PS2 Linux) maps them elsewhere. Per 64K page of virtual addresses:
 * VPAGE_OK when its code is the code at Norm (kseg0 and kseg1 always;
 * a TLB page when all of it maps there), else it is interpreted
 * (eeJitRunBlock_arm64); VPAGE_ELSEWHERE when the TLB maps it onto other
 * memory, read-only or onto a handler. A Norm page any page maps
 * elsewhere onto is poisoned: s_lut holds nothing there, so no chain into
 * it skips the dispatcher's check. An unmapped page is neither; a chain
 * from a kseg0/kseg1 block or an ERET checks it (EmitChainEpilogue). */
#define VPAGE_OK        1
#define VPAGE_ELSEWHERE 2
static u8 s_vpage[0x10000];
static u8 s_npage_poison[0x2000];

/* Code at a TLB page that is not VPAGE_OK but maps RAM (a process of PS2
 * Linux, in its own memory at the same addresses as the others) is still
 * compiled: its blocks carry a key, the 4K page of RAM it maps plus one,
 * so a block is found only at its pc under the mapping it was compiled
 * for. They are listed and protected on that RAM, never enter s_lut, end
 * before the last word of their page (the next page may map anything, or
 * nothing) and leave through a routed chain, or straight to a block of
 * their own page under the same key (EmitKeyedChain). The block being compiled's
 * key, 0 for any other: */
static u32 s_blk_key;
/* The pc of the keyed block being compiled, and its record, made before
 * it is emitted so its own exits can chain back to it */
static u32 s_blk_pc;
static BlockRec* s_blk_rec;
/* The physical address of a, in the block at pc keyed key */
static INLINE u32 BlkPhys(u32 pc, u32 key, u32 a)
{
	return key ? (key & ~0xfffu) + (pc & 0xfffu) + (a - pc) : Norm(a);
}
static INLINE bool InRam(u32 np) { return np < kRamBytes; }
static INLINE void LutClearAll(void) { if (s_lut) memzero_pages(s_lut, (size_t)kRamWords * sizeof(BlockFn)); }
/* An s_lut entry may go in at np */
static INLINE bool LutMay(u32 np) { return InRam(np) && !s_npage_poison[np >> 16]; }

/* The key of the code at each 4K page of virtual memory: that of a page
 * mapped onto RAM elsewhere (s_vpage VPAGE_ELSEWHERE, where the
 * dispatcher takes keyed blocks), else 0. Kept by the virtual map's hook,
 * for chains to find keyed blocks without the dispatcher. */
static u32 s_vkey[0x100000];

/* Keyed blocks the dispatcher has given out, by pc and key; a chain to a
 * keyed pc looks there first. A record is held by address, so an entry
 * goes stale only as its record does, which the chain checks. */
#define kKeyCacheSize 4096
static BlockRec* s_kcache[kKeyCacheSize];
static INLINE u32 KeyCacheIdx(u32 pc, u32 key)
{
	return ((pc >> 2) ^ (key >> 12)) & (kKeyCacheSize - 1);
}

static void VPageKeys(u32 page)
{
	u32* kp = &s_vkey[page << 4];
	u32 k;
	if (!(s_vpage[page] & VPAGE_ELSEWHERE))
	{
		memset(kp, 0, 16 * sizeof(u32));
		return;
	}
	for (k = 0; k < 16; k++)
	{
		u32 phys;
		kp[k] = vtlb_VPagePhys((page << 16) + (k << 12), &phys) && InRam(phys)
			? (phys & ~0xfffu) | 1u : 0;
	}
}

static void VPageRoute(u32 page)
{
	const u32 va  = page << 16;
	const u32 np  = Norm(va) >> 16;
	const u8  old = s_vpage[page];
	u8 st;
	if (page - 0x8000u < 0x4000u) /* kseg0, kseg1 */
		return;
	if (vtlb_VRangeIsPhys(va, Norm(va), 0x10000))
		st = VPAGE_OK;
	else if (vtlb_VRangeIsUnmapped(va, 0x10000))
		st = 0;
	else
		st = VPAGE_ELSEWHERE;
	if (st == old)
		return;
	if ((st ^ old) & VPAGE_ELSEWHERE)
	{
		if (!(st & VPAGE_ELSEWHERE))
			s_npage_poison[np]--;
		else if (s_npage_poison[np]++ == 0 && s_lut && InRam(np << 16))
			memset(&s_lut[(np << 16) >> 2], 0, (0x10000 >> 2) * sizeof(BlockFn));
	}
	s_vpage[page] = st;
}

/* vtlb_VMapChanged: a run of pages within one 64K page */
static void VMapChanged(u32 vaddr, u32 size)
{
	(void)size;
	VPageRoute(vaddr >> 16);
	VPageKeys(vaddr >> 16);
}

static void VPageRouteAll(void)
{
	u32 page;
	for (page = 0; page < 0x10000; page++)
		if (s_vpage[page] & VPAGE_ELSEWHERE)
			memset(&s_vkey[page << 4], 0, 16 * sizeof(u32));
	memset(s_vpage, 0, sizeof(s_vpage));
	memset(s_npage_poison, 0, sizeof(s_npage_poison));
	memset(&s_vpage[0x8000], VPAGE_OK, 0x4000);
	for (page = 0; page < 0x10000; page++)
	{
		VPageRoute(page);
		if (s_vpage[page] & VPAGE_ELSEWHERE)
			VPageKeys(page);
	}
	vtlb_VMapChanged = VMapChanged;
}

/* Block index (aBlocks.h), sized here once so compiling allocates nothing.
 * Records never move, so a manual block can bake its record's address into
 * its entry check (C.61). A clear marks what its pages list. Running out of
 * records, links or snapshot words flushes the cache, like running out of
 * code space does. */
#define kMaxBlocks 65536
#define kHashSize  16384
#define kMaxLinks  (4 * kMaxBlocks)
#define kSrcWords  (1024 * 1024)
#define kPages     (0x20000000u >> kPageShift)
/* pages one block's native range can span, and the words it can snapshot */
#define kBlockPages 2
#define kBlockWords (kMaxInsns + 2)

static a64_block     s_recs[kMaxBlocks];
static a64_page_link s_links[kMaxLinks];
static u32           s_src[kSrcWords];
static u32           s_hash[kHashSize];
static u32           s_page_head[kPages];
static a64_blocks    s_blocks = {
	s_recs, s_links, s_hash, s_page_head, s_src,
	kMaxBlocks, kMaxLinks, kHashSize - 1, kPages, kSrcWords
};

/* C.46: the whole cpuRegisters struct sits within the ldr/str immediate
 * window of the guest-reg base already pinned in x19, so reach its fields
 * through it instead of materializing a 64-bit absolute address (4
 * instructions) per access. Block tails touch pc/cycle/nextEventCycle
 * repeatedly, so this is a large part of their code size. An offset outside
 * the window would only make the emitter fall back to a scratch
 * register, so this stays correct by construction. */
static INLINE a64_mem RegsField(const void* field)
{
	const intptr_t off = ((intptr_t)(field)) -
	                     ((intptr_t)(&cpuRegs.GPR.r[0]));
	return a64_mem_off(A64_X(19), ((int64_t)(off)));
}

static bool EmitSelfTest(void)
{
	int64_t r;
	/* Emit into a real code page and run it: the code cache's W^X
	 * switching works on this host. */
	const size_t kPage = 16384;
	u8* page = (u8*)memjit_alloc(kPage);
	if (!page)
		return false;
	memjit_write_begin();
	{
		a64_emit masm_e;
		a64_emit* const masm = &masm_e;
		a64_init_split(masm, page, JIT_WRITABLE(page), kPage);
		a64_add_imm(masm, A64_X(0), A64_X(0), 1);
		a64_ret(masm);
	}
	memjit_write_end();
	memsync(page, page + 8);
	r = ((int64_t (*)(int64_t))(page))(41);
	memjit_free(page, kPage);
	return r == 42;
}

/* Inline vtlb fast path (Phase C.12): with the guest address in w0 (upper
 * half of x0 zero, as left by 32-bit address arithmetic), emit the vmap
 * lookup and leave the HOST pointer in x10, branching to 'slow' when the
 * entry is a handler (hw register -> take the C wrapper call instead).
 * Mirrors vtlb_memRead/Write's direct case exactly: vmv = vmap[addr>>12];
 * handler iff (s64)(vmv.value + addr) < 0; host = vmv.value + addr.
 * x10/x11 are scratch; w0/x1/q0 (address/value) are preserved. */
static INLINE bool InlineMemEnabled(void)
{
	return true;
}
/* The INLINE vmap path reads x28 as the VMAP base, so it is only legal when
 * fastmem is off (in fastmem mode x28 holds the fastmem base instead). An op
 * whose guest pc is blacklisted out of fastmem therefore takes the wrapper
 * call, not this path -- those are hardware-register accesses anyway, which
 * the vmap path would have sent to the wrapper too. */
static INLINE bool InlineVmapEnabled(void);

static INLINE void EmitVmapLookup(a64_emit* m, a64_label* slow)
{
	a64_lsr_imm(m, A64_W(11), A64_W(0), 12);
	a64_ldr(m, A64_X(10), a64_mem_reg(vmapbase, A64_X(11), 3)); /* vmv.value */
	/* + guest addr; the sign bit (N) = handler. (b.mi, not tbnz: the slow
	 * path is out of line past the block, beyond tbnz's 32 KB. No op keeps
	 * flags live across a memory access.) */
	a64_adds(m, A64_X(10), A64_X(10), A64_X(0));
	a64_b_cond(m, slow, A64_MI);
}
/* A store's: with software code protection it looks in vmapW, which
 * follows vmap at VTLB_VMAPW_OFFSET and sends a page holding compiled code
 * to the slow path (whose handler drops that code); else as a load's */
static INLINE void EmitVmapLookupStore(a64_emit* m, a64_label* slow)
{
	if (!vtlb_soft_protect)
	{
		EmitVmapLookup(m, slow);
		return;
	}
	a64_lsr_imm(m, A64_W(11), A64_W(0), 12);
	a64_add_imm(m, A64_X(10), vmapbase, (s64)VTLB_VMAPW_OFFSET);
	a64_ldr(m, A64_X(10), a64_mem_reg(A64_X(10), A64_X(11), 3));
	a64_adds(m, A64_X(10), A64_X(10), A64_X(0));
	a64_b_cond(m, slow, A64_MI);
}

/* ---- C.50: fastmem ----
 * The vtlb already maintains a 4 GB host area (vtlbdata.fastmem_base) in
 * which every memory-backed guest page is mapped at its own guest address --
 * it was built for the x86 rec and is kept up to date on arm64 too, we just
 * never used it. With its base pinned in x28, a load/store is ONE
 * instruction: ldr/str <data>, [x28, w<addr>, UXTW]. No vmap indirection, no
 * handler test (C.49 established that the two dependent loads, not the
 * address arithmetic, are what the old INLINE path costs).
 *
 * Pages that aren't memory-backed (hardware registers, unmapped vaddrs) are
 * absent from the area, so touching one SIGSEGVs. vtlb's PageFaultHandler
 * already routes such a fault here (eeFastmemFault_arm64): we rewrite the
 * faulting instruction into a branch to the slow stub emitted right next to
 * it at compile time, and remember the guest pc so later compiles of that op
 * skip fastmem. NOTHING is generated in the signal handler -- the stub
 * already exists, the patch is one store plus cache maintenance. (Stores
 * into write-protected RAM pages don't come here at all: the fault handler
 * takes its SMC branch first, exactly as it does for the old INLINE stores.)
 * Sites are code-cache offsets, appended as blocks are placed, so they
 * stay sorted by address; a full table flushes the cache. A full
 * blacklist only means a later compile of that op faults once more. */
typedef struct FmSite { u32 code; u32 stub; u32 pc; } FmSite;
#define kMaxFmSites  (128 * 1024)
#define kMaxFaulting 4096
static FmSite s_fm_sites[kMaxFmSites]; /* sorted by code address */
static u32    s_fm_nsites;
static u32    s_fm_faulting[kMaxFaulting]; /* sorted guest pcs: never fastmem again */
static u32    s_fm_nfaulting;

/* C.51: the stubs live OUT OF LINE, past the block's epilogue. The fast path
 * is then just the access itself -- no `b` over the stub, and no ~6 dead
 * instructions of wrapper call sitting in the middle of the hot instruction
 * stream. Sites of the block being emitted are collected here (absolute
 * addresses only exist once the block is placed) and their stubs are emitted, in
 * order, right before it.
 * kind 0: args are already live (w0 = addr, x1 = store value)
 * kind 1: 128-bit wrapper, needs x1 = &GPR[rt] first */
/* TLB exception cold paths (defined with the register cache below). */
static a64_label* TlbPendingNew(void);
static INLINE void EmitTlbBranch(a64_emit* m, a64_label* l);

typedef struct FmPending
{
	size_t   site_off; /* the patchable access */
	size_t   stub_off; /* filled in when the stub is emitted */
	u32      pc;
	uint64_t fn; /* wrapper to call */
	int      kind;
	u32      rt;
	a64_label*   resume; /* where the stub jumps back to (bound after the fast path) */
	a64_label*   tlb;    /* the TLB exception cold path for this access */
} FmPending;
/* Per-block bounds: one site, guard and exit per emitted op at most, and
 * a block emits at most kMaxInsns ops plus a delay slot. */
#define kMaxBlockSites 256
static FmPending s_fm_pending[kMaxBlockSites];
static u32       s_fm_npending;
/* Labels outlive their op's emission: pending stubs point at them. */
static a64_label s_fm_labels[kMaxBlockSites];
static u32       s_fm_nlabels;

/* Guest pc of the op being emitted (compilation is EE-thread-only, like s_rc). */
static u32 s_emit_pc = 0;

/* Latched once: x28 holds the fastmem base in this mode, the vmap base
 * otherwise, and every block's prologue must agree with every other block's
 * (they inherit x28 from each other across chain hops). */
static INLINE bool FastmemMode(void)
{
	static int mode = -1;
	if (mode < 0)
		mode = (CHECK_FASTMEM && vtlbdata.fastmem_base != 0 && !vtlb_soft_protect) ? 1 : 0;
	return mode != 0;
}
static INLINE bool InlineVmapEnabled(void) { return InlineMemEnabled() && !FastmemMode(); }

static INLINE bool FastmemOk(u32 guest_pc)
{
	u32 lo = 0, hi = s_fm_nfaulting;
	if (!FastmemMode())
		return false;
	while (lo < hi)
	{
		const u32 mid = lo + ((hi - lo) >> 1);
		if (s_fm_faulting[mid] < guest_pc) lo = mid + 1; else hi = mid;
	}
	return !(lo < s_fm_nfaulting && s_fm_faulting[lo] == guest_pc);
}
/* The patchable access is EXACTLY one instruction (the fault handler
 * patches that one word), emitted between FmSiteBegin and FmSiteEnd. */
static INLINE size_t FmSiteBegin(a64_emit* m)
{
	return a64_offset(m);
}
static INLINE void FmSiteEnd(size_t site_off)
{
	FmPending* p = &s_fm_pending[s_fm_npending++];
	pxAssert(s_fm_npending <= kMaxBlockSites);
	memset(p, 0, sizeof(*p));
	p->site_off = site_off;
	p->pc       = s_emit_pc;
}
/* Closes the site: binds the resume point at the cursor (i.e. after the whole
 * fast path -- for LQ that includes the Str into the guest register, which a
 * patched access must skip because the 128-bit wrapper writes GPR[rt] itself)
 * and queues the out-of-line stub. */
static INLINE void DeferFastmemStub(a64_emit* m, uint64_t fn, int kind, u32 rt)
{
	a64_label* resume = &s_fm_labels[s_fm_nlabels++];
	FmPending* p = &s_fm_pending[s_fm_npending - 1];
	pxAssert(s_fm_nlabels <= kMaxBlockSites);
	a64_label_init(resume);
	a64_bind(m, resume);
	p->fn = fn; p->kind = kind; p->rt = rt; p->resume = resume;
	p->tlb = TlbPendingNew();
}
/* The inline vmap path's wrapper calls, out of line the same way: without
 * fastmem (the Switch 2 has none) every access is a vmap lookup, and with
 * the call inline the common case jumped over it, a taken branch per
 * access. Now the lookup's handler test branches out to the call, and the
 * call branches back. Nothing is patched here: these are plain stubs.
 * kind as a fastmem stub's: 0 args live, 1 x1 = &GPR[rt] first; and 2, a
 * call that cannot raise a TLB exception (no check after it). */
typedef struct VmSlow
{
	a64_label slow;   /* the lookup's handler branch lands here */
	a64_label resume; /* after the fast path */
	uint64_t  fn;
	int       kind;
	u32       rt;
	a64_label* tlb;
} VmSlow;
static VmSlow s_vm_slow[kMaxBlockSites];
static u32    s_vm_nslow;

static INLINE VmSlow* VmSlowBegin(void)
{
	VmSlow* v = &s_vm_slow[s_vm_nslow++];
	pxAssert(s_vm_nslow <= kMaxBlockSites);
	a64_label_init(&v->slow);
	a64_label_init(&v->resume);
	return v;
}
/* Closes the fast path: the stub resumes here */
static INLINE void VmSlowEnd(a64_emit* m, VmSlow* v, uint64_t fn, int kind, u32 rt)
{
	a64_bind(m, &v->resume);
	v->fn = fn; v->kind = kind; v->rt = rt;
	v->tlb = kind == 2 ? NULL : TlbPendingNew();
}

/* Emitted once per block, after the epilogue: nothing falls through into it. */
static INLINE void EmitFastmemStubs(a64_emit* m)
{
	u32 i;
	for (i = 0; i < s_fm_npending; i++)
	{
		FmPending* p = &s_fm_pending[i];
		p->stub_off = a64_offset(m);
		if (p->kind == 1)
			a64_add_imm(m, A64_X(1), A64_X(19), p->rt * 16); /* x1 = &GPR[rt] (x19 = guest-reg base) */
		a64_mov_imm(m, A64_X(16), p->fn);
		a64_blr(m, A64_X(16));
		EmitTlbBranch(m, p->tlb);
		a64_b(m, p->resume);
	}
	for (i = 0; i < s_vm_nslow; i++)
	{
		VmSlow* v = &s_vm_slow[i];
		a64_bind(m, &v->slow);
		if (v->kind == 1)
			a64_add_imm(m, A64_X(1), A64_X(19), v->rt * 16);
		a64_mov_imm(m, A64_X(16), v->fn);
		a64_blr(m, A64_X(16));
		if (v->tlb)
			EmitTlbBranch(m, v->tlb);
		a64_b(m, &v->resume);
	}
	s_vm_nslow = 0;
}

/* ---- C.27: block-local write-through GPR register cache ----
 * The low 64 bits of guest GPRs are mirrored in the callee-saved host regs
 * x21..x27 for the duration of a block: repeated reads become reg-reg Movs
 * instead of Ldrs. WRITE-THROUGH: every StoreGpr still writes cpuRegs.GPR
 * immediately, so memory stays authoritative at all times -- event tests,
 * misalign cancels (fastjmp restores callee-saved regs), interpreter
 * handoffs and the branch not-taken/taken fork need no flush logic at all.
 * The only hazard is a STALE CACHE after something writes GPR memory
 * without going through StoreGpr; those sites invalidate:
 * MMI/PCPYH 128-bit results (rd), LQ (rt), the eeLWL/LWR/LDL/LDR helper
 * calls (rt), and EmitInterpOpCall bodies (any reg -> invalidate all).
 * Helper C calls preserve x21..x27 (AAPCS64), so the cache survives them.
 * HI/LO live at byte offsets >= 512 and are never cached. Compilation is
 * EE-thread-only, so the compile-time state can be a plain static. */
#define kCacheSlots (7) /* x21..x27 */
static INLINE a64r CacheX(int slot) { return A64_X(21 + slot); }
static INLINE a64r CacheW(int slot) { return A64_W(21 + slot); }
typedef struct RegCache
{
	int8_t host_of[32]; /* guest reg -> slot (-1 = uncached) */
	int8_t guest_of[kCacheSlots]; /* slot -> guest reg (-1 = free) */
	bool   dirty[kCacheSlots]; /* slot holds a value memory doesn't have yet */
	u8 rr; /* round-robin eviction cursor */
	u8 pinned; /* slots the CURRENT op holds Register handles to */
} RegCache;
static void RcReset(RegCache* c)
{
	int i;
	for (i = 0; i < 32; i++) c->host_of[i] = -1;
	for (i = 0; i < kCacheSlots; i++) { c->guest_of[i] = -1; c->dirty[i] = false; }
	c->rr = 0;
	c->pinned = 0;
}
static void RcInvalidate(RegCache* c, u32 g) /* drop without write-back (memory was just overwritten) */
{
	if (g < 32 && c->host_of[g] >= 0)
	{
		const int s = c->host_of[g];
		c->guest_of[s] = -1; c->dirty[s] = false; c->host_of[g] = -1;
	}
}
/* Claim a slot for guest reg g, write-back-evicting the round-robin
 * victim. Slots pinned by the current op (live Register handles from
 * SrcGpr/DstGpr) are skipped -- an op pins at most 3 of the 7 slots,
 * so the scan always terminates. */
static int RcAlloc(RegCache* c, a64_emit* m, a64r gpr, u32 g)
{
	int s;
	do
	{
		s = c->rr;
		c->rr = (u8)((c->rr + 1) % kCacheSlots);
	} while (c->pinned & (1u << s));
	if (c->guest_of[s] >= 0)
	{
		if (c->dirty[s]) a64_str(m, CacheX(s), a64_mem_off(gpr, (u32)c->guest_of[s] * 16));
		c->host_of[(int)c->guest_of[s]] = -1;
		c->dirty[s] = false;
	}
	c->guest_of[s] = (int8_t)g;
	c->host_of[g] = (int8_t)s;
	return s;
}
/* Write one guest reg back to memory if dirty (mapping stays, now clean). */
static void RcFlushReg(RegCache* c, a64_emit* m, a64r gpr, u32 g)
{
	int s;
	if (g >= 32 || c->host_of[g] < 0) return;
	s = c->host_of[g];
	if (!c->dirty[s]) return;
	a64_str(m, CacheX(s), a64_mem_off(gpr, g * 16));
	c->dirty[s] = false;
}
/* Write all dirty regs back (mappings stay, now clean). */
static void RcFlushDirty(RegCache* c, a64_emit* m, a64r gpr)
{
	int s;
	for (s = 0; s < kCacheSlots; s++)
		if (c->guest_of[s] >= 0 && c->dirty[s])
		{
			a64_str(m, CacheX(s), a64_mem_off(gpr, (u32)c->guest_of[s] * 16));
			c->dirty[s] = false;
		}
}
/* Emit write-backs WITHOUT touching compile-time state: for cold paths
 * (misalign -> eeCancelInstruction fastjmp) that leave the block while
 * the fall-through continuation keeps using the dirty state. */
static void RcFlushDirtyColdPath(const RegCache* c, a64_emit* m, a64r gpr)
{
	int s;
	for (s = 0; s < kCacheSlots; s++)
		if (c->guest_of[s] >= 0 && c->dirty[s])
			a64_str(m, CacheX(s), a64_mem_off(gpr, (u32)c->guest_of[s] * 16));
}
static RegCache s_rc;

/* ---- C.53: out-of-line misalign cold paths ----
 * A misaligned EE load/store raises an exception: flush the dirty register
 * cache (the interpreter resumes from GPR memory) and fastjmp out through
 * eeCancelInstruction. That is ~14 instructions -- up to 7 cache stores plus
 * the 4-instruction call setup -- and it was emitted INLINE after the
 * alignment test, i.e. in the middle of the hot instruction stream, once per
 * memory op. It never executes in practice (the guest keeps its accesses
 * aligned), so park it past the epilogue with the fastmem stubs and leave
 * only `Tst; B.ne <stub>` in the stream. The cold path never returns, so it
 * needs no resume point -- but it does need the register-cache state as it
 * was AT THE ACCESS, so snapshot that (RegCache is a plain value). */
typedef struct MaPending { a64_label* label; RegCache state; } MaPending;
static MaPending s_ma_pending[kMaxBlockSites];
static u32       s_ma_npending;
static a64_label s_ma_labels[kMaxBlockSites];

/* C.54: per-block exit state -- the event-due stubs and the single return tail. */
typedef struct ExitPending { a64_label* slow; uint64_t evt; } ExitPending;
static ExitPending s_exit_pending[kMaxBlockSites];
static u32         s_exit_npending;
static a64_label   s_exit_labels[kMaxBlockSites + 3];
static u32         s_exit_nlabels;
/* A fresh exit label, valid until the block is placed. */
static INLINE a64_label* ExitLabelNew(void)
{
	a64_label* l = &s_exit_labels[s_exit_nlabels++];
	pxAssert(s_exit_nlabels <= kMaxBlockSites + 3);
	a64_label_init(l);
	return l;
}
static a64_label*                   s_stale = NULL; /* C.60: manual block failed its check */
static u32                      s_stale_pc = 0;
u32 eeBlockValidate_arm64(BlockRec* r, u32 pc);
static a64_label*                   s_blk_ret = NULL;
/* A routed chain's way into a keyed block (EmitKeyedLookup), made for the
 * block when one of its chains first needs it */
static a64_label*                   s_blk_keyed = NULL;

static INLINE void EmitMisalignGuard(a64_emit* m, u32 amask)
{
	MaPending* p;
	a64_label* l;
	if (!amask)
		return;
	p = &s_ma_pending[s_ma_npending];
	l = &s_ma_labels[s_ma_npending++];
	pxAssert(s_ma_npending <= kMaxBlockSites);
	a64_label_init(l);
	a64_tst_imm(m, A64_W(0), amask);
	a64_b_cond(m, l, A64_NE);
	p->label = l;
	p->state = s_rc;
}
static INLINE void EmitMisalignStubs(a64_emit* m, a64r gpr)
{
	u32 i;
	for (i = 0; i < s_ma_npending; i++)
	{
		const MaPending* p = &s_ma_pending[i];
		a64_bind(m, p->label);
		RcFlushDirtyColdPath(&p->state, m, gpr);
		a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeCancelInstruction_arm64)));
		a64_blr(m, A64_X(16)); /* fastjmps out of the block; never returns */
	}
}

/* ---- TLB exceptions from translated loads and stores ----
 * The wrappers a memory op calls when it is not a direct RAM access mark the
 * access (Interpreter.c); a TLB miss there, or a store to a page mapped with
 * D clear, is recorded in vtlb_rec_exc instead of reading 0 or writing.
 * After the call the op tests for it and, on one, takes a cold path past the
 * epilogue: write back the register cache as it stood at the access, set pc
 * to the op (to its branch, for a delay slot -- the interpreter runs the
 * branch and raises with BD set), book the cycles of the ops before it, and
 * let the interpreter run the basic block from there. It takes the access
 * again and raises the exception exactly as it would have, cancelling back
 * to the execute loop. Only the test runs when nothing faults: a load of the
 * flag and a branch, after a call that already left the hot path. */
typedef struct TlbPending { a64_label* label; RegCache state; u32 resume_pc; int cyc; } TlbPending;
static TlbPending s_tlb_pending[kMaxBlockSites];
static u32        s_tlb_npending;
static a64_label  s_tlb_labels[kMaxBlockSites];
/* Of the op being emitted: its branch when it is a delay slot (0 when not),
 * and the raw cycles of the block's ops before it (or before the branch). */
static u32 s_emit_branch_pc = 0;
static int s_emit_cyc = 0;

/* A cold path for the access being emitted, with the cache state now. */
static a64_label* TlbPendingNew(void)
{
	TlbPending* p = &s_tlb_pending[s_tlb_npending];
	a64_label*  l = &s_tlb_labels[s_tlb_npending++];
	pxAssert(s_tlb_npending <= kMaxBlockSites);
	a64_label_init(l);
	p->label     = l;
	p->state     = s_rc;
	p->resume_pc = s_emit_branch_pc ? s_emit_branch_pc : s_emit_pc;
	p->cyc       = s_emit_cyc;
	return l;
}
static INLINE void EmitTlbBranch(a64_emit* m, a64_label* l)
{
	a64_mov_imm(m, A64_X(16), ((uint64_t)(&vtlb_rec_exc.pending)));
	a64_ldr(m, A64_W(16), a64_mem_off(A64_X(16), 0));
	a64_cbnz(m, A64_W(16), l);
}
/* After a wrapper call: leave through a cold path on a TLB exception. */
static INLINE void EmitTlbCheck(a64_emit* m)
{
	EmitTlbBranch(m, TlbPendingNew());
}
static void EmitChainEpilogue(a64_emit* m);
static void EmitCycleBookkeeping(a64_emit* m, int cyc);
static INLINE void StorePCImm(a64_emit* m, u32 v);
static INLINE void EmitTlbStubs(a64_emit* m, a64r gpr)
{
	u32 i;
	for (i = 0; i < s_tlb_npending; i++)
	{
		const TlbPending* p = &s_tlb_pending[i];
		a64_bind(m, p->label);
		RcFlushDirtyColdPath(&p->state, m, gpr);
		StorePCImm(m, p->resume_pc);
		EmitCycleBookkeeping(m, p->cyc);
		a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeRunBasicBlockTlb_arm64)));
		a64_blr(m, A64_X(16));
		EmitChainEpilogue(m); /* the interpreter left pc wherever it got to */
	}
}

static INLINE bool RegCacheOn(void)
{
	return true;
}

/* EE GPRs are 128-bit; integer ops use the low 64 bits at byte offset idx*16.
 * A cached guest reg reads as a reg-reg Mov; a miss loads from memory and
 * fills a slot (the extra Mov is far cheaper than the next avoided load). */
static INLINE void LoadGpr(a64_emit* m, a64r xd, a64r gpr, u32 idx)
{
	int s;
	if (idx == 0) { a64_mov_imm(m, xd, 0); return; }
	if (!RegCacheOn()) { a64_ldr(m, xd, a64_mem_off(gpr, idx * 16)); return; }
	s = s_rc.host_of[idx];
	if (s >= 0) { a64_mov(m, xd, CacheX(s)); return; }
	a64_ldr(m, xd, a64_mem_off(gpr, idx * 16));
	s = RcAlloc(&s_rc, m, gpr, idx);
	a64_mov(m, CacheX(s), xd);
}

/* Dirty write-back (C.27-2): the store lands only in the cache slot; memory
 * is written at the flush points (block exits, helper calls that observe
 * GPR memory, dirty-slot eviction, and the cold misalign-cancel paths). */
static INLINE void StoreGpr(a64_emit* m, a64r xs, a64r gpr, u32 idx)
{
	int s;
	if (!RegCacheOn() || idx == 0)
	{
		a64_str(m, xs, a64_mem_off(gpr, idx * 16));
		return;
	}
	s = s_rc.host_of[idx];
	if (s < 0) s = RcAlloc(&s_rc, m, gpr, idx);
	a64_mov(m, CacheX(s), xs);
	s_rc.dirty[s] = true;
}

/* ---- C.27-3: direct-to-cache emission API ----
 * Converted emitters get Register handles straight into the cache slots,
 * eliminating the load-into-x0 / store-from-x0 copy dance entirely:
 * const Register a = SrcGpr(m, gpr, rs, x0);
 * const Register d = DstGpr(m, gpr, rd, x0);
 * m.Add(d.W(), a.W(), ...); m.Sxtw(d, d.W());
 * FinishDst(m, gpr, rd, d);
 * With the cache ON: Src returns the (loaded) slot register or xzr for r0,
 * Dst returns the target slot marked dirty, FinishDst is a no-op; both pin
 * their slot so a later Alloc in the same op can't evict a live handle
 * (pins are cleared at every op boundary). With the cache OFF the same
 * call sequence degenerates to exactly the pre-C.27 code: Src loads into
 * the passed scratch, Dst returns the scratch, FinishDst stores it.
 * RULES for converted emitters: acquire all Srcs before the Dst; the
 * instruction that writes Dst must be the last reader of the Srcs (Dst
 * may alias a Src when the cache is off, or when rd==rs/rt). */
static INLINE a64r SrcGpr(a64_emit* m, a64r gpr, u32 idx, a64r scratch)
{
	int s;
	/* r0 materializes as Mov scratch,0 -- NOT xzr: register 31 in the Rn
	 * position of immediate/extended ADD/SUB/CMP encodes SP, so handing
	 * out xzr would be a silent footgun for converted emitters. */
	if (idx == 0) { a64_mov_imm(m, scratch, 0); return scratch; }
	if (!RegCacheOn())
	{
		a64_ldr(m, scratch, a64_mem_off(gpr, idx * 16));
		return scratch;
	}
	s = s_rc.host_of[idx];
	if (s < 0)
	{
		s = RcAlloc(&s_rc, m, gpr, idx);
		a64_ldr(m, CacheX(s), a64_mem_off(gpr, idx * 16));
	}
	s_rc.pinned |= (u8)(1u << s);
	return CacheX(s);
}
/* idx must be nonzero (callers guard r0 like they always have). */
static INLINE a64r DstGpr(a64_emit* m, a64r gpr, u32 idx, a64r scratch)
{
	int s;
	if (!RegCacheOn())
		return scratch;
	s = s_rc.host_of[idx];
	if (s < 0) s = RcAlloc(&s_rc, m, gpr, idx); /* no load: fully overwritten */
	s_rc.dirty[s] = true;
	s_rc.pinned |= (u8)(1u << s);
	return CacheX(s);
}
static INLINE void FinishDst(a64_emit* m, a64r gpr, u32 idx, a64r d)
{
	if (!RegCacheOn())
		a64_str(m, d, a64_mem_off(gpr, idx * 16));
}

/* COP1 (FPU) register sub-ops that are bit-exact and safe to translate
 * natively: the pure bit moves (MFC1/MTC1/MOV.S/NEG.S/ABS.S) plus, as of
 * C.23/C.24, the S-format arithmetic (native AArch64 FP ops with the EE's
 * fpuDouble()-clamp / checkOverflow/checkUnderflow / checkDivideByZero
 * semantics -- see EmitFpuMulExact/EmitDivS/EmitSqrtS/EmitRsqrtS/
 * EmitMaxMinS). CVT, C.cond, MADD/MSUB/xA_S, BC1 and CFC1/CTC1 stay with
 * the interpreter (a later increment).
 * rs=0x00 MFC1, rs=0x04 MTC1,
 * rs=0x10 + funct {0x00 ADD.S,0x01 SUB.S,0x02 MUL.S,0x03 DIV.S,0x04 SQRT.S,
 * 0x05 ABS.S,0x06 MOV.S,0x07 NEG.S,0x16 RSQRT.S,
 * 0x18 ADDA.S,0x19 SUBA.S,0x1a MULA.S,
 * 0x1c MADD.S,0x1d MSUB.S,0x1e MADDA.S,0x1f MSUBA.S,
 * 0x28 MAX.S,0x29 MIN.S} */
static bool Cop1RegSupported(u32 insn)
{
	const u32 rs = (insn >> 21) & 31;
	if (rs == 0x00 || rs == 0x04) return true;
	if (rs == 0x02 || rs == 0x06) return true; /* CFC1/CTC1 (C.65) */
	if (rs == 0x14) return (insn & 0x3f) == 0x20; /* W format: CVT.S.W */
	if (rs == 0x10)
	{
		const u32 funct = insn & 0x3f;
		/* Soft-float rec mode: the native S-format arithmetic mirrors the
		 * old fpuDouble interpreter, not the ps2float model, so those ops
		 * fall back to the interpreter, which is the model. The pure bit
		 * moves, the compares (equivalent integer ordering either way)
		 * and the conversions stay native. */
		if (CHECK_FPU_SOFT_REC &&
		    (funct <= 0x04 || funct == 0x16 || (funct >= 0x18 && funct <= 0x1a) ||
		     (funct >= 0x1c && funct <= 0x1f) || funct == 0x28 || funct == 0x29))
			return false;
		return funct == 0x00 || funct == 0x01 || funct == 0x02 || funct == 0x03 ||
		       funct == 0x04 || funct == 0x05 || funct == 0x06 || funct == 0x07 ||
		       funct == 0x16 || (funct >= 0x18 && funct <= 0x1a) ||
		       (funct >= 0x1c && funct <= 0x1f) || funct == 0x24 ||
		       funct == 0x28 || funct == 0x29 ||
		       funct == 0x30 || funct == 0x32 || funct == 0x34 || funct == 0x36;
	}
	return false;
}

/* Is this a Cop1RegSupported() instruction specifically one of the S-format
 * arithmetic/compare/convert ops (everything except the plain bit moves). */
static bool Cop1ArithSupported(u32 insn)
{
	u32 funct;
	const u32 rs = (insn >> 21) & 31;
	if (rs == 0x14) return true; /* CVT.S.W */
	if (rs != 0x10) return false;
	funct = insn & 0x3f;
	return funct == 0x00 || funct == 0x01 || funct == 0x02 || funct == 0x03 ||
	       funct == 0x04 || funct == 0x16 || (funct >= 0x18 && funct <= 0x1a) ||
	       (funct >= 0x1c && funct <= 0x1f) || funct == 0x24 ||
	       funct == 0x28 || funct == 0x29 ||
	       funct == 0x30 || funct == 0x32 || funct == 0x34 || funct == 0x36;
}

/* ---- C.23: native S-format ADD/SUB/MUL (bit-exact port of pcsx2/FPU.c) ----
 * The interpreter's ADD_S/SUB_S/MUL_S are, e.g.:
 * _FdValf_ = fpuDouble(Fs) + fpuDouble(Ft);
 * if (checkOverflow(_FdValUl_, O|SO)) return;
 * checkUnderflow(_FdValUl_, U|SU);
 * where fpuDouble() clamps a raw single INPUT (denormal/zero -> signed zero;
 * inf/nan -> signed posFmax 0x7f7fffff; else passthrough) and the "+"/"-"/"*"
 * is a real IEEE single-precision op (fpuDouble returns a `float`, despite the
 * name). This is NOT the x86 recompiler's double-promotion "full" mode (see
 * armsx2-pcsx2's aR5900FPU.c emitToPS2FPUFullCore) -- that targets a
 * different ground truth (the x86 JIT) with extra magnitude-preserving range.
 * Our target is the plain interpreter, so the natural translation is: clamp
 * each operand's raw bits, do the arithmetic natively in AArch64 single
 * precision (Sn regs -- exactly matches host `float op float`, no guard-bit
 * masking trickery needed since we never promote to double), then clamp the
 * raw result bits the same way checkOverflow/checkUnderflow do. Verified safe
 * against host FPCR: EE blocks always run with FPCR left at its process
 * default (bitmask 0, no flush-to-zero) -- only VU1 briefly swaps FPCR
 * (RAII-restored), so denormal results here are never
 * silently flushed by the host before we can inspect them. */

/* Clamp a raw single bit pattern per fpuDouble(). wtmp is scratch. */
static INLINE void EmitFpuClampBits(a64_emit* m, a64r wd, a64r wtmp)
{
	a64_label notZero = A64_LABEL_INIT, done = A64_LABEL_INIT;
	a64_and_imm(m, wtmp, wd, 0x7f800000); /* exponent field */
	a64_cbnz(m, wtmp, &notZero);
	a64_and_imm(m, wd, wd, 0x80000000); /* exp==0 (zero/denormal) -> signed zero */
	a64_b(m, &done);
	a64_bind(m, &notZero);
	a64_cmp_imm(m, wtmp, 0x7f800000);
	a64_b_cond(m, &done, A64_NE); /* normal finite -> untouched */
	a64_and_imm(m, wtmp, wd, 0x80000000);
	a64_orr_imm(m, wd, wtmp, 0x7f7fffff); /* exp==0xff -> signed posFmax */
	a64_bind(m, &done);
}

/* checkOverflow(wd, O|SO) then, only if no overflow, checkUnderflow(wd, U|SU) --
 * exact mirror of pcsx2/FPU.c for the ADD_S/SUB_S/MUL_S family. wd holds the
 * raw result bits (updated in place with the clamped value); xfbase must hold
 * &fpuRegs. Scratch: w2, w3. */
static INLINE void EmitFpuOverflowUnderflow(a64_emit* m, a64r wd, a64r xfbase)
{
	a64_label overflow = A64_LABEL_INIT, notDenormal = A64_LABEL_INIT, done = A64_LABEL_INIT;

	a64_and_imm(m, A64_W(2), wd, 0x7fffffff);
	a64_cmp_imm(m, A64_W(2), 0x7f800000);
	a64_b_cond(m, &overflow, A64_EQ);

	/* no overflow: checkOverflow's else-branch clears FPUflagO only. */
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x8000);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));

	/* checkUnderflow: exp==0 && mantissa!=0 (true denormal) -> flush + U|SU;
	 * else clear U only (exact zero is NOT underflow). */
	a64_and_imm(m, A64_W(2), wd, 0x7f800000);
	a64_cbnz(m, A64_W(2), &notDenormal);
	a64_and_imm(m, A64_W(2), wd, 0x7fffff);
	a64_cbz(m, A64_W(2), &notDenormal);
	a64_and_imm(m, wd, wd, 0x80000000); /* flush to signed zero */
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x4000);
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x8);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_b(m, &done);

	a64_bind(m, &notDenormal);
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x4000);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_b(m, &done);

	a64_bind(m, &overflow);
	a64_and_imm(m, A64_W(3), wd, 0x80000000);
	a64_orr_imm(m, wd, A64_W(3), 0x7f7fffff); /* signed posFmax */
	a64_ldr(m, A64_W(2), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(2), A64_W(2), 0x8000);
	a64_orr_imm(m, A64_W(2), A64_W(2), 0x10);
	a64_str(m, A64_W(2), a64_mem_off(xfbase, 252));

	a64_bind(m, &done);
}

/* The ACC accumulator lives right after fpr[32] (128 B) + fprc[32] (128 B). */
#define kFpuAcc (256)

/* Runs an FPU interpreter op from inside a block, for the cases the
 * emitted code hands to the model. The FPU ops read and write fpuRegs
 * only, and the cached guest GPRs live in callee-saved registers, so
 * unlike EmitInterpOpCall nothing is flushed. Clobbers x0-x18. */
static void EmitFpuInterpCall(a64_emit* m, u32 insn, void (*fn)(void))
{
	a64_mov_imm(m, A64_W(0), insn);
	a64_str(m, A64_W(0), RegsField(&cpuRegs.code));
	a64_mov_imm(m, A64_X(16), ((uint64_t)(fn)));
	a64_blr(m, A64_X(16));
}

/* The PS2 multiply, exact (ps2float ps2f_mul): the 24x24-bit mantissa
 * product in a GPR, truncated, with the model's exponent ranges. The PS2's
 * tree corrects the product by 0x8000 at times (ps2f_mul_correct), which
 * moves the truncated result only when the bits under it are below
 * 0x8000: so a product with bits 15..22 all clear (about 1 in 256) goes
 * to *slow, where the caller runs the interpreter's op, which is the
 * model. Exponent above 255 goes to *of with w3 the product's sign;
 * below 1 to *uf (or, with uf NULL, falls through) with w3 its signed
 * zero; a zero or denormal operand falls through with w3 the signed
 * zero; anything else falls through with w3 the product.
 * Scratch: w0, w2-w7 (+ x aliases). */
static void EmitFpuMulCore(a64_emit* m, a64r xfbase, u32 fs, u32 ft, a64_label* slow, a64_label* of, a64_label* uf)
{
	a64_label done = A64_LABEL_INIT, underflow = A64_LABEL_INIT;

	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4));
	a64_ldr(m, A64_W(2), a64_mem_off(xfbase, ft * 4));
	a64_eor(m, A64_W(3), A64_W(0), A64_W(2));
	a64_and_imm(m, A64_W(3), A64_W(3), 0x80000000); /* sign */
	a64_ubfx(m, A64_W(4), A64_W(0), 23, 8);
	a64_ubfx(m, A64_W(5), A64_W(2), 23, 8);
	a64_cbz(m, A64_W(4), &done);
	a64_cbz(m, A64_W(5), &done);
	a64_and_imm(m, A64_W(6), A64_W(0), 0x7fffff);
	a64_orr_imm(m, A64_W(6), A64_W(6), 0x800000);
	a64_and_imm(m, A64_W(7), A64_W(2), 0x7fffff);
	a64_orr_imm(m, A64_W(7), A64_W(7), 0x800000);
	a64_umull(m, A64_X(6), A64_W(6), A64_W(7)); /* the 47- or 48-bit product */
	a64_tst_imm(m, A64_X(6), 0x7f8000);
	a64_b_cond(m, slow, A64_EQ);
	a64_lsr_imm(m, A64_X(7), A64_X(6), 47);     /* carry out of the top */
	a64_add(m, A64_W(4), A64_W(4), A64_W(5));
	a64_sub_imm(m, A64_W(4), A64_W(4), 127);
	a64_add(m, A64_W(4), A64_W(4), A64_W(7));   /* exponent */
	a64_add_imm(m, A64_W(7), A64_W(7), 23);
	a64_lsr(m, A64_X(6), A64_X(6), A64_X(7));
	a64_and_imm(m, A64_W(6), A64_W(6), 0x7fffff); /* mantissa */
	a64_cmp_imm(m, A64_W(4), 255);
	a64_b_cond(m, of, A64_GT);
	a64_cmp_imm(m, A64_W(4), 1);
	a64_b_cond(m, uf ? uf : &underflow, A64_LT);
	a64_lsl_imm(m, A64_W(4), A64_W(4), 23);
	a64_orr(m, A64_W(6), A64_W(6), A64_W(4));
	a64_orr(m, A64_W(3), A64_W(6), A64_W(3));
	a64_bind(m, &underflow);
	a64_bind(m, &done);
}

/* MUL.S / MULA.S, exact, flags as intMUL_S: above 255 the true MAX
 * 0x7fffffff with O|SO; below 1 a signed zero with U|SU and O cleared;
 * else O cleared. x1 = &fpuRegs. The slow path clobbers x0-x18. */
static void EmitFpuMulExact(a64_emit* m, a64r xfbase, u32 dst_off, u32 fs, u32 ft, u32 insn, void (*model)(void))
{
	a64_label slow = A64_LABEL_INIT, of = A64_LABEL_INIT, uf = A64_LABEL_INIT, done = A64_LABEL_INIT;

	EmitFpuMulCore(m, xfbase, fs, ft, &slow, &of, &uf);
	a64_ldr(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(5), A64_W(5), 0x8000);
	a64_str(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_str(m, A64_W(3), a64_mem_off(xfbase, dst_off));
	a64_b(m, &done);

	a64_bind(m, &of);
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x7fffffff);
	a64_ldr(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(5), A64_W(5), 0x8000); /* O */
	a64_orr_imm(m, A64_W(5), A64_W(5), 0x10);   /* SO */
	a64_str(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_str(m, A64_W(3), a64_mem_off(xfbase, dst_off));
	a64_b(m, &done);

	a64_bind(m, &uf);
	a64_ldr(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(5), A64_W(5), 0x8000);
	a64_orr_imm(m, A64_W(5), A64_W(5), 0x4000); /* U */
	a64_orr_imm(m, A64_W(5), A64_W(5), 0x8);    /* SU */
	a64_str(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_str(m, A64_W(3), a64_mem_off(xfbase, dst_off)); /* signed zero */
	a64_b(m, &done);

	a64_bind(m, &slow);
	EmitFpuInterpCall(m, insn, model);

	a64_bind(m, &done);
}



/* Exact ADD.S/SUB.S (and the A forms): the proven double pipeline from
 * the x86 iFPUd path, expressed in GPRs with one exact double Fadd.
 * Mask the smaller-exponent operand's low (|d|-1) bits (drop it at
 * |d| >= 25), convert each operand to an extended-range double by
 * integer bit construction - the PS2 treats exponent 255 as ordinary
 * numbers, so cvt-style conversion is wrong for them - add exactly in
 * double (a sum of two 24-bit mantissas within 25 exponents needs at
 * most 49 bits, so the Fadd never rounds and FPCR cannot matter), and
 * chop-pack manually with the model's ranges: overflow above exponent
 * 255 clamps to the true MAX 0x7fffffff with O|SO, underflow below
 * exponent 1 flushes to signed zero with U|SU. Byte-exact against the
 * ps2float model over 4.4 million vectors in the C model of this
 * sequence; the single-precision path it replaces measured 38.5%
 * wrong, exponent-255 operands and guard-bit discard both.
 * Scratch: w0/w2-w7 (+ x aliases), d0/d1.
 * Core of the exact pipeline: operands already loaded, a in w0, b in w2. */
static void EmitFpuAddSubExactCore(a64_emit* m, a64r xfbase, bool issub, u32 dst_off)
{
	a64_label mask_done = A64_LABEL_INIT, big_a = A64_LABEL_INIT, big_b = A64_LABEL_INIT, chk_neg = A64_LABEL_INIT;
	a64_label a_zero = A64_LABEL_INIT, a_done = A64_LABEL_INIT, b_zero = A64_LABEL_INIT, b_done = A64_LABEL_INIT;
	a64_label zero_res = A64_LABEL_INIT, of = A64_LABEL_INIT, uf = A64_LABEL_INIT, done = A64_LABEL_INIT;

	/* signed exponent difference */
	a64_ubfx(m, A64_W(3), A64_W(0), 23, 8);
	a64_ubfx(m, A64_W(4), A64_W(2), 23, 8);
	a64_sub(m, A64_W(3), A64_W(3), A64_W(4));

	a64_cmp_imm(m, A64_W(3), 25);
	a64_b_cond(m, &big_a, A64_GE); /* d >= 25: b -> sign only */
	a64_cmp_imm(m, A64_W(3), 1);
	a64_b_cond(m, &chk_neg, A64_LT);
	a64_sub_imm(m, A64_W(4), A64_W(3), 1); /* 1..24: b &= ~0 << (d-1) */
	a64_mov_imm(m, A64_W(5), 0xffffffff);
	a64_lsl(m, A64_W(5), A64_W(5), A64_W(4));
	a64_and(m, A64_W(2), A64_W(2), A64_W(5));
	a64_b(m, &mask_done);
	a64_bind(m, &chk_neg);
	a64_cbz(m, A64_W(3), &mask_done); /* d == 0: no mask */
	a64_cmp_imm(m, A64_W(3), -24);
	a64_b_cond(m, &big_b, A64_LT); /* d <= -25: a -> sign only */
	a64_neg(m, A64_W(4), A64_W(3)); /* -24..-1: a &= ~0 << (-d-1) */
	a64_sub_imm(m, A64_W(4), A64_W(4), 1);
	a64_mov_imm(m, A64_W(5), 0xffffffff);
	a64_lsl(m, A64_W(5), A64_W(5), A64_W(4));
	a64_and(m, A64_W(0), A64_W(0), A64_W(5));
	a64_b(m, &mask_done);
	a64_bind(m, &big_a);
	a64_and_imm(m, A64_W(2), A64_W(2), 0x80000000);
	a64_b(m, &mask_done);
	a64_bind(m, &big_b);
	a64_and_imm(m, A64_W(0), A64_W(0), 0x80000000);
	a64_bind(m, &mask_done);

	/* a -> d0 with PS2-normal semantics (denormal -> signed zero) */
	a64_ubfx(m, A64_W(4), A64_W(0), 23, 8);
	a64_cbz(m, A64_W(4), &a_zero);
	a64_add_imm(m, A64_W(4), A64_W(4), 896);
	a64_lsl_imm(m, A64_X(4), A64_X(4), 52);
	a64_and_imm(m, A64_W(6), A64_W(0), 0x7fffff);
	a64_lsl_imm(m, A64_X(6), A64_X(6), 29);
	a64_orr(m, A64_X(6), A64_X(6), A64_X(4));
	a64_lsr_imm(m, A64_W(5), A64_W(0), 31);
	a64_lsl_imm(m, A64_X(5), A64_X(5), 63);
	a64_orr(m, A64_X(6), A64_X(6), A64_X(5));
	a64_b(m, &a_done);
	a64_bind(m, &a_zero);
	a64_lsr_imm(m, A64_W(5), A64_W(0), 31);
	a64_lsl_imm(m, A64_X(6), A64_X(5), 63);
	a64_bind(m, &a_done);
	a64_fmov(m, A64_D(0), A64_X(6));

	/* b -> d1 */
	a64_ubfx(m, A64_W(4), A64_W(2), 23, 8);
	a64_cbz(m, A64_W(4), &b_zero);
	a64_add_imm(m, A64_W(4), A64_W(4), 896);
	a64_lsl_imm(m, A64_X(4), A64_X(4), 52);
	a64_and_imm(m, A64_W(6), A64_W(2), 0x7fffff);
	a64_lsl_imm(m, A64_X(6), A64_X(6), 29);
	a64_orr(m, A64_X(6), A64_X(6), A64_X(4));
	a64_lsr_imm(m, A64_W(5), A64_W(2), 31);
	a64_lsl_imm(m, A64_X(5), A64_X(5), 63);
	a64_orr(m, A64_X(6), A64_X(6), A64_X(5));
	a64_b(m, &b_done);
	a64_bind(m, &b_zero);
	a64_lsr_imm(m, A64_W(5), A64_W(2), 31);
	a64_lsl_imm(m, A64_X(6), A64_X(5), 63);
	a64_bind(m, &b_done);
	a64_fmov(m, A64_D(1), A64_X(6));

	if (issub)
		a64_fsub(m, A64_D(0), A64_D(0), A64_D(1));
	else
		a64_fadd(m, A64_D(0), A64_D(0), A64_D(1));

	/* chop-pack to PS2 single */
	a64_fmov(m, A64_X(6), A64_D(0));
	a64_and_imm(m, A64_X(7), A64_X(6), 0x7fffffffffffffffull);
	a64_lsr_imm(m, A64_X(5), A64_X(6), 63);
	a64_lsl_imm(m, A64_W(5), A64_W(5), 31); /* sign << 31 */
	a64_cbz(m, A64_X(7), &zero_res); /* exact zero */
	a64_lsr_imm(m, A64_X(4), A64_X(6), 52);
	a64_and_imm(m, A64_W(4), A64_W(4), 0x7ff);
	a64_sub_imm(m, A64_W(4), A64_W(4), 896); /* PS2 exponent */
	a64_cmp_imm(m, A64_W(4), 255);
	a64_b_cond(m, &of, A64_GT);
	a64_cmp_imm(m, A64_W(4), 1);
	a64_b_cond(m, &uf, A64_LT);
	a64_lsr_imm(m, A64_X(6), A64_X(6), 29);
	a64_and_imm(m, A64_W(6), A64_W(6), 0x7fffff);
	a64_orr(m, A64_W(0), A64_W(5), A64_W(6));
	a64_orr_shift(m, A64_W(0), A64_W(0), A64_W(4), A64_LSL, 23);
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252)); /* clear O, clear U */
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x8000);
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x4000);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_b(m, &done);

	a64_bind(m, &zero_res);
	a64_mov(m, A64_W(0), A64_W(5));
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x8000);
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x4000);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_b(m, &done);

	a64_bind(m, &of);
	a64_orr_imm(m, A64_W(0), A64_W(5), 0x7fffffff); /* true PS2 MAX, exponent 255 */
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x8000);
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x10);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_b(m, &done);

	a64_bind(m, &uf);
	a64_mov(m, A64_W(0), A64_W(5));
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x4000);
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x8);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));

	a64_bind(m, &done);
	a64_str(m, A64_W(0), a64_mem_off(xfbase, dst_off));
}

static void EmitFpuAddSubExact(a64_emit* m, a64r xfbase, bool issub, u32 dst_off, u32 fs, u32 ft)
{
	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4)); /* a */
	a64_ldr(m, A64_W(2), a64_mem_off(xfbase, ft * 4)); /* b */
	EmitFpuAddSubExactCore(m, xfbase, issub, dst_off);
}

/* funct 0x1c MADD.S / 0x1d MSUB.S and, below, 0x1e MADDA.S / 0x1f
 * MSUBA.S: the model's fused chain (ps2f_madd/ps2f_msub). The product is
 * the exact multiply (EmitFpuMulCore); ACC enters raw and the accumulate
 * runs the exact double pipeline, which handles denormals and exponent
 * 255 the way the model does. An overflowing product decides the result
 * instead, as the model's exception ladder has it. There is no fused
 * multiply-add on the EE: the product is truncated to a single first. */
static void EmitFpuMaddCommon(a64_emit* m, a64r xfbase, u32 dst_off, u32 fs, u32 ft, bool sub, u32 insn, void (*model)(void))
{
	a64_label slow = A64_LABEL_INIT, of = A64_LABEL_INIT, done = A64_LABEL_INIT;

	/* the exact product (ps2f_mul); its underflow is a signed zero the
	 * accumulate takes as is (ps2f_mac_finish looks at its overflow only) */
	EmitFpuMulCore(m, xfbase, fs, ft, &slow, &of, NULL);
	a64_mov(m, A64_W(2), A64_W(3));
	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, kFpuAcc)); /* raw ACC: the core handles it */
	EmitFpuAddSubExactCore(m, xfbase, sub, dst_off);
	a64_b(m, &done);

	/* An overflowing product decides the result (ps2f_mac_finish): MAX
	 * 0x7fffffff or MIN 0xffffffff, toward the sign it pushes ACC, with
	 * O|SO. w3 is the product's sign. */
	a64_bind(m, &of);
	if (sub)
		a64_eor_imm(m, A64_W(3), A64_W(3), 0x80000000);
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x7fffffff);
	a64_ldr(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(5), A64_W(5), 0x8000); /* O */
	a64_orr_imm(m, A64_W(5), A64_W(5), 0x10);   /* SO */
	a64_str(m, A64_W(5), a64_mem_off(xfbase, 252));
	a64_str(m, A64_W(3), a64_mem_off(xfbase, dst_off));
	a64_b(m, &done);

	a64_bind(m, &slow);
	EmitFpuInterpCall(m, insn, model);

	a64_bind(m, &done);
}

static void EmitFpuMaddS(a64_emit* m, a64r xfbase, u32 fd, u32 fs, u32 ft, bool sub, u32 insn)
{
	EmitFpuMaddCommon(m, xfbase, fd * 4, fs, ft, sub, insn, sub ? intMSUB_S : intMADD_S);
}

/* funct 0x1e MADDA.S / 0x1f MSUBA.S. The old interpreter read raw ACC
 * and the raw IEEE product here, unlike MADD - that asymmetry died when
 * the interpreter moved to the soft model, where the A forms are the
 * same fused chain with the accumulator as destination. */
static void EmitFpuMaddaS(a64_emit* m, a64r xfbase, u32 fs, u32 ft, bool sub, u32 insn)
{
	EmitFpuMaddCommon(m, xfbase, kFpuAcc, fs, ft, sub, insn, sub ? intMSUBA_S : intMADDA_S);
}

/* checkOverflow(wd,0) + checkUnderflow(wd,0): DIV.S/SQRT.S/RSQRT.S pass
 * cFlagsToSet=0 to both checks (pcsx2/FPU.c), so the raw result bits get
 * value-clamped exactly like EmitFpuOverflowUnderflow but FCR31 is NEVER
 * touched (neither set nor cleared) -- a real ground-truth quirk, not an
 * oversight, so no fbase param here. */
static INLINE void EmitFpuClampOutValueOnly(a64_emit* m, a64r wd)
{
	a64_label overflow = A64_LABEL_INIT, done = A64_LABEL_INIT;
	a64_and_imm(m, A64_W(2), wd, 0x7fffffff);
	a64_cmp_imm(m, A64_W(2), 0x7f800000);
	a64_b_cond(m, &overflow, A64_EQ);
	a64_and_imm(m, A64_W(2), wd, 0x7f800000);
	a64_cbnz(m, A64_W(2), &done);
	a64_and_imm(m, A64_W(2), wd, 0x7fffff);
	a64_cbz(m, A64_W(2), &done);
	a64_and_imm(m, wd, wd, 0x80000000);
	a64_b(m, &done);
	a64_bind(m, &overflow);
	a64_and_imm(m, A64_W(3), wd, 0x80000000);
	a64_orr_imm(m, wd, A64_W(3), 0x7f7fffff);
	a64_bind(m, &done);
}

/* funct 0x03 DIV.S: checkDivideByZero(fd, Ft, Fs, D|SD, I|SI) first -- if Ft's
 * raw exponent field is 0 (zero/denormal): set D|SD, or I|SI instead if Fs's
 * exponent field is ALSO 0 (0/0); fd = sign(Ft^Fs) | posFmax; EARLY RETURN, no
 * overflow/underflow check at all. Otherwise fd = fpuDouble(Fs)/fpuDouble(Ft),
 * then checkOverflow(0)/checkUnderflow(0) (value-clamp only, no flags). */
static void EmitDivS(a64_emit* m, a64r xfbase, u32 fd, u32 fs, u32 ft)
{
	a64_label divByZero = A64_LABEL_INIT, done = A64_LABEL_INIT;

	a64_ldr(m, A64_W(5), a64_mem_off(xfbase, ft * 4)); /* raw Ft: divisor sign + zero-check */
	a64_and_imm(m, A64_W(2), A64_W(5), 0x7f800000);
	a64_cbz(m, A64_W(2), &divByZero);

	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4));
	EmitFpuClampBits(m, A64_W(0), A64_W(4));
	a64_fmov(m, A64_S(0), A64_W(0));
	a64_mov(m, A64_W(0), A64_W(5));
	EmitFpuClampBits(m, A64_W(0), A64_W(4));
	a64_fmov(m, A64_S(1), A64_W(0));
	a64_fdiv(m, A64_S(0), A64_S(0), A64_S(1));
	a64_fmov(m, A64_W(0), A64_S(0));
	EmitFpuClampOutValueOnly(m, A64_W(0));
	a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));
	a64_b(m, &done);

	a64_bind(m, &divByZero);
	{
		a64_label zeroFs = A64_LABEL_INIT, flagsDone = A64_LABEL_INIT;
		a64_ldr(m, A64_W(6), a64_mem_off(xfbase, fs * 4)); /* raw Fs: 0/0 check + result sign */
		a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
		a64_and_imm(m, A64_W(2), A64_W(6), 0x7f800000);
		a64_cbz(m, A64_W(2), &zeroFs);
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x10000); /* D */
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x20); /* SD */
		a64_b(m, &flagsDone);
		a64_bind(m, &zeroFs);
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x20000); /* I */
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x40); /* SI */
		a64_bind(m, &flagsDone);
		a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
		a64_eor(m, A64_W(0), A64_W(5), A64_W(6));
		a64_and_imm(m, A64_W(0), A64_W(0), 0x80000000);
		a64_orr_imm(m, A64_W(0), A64_W(0), 0x7f7fffff);
		a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));
	}

	a64_bind(m, &done);
}

/* funct 0x04 SQRT.S: single operand in the Ft field (not Fs -- matches the
 * x86 recompiler's XMMINFO_READT, a real EE quirk vs standard MIPS unary
 * COP1 encoding). Unconditionally clears I|D, then: Ft exponent-field==0 ->
 * fd = +0, and I|SI if Ft is -0 (the console's +0 for sqrt(-0); PCSX2/pcsx2
 * 6d05c7e); Ft negative -> sets I|SI,
 * fd = +sqrt(|fpuDouble(Ft)|) (positive magnitude only -- sqrt of a negative
 * does NOT reapply the sign); Ft positive -> fd = sqrt(fpuDouble(Ft)). No
 * overflow/underflow clamp at all in any path (ground truth has none). */
static void EmitSqrtS(a64_emit* m, a64r xfbase, u32 fd, u32 ft)
{
	a64_label isZero = A64_LABEL_INIT, isNeg = A64_LABEL_INIT, done = A64_LABEL_INIT;

	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x30000); /* clear I|D unconditionally */
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));

	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, ft * 4));
	a64_and_imm(m, A64_W(2), A64_W(0), 0x7f800000);
	a64_cbz(m, A64_W(2), &isZero);
	a64_tst_imm(m, A64_W(0), 0x80000000);
	a64_b_cond(m, &isNeg, A64_NE);

	/* positive, nonzero-exp */
	EmitFpuClampBits(m, A64_W(0), A64_W(4));
	a64_fmov(m, A64_S(0), A64_W(0));
	a64_fsqrt(m, A64_S(0), A64_S(0));
	a64_fmov(m, A64_W(0), A64_S(0));
	a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));
	a64_b(m, &done);

	a64_bind(m, &isNeg);
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x20000); /* I */
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x40); /* SI */
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	EmitFpuClampBits(m, A64_W(0), A64_W(4));
	a64_and_imm(m, A64_W(0), A64_W(0), 0x7fffffff); /* fabs */
	a64_fmov(m, A64_S(0), A64_W(0));
	a64_fsqrt(m, A64_S(0), A64_S(0));
	a64_fmov(m, A64_W(0), A64_S(0));
	a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));
	a64_b(m, &done);

	a64_bind(m, &isZero);
	{
		a64_label pos = A64_LABEL_INIT;
		a64_tbz(m, A64_W(0), 31, &pos);
		a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x20000); /* I */
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x40); /* SI */
		a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
		a64_bind(m, &pos);
	}
	a64_mov_imm(m, A64_W(0), 0); /* +0 */
	a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));

	a64_bind(m, &done);
}

/* funct 0x16 RSQRT.S: fd = Fs / rsqrt-source(Ft). Unconditionally clears D|I,
 * then: Ft exponent-field==0 -> I|SI if Ft is -0, then I|SI for 0/0 (Fs
 * exponent 0 too) or D|SD for x/0, fd = sign(Fs) | posFmax, as the console
 * signs it (PCSX2/pcsx2 6d05c7e; this took Ft's sign and set D for 0/0),
 * EARLY RETURN (no overflow/underflow).
 * Ft negative -> sets I|SI, divisor = fpuDouble(sqrt(|fpuDouble(Ft)|)) (the
 * sqrt RESULT is re-clamped through fpuDouble before dividing). Ft positive
 * -> divisor = sqrt(fpuDouble(Ft)) (sqrt result NOT re-clamped -- another
 * real asymmetry vs the negative path; replicate both exactly, do not
 * "simplify" to match). Both non-early-return paths fall through to
 * checkOverflow(0)/checkUnderflow(0) (value-clamp only, no flags). */
static void EmitRsqrtS(a64_emit* m, a64r xfbase, u32 fd, u32 fs, u32 ft)
{
	a64_label isZero = A64_LABEL_INIT, isNeg = A64_LABEL_INIT, compute = A64_LABEL_INIT, done = A64_LABEL_INIT;

	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(3), A64_W(3), 0x30000); /* clear D|I unconditionally */
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));

	a64_ldr(m, A64_W(5), a64_mem_off(xfbase, ft * 4)); /* raw Ft */
	a64_and_imm(m, A64_W(2), A64_W(5), 0x7f800000);
	a64_cbz(m, A64_W(2), &isZero);
	a64_tst_imm(m, A64_W(5), 0x80000000);
	a64_b_cond(m, &isNeg, A64_NE);

	/* positive, nonzero-exp: s1 = sqrt(fpuDouble(Ft)), NOT re-clamped */
	a64_mov(m, A64_W(0), A64_W(5));
	EmitFpuClampBits(m, A64_W(0), A64_W(4));
	a64_fmov(m, A64_S(1), A64_W(0));
	a64_fsqrt(m, A64_S(1), A64_S(1));
	a64_b(m, &compute);

	a64_bind(m, &isNeg);
	a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x20000); /* I */
	a64_orr_imm(m, A64_W(3), A64_W(3), 0x40); /* SI */
	a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	a64_mov(m, A64_W(0), A64_W(5));
	EmitFpuClampBits(m, A64_W(0), A64_W(4));
	a64_and_imm(m, A64_W(0), A64_W(0), 0x7fffffff); /* fabs */
	a64_fmov(m, A64_S(1), A64_W(0));
	a64_fsqrt(m, A64_S(1), A64_S(1));
	a64_fmov(m, A64_W(0), A64_S(1));
	EmitFpuClampBits(m, A64_W(0), A64_W(4)); /* re-clamp temp.UL before dividing */
	a64_fmov(m, A64_S(1), A64_W(0));
	a64_b(m, &compute);

	a64_bind(m, &compute);
	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4));
	EmitFpuClampBits(m, A64_W(0), A64_W(4));
	a64_fmov(m, A64_S(0), A64_W(0));
	a64_fdiv(m, A64_S(0), A64_S(0), A64_S(1));
	a64_fmov(m, A64_W(0), A64_S(0));
	EmitFpuClampOutValueOnly(m, A64_W(0));
	a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));
	a64_b(m, &done);

	a64_bind(m, &isZero);
	{
		a64_label pos = A64_LABEL_INIT, xdiv0 = A64_LABEL_INIT, flagged = A64_LABEL_INIT;
		a64_ldr(m, A64_W(3), a64_mem_off(xfbase, 252));
		a64_tbz(m, A64_W(5), 31, &pos);
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x20000); /* I: -0 */
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x40); /* SI */
		a64_bind(m, &pos);
		a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4)); /* raw Fs */
		a64_and_imm(m, A64_W(2), A64_W(0), 0x7f800000);
		a64_cbnz(m, A64_W(2), &xdiv0);
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x20000); /* I: 0/0 */
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x40); /* SI */
		a64_b(m, &flagged);
		a64_bind(m, &xdiv0);
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x10000); /* D: x/0 */
		a64_orr_imm(m, A64_W(3), A64_W(3), 0x20); /* SD */
		a64_bind(m, &flagged);
		a64_str(m, A64_W(3), a64_mem_off(xfbase, 252));
	}
	a64_and_imm(m, A64_W(0), A64_W(0), 0x80000000); /* Fs's sign */
	a64_orr_imm(m, A64_W(0), A64_W(0), 0x7f7fffff);
	a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));

	a64_bind(m, &done);
}

/* funct 0x24 CVT.W.S: if the exponent field of the RAW single (no fpuDouble
 * clamp!) is <= 0x4E800000, fd = (s32)Fs.f (C cast = truncate toward zero,
 * exactly Fcvtzs); else out-of-range: positive -> 0x7fffffff, negative ->
 * 0x80000000. Denormals/zero have exp 0 -> in-range -> truncate to 0. */
static void EmitCvtW(a64_emit* m, a64r xfbase, u32 fd, u32 fs)
{
	a64_label outOfRange = A64_LABEL_INIT, done = A64_LABEL_INIT;
	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4));
	a64_and_imm(m, A64_W(2), A64_W(0), 0x7f800000);
	a64_mov_imm(m, A64_W(3), 0x4E800000);
	a64_cmp(m, A64_W(2), A64_W(3));
	a64_b_cond(m, &outOfRange, A64_HI);
	a64_fmov(m, A64_S(0), A64_W(0));
	a64_fcvtzs(m, A64_W(2), A64_S(0));
	a64_str(m, A64_W(2), a64_mem_off(xfbase, fd * 4));
	a64_b(m, &done);
	a64_bind(m, &outOfRange);
	a64_mov_imm(m, A64_W(2), 0x7fffffff);
	a64_mov_imm(m, A64_W(3), 0x80000000);
	a64_tst_imm(m, A64_W(0), 0x80000000);
	a64_csel(m, A64_W(2), A64_W(3), A64_W(2), A64_NE);
	a64_str(m, A64_W(2), a64_mem_off(xfbase, fd * 4));
	a64_bind(m, &done);
}

/* rs=0x14 (W format) funct 0x20 CVT.S.W: fd = Fs.SL as a single,
 * truncated like every EE FPU result (the interpreter's cvt_s_w; x86
 * gets it from its round-to-zero MXCSR). EE blocks here run under the
 * host's round-to-nearest FPCR, so the int goes to a double, which holds
 * it exactly, and the double's bits are cut down to a single: the
 * mantissa's top 23 bits, the exponent rebiased (1023 - 127 = 896), the
 * sign moved down. Zero keeps its zero. No flags, no clamps: an int32
 * never makes a denormal or exponent 255. */
static void EmitCvtS(a64_emit* m, a64r xfbase, u32 fd, u32 fs)
{
	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4));
	a64_cmp_imm(m, A64_W(0), 0);
	a64_scvtf(m, A64_D(0), A64_W(0));
	a64_fmov(m, A64_X(2), A64_D(0));
	a64_lsr_imm(m, A64_X(3), A64_X(2), 29);        /* sign 34, exp 33..23, mant 22..0 */
	a64_mov_imm(m, A64_X(0), (u64)896 << 23);
	a64_sub(m, A64_X(3), A64_X(3), A64_X(0));      /* exp now fits 30..23 */
	a64_lsr_imm(m, A64_X(2), A64_X(2), 32);
	a64_and_imm(m, A64_W(2), A64_W(2), 0x80000000u);
	a64_orr(m, A64_W(3), A64_W(3), A64_W(2));
	a64_csel(m, A64_W(3), A64_W(3), A64_WZR, A64_NE);
	a64_str(m, A64_W(3), a64_mem_off(xfbase, fd * 4));
}

/* funct 0x30 C.F / 0x32 C.EQ / 0x34 C.LT / 0x36 C.LE: the compares are
 * the interpreter's fpuCompareFull total order - flush denormals to
 * zero, fold the non-sign bits of negatives, then one signed integer
 * compare - so no clamps and no host FP. The clamped Fcmp this
 * replaces collapsed distinct same-signed exponent-255 values, which
 * are ordinary numbers to the PS2, onto one clamp value and misordered
 * them. C.F unconditionally clears the C flag (0x00800000). */
static void EmitFpuCmpS(a64_emit* m, a64r xfbase, u32 funct, u32 fs, u32 ft)
{
	if (funct == 0x30) /* C.F: clear C only */
	{
		a64_ldr(m, A64_W(2), a64_mem_off(xfbase, 252));
		a64_bic_imm(m, A64_W(2), A64_W(2), 0x00800000);
		a64_str(m, A64_W(2), a64_mem_off(xfbase, 252));
		return;
	}
	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4));
	a64_ldr(m, A64_W(2), a64_mem_off(xfbase, ft * 4));
	/* flush denormals: exponent field zero -> +0 */
	a64_tst_imm(m, A64_W(0), 0x7f800000);
	a64_csel(m, A64_W(0), A64_WZR, A64_W(0), A64_EQ);
	a64_tst_imm(m, A64_W(2), 0x7f800000);
	a64_csel(m, A64_W(2), A64_WZR, A64_W(2), A64_EQ);
	/* sign-fold onto two's-complement order */
	a64_asr_imm(m, A64_W(4), A64_W(0), 31);
	a64_lsr_imm(m, A64_W(4), A64_W(4), 1);
	a64_eor(m, A64_W(0), A64_W(0), A64_W(4));
	a64_asr_imm(m, A64_W(4), A64_W(2), 31);
	a64_lsr_imm(m, A64_W(4), A64_W(4), 1);
	a64_eor(m, A64_W(2), A64_W(2), A64_W(4));
	a64_cmp(m, A64_W(0), A64_W(2));
	a64_cset(m, A64_W(0), funct == 0x32 ? A64_EQ : (funct == 0x34 ? A64_LT : A64_LE));
	a64_ldr(m, A64_W(2), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(2), A64_W(2), 0x00800000);
	a64_orr_shift(m, A64_W(2), A64_W(2), A64_W(0), A64_LSL, 23);
	a64_str(m, A64_W(2), a64_mem_off(xfbase, 252));
}

/* funct 0x28 MAX.S / 0x29 MIN.S: pure signed-int32 comparison on the raw
 * bits (pcsx2/FPU.c fp_max/fp_min) -- NOT a float compare: no fpuDouble
 * clamp, no overflow/underflow. Two negative operands invert the natural
 * signed-int order vs float magnitude, hence the bothNeg swap. Clears O|U
 * (same bits ABS_S/NEG_S clear). NOTE: xfbase is x1, so w1 must NOT be
 * used as a value register here -- the C.24 crash was exactly that
 * (`Ldr(w1, [x1, ...])` zeroed the base, sending the result store to
 * ~NULL); values live in w0/w2..w5 instead. */
static void EmitMaxMinS(a64_emit* m, a64r xfbase, u32 fd, u32 fs, u32 ft, bool isMax)
{
	a64_ldr(m, A64_W(0), a64_mem_off(xfbase, fs * 4));
	a64_ldr(m, A64_W(2), a64_mem_off(xfbase, ft * 4));
	a64_cmp(m, A64_W(0), A64_W(2)); /* signed s32 compare */
	a64_csel(m, A64_W(3), A64_W(0), A64_W(2), A64_GT); /* w3 = max(fs,ft) */
	a64_csel(m, A64_W(4), A64_W(0), A64_W(2), A64_LT); /* w4 = min(fs,ft) */
	a64_and(m, A64_W(5), A64_W(0), A64_W(2));
	a64_tst_imm(m, A64_W(5), 0x80000000); /* both negative? */
	if (isMax) a64_csel(m, A64_W(0), A64_W(4), A64_W(3), A64_NE); /* bothNeg -> min, else -> max */
	else       a64_csel(m, A64_W(0), A64_W(3), A64_W(4), A64_NE); /* bothNeg -> max, else -> min */
	a64_str(m, A64_W(0), a64_mem_off(xfbase, fd * 4));
	a64_ldr(m, A64_W(2), a64_mem_off(xfbase, 252));
	a64_bic_imm(m, A64_W(2), A64_W(2), 0xC000); /* clear O|U */
	a64_str(m, A64_W(2), a64_mem_off(xfbase, 252));
}

/* fpuRegisters layout: FPRreg fpr[32] (4 bytes each) at offset 0; u32 fprc[32]
 * at offset 128 -> FCR31 (the status/cause reg) at offset 128 + 31*4 = 252. */
static void EmitCop1Reg(a64_emit* m, a64r gpr, u32 insn)
{
	u32 ft;
	const u32 rs    = (insn >> 21) & 31;
	const u32 rt    = (insn >> 16) & 31; /* GPR for MFC1/MTC1 */
	const u32 fs    = (insn >> 11) & 31;
	const u32 fd    = (insn >>  6) & 31;
	const u32 funct = insn & 0x3f;
	const uint64_t fbase = ((uint64_t)(&fpuRegs));

	if (rs == 0x00) /* MFC1 rt, fs : GPR[rt] = sign_extend_32_to_64(fpr[fs].UL) */
	{
		if (rt) { a64_mov_imm(m, A64_X(1), fbase); a64_ldr(m, A64_W(0), a64_mem_off(A64_X(1), fs * 4)); a64_sxtw(m, A64_X(0), A64_W(0)); StoreGpr(m, A64_X(0), gpr, rt); }
		return;
	}
	if (rs == 0x04) /* MTC1 rt, fs : fpr[fs].UL = GPR[rt].UL[0] */
	{
		a64_mov_imm(m, A64_X(1), fbase); LoadGpr(m, A64_X(0), gpr, rt); a64_str(m, A64_W(0), a64_mem_off(A64_X(1), fs * 4));
		return;
	}
	/* C.65: the control-register moves. fs is a compile-time constant, so
	 * CFC1 specializes to one of two loads, and a CTC1 to any register but
	 * FCR31 is a nop. fprc[31] sits at fpuRegs byte offset 252 (fpr[32]
	 * first, 4 bytes each) and fprc[0] at 128 -- same base as the BC1 test.
	 *
	 * Only FCR0 and FCR31 exist and the hardware decodes one bit of the
	 * register number, so 0-15 read as FCR0 and 16-31 as FCR31. FCR31 reads
	 * drop the always-zero bits and set the always-one ones. This used to
	 * mirror FPU.c's interpreter, which returned a literal 0x2E00 for
	 * FCR0, zero for everything but 0 and 31, and an unmasked FCR31 -- all
	 * three wrong against ps2autotests tests/cpu/ee_fpu/fcr.expected, which
	 * prints the whole file after reset. FPU.c is fixed; this follows it
	 * so the three engines agree. */
	if (rs == 0x02) /* CFC1 rt, fs */
	{
		if (rt)
		{
			a64_mov_imm(m, A64_X(1), fbase);
			if (fs & 0x10)
			{
				a64_ldr(m, A64_W(0), a64_mem_off(A64_X(1), 252));
				a64_and_imm(m, A64_W(0), A64_W(0), 0x0083c078);
				a64_orr_imm(m, A64_W(0), A64_W(0), 0x01000001);
				a64_sxtw(m, A64_X(0), A64_W(0));
			}
			else
			{
				a64_ldr(m, A64_W(0), a64_mem_off(A64_X(1), 128));
				a64_sxtw(m, A64_X(0), A64_W(0));
			}
			StoreGpr(m, A64_X(0), gpr, rt);
		}
		return;
	}
	if (rs == 0x06) /* CTC1 rt, fs : only FCR31 is writable */
	{
		if (fs == 31) { a64_mov_imm(m, A64_X(1), fbase); LoadGpr(m, A64_X(0), gpr, rt); a64_str(m, A64_W(0), a64_mem_off(A64_X(1), 252)); }
		return;
	}
	if (rs == 0x14) /* W format: CVT.S.W only */
	{
		a64_mov_imm(m, A64_X(1), fbase);
		EmitCvtS(m, A64_X(1), fd, fs);
		return;
	}
	/* rs == 0x10 single-precision ops */
	ft = (insn >> 16) & 31;
	a64_mov_imm(m, A64_X(1), fbase);
	if (funct == 0x00 || funct == 0x01 || funct == 0x02) /* ADD.S/SUB.S/MUL.S */
	{
		if (funct <= 1)
			EmitFpuAddSubExact(m, A64_X(1), funct == 1, fd * 4, fs, ft);
		else
			EmitFpuMulExact(m, A64_X(1), fd * 4, fs, ft, insn, intMUL_S);
		return;
	}
	if (funct == 0x18 || funct == 0x19 || funct == 0x1a) /* ADDA.S/SUBA.S/MULA.S */
	{
		if ((funct & 3) <= 1)
			EmitFpuAddSubExact(m, A64_X(1), (funct & 3) == 1, kFpuAcc, fs, ft);
		else
			EmitFpuMulExact(m, A64_X(1), kFpuAcc, fs, ft, insn, intMULA_S);
		return;
	}
	/* DIV.S, SQRT.S and RSQRT.S under the accurate FPU option: the
	 * model's result and flags (issue #197's console captures differ
	 * from the host's by an ulp at times); rare ops, so the
	 * interpreter's. */
	if ((funct == 0x03 || funct == 0x04 || funct == 0x16) && CHECK_FPU_ACC_ARITH)
	{
		EmitFpuInterpCall(m, insn, funct == 0x03 ? intDIV_S
			: funct == 0x04 ? intSQRT_S : intRSQRT_S);
		return;
	}
	if (funct == 0x03) { EmitDivS(m, A64_X(1), fd, fs, ft); return; } /* DIV.S */
	if (funct == 0x04) { EmitSqrtS(m, A64_X(1), fd, ft); return; } /* SQRT.S (source is Ft, not Fs) */
	if (funct == 0x16) { EmitRsqrtS(m, A64_X(1), fd, fs, ft); return; } /* RSQRT.S */
	if (funct == 0x1c) { EmitFpuMaddS(m, A64_X(1), fd, fs, ft, false, insn); return; } /* MADD.S */
	if (funct == 0x1d) { EmitFpuMaddS(m, A64_X(1), fd, fs, ft, true, insn); return; } /* MSUB.S */
	if (funct == 0x1e) { EmitFpuMaddaS(m, A64_X(1), fs, ft, false, insn); return; } /* MADDA.S */
	if (funct == 0x1f) { EmitFpuMaddaS(m, A64_X(1), fs, ft, true, insn); return; } /* MSUBA.S */
	if (funct == 0x24) { EmitCvtW(m, A64_X(1), fd, fs); return; } /* CVT.W.S */
	if (funct == 0x28) { EmitMaxMinS(m, A64_X(1), fd, fs, ft, true); return; } /* MAX.S */
	if (funct == 0x29) { EmitMaxMinS(m, A64_X(1), fd, fs, ft, false); return; } /* MIN.S */
	if (funct == 0x30 || funct == 0x32 || funct == 0x34 || funct == 0x36) /* C.F/C.EQ/C.LT/C.LE */
	{
		EmitFpuCmpS(m, A64_X(1), funct, fs, ft);
		return;
	}
	a64_ldr(m, A64_W(0), a64_mem_off(A64_X(1), fs * 4));
	if (funct == 0x06) { a64_str(m, A64_W(0), a64_mem_off(A64_X(1), fd * 4)); return; } /* MOV.S */
	if (funct == 0x05) a64_and_imm(m, A64_W(0), A64_W(0), 0x7fffffff); /* ABS.S */
	else               a64_eor_imm(m, A64_W(0), A64_W(0), 0x80000000); /* NEG.S */
	a64_str(m, A64_W(0), a64_mem_off(A64_X(1), fd * 4));
	/* clear the O|U cause flags in FCR31 (ABS.S/NEG.S do clearFPUFlags(O|U)) */
	a64_ldr(m, A64_W(0), a64_mem_off(A64_X(1), 252));
	a64_bic_imm(m, A64_W(0), A64_W(0), 0xC000);
	a64_str(m, A64_W(0), a64_mem_off(A64_X(1), 252));
}

/* ---- MMI (opcode 0x1C): 128-bit parallel integer ops -> ARM NEON ----
 * The EE GPRs are 128 bits; MMI does packed byte/half/word arithmetic over the
 * whole register, which maps 1:1 onto AArch64 NEON Q-registers. We translate
 * only the bit-exact, side-effect-free ops (parallel add/sub incl. saturating,
 * logical, signed compares, signed max/min, the EXTL/EXTU interleaves, the
 * immediate shifts, the PPAC* even-element packs and PCPYLD/PCPYUD). PMFHL/
 * PMTHL, the HI/LO multiply-divide ops, variable shifts, PMADD, the remaining
 * shuffles (PINTH/PEXEH/PREVH/PCPYH...), etc. stay with the interpreter. */
enum { M_ADD, M_SUB, M_SQADD, M_UQADD, M_SQSUB, M_UQSUB, M_AND, M_ORR, M_EOR,
       M_NOR, M_CMGT, M_CMEQ, M_SMAX, M_SMIN, M_ZIP1, M_ZIP2,
       M_SLLI, M_SRLI, M_SRAI, /* immediate shifts (fmt 1=.8H sa&0xf, 2=.4S sa) */
       M_PACK, /* PPACB/H/W: even elements, rt -> low, rs -> high */
       M_CPYLD, M_CPYUD, /* PCPYLD/PCPYUD (64-bit lane zips) */
       M_REVH }; /* PREVH: reverse the halfwords within each 64-bit half */

/* Decode an MMI instruction to (action, lane fmt: 0=16B,1=8H,2=4S). Returns the
 * action or -1 if not natively supported. funct selects the sub-class
 * (MMI0=0x08, MMI1=0x28, MMI2=0x09, MMI3=0x29); (insn>>6)&0x1f the op. */
static int MmiAction(u32 insn, int* fmt)
{
	const u32 funct = insn & 0x3f;
	const u32 sub   = (insn >> 6) & 0x1f;
	switch (funct)
	{
		/* top-level MMI functs: immediate shifts (sub = shift amount) */
		case 0x34: *fmt = 1; return M_SLLI; /* PSLLH */
		case 0x36: *fmt = 1; return M_SRLI; /* PSRLH */
		case 0x37: *fmt = 1; return M_SRAI; /* PSRAH */
		case 0x3c: *fmt = 2; return M_SLLI; /* PSLLW */
		case 0x3e: *fmt = 2; return M_SRLI; /* PSRLW */
		case 0x3f: *fmt = 2; return M_SRAI; /* PSRAW */
		case 0x08: /* MMI0 */
			switch (sub)
			{
				case 0x00: *fmt = 2; return M_ADD; /* PADDW */
				case 0x01: *fmt = 2; return M_SUB; /* PSUBW */
				case 0x02: *fmt = 2; return M_CMGT; /* PCGTW */
				case 0x03: *fmt = 2; return M_SMAX; /* PMAXW */
				case 0x04: *fmt = 1; return M_ADD; /* PADDH */
				case 0x05: *fmt = 1; return M_SUB; /* PSUBH */
				case 0x06: *fmt = 1; return M_CMGT; /* PCGTH */
				case 0x07: *fmt = 1; return M_SMAX; /* PMAXH */
				case 0x08: *fmt = 0; return M_ADD; /* PADDB */
				case 0x09: *fmt = 0; return M_SUB; /* PSUBB */
				case 0x0a: *fmt = 0; return M_CMGT; /* PCGTB */
				case 0x10: *fmt = 2; return M_SQADD; /* PADDSW */
				case 0x11: *fmt = 2; return M_SQSUB; /* PSUBSW */
				case 0x12: *fmt = 2; return M_ZIP1; /* PEXTLW */
				case 0x13: *fmt = 2; return M_PACK; /* PPACW */
				case 0x14: *fmt = 1; return M_SQADD; /* PADDSH */
				case 0x15: *fmt = 1; return M_SQSUB; /* PSUBSH */
				case 0x16: *fmt = 1; return M_ZIP1; /* PEXTLH */
				case 0x17: *fmt = 1; return M_PACK; /* PPACH */
				case 0x18: *fmt = 0; return M_SQADD; /* PADDSB */
				case 0x19: *fmt = 0; return M_SQSUB; /* PSUBSB */
				case 0x1a: *fmt = 0; return M_ZIP1; /* PEXTLB */
				case 0x1b: *fmt = 0; return M_PACK; /* PPACB */
			}
			return -1;
		case 0x28: /* MMI1 */
			switch (sub)
			{
				case 0x02: *fmt = 2; return M_CMEQ; /* PCEQW */
				case 0x03: *fmt = 2; return M_SMIN; /* PMINW */
				case 0x06: *fmt = 1; return M_CMEQ; /* PCEQH */
				case 0x07: *fmt = 1; return M_SMIN; /* PMINH */
				case 0x0a: *fmt = 0; return M_CMEQ; /* PCEQB */
				case 0x10: *fmt = 2; return M_UQADD; /* PADDUW */
				case 0x11: *fmt = 2; return M_UQSUB; /* PSUBUW */
				case 0x12: *fmt = 2; return M_ZIP2; /* PEXTUW */
				case 0x14: *fmt = 1; return M_UQADD; /* PADDUH */
				case 0x15: *fmt = 1; return M_UQSUB; /* PSUBUH */
				case 0x16: *fmt = 1; return M_ZIP2; /* PEXTUH */
				case 0x18: *fmt = 0; return M_UQADD; /* PADDUB */
				case 0x19: *fmt = 0; return M_UQSUB; /* PSUBUB */
				case 0x1a: *fmt = 0; return M_ZIP2; /* PEXTUB */
			}
			return -1;
		case 0x09: /* MMI2 */
			if (sub == 0x0e) { *fmt = 3; return M_CPYLD; } /* PCPYLD */
			if (sub == 0x12) { *fmt = 0; return M_AND; } /* PAND */
			if (sub == 0x13) { *fmt = 0; return M_EOR; } /* PXOR */
			if (sub == 0x1b) { *fmt = 1; return M_REVH; } /* PREVH (C.63) */
			return -1;
		case 0x29: /* MMI3 */
			if (sub == 0x0e) { *fmt = 3; return M_CPYUD; } /* PCPYUD */
			if (sub == 0x12) { *fmt = 0; return M_ORR; } /* POR */
			if (sub == 0x13) { *fmt = 0; return M_NOR; } /* PNOR */
			return -1;
	}
	return -1;
}

static bool MmiSupported(u32 insn) { int f; return MmiAction(insn, &f) >= 0; }

/* Load a full 128-bit GPR into a NEON Q-register (r0 reads as all-zero). */
static void LoadQ(a64_emit* m, a64r q, a64r gpr, u32 idx)
{
	if (idx == 0) a64_movi(m, a64_as(q, A64K_2D), (uint64_t)0);
	else          a64_ldr(m, q, a64_mem_off(gpr, idx * 16));
}

static void EmitMmi(a64_emit* m, a64r gpr, u32 insn)
{
	a64r d, n, o; /* n = rs(v1), o = rt(v2) */
	int shamt;
	int fmt;
	const int act = MmiAction(insn, &fmt);
	const u32 rd = (insn >> 11) & 31, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31;
	if (!rd) return; /* result discarded (r0 stays zero) */

	RcFlushReg(&s_rc, m, gpr, rs); /* 128-bit sources are read from memory */
	RcFlushReg(&s_rc, m, gpr, rt);
	LoadQ(m, A64_Q(1), gpr, rs); /* rs -> v1 */
	LoadQ(m, A64_Q(2), gpr, rt); /* rt -> v2 */
	switch (fmt)
	{
		case 0:  d = a64_as(A64_Q(0), A64K_16B); n = a64_as(A64_Q(1), A64K_16B); o = a64_as(A64_Q(2), A64K_16B); break;
		case 1:  d = a64_as(A64_Q(0), A64K_8H);  n = a64_as(A64_Q(1), A64K_8H);  o = a64_as(A64_Q(2), A64K_8H);  break;
		case 2:  d = a64_as(A64_Q(0), A64K_4S);  n = a64_as(A64_Q(1), A64K_4S);  o = a64_as(A64_Q(2), A64K_4S);  break;
		default: d = a64_as(A64_Q(0), A64K_2D);  n = a64_as(A64_Q(1), A64K_2D);  o = a64_as(A64_Q(2), A64K_2D);  break;
	}
	/* Immediate shift amount: PS*H uses sa & 0xf, PS*W the full 5-bit sa. */
	shamt = (int)((insn >> 6) & (fmt == 1 ? 0xf : 0x1f));
	switch (act)
	{
		case M_ADD:   a64_add(m, d, n, o);   break;
		case M_SUB:   a64_sub(m, d, n, o);   break;
		case M_SQADD: a64_sqadd(m, d, n, o); break;
		case M_UQADD: a64_uqadd(m, d, n, o); break;
		case M_SQSUB: a64_sqsub(m, d, n, o); break;
		case M_UQSUB: a64_uqsub(m, d, n, o); break;
		case M_AND:   a64_and(m, d, n, o);   break;
		case M_ORR:   a64_orr(m, d, n, o);   break;
		case M_EOR:   a64_eor(m, d, n, o);   break;
		case M_NOR:   a64_orr(m, d, n, o); a64_mvn(m, d, d); break;
		case M_CMGT:  a64_cmgt(m, d, n, o);  break;
		case M_CMEQ:  a64_cmeq(m, d, n, o);  break;
		case M_SMAX:  a64_smax(m, d, n, o);  break;
		case M_SMIN:  a64_smin(m, d, n, o);  break;
		case M_ZIP1:  a64_zip1(m, d, o, n);  break; /* PEXTL: interleave rt then rs */
		case M_ZIP2:  a64_zip2(m, d, o, n);  break; /* PEXTU */
		/* NEON USHR/SSHR immediates encode 1..lanebits only; shift 0 is a copy. */
		case M_SLLI:  a64_shl(m, d, o, shamt); break; /* PSLLH/PSLLW */
		case M_SRLI:  if (shamt) a64_ushr(m, d, o, shamt); else a64_mov(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B)); break; /* PSRLH/PSRLW */
		case M_SRAI:  if (shamt) a64_sshr(m, d, o, shamt); else a64_mov(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B)); break; /* PSRAH/PSRAW */
		case M_PACK:  a64_uzp1(m, d, o, n);  break; /* PPAC*: rt evens -> low, rs evens -> high */
		case M_CPYLD: a64_zip1(m, d, o, n);  break; /* PCPYLD: rd = {rt.UD[0], rs.UD[0]} */
		case M_CPYUD: a64_zip2(m, d, n, o);  break; /* PCPYUD: rd = {rs.UD[1], rt.UD[1]} */
		/* PREVH: rd.US[0..3] = rt.US[3..0], rd.US[4..7] = rt.US[7..4] -- exactly
		 * what REV64 does on a .8H view (reverse halfwords within each 64 bits). */
		case M_REVH:  a64_rev64(m, d, o);    break;
	}
	a64_str(m, A64_Q(0), a64_mem_off(gpr, rd * 16));
	RcInvalidate(&s_rc, rd); /* 128-bit write bypasses StoreGpr */
}

/* HI/LO live right after the 32 128-bit GPRs: HI at byte offset 32*16, LO
 * at 32*16+16. Both are full 128-bit (cpuRegisters: GPR_reg HI, LO). */
#define kHI (32 * 16)
#define kLO (kHI + 16)

/* C.79: the remaining EE MMI ops that actually break blocks in-race (GT3):
 * PPAC5 (per-word RGB1555 pack) and the full-128-bit HI/LO moves PMFHI/PMFLO
 * (rd <- HI/LO) and PMTHI/PMTLO (HI/LO <- rs). HI/LO are 128-bit and live at
 * kHI/kLO right after the 32 GPRs (see EmitMulDiv). All bit-exact, no side
 * effects. PMFHL/PMTHL stay with the interpreter -- they never fire in the
 * reference games, so a native path couldn't be golden-verified. */
enum { HL_NONE, HL_PMFHI, HL_PMFLO, HL_PMTHI, HL_PMTLO, HL_PPAC5 };
static int MmiHiLoAction(u32 insn)
{
	const u32 funct = insn & 0x3f, sub = (insn >> 6) & 0x1f;
	if (funct == 0x09) { if (sub == 0x08) return HL_PMFHI; if (sub == 0x09) return HL_PMFLO; } /* MMI2 */
	if (funct == 0x29) { if (sub == 0x08) return HL_PMTHI; if (sub == 0x09) return HL_PMTLO; } /* MMI3 */
	if (funct == 0x08 && sub == 0x1f) return HL_PPAC5; /* MMI0 */
	return HL_NONE;
}

/* Element permutes, the saturating absolutes, the variable word shifts,
 * PADSBH and PEXT5.
 *
 * The permutes are pure data movement: each destination element is one
 * source element, so they are emitted as word or halfword loads followed
 * by stores. Every load is issued before any store, which is what makes
 * rd aliasing rs or rt safe -- the interpreter reads its sources into
 * locals for the same reason.
 *
 * PABSW/PABSH are the saturating absolute value, clamping 0x80000000 to
 * 0x7fffffff and 0x8000 to 0x7fff, which is precisely what SQABS does. */
enum { MP_NONE, MP_PEXEW, MP_PEXCW, MP_PROT3W, MP_PEXEH, MP_PEXCH,
       MP_PINTH, MP_PINTEH, MP_PABSW, MP_PABSH, MP_PEXT5, MP_PADSBH,
       MP_PSLLVW, MP_PSRLVW, MP_PSRAVW };
static int MmiPermAction(u32 insn)
{
	const u32 funct = insn & 0x3f, sub = (insn >> 6) & 0x1f;
	if (funct == 0x08 && sub == 0x1e) return MP_PEXT5; /* MMI0 */
	if (funct == 0x28) /* MMI1 */
	{
		if (sub == 0x01) return MP_PABSW;
		if (sub == 0x04) return MP_PADSBH;
		if (sub == 0x05) return MP_PABSH;
	}
	if (funct == 0x09) /* MMI2 */
	{
		if (sub == 0x02) return MP_PSLLVW;
		if (sub == 0x03) return MP_PSRLVW;
		if (sub == 0x0a) return MP_PINTH;
		if (sub == 0x1a) return MP_PEXEH;
		if (sub == 0x1e) return MP_PEXEW;
		if (sub == 0x1f) return MP_PROT3W;
	}
	if (funct == 0x29) /* MMI3 */
	{
		if (sub == 0x03) return MP_PSRAVW;
		if (sub == 0x0a) return MP_PINTEH;
		if (sub == 0x1a) return MP_PEXCH;
		if (sub == 0x1e) return MP_PEXCW;
	}
	return MP_NONE;
}

static void EmitMmiPerm(a64_emit* m, a64r gpr, u32 insn)
{
	static const int kPexew[4]  = { 2, 1, 0, 3 };
	static const int kPexcw[4]  = { 0, 2, 1, 3 };
	static const int kProt3w[4] = { 1, 2, 0, 3 };
	static const int kPexeh[8]  = { 2, 1, 0, 3, 6, 5, 4, 7 };
	static const int kPexch[8]  = { 0, 2, 1, 3, 4, 6, 5, 7 };
	static const int kPinth[8]  = { 0, 8 + 4, 1, 8 + 5, 2, 8 + 6, 3, 8 + 7 };
	static const int kPinteh[8] = { 0, 8 + 0, 2, 8 + 2, 4, 8 + 4, 6, 8 + 6 };
	bool word;
	bool two;
	int count;
	int size;
	const int*     idx;
	const int act = MmiPermAction(insn);
	const u32 rd = (insn >> 11) & 31, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31;
	int i;

	if (!rd)
		return;

	/* PSLLVW/PSRLVW/PSRAVW shift words 0 and 2 of rt by the low five bits
	 * of the matching word of rs, each 32-bit result sign-extended into a
	 * 64-bit lane of rd. A 32-bit variable shift on AArch64 already takes
	 * its amount modulo 32, but the mask is emitted anyway so the code
	 * says what the interpreter says. */
	if (act == MP_PSLLVW || act == MP_PSRLVW || act == MP_PSRAVW)
	{
		RcFlushReg(&s_rc, m, gpr, rs);
		RcFlushReg(&s_rc, m, gpr, rt);
		for (i = 0; i < 2; i++)
		{
			const u32 word = (u32)(i * 2);
			a64_ldr(m, A64_W(0), a64_mem_off(gpr, rt * 16 + word * 4));
			a64_ldr(m, A64_W(1), a64_mem_off(gpr, rs * 16 + word * 4));
			a64_and_imm(m, A64_W(1), A64_W(1), 0x1f);
			if      (act == MP_PSLLVW) a64_lsl(m, A64_W(2), A64_W(0), A64_W(1));
			else if (act == MP_PSRLVW) a64_lsr(m, A64_W(2), A64_W(0), A64_W(1));
			else                       a64_asr(m, A64_W(2), A64_W(0), A64_W(1));
			a64_sxtw(m, A64_X(2), A64_W(2));
			a64_str(m, A64_X(2), a64_mem_off(gpr, rd * 16 + (u32)(i * 8)));
		}
		RcInvalidate(&s_rc, rd);
		return;
	}

	/* PADSBH subtracts in the lower four halfwords and adds in the upper
	 * four, both wrapping (the saturating forms are PSUBSH/PADDSH). */
	if (act == MP_PADSBH)
	{
		RcFlushReg(&s_rc, m, gpr, rs);
		RcFlushReg(&s_rc, m, gpr, rt);
		LoadQ(m, A64_Q(1), gpr, rs);
		LoadQ(m, A64_Q(2), gpr, rt);
		a64_sub(m, a64_as(A64_Q(3), A64K_8H), a64_as(A64_Q(1), A64K_8H), a64_as(A64_Q(2), A64K_8H));
		a64_add(m, a64_as(A64_Q(4), A64K_8H), a64_as(A64_Q(1), A64K_8H), a64_as(A64_Q(2), A64K_8H));
		a64_ins_elem(m, a64_as(A64_Q(3), A64K_2D), 1, a64_as(A64_Q(4), A64K_2D), 1); /* keep sub low, add high */
		a64_str(m, A64_Q(3), a64_mem_off(gpr, rd * 16));
		RcInvalidate(&s_rc, rd);
		return;
	}

	/* PEXT5 is the inverse of PPAC5 above: unpack RGB1555 out of each
	 * word, the same four fields shifted the other way. */
	if (act == MP_PEXT5)
	{
		RcFlushReg(&s_rc, m, gpr, rt);
		LoadQ(m, A64_Q(1), gpr, rt);
		a64_movi(m, a64_as(A64_Q(4), A64K_4S), 0x1f);
		a64_shl(m, a64_as(A64_Q(5), A64K_4S), a64_as(A64_Q(4), A64K_4S), 5); /* 0x3e0 */
		a64_shl(m, a64_as(A64_Q(6), A64K_4S), a64_as(A64_Q(4), A64K_4S), 10); /* 0x7c00 */
		a64_movi_shift(m, a64_as(A64_Q(7), A64K_4S), 0x80, A64_LSL, 8); /* 0x8000 */
		a64_and(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(1), A64K_16B), a64_as(A64_Q(4), A64K_16B)); a64_shl(m, a64_as(A64_Q(0), A64K_4S), a64_as(A64_Q(0), A64K_4S), 3);
		a64_and(m, a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(1), A64K_16B), a64_as(A64_Q(5), A64K_16B)); a64_shl(m, a64_as(A64_Q(2), A64K_4S), a64_as(A64_Q(2), A64K_4S), 6);
		a64_orr(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B));
		a64_and(m, a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(1), A64K_16B), a64_as(A64_Q(6), A64K_16B)); a64_shl(m, a64_as(A64_Q(2), A64K_4S), a64_as(A64_Q(2), A64K_4S), 9);
		a64_orr(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B));
		a64_and(m, a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(1), A64K_16B), a64_as(A64_Q(7), A64K_16B)); a64_shl(m, a64_as(A64_Q(2), A64K_4S), a64_as(A64_Q(2), A64K_4S), 16);
		a64_orr(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B));
		a64_str(m, A64_Q(0), a64_mem_off(gpr, rd * 16));
		RcInvalidate(&s_rc, rd);
		return;
	}

	if (act == MP_PABSW || act == MP_PABSH)
	{
		RcFlushReg(&s_rc, m, gpr, rt);
		LoadQ(m, A64_Q(1), gpr, rt);
		if (act == MP_PABSW) a64_sqabs(m, a64_as(A64_Q(0), A64K_4S), a64_as(A64_Q(1), A64K_4S));
		else                 a64_sqabs(m, a64_as(A64_Q(0), A64K_8H), a64_as(A64_Q(1), A64K_8H));
		a64_str(m, A64_Q(0), a64_mem_off(gpr, rd * 16));
		RcInvalidate(&s_rc, rd); /* 128-bit write bypasses StoreGpr */
		return;
	}

	/* Source element index per destination element, matching MMI.c.
	 * Two-source forms take rs elements as indices 8..15 (halfwords) so
	 * the tables stay uniform. */

	word = (act == MP_PEXEW || act == MP_PEXCW || act == MP_PROT3W);
	two = (act == MP_PINTH || act == MP_PINTEH);
	count = word ? 4 : 8;
	size = word ? 4 : 2;
	idx = (act == MP_PEXEW)  ? kPexew  :
	                       (act == MP_PEXCW)  ? kPexcw  :
	                       (act == MP_PROT3W) ? kProt3w :
	                       (act == MP_PEXEH)  ? kPexeh  :
	                       (act == MP_PEXCH)  ? kPexch  :
	                       (act == MP_PINTH)  ? kPinth  : kPinteh;
	/* w0..w7 hold the gathered elements; count is 4 or 8, so they fit. */

	RcFlushReg(&s_rc, m, gpr, rt);
	if (two)
		RcFlushReg(&s_rc, m, gpr, rs);

	for (i = 0; i < count; i++)
	{
		const int  e    = idx[i];
		const bool from = (e >= 8); /* two-source: 8.. selects rs */
		const u32  base = (from ? rs : rt) * 16;
		const u32  off  = base + (u32)((from ? e - 8 : e) * size);
		if (word) a64_ldr(m, A64_W(i), a64_mem_off(gpr, off));
		else      a64_ldrh(m, A64_W(i), a64_mem_off(gpr, off));
	}
	for (i = 0; i < count; i++)
	{
		const u32 off = rd * 16 + (u32)(i * size);
		if (word) a64_str(m, A64_W(i), a64_mem_off(gpr, off));
		else      a64_strh(m, A64_W(i), a64_mem_off(gpr, off));
	}
	RcInvalidate(&s_rc, rd); /* 128-bit write bypasses StoreGpr */
}

/* The halfword multiply-accumulates: PMADDH (MMI2 0x10), PHMADH (0x11),
 * PMSUBH (0x14) and PHMSBH (0x15).
 *
 * PMADDH and PMSUBH accumulate eight halfword products into HI and LO on
 * the same scatter PMULTH uses: products 0,1,4,5 to LO words 0..3 and
 * 2,3,6,7 to HI words 0..3, each added to or subtracted from what is
 * already in that word.
 *
 * PHMADH and PHMSBH are horizontal and do not accumulate at all. For each
 * pair they compute the product of the upper halfword, then add or
 * subtract the product of the lower one, writing the combined value to
 * the even word and the upper product alone to the odd word. PHMSBH
 * stores that second value complemented -- undocumented, but what the
 * hardware does and what MMI.c reproduces.
 *
 * All four then fill rd, when written, from LO word 0, HI word 0, LO word
 * 2 and HI word 2, read back after the products are in place, exactly as
 * the interpreter assigns them. */
enum { MH_NONE, MH_PMADDH, MH_PMSUBH, MH_PHMADH, MH_PHMSBH };
static int MmiHmaccAction(u32 insn)
{
	const u32 funct = insn & 0x3f, sub = (insn >> 6) & 0x1f;
	if (funct != 0x09) /* all four are MMI2 */
		return MH_NONE;
	if (sub == 0x10) return MH_PMADDH;
	if (sub == 0x11) return MH_PHMADH;
	if (sub == 0x14) return MH_PMSUBH;
	if (sub == 0x15) return MH_PHMSBH;
	return MH_NONE;
}

static void EmitMmiHmacc(a64_emit* m, a64r gpr, u32 insn)
{
	const int  act  = MmiHmaccAction(insn);
	const u32  rd   = (insn >> 11) & 31, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31;
	const bool add  = (act == MH_PMADDH || act == MH_PHMADH);
	const bool horiz = (act == MH_PHMADH || act == MH_PHMSBH);
	int        i;

	RcFlushReg(&s_rc, m, gpr, rs);
	RcFlushReg(&s_rc, m, gpr, rt);

	if (!horiz)
	{
		static const int kToLo[8] = { 1, 1, 0, 0, 1, 1, 0, 0 };
		static const int kWord[8] = { 0, 1, 0, 1, 2, 3, 2, 3 };
		for (i = 0; i < 8; i++)
		{
			const u32 dest = (kToLo[i] ? kLO : kHI) + (u32)(kWord[i] * 4);
			a64_ldrsh(m, A64_W(0), a64_mem_off(gpr, rs * 16 + (u32)(i * 2)));
			a64_ldrsh(m, A64_W(1), a64_mem_off(gpr, rt * 16 + (u32)(i * 2)));
			a64_mul(m, A64_W(2), A64_W(0), A64_W(1));
			a64_ldr(m, A64_W(3), a64_mem_off(gpr, dest));
			if (add) a64_add(m, A64_W(2), A64_W(3), A64_W(2));
			else     a64_sub(m, A64_W(2), A64_W(3), A64_W(2));
			a64_str(m, A64_W(2), a64_mem_off(gpr, dest));
		}
	}
	else
	{
		/* (destination, halfword) pairs: LO from 0, HI from 2, LO from 4,
		 * HI from 6, filling words 0/1 then 2/3 of each. */
		static const int kToLo[4] = { 1, 0, 1, 0 };
		static const int kDd[4]   = { 0, 0, 2, 2 };
		static const int kN[4]    = { 0, 2, 4, 6 };
		for (i = 0; i < 4; i++)
		{
			const u32 base = (kToLo[i] ? kLO : kHI);
			a64_ldrsh(m, A64_W(0), a64_mem_off(gpr, rs * 16 + (u32)((kN[i] + 1) * 2)));
			a64_ldrsh(m, A64_W(1), a64_mem_off(gpr, rt * 16 + (u32)((kN[i] + 1) * 2)));
			a64_mul(m, A64_W(2), A64_W(0), A64_W(1)); /* firsttemp */
			a64_ldrsh(m, A64_W(0), a64_mem_off(gpr, rs * 16 + (u32)(kN[i] * 2)));
			a64_ldrsh(m, A64_W(1), a64_mem_off(gpr, rt * 16 + (u32)(kN[i] * 2)));
			a64_mul(m, A64_W(3), A64_W(0), A64_W(1));
			if (add) a64_add(m, A64_W(1), A64_W(2), A64_W(3));
			else     a64_sub(m, A64_W(1), A64_W(2), A64_W(3));
			a64_str(m, A64_W(1), a64_mem_off(gpr, base + (u32)(kDd[i] * 4)));
			if (!add)
				a64_mvn(m, A64_W(2), A64_W(2)); /* ~firsttemp */
			a64_str(m, A64_W(2), a64_mem_off(gpr, base + (u32)((kDd[i] + 1) * 4)));
		}
	}

	if (rd)
	{
		a64_ldr(m, A64_W(0), a64_mem_off(gpr, kLO + 0));
		a64_ldr(m, A64_W(1), a64_mem_off(gpr, kHI + 0));
		a64_ldr(m, A64_W(2), a64_mem_off(gpr, kLO + 8));
		a64_ldr(m, A64_W(3), a64_mem_off(gpr, kHI + 8));
		a64_str(m, A64_W(0), a64_mem_off(gpr, rd * 16 + 0));
		a64_str(m, A64_W(1), a64_mem_off(gpr, rd * 16 + 4));
		a64_str(m, A64_W(2), a64_mem_off(gpr, rd * 16 + 8));
		a64_str(m, A64_W(3), a64_mem_off(gpr, rd * 16 + 12));
		RcInvalidate(&s_rc, rd);
	}
}

/* The word-lane multiply-accumulates: PMADDW (MMI2 0x00), PMSUBW
 * (MMI2 0x04) and PMADDUW (MMI3 0x00). Unlike the PMULT forms these read
 * HI and LO back and combine with what is already there.
 *
 * All three treat the lane's accumulator as one 64-bit quantity spanning
 * LO and HI rather than two independent halves, so the carry out of the
 * low word reaches the high one, and both destinations are re-derived
 * from that single result. PMADDW and PMSUBW previously reproduced two
 * claimed errata here -- a divide by 0xffffffff standing in for >> 32 and
 * a conditional +0x70000000 on lane 0 -- which the ps2autotests console
 * captures do not support (30/32 and 28/32 against them, versus 32/32
 * for this form), and which the x86 recompiler never implemented either. */
enum { MA_NONE, MA_PMADDW, MA_PMSUBW, MA_PMADDUW };
static int MmiMaccAction(u32 insn)
{
	const u32 funct = insn & 0x3f, sub = (insn >> 6) & 0x1f;
	if (funct == 0x09 && sub == 0x00) return MA_PMADDW; /* MMI2 */
	if (funct == 0x09 && sub == 0x04) return MA_PMSUBW; /* MMI2 */
	if (funct == 0x29 && sub == 0x00) return MA_PMADDUW; /* MMI3 */
	return MA_NONE;
}

static void EmitMmiMacc(a64_emit* m, a64r gpr, u32 insn)
{
	const int  act  = MmiMaccAction(insn);
	const u32  rd   = (insn >> 11) & 31, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31;
	const bool madd = (act == MA_PMADDW);
	int        i;

	RcFlushReg(&s_rc, m, gpr, rs);
	RcFlushReg(&s_rc, m, gpr, rt);

	for (i = 0; i < 2; i++)
	{
		const u32 ss   = (u32)(i * 2); /* source word */
		const u32 lane = (u32)(i * 8); /* destination 64-bit lane */

		if (act == MA_PMADDUW)
		{
			/* tempu = (LO.UL[ss] | HI.UL[ss] << 32) + rs.UL[ss] * rt.UL[ss] */
			a64_ldr(m, A64_W(0), a64_mem_off(gpr, rs * 16 + ss * 4));
			a64_ldr(m, A64_W(1), a64_mem_off(gpr, rt * 16 + ss * 4));
			a64_umull(m, A64_X(2), A64_W(0), A64_W(1));
			a64_ldr(m, A64_W(3), a64_mem_off(gpr, kLO + ss * 4));
			a64_ldr(m, A64_W(4), a64_mem_off(gpr, kHI + ss * 4));
			a64_orr_shift(m, A64_X(3), A64_X(3), A64_X(4), A64_LSL, 32);
			a64_add(m, A64_X(2), A64_X(2), A64_X(3));
			a64_sxtw(m, A64_X(5), A64_W(2)); /* LO = sign-extended low */
			a64_lsr_imm(m, A64_X(6), A64_X(2), 32); a64_sxtw(m, A64_X(6), A64_W(6)); /* HI = sign-extended high */
			a64_str(m, A64_X(5), a64_mem_off(gpr, kLO + lane));
			a64_str(m, A64_X(6), a64_mem_off(gpr, kHI + lane));
			if (rd)
				a64_str(m, A64_X(2), a64_mem_off(gpr, rd * 16 + lane)); /* rd = whole sum */
			continue;
		}

		/* product = (s64)rs.SL[ss] * rt.SL[ss] */
		a64_ldr(m, A64_W(0), a64_mem_off(gpr, rs * 16 + ss * 4));
		a64_ldr(m, A64_W(1), a64_mem_off(gpr, rt * 16 + ss * 4));
		a64_smull(m, A64_X(2), A64_W(0), A64_W(1));
		/* acc = LO.UL[ss] | HI.UL[ss] << 32, as one 64-bit value */
		a64_ldr(m, A64_W(3), a64_mem_off(gpr, kLO + ss * 4));
		a64_ldr(m, A64_W(4), a64_mem_off(gpr, kHI + ss * 4));
		a64_orr_shift(m, A64_X(3), A64_X(3), A64_X(4), A64_LSL, 32);
		if (madd) a64_add(m, A64_X(2), A64_X(3), A64_X(2));
		else      a64_sub(m, A64_X(2), A64_X(3), A64_X(2));
		a64_sxtw(m, A64_X(5), A64_W(2)); /* LO = sign-extended low */
		a64_lsr_imm(m, A64_X(6), A64_X(2), 32); a64_sxtw(m, A64_X(6), A64_W(6)); /* HI = sign-extended high */
		a64_str(m, A64_X(5), a64_mem_off(gpr, kLO + lane));
		a64_str(m, A64_X(6), a64_mem_off(gpr, kHI + lane));
		if (rd)
		{
			/* rd word dd*2 takes LO's low word, dd*2+1 takes HI's,
			 * which together are the 64-bit result. */
			a64_str(m, A64_X(2), a64_mem_off(gpr, rd * 16 + lane));
		}
	}
	if (rd)
		RcInvalidate(&s_rc, rd);
}

/* The parallel multiplies that only write: PMULTW and PMULTUW (MMI2 0x0c,
 * MMI3 0x0c) and PMULTH (MMI2 0x1c). The multiply-accumulate forms are a
 * different problem -- they read HI/LO back -- and stay with the
 * interpreter.
 *
 * PMULTW multiplies words 0 and 2 signed into 64-bit products; PMULTUW is
 * the same unsigned. Both split the product into LO and HI as two
 * sign-extended halves and, when rd is written, put the whole 64-bit
 * product in the matching lane of rd.
 *
 * PMULTH multiplies all eight halfword pairs into 32-bit products and
 * scatters them: products 0,1,4,5 to LO words 0,1,2,3 and products
 * 2,3,6,7 to HI words 0,1,2,3. rd, when written, takes products 0,2,4,6.
 * Every product is computed before anything is stored, so rd aliasing rs
 * or rt behaves as the interpreter does. */
enum { MM_NONE, MM_PMULTW, MM_PMULTUW, MM_PMULTH };
static int MmiMulAction(u32 insn)
{
	const u32 funct = insn & 0x3f, sub = (insn >> 6) & 0x1f;
	if (funct == 0x09 && sub == 0x0c) return MM_PMULTW; /* MMI2 */
	if (funct == 0x09 && sub == 0x1c) return MM_PMULTH; /* MMI2 */
	if (funct == 0x29 && sub == 0x0c) return MM_PMULTUW; /* MMI3 */
	return MM_NONE;
}

static void EmitMmiMul(a64_emit* m, a64r gpr, u32 insn)
{
	const int act = MmiMulAction(insn);
	const u32 rd = (insn >> 11) & 31, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31;
	int i;

	RcFlushReg(&s_rc, m, gpr, rs);
	RcFlushReg(&s_rc, m, gpr, rt);

	if (act == MM_PMULTH)
	{
		/* Products 0,1,4,5 land in LO words 0,1,2,3 and products 2,3,6,7
		 * in HI words 0,1,2,3. Each is stored as it is computed; only
		 * LO/HI are touched in this pass, so rd aliasing rs or rt cannot
		 * disturb a source that has not been read yet. */
		static const int kToLo[8] = { 1, 1, 0, 0, 1, 1, 0, 0 };
		static const int kWord[8] = { 0, 1, 0, 1, 2, 3, 2, 3 };

		for (i = 0; i < 8; i++)
		{
			a64_ldrsh(m, A64_W(0), a64_mem_off(gpr, rs * 16 + (u32)(i * 2)));
			a64_ldrsh(m, A64_W(1), a64_mem_off(gpr, rt * 16 + (u32)(i * 2)));
			a64_mul(m, A64_W(2), A64_W(0), A64_W(1));
			a64_str(m, A64_W(2), a64_mem_off(gpr, (kToLo[i] ? kLO : kHI) + (u32)(kWord[i] * 4)));
		}
		if (rd)
		{
			/* rd takes LO word 0, HI word 0, LO word 2, HI word 2, read
			 * back after every product is in place exactly as the
			 * interpreter assigns them. */
			a64_ldr(m, A64_W(0), a64_mem_off(gpr, kLO + 0));
			a64_ldr(m, A64_W(1), a64_mem_off(gpr, kHI + 0));
			a64_ldr(m, A64_W(2), a64_mem_off(gpr, kLO + 8));
			a64_ldr(m, A64_W(3), a64_mem_off(gpr, kHI + 8));
			a64_str(m, A64_W(0), a64_mem_off(gpr, rd * 16 + 0));
			a64_str(m, A64_W(1), a64_mem_off(gpr, rd * 16 + 4));
			a64_str(m, A64_W(2), a64_mem_off(gpr, rd * 16 + 8));
			a64_str(m, A64_W(3), a64_mem_off(gpr, rd * 16 + 12));
			RcInvalidate(&s_rc, rd);
		}
		return;
	}

	for (i = 0; i < 2; i++)
	{
		const u32 word = (u32)(i * 2);
		const u32 lane = (u32)(i * 8);
		a64_ldr(m, A64_W(0), a64_mem_off(gpr, rs * 16 + word * 4));
		a64_ldr(m, A64_W(1), a64_mem_off(gpr, rt * 16 + word * 4));
		if (act == MM_PMULTW) a64_smull(m, A64_X(2), A64_W(0), A64_W(1));
		else                  a64_umull(m, A64_X(2), A64_W(0), A64_W(1));
		a64_sxtw(m, A64_X(3), A64_W(2)); /* LO = sign-extended low half */
		a64_lsr_imm(m, A64_X(4), A64_X(2), 32); a64_sxtw(m, A64_X(4), A64_W(4)); /* HI = sign-extended high half */
		a64_str(m, A64_X(3), a64_mem_off(gpr, kLO + lane));
		a64_str(m, A64_X(4), a64_mem_off(gpr, kHI + lane));
		if (rd)
			a64_str(m, A64_X(2), a64_mem_off(gpr, rd * 16 + lane)); /* whole product */
	}
	if (rd)
		RcInvalidate(&s_rc, rd);
}

/* The parallel divides: PDIVW (MMI2 sub 0x0d) and PDIVBW (MMI3 sub 0x1d)
 * signed, PDIVUW (MMI3 sub 0x0d) unsigned. Two 32-bit lanes each except
 * PDIVBW, which has four. Without these a block containing one runs
 * entirely on the interpreter.
 *
 * Both mirror MMI.c _PDIVW/_PDIVBW, including the two results the EE
 * defines where hardware division would otherwise misbehave: INT_MIN / -1
 * gives INT_MIN remainder 0, and division by zero gives a quotient of
 * (dividend < 0) ? 1 : -1 with the dividend as the remainder. SDIV traps
 * on neither case, but it answers 0 and INT_MIN, so the guards are still
 * needed to match.
 *
 * PDIVW divides word ss of rs by word ss of rt for ss = 0 and 2, writing
 * the sign-extended results to the two 64-bit lanes of LO and HI. PDIVBW
 * divides each of the four words of rs by halfword 0 of rt -- one signed
 * divisor shared by every lane -- writing four 32-bit lanes. */
enum { MD_NONE, MD_PDIVW, MD_PDIVBW, MD_PDIVUW };
static int MmiDivAction(u32 insn)
{
	const u32 funct = insn & 0x3f, sub = (insn >> 6) & 0x1f;
	if (funct == 0x09 && sub == 0x0d) return MD_PDIVW; /* MMI2 */
	if (funct == 0x29 && sub == 0x1d) return MD_PDIVBW; /* MMI3 */
	if (funct == 0x29 && sub == 0x0d) return MD_PDIVUW; /* MMI3 */
	return MD_NONE;
}

static void EmitMmiDiv(a64_emit* m, a64r gpr, u32 insn)
{
	const int  act   = MmiDivAction(insn);
	const u32  rs    = (insn >> 21) & 31, rt = (insn >> 16) & 31;
	const bool bw    = (act == MD_PDIVBW);
	const bool uw    = (act == MD_PDIVUW);
	const int  lanes = bw ? 4 : 2;
	int        i;

	/* Both operands are read straight out of memory, so any cached low
	 * half has to be in memory first (as PCPYH and PPAC5 do above). */
	RcFlushReg(&s_rc, m, gpr, rs);
	RcFlushReg(&s_rc, m, gpr, rt);

	/* PDIVBW's divisor is halfword 0 of rt, sign-extended once and reused
	 * by every lane. Reading it signed also makes the -1 test below work
	 * on the same register the division uses. */
	if (bw)
		a64_ldrsh(m, A64_W(1), a64_mem_off(gpr, rt * 16));

	for (i = 0; i < lanes; i++)
	{
		a64_label zero = A64_LABEL_INIT, normal = A64_LABEL_INIT, store = A64_LABEL_INIT;
		const int word = bw ? i : i * 2; /* word index within rs */
		const u32 loo  = kLO + (u32)(bw ? i * 4 : i * 8);
		const u32 hio  = kHI + (u32)(bw ? i * 4 : i * 8);

		a64_ldr(m, A64_W(0), a64_mem_off(gpr, rs * 16 + word * 4));
		if (!bw)
			a64_ldr(m, A64_W(1), a64_mem_off(gpr, rt * 16 + word * 4));

		if (uw)
		{
			/* PDIVUW is unsigned and has no overflow case: the only
			 * result the divider would get wrong is division by zero,
			 * which the EE defines as quotient -1 remainder dividend. */
			a64_cbz(m, A64_W(1), &zero);
			a64_udiv(m, A64_W(2), A64_W(0), A64_W(1)); a64_msub(m, A64_W(3), A64_W(2), A64_W(1), A64_W(0));
			a64_b(m, &store);
			a64_bind(m, &zero);
			a64_mov_imm(m, A64_W(2), -1); a64_mov(m, A64_W(3), A64_W(0));
			a64_bind(m, &store);
			a64_sxtw(m, A64_X(2), A64_W(2)); a64_sxtw(m, A64_X(3), A64_W(3));
			a64_str(m, A64_X(2), a64_mem_off(gpr, loo));
			a64_str(m, A64_X(3), a64_mem_off(gpr, hio));
			continue;
		}

		a64_cbz(m, A64_W(1), &zero); /* divisor == 0 */
		a64_mov_imm(m, A64_W(5), 0x80000000); a64_cmp(m, A64_W(0), A64_W(5)); a64_b_cond(m, &normal, A64_NE); /* dividend == INT_MIN */
		a64_cmn_imm(m, A64_W(1), 1); a64_b_cond(m, &normal, A64_NE); /* && divisor == -1 */
		a64_mov_imm(m, A64_W(2), 0x80000000); a64_mov(m, A64_W(3), A64_WZR); a64_b(m, &store); /* -> INT_MIN rem 0 */

		a64_bind(m, &normal);
		a64_sdiv(m, A64_W(2), A64_W(0), A64_W(1)); a64_msub(m, A64_W(3), A64_W(2), A64_W(1), A64_W(0)); /* q, rem = rs - q*rt */
		a64_b(m, &store);

		a64_bind(m, &zero);
		a64_mov_imm(m, A64_W(6), 1); a64_mov_imm(m, A64_W(7), -1); a64_cmp_imm(m, A64_W(0), 0);
		a64_csel(m, A64_W(2), A64_W(6), A64_W(7), A64_LT); /* q = (rs < 0) ? 1 : -1 */
		a64_mov(m, A64_W(3), A64_W(0)); /* rem = rs */

		a64_bind(m, &store);
		if (bw)
		{
			a64_str(m, A64_W(2), a64_mem_off(gpr, loo));
			a64_str(m, A64_W(3), a64_mem_off(gpr, hio));
		}
		else
		{
			a64_sxtw(m, A64_X(2), A64_W(2)); a64_sxtw(m, A64_X(3), A64_W(3));
			a64_str(m, A64_X(2), a64_mem_off(gpr, loo));
			a64_str(m, A64_X(3), a64_mem_off(gpr, hio));
		}
	}
}

static void EmitMmiHiLo(a64_emit* m, a64r gpr, u32 insn)
{
	const int act = MmiHiLoAction(insn);
	const u32 rd = (insn >> 11) & 31, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31;
	switch (act)
	{
		case HL_PMFHI: case HL_PMFLO: /* rd = HI / LO (full 128 bits) */
			if (!rd) return;
			a64_ldr(m, A64_Q(0), a64_mem_off(gpr, act == HL_PMFHI ? kHI : kLO));
			a64_str(m, A64_Q(0), a64_mem_off(gpr, rd * 16));
			RcInvalidate(&s_rc, rd); /* 128-bit write bypasses StoreGpr */
			return;

		case HL_PMTHI: case HL_PMTLO: /* HI / LO = rs (full 128 bits) */
			RcFlushReg(&s_rc, m, gpr, rs); /* rs low half may be dirty in the cache */
			LoadQ(m, A64_Q(0), gpr, rs); /* rs (r0 reads as zero) */
			a64_str(m, A64_Q(0), a64_mem_off(gpr, act == HL_PMTHI ? kHI : kLO));
			return;

		case HL_PPAC5: /* rd.UL[n] = RGB1555 pack of rt.UL[n], for each of the 4 words */
		{
			if (!rd) return;
			RcFlushReg(&s_rc, m, gpr, rt);
			LoadQ(m, A64_Q(1), gpr, rt); /* rt -> v1 */
			/* Field masks, splat across the 4 words (matches the interpreter's
			 * shifts/masks exactly: 0x1f, 0x3e0, 0x7c00, 0x8000). */
			a64_movi(m, a64_as(A64_Q(4), A64K_4S), 0x1f);
			a64_shl(m, a64_as(A64_Q(5), A64K_4S), a64_as(A64_Q(4), A64K_4S), 5); /* 0x3e0 */
			a64_shl(m, a64_as(A64_Q(6), A64K_4S), a64_as(A64_Q(4), A64K_4S), 10); /* 0x7c00 */
			a64_movi_shift(m, a64_as(A64_Q(7), A64K_4S), 0x80, A64_LSL, 8); /* 0x8000 */
			a64_ushr(m, a64_as(A64_Q(0), A64K_4S), a64_as(A64_Q(1), A64K_4S), 3);  a64_and(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(4), A64K_16B));
			a64_ushr(m, a64_as(A64_Q(2), A64K_4S), a64_as(A64_Q(1), A64K_4S), 6);  a64_and(m, a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(5), A64K_16B)); a64_orr(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B));
			a64_ushr(m, a64_as(A64_Q(2), A64K_4S), a64_as(A64_Q(1), A64K_4S), 9);  a64_and(m, a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(6), A64K_16B)); a64_orr(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B));
			a64_ushr(m, a64_as(A64_Q(2), A64K_4S), a64_as(A64_Q(1), A64K_4S), 16); a64_and(m, a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(2), A64K_16B), a64_as(A64_Q(7), A64K_16B)); a64_orr(m, a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(0), A64K_16B), a64_as(A64_Q(2), A64K_16B));
			a64_str(m, A64_Q(0), a64_mem_off(gpr, rd * 16));
			RcInvalidate(&s_rc, rd);
			return;
		}
	}
}

/* ---- Integer mult/div + HI/LO moves (opcode 0x00) ----
 * All bit-exact, side-effect-free integer ops on the low 32 bits, with the
 * 64-bit HI/LO results stored sign-extended, matching the interpreter exactly
 * (R5900OpcodeImpl.c MULT/MULTU/DIV/DIVU). HI/LO layout: see kHI/kLO above
 * (the mult/div path uses only their low 64 bits). */

/* Load the low 32 bits of a GPR into a w-register (r0 reads as zero). */
static INLINE void LoadW(a64_emit* m, a64r wd, a64r gpr, u32 idx)
{
	if (idx == 0) { a64_mov_imm(m, wd, 0); return; }
	if (RegCacheOn())
	{
		/* A cached 64-bit value's W view is exactly the guest low 32 bits;
		 * on a miss just load (no fill -- we only have half the value). */
		const int s = s_rc.host_of[idx];
		if (s >= 0) { a64_mov(m, wd, CacheW(s)); return; }
	}
	a64_ldr(m, wd, a64_mem_off(gpr, idx * 16));
}

/* off = 0 for the SPECIAL (pipeline 0) forms, 8 for the MMI pipeline-1
 * forms (MULT1/DIV1/MFHI1/...): HI1/LO1 are the upper 64 bits of HI/LO,
 * and the funct encodings line up exactly between the two op spaces. */
static void EmitMulDiv(a64_emit* m, a64r gpr, u32 funct, u32 rs, u32 rt, u32 rd, u32 off)
{
	const u32 kHIo = kHI + off, kLOo = kLO + off;
	switch (funct)
	{
		case 0x10: if (rd) { a64_ldr(m, A64_X(0), a64_mem_off(gpr, kHIo)); StoreGpr(m, A64_X(0), gpr, rd); } return; /* MFHI */
		case 0x12: if (rd) { a64_ldr(m, A64_X(0), a64_mem_off(gpr, kLOo)); StoreGpr(m, A64_X(0), gpr, rd); } return; /* MFLO */
		case 0x11: LoadGpr(m, A64_X(0), gpr, rs); a64_str(m, A64_X(0), a64_mem_off(gpr, kHIo)); return; /* MTHI */
		case 0x13: LoadGpr(m, A64_X(0), gpr, rs); a64_str(m, A64_X(0), a64_mem_off(gpr, kLOo)); return; /* MTLO */

		case 0x18: /* MULT (signed) */
		case 0x19: /* MULTU (unsigned) */
		{
			LoadW(m, A64_W(0), gpr, rs); LoadW(m, A64_W(1), gpr, rt);
			if (funct == 0x18) a64_smull(m, A64_X(0), A64_W(0), A64_W(1)); else a64_umull(m, A64_X(0), A64_W(0), A64_W(1));
			a64_sxtw(m, A64_X(2), A64_W(0)); /* LO = (s32)(res & 0xffffffff) */
			a64_lsr_imm(m, A64_X(3), A64_X(0), 32); a64_sxtw(m, A64_X(3), A64_W(3)); /* HI = (s32)(res >> 32) */
			a64_str(m, A64_X(2), a64_mem_off(gpr, kLOo));
			a64_str(m, A64_X(3), a64_mem_off(gpr, kHIo));
			if (rd) StoreGpr(m, A64_X(2), gpr, rd); /* rd = LO.UD[0] */
			return;
		}
		case 0x1a: /* DIV (signed) */
		{
			a64_label zero = A64_LABEL_INIT, normal = A64_LABEL_INIT, store = A64_LABEL_INIT;
			LoadW(m, A64_W(0), gpr, rs); LoadW(m, A64_W(1), gpr, rt);
			a64_cbz(m, A64_W(1), &zero);
			a64_mov_imm(m, A64_W(5), 0x80000000); a64_cmp(m, A64_W(0), A64_W(5)); a64_b_cond(m, &normal, A64_NE); /* overflow: rs==INT_MIN */
			a64_cmn_imm(m, A64_W(1), 1); a64_b_cond(m, &normal, A64_NE); /* && rt==-1 */
			a64_mov_imm(m, A64_X(2), (uint64_t)(int64_t)(s32)0x80000000); a64_mov_imm(m, A64_X(3), 0); a64_b(m, &store);
			a64_bind(m, &normal);
			a64_sdiv(m, A64_W(2), A64_W(0), A64_W(1)); a64_msub(m, A64_W(4), A64_W(2), A64_W(1), A64_W(0)); /* q, rem=rs-q*rt */
			a64_sxtw(m, A64_X(2), A64_W(2)); a64_sxtw(m, A64_X(3), A64_W(4)); a64_b(m, &store);
			a64_bind(m, &zero); /* div by 0 */
			a64_mov_imm(m, A64_W(6), 1); a64_mov_imm(m, A64_W(7), -1); a64_cmp_imm(m, A64_W(0), 0); a64_csel(m, A64_W(2), A64_W(6), A64_W(7), A64_LT); /* LO=(rs<0)?1:-1 */
			a64_sxtw(m, A64_X(2), A64_W(2)); a64_sxtw(m, A64_X(3), A64_W(0)); /* HI=sext(rs) */
			a64_bind(m, &store);
			a64_str(m, A64_X(2), a64_mem_off(gpr, kLOo)); a64_str(m, A64_X(3), a64_mem_off(gpr, kHIo));
			return;
		}
		case 0x1b: /* DIVU (unsigned) */
		{
			a64_label zero = A64_LABEL_INIT, store = A64_LABEL_INIT;
			LoadW(m, A64_W(0), gpr, rs); LoadW(m, A64_W(1), gpr, rt);
			a64_cbz(m, A64_W(1), &zero);
			a64_udiv(m, A64_W(2), A64_W(0), A64_W(1)); a64_msub(m, A64_W(4), A64_W(2), A64_W(1), A64_W(0));
			a64_sxtw(m, A64_X(2), A64_W(2)); a64_sxtw(m, A64_X(3), A64_W(4)); a64_b(m, &store);
			a64_bind(m, &zero);
			a64_mov_imm(m, A64_X(2), (uint64_t)-1); a64_sxtw(m, A64_X(3), A64_W(0)); /* LO=-1, HI=sext(rs) */
			a64_bind(m, &store);
			a64_str(m, A64_X(2), a64_mem_off(gpr, kLOo)); a64_str(m, A64_X(3), a64_mem_off(gpr, kHIo));
			return;
		}
	}
}

/* MADD/MADDU (+ pipeline-1 MADD1/MADDU1, off=8): multiply-accumulate into
 * the 64-bit {HI.low32, LO.low32} accumulator, split back sign-extended.
 * Mirrors MMI.c MADD: temp = (u64)LO.UL[0] | ((u64)HI.UL[0]<<32) + rs*rt;
 * LO.SD = sext(temp[31:0]); HI.SD = sext(temp[63:32]); rd = LO.SD[0]. */
static void EmitMadd(a64_emit* m, a64r gpr, bool is_unsigned, u32 rs, u32 rt, u32 rd, u32 off)
{
	const u32 kHIo = kHI + off, kLOo = kLO + off;
	a64_ldr(m, A64_W(0), a64_mem_off(gpr, kLOo)); /* acc[31:0]  = LO.UL[0] (zero-ext) */
	a64_ldr(m, A64_W(1), a64_mem_off(gpr, kHIo)); /* acc[63:32] = HI.UL[0] */
	a64_orr_shift(m, A64_X(0), A64_X(0), A64_X(1), A64_LSL, 32); /* acc */
	LoadW(m, A64_W(2), gpr, rs); LoadW(m, A64_W(3), gpr, rt);
	if (is_unsigned) a64_umull(m, A64_X(2), A64_W(2), A64_W(3)); else a64_smull(m, A64_X(2), A64_W(2), A64_W(3));
	a64_add(m, A64_X(0), A64_X(0), A64_X(2)); /* temp = acc + rs*rt */
	a64_sxtw(m, A64_X(1), A64_W(0)); /* LO = sext(temp[31:0]) */
	a64_lsr_imm(m, A64_X(2), A64_X(0), 32); a64_sxtw(m, A64_X(2), A64_W(2)); /* HI = sext(temp[63:32]) */
	a64_str(m, A64_X(1), a64_mem_off(gpr, kLOo));
	a64_str(m, A64_X(2), a64_mem_off(gpr, kHIo));
	if (rd) StoreGpr(m, A64_X(1), gpr, rd); /* rd = LO.SD[0] */
}

/* Per-opcode cycle cost, mirroring R5900OpcodeTables.c exactly (Cycles::*):
 * Default=9, Branch=11, CopDefault=7, Mult=2*8=16, Div=14*8=112, Load=14,
 * Store=14, MMI_Default=14. Used to accumulate cpuBlockCycles accurately
 * (cpuBlockCycles += cost * (2 - CP0.Config[18]), summed over the block's ops).
 * NOTE: loads/stores/COP1-moves/MMI must NOT fall through to Default(9) --
 * undercounting their cost makes the JIT's cpuRegs.cycle lag the interpreter's,
 * so scheduled vsync/timer/DMA interrupts fire at different instruction
 * boundaries. That timing drift is what made MMX7 stall after the logo (the EE
 * idle loop 0x00081fc0 spins waiting for an interrupt that the JIT delivered
 * late relative to a NO_EE_MEM reference). */
static int OpCycles(u32 insn)
{
	const u32 op = insn >> 26, funct = insn & 0x3f;
	switch (op)
	{
		case 0x00: /* SPECIAL */
			if (funct == 0x18 || funct == 0x19) return 16; /* MULT/MULTU */
			if (funct == 0x1a || funct == 0x1b) return 112; /* DIV/DIVU */
			return 9; /* ALU/shift/JR/JALR/MFHI... */
		case 0x01: /* REGIMM */
			/* MTSAB/MTSAH are Default; the rest (BLTZ/BGEZ/B*ZAL/likely) Branch. */
			if (((insn >> 16) & 31) == 0x18 || ((insn >> 16) & 31) == 0x19) return 9;
			return 11; /* Branch */
		case 0x04: case 0x05: case 0x06: case 0x07: /* BEQ/BNE/BLEZ/BGTZ */
		case 0x14: case 0x15: case 0x16: case 0x17: /* BEQL/BNEL/BLEZL/BGTZL */
			return 11; /* Branch */
		case 0x10: /* COP0 */
			if (((insn >> 21) & 31) == 0x08) return 11; /* BC0x (Branch) */
			return 7; /* MFC0/MTC0 (CopDefault) */
		case 0x11: /* COP1 */
			/* Per R5900OpcodeTables.c: BC1F/T(L) = Branch(11); MUL/MULA/
			 * MADD/MSUB/MADDA/MSUBA.S = FPU_Mult(4*8=32), DIV.S/SQRT.S =
			 * 6*8=48, RSQRT.S = 8*8=64; everything else we translate (MFC1/
			 * MTC1/MOV/NEG/ABS/ADD/SUB/ADDA/SUBA/MAX/MIN/CVT/C.cond) is
			 * CopDefault(7). */
			if (((insn >> 21) & 31) == 0x08) return 11; /* BC1x (Branch) */
			if (((insn >> 21) & 31) == 0x10)
			{
				switch (insn & 0x3f)
				{
					case 0x02: case 0x1a: /* MUL.S/MULA.S */
					case 0x1c: case 0x1d: /* MADD.S/MSUB.S */
					case 0x1e: case 0x1f: return 32; /* MADDA.S/MSUBA.S */
					case 0x03: case 0x04: return 48; /* DIV.S/SQRT.S */
					case 0x16: return 64; /* RSQRT.S */
				}
			}
			return 7; /* CopDefault */
		case 0x1c: /* MMI */
			if (funct == 0x18 || funct == 0x19) return 16; /* MULT1/MULTU1 (Mult) */
			if (funct == 0x1a || funct == 0x1b) return 112; /* DIV1/DIVU1 (Div) */
			if (funct >= 0x10 && funct <= 0x13) return 9; /* MFHI1/MTHI1/MFLO1/MTLO1 (Default) */
			if (funct == 0x00 || funct == 0x01 || funct == 0x20 || funct == 0x21) return 16; /* MADD/MADDU(1) (Mult) */
			return 14; /* MMI_Default */
		case 0x1a: case 0x1b: /* LDL/LDR */
		case 0x1e: /* LQ */
		case 0x20: case 0x21: case 0x22: case 0x23: /* LB/LH/LWL/LW */
		case 0x24: case 0x25: case 0x26: case 0x27: /* LBU/LHU/LWR/LWU */
		case 0x31: /* LWC1 */
		case 0x36: /* LQC2 */
		case 0x37: /* LD */
			return 14; /* Load */
		case 0x1f: /* SQ */
		case 0x28: case 0x29: case 0x2a: case 0x2b: /* SB/SH/SWL/SW */
		case 0x2c: case 0x2d: case 0x2e: /* SDL/SDR/SWR */
		case 0x39: /* SWC1 */
		case 0x3e: /* SQC2 */
		case 0x3f: /* SD */
			return 14; /* Store */
		default:
			return 9; /* Default (addi/ori/lui/J/JAL/daddi...) */
	}
}

/* Translate one simple integer ALU op (32- and 64-bit forms). Returns false,
 * emitting nothing, for control flow / memory / FPU / MMI / anything else.
 * C.18: execute an interpreter op implementation from inside the block.
 * Only for ops with contained side effects: no control flow, no exception,
 * and no reads of cpuRegs.pc or cpuBlockCycles (MFC0's Count uses
 * cpuRegs.cycle, which advances at branch boundaries identically in both
 * execution modes, so mid-block reads match the interpreter handoff). */
static void EmitInterpOpCall(a64_emit* m, a64r gpr, u32 insn, void (*fn)())
{
	/* The interp op body reads guest GPRs from memory (MTC0 rt, QFSRV
	 * rs/rt) -- write the dirty cache back first... */
	RcFlushDirty(&s_rc, m, gpr);
	a64_mov_imm(m, A64_W(0), insn);
	a64_str(m, A64_W(0), RegsField(&cpuRegs.code));
	a64_mov_imm(m, A64_X(16), ((uint64_t)(fn)));
	a64_blr(m, A64_X(16));
	/* ...and it may also write any guest GPR directly (MFC0 rt, QFSRV rd):
	 * drop the whole cache afterwards. */
	RcReset(&s_rc);
}

/* C.78: adrp+pageoff fold for absolute data addresses -- the EE-rec twin of
 * AsmHelpers' armAbsMemOperand, which reads the armAsm thread-locals and is
 * only valid during the COP2-macro assembler handoff. Blocks are emitted in
 * place (masm is constructed over s_code + s_code_pos), so the current host
 * address is the buffer start plus the cursor. Falls back to the full
 * materialization when the page displacement does not encode or the page
 * offset is not size-aligned. */
static a64_mem AbsMem(a64_emit* m, a64r scratch, const void* addr, unsigned size)
{
	s64 page_disp;
	u32 page_off;
	const uintptr_t cur = ((uintptr_t)(a64_start(m))) +
	                      a64_offset(m);
	page_disp = (((s64)(((uintptr_t)(addr)) & ~((uintptr_t)(0xFFF)))) -
	                       ((s64)(cur & ~((uintptr_t)(0xFFF))))) >> 12;
	page_off = ((u32)(((uintptr_t)(addr)) & 0xFFFu));
	if (a64_is_int(page_disp, 21) && size && (page_off % size) == 0)
	{
		{
			a64_adrp(m, scratch, page_disp);
		}
		return a64_mem_off(scratch, page_off);
	}
	a64_mov_imm(m, scratch, ((uint64_t)(addr)));
	return a64_mem_off(scratch, 0);
}

/* C.30-2: native COP2 macro emission. The vendored aVU_Macro emitters gate
 * flag maintenance on g_pCurInstInfo's M1 analysis bits; we run no analysis
 * pass, so a static "everything live" record keeps every gate conservative
 * (always denormalize/update/normalize the flags -- correct, just not
 * minimal). The emitters write through the AsmHelpers thread-locals, so we
 * hand them OUR in-flight assembler for the duration of the op: armAsmPtr
 * must be the block buffer's start so armGetCurrentCodePointer() (used for
 * ADRP/call displacement math) computes true host addresses. */
static EEINST s_cop2AllLive; /* .info set on first use */


/* C.66: verbatim copy of x86 ix86-32/iR5900-32.c cop2flags() -- that TU is not
 * in the arm64 build. Returns a bitmask of the flags a COP2 macro op WRITES:
 * 1 = status, 2 = MAC, 4 = clip; 0 for non-flag ops, branches and transfers.
 * (Declared in arm64/aR5900Analysis.h.) */
static int cop2flags(u32 code)
{
	if (code >> 26 != 022)
		return 0; /* not COP2 */
	if ((code >> 25 & 1) == 0)
		return 0; /* a branch or transfer instruction */

	switch (code >> 2 & 15)
	{
		case 15:
			switch (code >> 6 & 0x1f)
			{
				case 4: /* ITOF* */
				case 5: /* FTOI* */
				case 12: /* MOVE MR32 */
				case 13: /* LQI SQI LQD SQD */
				case 15: /* MTIR MFIR ILWR ISWR */
				case 16: /* RNEXT RGET RINIT RXOR */
					return 0;
				case 7: /* MULAq, ABS, MULAi, CLIP */
					if ((code & 3) == 1) /* ABS */
						return 0;
					if ((code & 3) == 3) /* CLIP */
						return 4;
					break;
				case 11: /* SUBA, MSUBA, OPMULA, NOP */
					if ((code & 3) == 3) /* NOP */
						return 0;
					break;
				case 14: /* DIV, SQRT, RSQRT, WAITQ */
					if ((code & 3) == 3) /* WAITQ */
						return 0;
					return 1; /* but different timing, ugh */
				default:
					break;
			}
			break;
		case 4: /* MAXbc */
		case 5: /* MINbc */
		case 12: /* IADD, ISUB, IADDI */
		case 13: /* IAND, IOR */
		case 14: /* VCALLMS, VCALLMSR */
			return 0;
		case 7:
			if ((code & 1) == 1) /* MAXi, MINIi */
				return 0;
			break;
		case 10:
			if ((code & 3) == 3) /* MAX */
				return 0;
			break;
		case 11:
			if ((code & 3) == 3) /* MINI */
				return 0;
			break;
		default:
			break;
	}
	return 3;
}

/* ---- C.66: run-local COP2 flag liveness ----
 * The aVU macro emitters already gate every piece of flag maintenance on
 * g_pCurInstInfo's analysis bits (CHECK_VU_FLAGHACK is default-on), but we
 * fed them a static "everything live" record, so every VMUL/VMADD in GT3's
 * VU0-macro matrix code carried the full MAC+status pipeline -- fcmeq/sshr/
 * addv/fmov plus the sticky-fold, ~40 host instructions per op, most of the
 * hottest block's bytes. The x86 rec computes real liveness with
 * COP2FlagHackPass over the whole block; our builder interleaves analysis
 * and emission, so the block end isn't known up front. Instead the analysis
 * runs over a RUN: the maximal sequence of consecutive native macro ALU ops
 * starting at the op being emitted, capped by the block's remaining
 * instruction budget (a run never crosses the block end). Anything else --
 * CFC2/CTC2, transfers, stores, branches, CALLMS, a skipped op -- ends the
 * run, and the last writer of each flag category before it commits, exactly
 * like the x86 pass commits at reads/hazards/block end:
 * * status: first writer DENORMALIZEs into gprF0, dead intermediate
 * writers skip flag work entirely (their sticky contribution is the
 * documented flag-hack trade), the last writer computes + NORMALIZEs.
 * All writers stay live when the run is bracketed by the Tekken-style
 * CTC2-to-STATUS ... CFC2-from-STATUS pattern (sticky accuracy), and
 * DIV/SQRT/RSQRT compute unconditionally, both as in x86.
 * * MAC: only the last writer computes (MAC is last-op state, not sticky).
 * * clip: every writer computes (x86 does not track clip liveness either). */
#define kCop2RunMax (64)
static EEINST s_cop2Run[kCop2RunMax];
static u32    s_cop2RunStart = 1, s_cop2RunEnd = 0; /* empty */
static int    s_emit_budget  = 1; /* insns the current block may still emit (set by the builder) */
static INLINE void Cop2RunInvalidate(void) { s_cop2RunStart = 1; s_cop2RunEnd = 0; }


static INLINE bool Cop2NativeMacroAlu(u32 insn)
{
	u32 sub;
	if ((insn >> 26) != 0x12 || !((insn >> 25) & 1))
		return false;
	if (((insn >> 2) & 15) == 14)
		return false; /* VCALLMS/VCALLMSR */
	sub = (insn & 3) | ((insn >> 4) & 0x7c);
	if ((insn & 0x3f) >= 0x3c && sub == 0x1f)
		return false; /* VCLIP (interp-pinned, C.30-4) */
	/* C.78: VNOP/VWAITQ have EMPTY emitters (recVNOP/recVWAITQ are {}), so
	 * they never call setupMacroOp/endMacroOp. A run-hoisted bracket whose
	 * LAST op is one of them never emits the x19 restore -- the rest of the
	 * block then runs with x19 still pointing at vuRegs[0] (GT3's VU0 -> GS
	 * upload loop ends `...VSQI, VSQI, VNOP, VNOP`: the following branch
	 * read its GPRs from VF registers and stored pc into VI space -- instant
	 * wedge). Keep them out of runs entirely; they still emit through the
	 * per-op path (first = last = true), where no bracket means no restore
	 * is needed. */
	if ((insn & 0x3f) >= 0x3c && (sub == 0x2f || sub == 0x3b))
		return false; /* VNOP/VWAITQ (bracket-less empty emitters) */
	return recVUMacroIsMode0(insn);
}

static INLINE bool is_status_move(u32 i, u32 rs)
{
	return (i >> 26) == 0x12 && ((i >> 21) & 31) == rs && ((i >> 11) & 31) == REG_STATUS_FLAG;
}

static void Cop2AnalyzeRun(u32 pc)
{
	const int kHorizonScan = 64;
	bool all_status = false;
	bool denormalized = false;
	int last_status = -1, last_mac = -1;
	int i;
	int n = 0;
	u32 p = pc;
	while (n < kCop2RunMax && n < s_emit_budget && Cop2NativeMacroAlu(memRead32(p)))
	{
		s_cop2Run[n].info = EEINST_COP2_SYNC_VU0 | EEINST_COP2_FINISH_VU0 |
		                    EEINST_COP2_FLUSH_VU0_REGISTERS;
		n++; p += 4;
	}
	s_cop2RunStart = pc;
	s_cop2RunEnd   = p;
	if (!n)
		return;

	/* Tekken pattern (x86 m_cfc2_pc): CTC2 to REG_STATUS right before the
	 * run, or a CFC2 from REG_STATUS right after it -> keep every status
	 * write live so the sticky bits accumulate accurately. The peeks stay
	 * inside RAM: one word past either end of a block could leave the
	 * mapped range, and a compile-time vtlb miss is not an option. */

	/* x86's COP2FlagHackPass tracks a HORIZON, not adjacency: a CTC2 to
	 * REG_STATUS starts it and it runs to the matching CFC2 from
	 * REG_STATUS, so every status write in between stays live even when
	 * other instructions (a store, a NOP, an interp-pinned VU op) split
	 * the macro ops into several runs. Peeking only one word either side
	 * of the run misses that, and the sticky bits the CFC2 reads never
	 * accumulate. Scan instead, bounded, and stop at whichever comes
	 * first. The scans stay inside mapped RAM: a compile-time vtlb miss
	 * is not an option. */
	{
		int k;
		for (k = 1; k <= kHorizonScan; k++) /* backwards: CTC2 Status? */
		{
			const u32 a = Norm(pc) - (u32)k * 4;
			u32 w;
			if (!InRam(a) || (s_blk_key && ((pc - (u32)k * 4) ^ pc) > 0xfffu))
				break; /* a keyed block's neighbour pages may map nothing */
			w = memRead32(pc - (u32)k * 4);
			if (is_status_move(w, 2)) /* an earlier CFC2 closed it */
				break;
			if (is_status_move(w, 6)) { all_status = true; break; }
		}
		for (k = 0; !all_status && k < kHorizonScan; k++) /* forwards: CFC2 Status? */
		{
			const u32 a = Norm(p) + (u32)k * 4;
			u32 w;
			if (!InRam(a) || (s_blk_key && ((p + (u32)k * 4) ^ pc) > 0xfffu))
				break;
			w = memRead32(p + (u32)k * 4);
			if (is_status_move(w, 2)) { all_status = true; break; }
			if (is_status_move(w, 6)) /* a later CTC2 reopens it */
				break;
		}
	}

	for (i = 0; i < n; i++)
	{
		const u32 insn = memRead32(pc + i * 4);
		const int f = cop2flags(insn);
		if (f & 1)
		{
			u32 sub;
			if (!denormalized)
			{
				s_cop2Run[i].info |= EEINST_COP2_DENORMALIZE_STATUS_FLAG;
				denormalized = true;
			}
			/* x86: DIV/SQRT/RSQRT update status unconditionally. */
			sub = (insn & 3) | ((insn >> 4) & 0x7c);
			if (all_status || (((insn >> 21) & 31) >= 0x10 && (insn & 0x3f) >= 0x3c && sub >= 0x38 && sub <= 0x3a))
				s_cop2Run[i].info |= EEINST_COP2_STATUS_FLAG;
			last_status = i;
		}
		if (f & 2)
			last_mac = i;
		if (f & 4)
			s_cop2Run[i].info |= EEINST_COP2_CLIP_FLAG;
	}
	if (last_status >= 0)
		s_cop2Run[last_status].info |= EEINST_COP2_STATUS_FLAG | EEINST_COP2_NORMALIZE_STATUS_FLAG;
	if (last_mac >= 0)
		s_cop2Run[last_mac].info |= EEINST_COP2_MAC_FLAG;
}

/* ---- C.67: fused unaligned pairs ----
 * The canonical MIPS unaligned idioms are two-op sequences that fully
 * overwrite their target: LDL rt,off+7(b); LDR rt,off(b) is an unaligned
 * 64-bit load from b+off, and LWL/LWR, SDL/SDR, SWL/SWR likewise. Each half
 * used to cost a full helper call (address materialization + blr + the
 * helper's masked merge) -- GT3's hot in-race block opens with two such
 * pairs. ARM does unaligned accesses natively on normal memory, and the
 * fastmem area lays guest pages out contiguously at their guest addresses,
 * so the pair fuses into the same one-instruction patchable access the
 * aligned ops use (crossing a guest page stays contiguous by construction;
 * an unmapped/hw page faults into the stub, whose wrapper replays the exact
 * two-access guest-order semantics). Only the canonical left-then-right
 * order fuses; loads additionally require rt != rs (the left op would
 * clobber the base mid-pair) and rt != 0 (the helpers' discard semantics).
 * Without fastmem a pair fuses through one page's vmap lookup when both
 * of its ends fall on that page, checked as it runs; one that crosses
 * takes the wrapper. */
typedef struct UPair { bool load, is64; u32 rt, rs; s32 off; } UPair;
static INLINE bool UnalignedPair(u32 a, u32 b, UPair* out)
{
	bool load, is64;
	const u32 opa = a >> 26, opb = b >> 26;
	const u32 rta = (a >> 16) & 31, rtb = (b >> 16) & 31;
	const u32 rsa = (a >> 21) & 31, rsb = (b >> 21) & 31;
	const s32 offa = (int16_t)(a & 0xffff), offb = (int16_t)(b & 0xffff);
	if (rta != rtb || rsa != rsb)
		return false;
	if      (opa == 0x1a && opb == 0x1b) { load = true;  is64 = true;  if (offa != offb + 7) return false; }
	else if (opa == 0x22 && opb == 0x26) { load = true;  is64 = false; if (offa != offb + 3) return false; }
	else if (opa == 0x2c && opb == 0x2d) { load = false; is64 = true;  if (offa != offb + 7) return false; }
	else if (opa == 0x2a && opb == 0x2e) { load = false; is64 = false; if (offa != offb + 3) return false; }
	else return false;
	if (load && (rta == 0 || rta == rsa))
		return false;
	out->load = load; out->is64 = is64; out->rt = rta; out->rs = rsa; out->off = offb;
	return true;
}

/* Without fastmem a pair goes inline through one page's vmap lookup, so
 * both of its ends must be on that page: one reaching into the next goes
 * to the wrapper, which does the two accesses in guest order. (The host
 * access itself may be unaligned: the page is normal memory.) */
static INLINE void EmitUnalignedSamePage(a64_emit* m, const UPair* u, a64_label* slow)
{
	a64_and_imm(m, A64_W(11), A64_W(0), 0xfff);
	a64_cmp_imm(m, A64_W(11), u->is64 ? 0x1000 - 8 : 0x1000 - 4);
	a64_b_cond(m, slow, A64_HI);
}

static void EmitUnalignedPair(a64_emit* m, a64r gpr, const UPair* u)
{
	{ const a64r a = SrcGpr(m, gpr, u->rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), u->off); }
	if (u->load)
	{
		const uint64_t fn = u->is64 ? ((uint64_t)(&eeReadU64_arm64))
		                           : ((uint64_t)(&eeReadU32_arm64));
		if (FastmemOk(s_emit_pc))
		{
			{
				const size_t fm_site = FmSiteBegin(m);
				if (u->is64) a64_ldr(m, A64_X(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				else        a64_ldr(m, A64_W(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				FmSiteEnd(fm_site);
			}
			DeferFastmemStub(m, fn, 0, 0);
		}
		else if (InlineVmapEnabled())
		{
			VmSlow* v = VmSlowBegin();
			EmitUnalignedSamePage(m, u, &v->slow);
			EmitVmapLookup(m, &v->slow);
			if (u->is64) a64_ldr(m, A64_X(0), a64_mem_off(A64_X(10), 0));
			else        a64_ldr(m, A64_W(0), a64_mem_off(A64_X(10), 0));
			VmSlowEnd(m, v, fn, 0, 0);
		}
		else { a64_mov_imm(m, A64_X(16), fn); a64_blr(m, A64_X(16)); EmitTlbCheck(m); }
		if (!u->is64)
			a64_sxtw(m, A64_X(0), A64_W(0)); /* LWL/LWR pairs sign-extend, exactly like LW */
		StoreGpr(m, A64_X(0), gpr, u->rt);
	}
	else
	{
		uint64_t fn;
		LoadGpr(m, A64_X(1), gpr, u->rt);
		fn = u->is64 ? ((uint64_t)(&eeWriteU64_arm64))
		                           : ((uint64_t)(&eeWriteU32_arm64));
		if (FastmemOk(s_emit_pc))
		{
			{
				const size_t fm_site = FmSiteBegin(m);
				if (u->is64) a64_str(m, A64_X(1), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				else        a64_str(m, A64_W(1), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				FmSiteEnd(fm_site);
			}
			DeferFastmemStub(m, fn, 0, 0);
		}
		else if (InlineVmapEnabled())
		{
			VmSlow* v = VmSlowBegin();
			EmitUnalignedSamePage(m, u, &v->slow);
			EmitVmapLookupStore(m, &v->slow);
			if (u->is64) a64_str(m, A64_X(1), a64_mem_off(A64_X(10), 0));
			else        a64_str(m, A64_W(1), a64_mem_off(A64_X(10), 0));
			VmSlowEnd(m, v, fn, 0, 0);
		}
		else { a64_mov_imm(m, A64_X(16), fn); a64_blr(m, A64_X(16)); EmitTlbCheck(m); }
	}
}


/* C.78: compile-time state of the run-hoisted macro bracket: true while the
 * emitted code has x19 == &vuRegs[0] (and x27 == &microVU0) left over from
 * a previous macro op of the same run whose endMacroOp skipped the restore. */
static bool s_x19HeldVu = false;

/* C.78: force-close a held bracket -- repoint x19 back at cpuRegs so the
 * code emitted next (interp call, block tail) sees the EE base again. Cold
 * path: only reachable if an op inside an analyzed run refuses native
 * emission, which the shared predicate (Cop2NativeMacroAlu vs the gates
 * below) is supposed to rule out. Invalidate the run so the next macro op
 * re-analyzes and re-opens a fresh bracket (with its VU0 sync). */
static void Cop2CloseHold(a64_emit* m, a64r gpr)
{
	if (!s_x19HeldVu)
		return;
	a64_mov_imm(m, gpr, ((uint64_t)(&cpuRegs)));
	s_x19HeldVu = false;
	Cop2RunInvalidate();
}

static bool EmitCop2Macro(a64_emit* m, a64r gpr, u32 insn)
{
	EEINST* saved_inst;
	bool in_run = false;
	bool hoist;
	bool first;
	bool last;
	a64_emit* saved_asm;
	u8* saved_ptr;
	size_t saved_cap;
	bool ok;
	if (!recVUMacroIsMode0(insn))
		{ Cop2CloseHold(m, gpr); return false; } /* CALLMS/CALLMSR/unknown -> C.29-1 interp call */
	/* The emitters call stubs in microVU0's code cache: none, no native op. */
	if (!vucpu_rec_vu_ready(0))
		{ Cop2CloseHold(m, gpr); return false; }
	/* VCLIP stays on the interpreter call PERMANENTLY (C.30-4 root cause,
	 * GT3 black road): the interpreter's macro path keeps the live clip
	 * shift register in VU->clipflag and commits it to VI[REG_CLIP_FLAG]
	 * through the FMAC pipeline -- i.e. VI lags the live value by one op.
	 * GT3 reads the flag via CFC2 tens of thousands of times per race and
	 * depends on that delayed view; the native emitter's immediate
	 * read-shift-write on VI hands CFC2 a value shifted 6 bits too far
	 * and the road-chunk culling goes wrong. A native version would have
	 * to replicate the delayed commit (VI = old clipflag; clipflag = new)
	 * -- not worth it for an op this rare next to the ALU stream. */
	if ((insn & 0x3f) >= 0x3c && ((insn & 3) | ((insn >> 4) & 0x7c)) == 0x1f)
		{ Cop2CloseHold(m, gpr); return false; }

	s_cop2AllLive.info = EEINST_COP2_DENORMALIZE_STATUS_FLAG | EEINST_COP2_NORMALIZE_STATUS_FLAG |
	                     EEINST_COP2_STATUS_FLAG | EEINST_COP2_MAC_FLAG | EEINST_COP2_CLIP_FLAG |
	                     EEINST_COP2_SYNC_VU0 | EEINST_COP2_FINISH_VU0 | EEINST_COP2_FLUSH_VU0_REGISTERS;
	saved_inst = g_pCurInstInfo;
	/* C.66: real per-op liveness from the run analysis; the static all-live
	 * record only remains for an
	 * op the analyzer would not include (should not happen -- the same
	 * predicate guards both). C.78: the analysis moved ahead of the VU0
	 * sync + cache retire so the run boundaries can gate them too. */
	g_pCurInstInfo = &s_cop2AllLive;
	if (s_emit_pc < s_cop2RunStart || s_emit_pc >= s_cop2RunEnd)
		Cop2AnalyzeRun(s_emit_pc);
	if (s_emit_pc >= s_cop2RunStart && s_emit_pc < s_cop2RunEnd)
	{
		g_pCurInstInfo = &s_cop2Run[(s_emit_pc - s_cop2RunStart) >> 2];
		in_run = true;
	}
	/* C.78: hoist the per-op bracket overhead to once per run. First op of
	 * a run: VU0 sync + x19/x27 materialization (setupMacroOp reads
	 * g_cop2MacroFirst); ops after it skip both -- between the ops of a run
	 * nothing else is emitted, no event test runs (events fire at block
	 * tails), and no run op can start a VU0 microprogram (CALLMS and CTC2
	 * CMSAR1 are excluded from runs by the analyzer), so VU0 stays idle and
	 * x19/x27 stay valid for the run's whole emitted extent. The last op
	 * restores x19 in endMacroOp (g_cop2MacroLast). */
	hoist = in_run;
	first = !hoist || !s_x19HeldVu;
	last = !hoist || (s_emit_pc + 4 >= s_cop2RunEnd);
	g_cop2MacroFirst = first;
	g_cop2MacroLast  = last;

	/* The macro emitters clobber gprF0 (w23 -- one of OUR cache slots) and
	 * run their own VI-GPR allocator (macro mode excludes x19-x26; x27 is
	 * untracked but our cache is dead after this anyway): retire the guest
	 * GPR cache exactly like an interp-call would. Mid-run this emits
	 * nothing (the first op already retired it and nothing refilled it). */
	RcFlushDirty(&s_rc, m, gpr);
	RcReset(&s_rc);

	/* Conservative VU0 sync (their aR5900 does this analysis-driven): a
	 * macro op reads/writes VU0 state, so any in-flight VU0 microprogram
	 * must finish first. The interpreter ops self-sync the same way.
	 * C.78: once per run (see above). */
	if (first)
	{
		a64_label vu0_idle = A64_LABEL_INIT;
		a64_ldr(m, A64_W(0), AbsMem(m, A64_X(10), &vuRegs[0].VI[REG_VPU_STAT].UL, 4)); /* C.78: adrp fold */
		a64_tbz(m, A64_W(0), 0, &vu0_idle); /* VPU_STAT bit0 = VU0 running */
		a64_mov_imm(m, A64_X(16), ((uint64_t)(&_vu0FinishMicro)));
		a64_blr(m, A64_X(16));
		a64_bind(m, &vu0_idle);
	}
	cpuRegs.code = insn; /* emit-time input: the emitters' _Fs_/_Ft_/... macros read it */

	saved_asm = armAsm;
	saved_ptr = armAsmPtr;
	saved_cap = armAsmCapacity;
	armAsm = m;
	armAsmPtr = a64_start(m);
	armAsmCapacity = a64_capacity(m);

	ok = recVUMacroEmitMode0(insn);

	armAsm = saved_asm;
	armAsmPtr = saved_ptr;
	armAsmCapacity = saved_cap;
	g_pCurInstInfo = saved_inst;
	/* C.78: a non-last run op skipped its endMacroOp restore -- record that
	 * the emitted stream is mid-bracket. A dispatch miss (should not happen
	 * after recVUMacroIsMode0) emits nothing, so a bracket held from a
	 * previous op must be closed before the interp-call fallback. */
	if (ok)
		s_x19HeldVu = hoist && !last;
	else
		Cop2CloseHold(m, gpr);
	return ok;
}

/* ---- C.58: native COP2 transfers (QMFC2 / CFC2 / QMTC2 / CTC2) ----
 *
 * Once the VU0 syncs are done these are plain register moves, but they were
 * still going out through EmitInterpOpCall, which flushes the GPR register
 * cache before the call and drops the whole thing afterwards -- expensive in
 * a COP2-heavy block. Emit them natively instead, mirroring VU0.c exactly:
 *
 * * every one of them calls vu0Sync() first;
 * * the interlock bit is cpuRegs.code & 1, which we know while COMPILING,
 * so the _vu0FinishMicro/_vu0WaitMicro call is only emitted when it is
 * actually set (it usually isn't);
 * * CFC2's REG_R case writes only UL[0] and leaves UL[1] alone, while the
 * general case sign-extends into UL[1] -- i.e. a 64-bit signed store. The
 * upper 64 bits of the 128-bit GPR are untouched in both, so the write is
 * a read-modify-write of the low half, not a StoreGpr;
 * * CTC2 to FBRST or CMSAR1 resets a VU / kicks off a VU1 microprogram, and
 * MAC_FLAG/TPC/VPU_STAT are read-only. The side-effect pair stays on the
 * interpreter call (return false); the read-only ones become no-ops (but
 * still sync).
 *
 * vu0Sync() reads cpuRegs.cycle, which inside a JIT block only advances at
 * block boundaries -- exactly as it did through the interpreter call, so this
 * changes nothing about VU0 timing (same argument as MFC0 Count, C.18).
 * Must agree with EmitCop2Transfer exactly: IsTranslatable and the emitter
 * have to make the same call, or the block builder and the delay-slot path
 * disagree about where a block ends. */
static INLINE bool Cop2XferSupported(u32 insn)
{
	const u32 rs = (insn >> 21) & 31;
	const u32 fs = (insn >> 11) & 31;
	if (rs != 0x01 && rs != 0x02 && rs != 0x05 && rs != 0x06)
		return false; /* CALLMS/CALLMSR and friends stay interpreted */
	/* CTC2 to FBRST resets a VU and to CMSAR1 kicks off a VU1 microprogram:
	 * side effects not worth open-coding. */
	if (rs == 0x06 && fs != 0 && (fs == REG_FBRST || fs == REG_CMSAR1))
		return false;
	return true;
}

static bool EmitCop2Transfer(a64_emit* m, a64r gpr, u32 insn)
{
	u32 rs;
	u32 rt;
	u32 fs;
	bool interlock;
	bool is_read;
	if (!Cop2XferSupported(insn))
		return false;

	rs = (insn >> 21) & 31; /* COP2 sub-op */
	rt = (insn >> 16) & 31;
	fs = (insn >> 11) & 31; /* rd slot */
	interlock = (insn & 1) != 0;

	is_read = (rs == 0x01 || rs == 0x02); /* QMFC2 / CFC2 */

	a64_mov_imm(m, A64_X(16), ((uint64_t)(&vu0Sync)));
	a64_blr(m, A64_X(16));
	if (interlock)
	{
		a64_mov_imm(m, A64_X(16), is_read ? ((uint64_t)(&_vu0FinishMicro))
		                   : ((uint64_t)(&_vu0WaitMicro)));
		a64_blr(m, A64_X(16));
	}

	switch (rs)
	{
		case 0x01: /* QMFC2 rt, fs: GPR[rt].UQ = VF[fs].UQ */
			if (!rt) return true;
			a64_ldr(m, A64_Q(0), AbsMem(m, A64_X(10), &vuRegs[0].VF[fs], 16)); /* C.78: adrp fold */
			a64_str(m, A64_Q(0), a64_mem_off(gpr, rt * 16));
			RcInvalidate(&s_rc, rt); /* 128-bit write bypasses StoreGpr */
			return true;

		case 0x05: /* QMTC2 rt, fs: VF[fs].UQ = GPR[rt].UQ  (fs == 0 is a no-op) */
			if (!fs) return true;
			RcFlushReg(&s_rc, m, gpr, rt); /* the 128-bit source is read from memory */
			a64_ldr(m, A64_Q(0), a64_mem_off(gpr, rt * 16));
			a64_str(m, A64_Q(0), AbsMem(m, A64_X(10), &vuRegs[0].VF[fs], 16)); /* C.78: adrp fold */
			return true;

		case 0x02: /* CFC2 rt, fs */
		{
			if (!rt) return true;
			a64_ldr(m, A64_W(0), AbsMem(m, A64_X(10), &vuRegs[0].VI[fs], 4)); /* C.78: adrp fold */
			RcFlushReg(&s_rc, m, gpr, rt); /* read-modify-write of GPR memory below */
			if (fs == REG_R)
			{
				/* UL[0] = VI[R] & 0x7fffff; UL[1] untouched. */
				a64_and_imm(m, A64_W(0), A64_W(0), 0x7fffff);
				a64_ldr(m, A64_X(1), a64_mem_off(gpr, rt * 16));
				a64_bfi(m, A64_X(1), A64_X(0), 0, 32);
				a64_str(m, A64_X(1), a64_mem_off(gpr, rt * 16));
			}
			else
			{
				/* UL[0] = VI[fs]; UL[1] = sign of it -- a 64-bit signed store. */
				a64_sxtw(m, A64_X(0), A64_W(0));
				a64_str(m, A64_X(0), a64_mem_off(gpr, rt * 16));
			}
			RcInvalidate(&s_rc, rt);
			return true;
		}

		case 0x06: /* CTC2 rt, fs */
		{
			a64r src;
			a64_mem vi;
			if (!fs) return true;
			if (fs == REG_MAC_FLAG || fs == REG_TPC || fs == REG_VPU_STAT)
				return true; /* read-only: the syncs above are the whole op */
			src = SrcGpr(m, gpr, rt, A64_X(0));
			vi = AbsMem(m, A64_X(10), &vuRegs[0].VI[fs], 4); /* C.78: adrp fold */
			if (fs == REG_R)
			{
				a64_and_imm(m, A64_W(1), a64_asw(src), 0x7fffff);
				a64_orr_imm(m, A64_W(1), A64_W(1), 0x3f800000);
				a64_str(m, A64_W(1), vi);
			}
			else if (fs == REG_STATUS_FLAG)
			{
				/* only the sticky flags are written (VU0.c CTC2) */
				a64_ldr(m, A64_W(2), vi);
				a64_and_imm(m, A64_W(2), A64_W(2), 0x3f);
				a64_and_imm(m, A64_W(1), a64_asw(src), 0xfc0);
				a64_orr(m, A64_W(1), A64_W(1), A64_W(2));
				a64_str(m, A64_W(1), vi);
			}
			else if (fs == REG_CLIP_FLAG)
			{
				/* VCLIP runs on the interpreter here, and its shift
				 * register is VU0.clipflag, not VI: set both, as VU0.c's
				 * CTC2 does, or the next VCLIP shifts the old flags in */
				a64_str(m, a64_asw(src), vi);
				a64_str(m, a64_asw(src), AbsMem(m, A64_X(10), &vuRegs[0].clipflag, 4));
			}
			else
			{
				a64_str(m, a64_asw(src), vi);
			}
			return true;
		}
	}
	return false;
}

/* QFSRV is MMI1 (funct 0x28) sub 0x1b -- NOT MMI3 (0x29), whose sub 0x1b is
 * PCPYH. The first C.18 cut called QFSRV() on PCPYH instructions (the
 * GT3-attract breaker at funct=29/sub=1b) and broke MMX7's post-logo
 * progression -- same shifted-table bug class as the C.10 DADDU miscompile. */
static INLINE bool IsQfsrv(u32 insn) { return (insn & 0x3f) == 0x28 && ((insn >> 6) & 0x1f) == 0x1b; }
static INLINE bool IsPcpyh(u32 insn) { return (insn & 0x3f) == 0x29 && ((insn >> 6) & 0x1f) == 0x1b; }

/* vu0Sync() returns at once unless VU0 is running (VPU_STAT bit 0): test
 * that here and call it, out of line, only then */
static INLINE void EmitVu0SyncIfRunning(a64_emit* m)
{
	VmSlow* v = VmSlowBegin();
	a64_ldr(m, A64_W(16), AbsMem(m, A64_X(16), &vuRegs[0].VI[REG_VPU_STAT].UL, 4));
	a64_tst_imm(m, A64_W(16), 1);
	a64_b_cond(m, &v->slow, A64_NE);
	VmSlowEnd(m, v, ((uint64_t)(&vu0Sync)), 2, 0);
}

static bool EmitSimple(a64_emit* m, a64r gpr, u32 insn)
{
	u32 op;
	u32 rs, rt, rd, sa;
	u32 funct;
	int32_t simm;
	uint64_t simm64;
	u32 zimm;
	s_rc.pinned = 0; /* new op: previous op's Register handles are dead */
	op = insn >> 26;
	rs = (insn >> 21) & 31; rt = (insn >> 16) & 31; rd = (insn >> 11) & 31; sa = (insn >> 6) & 31;
	funct = insn & 0x3f;
	simm = (int16_t)(insn & 0xffff);
	simm64 = (uint64_t)(int64_t)simm;
	zimm = insn & 0xffff;

	switch (op)
	{
		case 0x00:
			switch (funct)
			{
				/* 32-bit shifts -> sign-extend to 64 (direct-to-cache, C.27-3) */
				case 0x00: /* SLL */
				case 0x02: /* SRL */
				case 0x03: /* SRA: each the shift and its sign extension as one bitfield move */
					if (rd) { ee_shiftpair_field f; const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), d = DstGpr(m, gpr, rd, A64_X(0)); ee_shiftpair_single(insn, &f); ee_shiftpair_emit(m, d, a, &f); FinishDst(m, gpr, rd, d); } return true;
				case 0x04: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), b = SrcGpr(m, gpr, rs, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsl(m, a64_asw(d), a64_asw(a), a64_asw(b)); a64_sxtw(m, d, a64_asw(d)); FinishDst(m, gpr, rd, d); } return true; /* SLLV */
				case 0x06: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), b = SrcGpr(m, gpr, rs, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsr(m, a64_asw(d), a64_asw(a), a64_asw(b)); a64_sxtw(m, d, a64_asw(d)); FinishDst(m, gpr, rd, d); } return true; /* SRLV */
				case 0x07: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), b = SrcGpr(m, gpr, rs, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_asr(m, a64_asw(d), a64_asw(a), a64_asw(b)); a64_sxtw(m, d, a64_asw(d)); FinishDst(m, gpr, rd, d); } return true; /* SRAV */
				/* 32-bit add/sub -> sign-extend to 64
				 * ADD/SUB trap on signed overflow; the x86 rec does not emulate that
				 * exception and neither do we for ADDI/DADDI, so they are ADDU/SUBU. */
				case 0x20:
				case 0x21: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_add(m, a64_asw(d), a64_asw(a), a64_asw(b)); a64_sxtw(m, d, a64_asw(d)); FinishDst(m, gpr, rd, d); } return true; /* ADD/ADDU */
				case 0x22:
				case 0x23: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_sub(m, a64_asw(d), a64_asw(a), a64_asw(b)); a64_sxtw(m, d, a64_asw(d)); FinishDst(m, gpr, rd, d); } return true; /* SUB/SUBU */
				/* 64-bit logic / set / add / sub */
				case 0x24: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_and(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* AND */
				case 0x25: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_orr(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* OR */
				case 0x26: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_eor(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* XOR */
				case 0x27: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_orr(m, d, a, b); a64_mvn(m, d, d); FinishDst(m, gpr, rd, d); } return true; /* NOR */
				case 0x2a: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_cmp(m, a, b); a64_cset(m, d, A64_LT); FinishDst(m, gpr, rd, d); } return true; /* SLT */
				case 0x2b: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_cmp(m, a, b); a64_cset(m, d, A64_LO); FinishDst(m, gpr, rd, d); } return true; /* SLTU */
				/* funct map: 0x2c=DADD 0x2d=DADDU 0x2e=DSUB 0x2f=DSUBU (the
				 * interpreter's DADD/DSUB don't trap on overflow, so both
				 * pairs emit the same Add/Sub). 0x2d used to emit Sub --
				 * every real DADDU rd,rs,rt computed rs-rt; it survived boot
				 * because `move rd,rs` == `daddu rd,rs,$zero` where rs-0 is
				 * accidentally correct (MMX7 post-logo stall, C.9). */
				case 0x2c:
				case 0x2d: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_add(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* DADD/DADDU */
				case 0x2e:
				case 0x2f: if (rd) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), b = SrcGpr(m, gpr, rt, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_sub(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* DSUB/DSUBU */
				/* 64-bit shifts (variable) */
				case 0x14: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), b = SrcGpr(m, gpr, rs, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsl(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* DSLLV */
				case 0x16: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), b = SrcGpr(m, gpr, rs, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsr(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* DSRLV */
				case 0x17: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), b = SrcGpr(m, gpr, rs, A64_X(1)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_asr(m, d, a, b); FinishDst(m, gpr, rd, d); } return true; /* DSRAV */
				/* 64-bit shifts (immediate) */
				case 0x38: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsl_imm(m, d, a, sa);      FinishDst(m, gpr, rd, d); } return true; /* DSLL */
				case 0x3a: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsr_imm(m, d, a, sa);      FinishDst(m, gpr, rd, d); } return true; /* DSRL */
				case 0x3b: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_asr_imm(m, d, a, sa);      FinishDst(m, gpr, rd, d); } return true; /* DSRA */
				case 0x3c: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsl_imm(m, d, a, sa + 32); FinishDst(m, gpr, rd, d); } return true; /* DSLL32 */
				case 0x3e: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_lsr_imm(m, d, a, sa + 32); FinishDst(m, gpr, rd, d); } return true; /* DSRL32 */
				case 0x3f: if (rd) { const a64r a = SrcGpr(m, gpr, rt, A64_X(0)), d = DstGpr(m, gpr, rd, A64_X(0)); a64_asr_imm(m, d, a, sa + 32); FinishDst(m, gpr, rd, d); } return true; /* DSRA32 */
				/* HI/LO moves + integer mult/div (bit-exact, sign-extended results) */
				case 0x10: case 0x11: case 0x12: case 0x13: /* MFHI/MTHI/MFLO/MTLO */
				case 0x18: case 0x19: case 0x1a: case 0x1b: /* MULT/MULTU/DIV/DIVU */
					EmitMulDiv(m, gpr, funct, rs, rt, rd, 0); return true;
				/* SYNC is architecturally a barrier; the interpreter's SYNC()
				 * body is empty, so it translates to pure cycle bookkeeping. */
				case 0x0f: return true;
				/* MFSA/MTSA: the shift-amount register (also written by
				 * MTSAB/MTSAH, read by QFSRV). MFSA zero-extends sa into
				 * rd (interp: GPR[rd].UD[0] = (u64)cpuRegs.sa). */
				case 0x28:
					if (rd)
					{
						const a64r d = DstGpr(m, gpr, rd, A64_X(0));
						a64_ldr(m, a64_asw(d), RegsField(&cpuRegs.sa)); /* 32-bit load zero-extends */
						FinishDst(m, gpr, rd, d);
					}
					return true;
				case 0x29:
					/* MTSA: sa is four bits (a byte count for QFSRV), so
					 * mask like recMTSA and the interpreter do. */
					LoadGpr(m, A64_X(0), gpr, rs);
					a64_and_imm(m, A64_W(0), A64_W(0), 0xf);
					a64_str(m, A64_W(0), RegsField(&cpuRegs.sa));
					return true;
				/* MOVZ/MOVN: rd = rs when rt ==/!= 0 (full 64-bit compare),
				 * rd unchanged otherwise. */
				case 0x0a:
				case 0x0b:
					if (rd)
					{
						const a64r a = SrcGpr(m, gpr, rs, A64_X(0));
						const a64r b = SrcGpr(m, gpr, rt, A64_X(1));
						const a64r dold = SrcGpr(m, gpr, rd, A64_X(2)); /* OLD rd value */
						const a64r d = DstGpr(m, gpr, rd, A64_X(2)); /* same slot / same scratch */
						a64_cmp_imm(m, b, 0);
						a64_csel(m, d, a, dold, funct == 0x0a ? A64_EQ : A64_NE);
						FinishDst(m, gpr, rd, d);
					}
					return true;
				default: return false;
			}
		/* ADDI/DADDI (0x08/0x18): the R5900's overflow trap is dropped, exactly
		 * like the upstream x86 recompiler (recADDIU just calls recADDI, which
		 * never checks overflow -- no game relies on the exception). So they are
		 * emitted identically to ADDIU/DADDIU. C.42. */
		case 0x08: /* ADDI */
		/* C.57: fold the immediate into the add (the emitter materializes a scratch
		 * itself if it doesn't fit an add/sub imm, i.e. never worse), and skip
		 * the add entirely when rs is r0 -- `li` is everywhere and cost three
		 * instructions: a zero into a scratch, the immediate into another, then
		 * the add. Safe for the same reason as C.48: SrcGpr(r0) hands back a
		 * scratch holding zero, never xzr (xzr in the Rn slot of an immediate
		 * add encodes SP). */
		case 0x09: if (rt) {
			/* NB: the source must be claimed BEFORE the destination -- for the
			 * very common rs == rt form, DstGpr would otherwise hand back a
			 * slot it never loaded and SrcGpr would read garbage out of it. */
			if (!rs) { const a64r d = DstGpr(m, gpr, rt, A64_X(0)); a64_mov_imm(m, d, ((int64_t)(simm))); FinishDst(m, gpr, rt, d); }
			else { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), d = DstGpr(m, gpr, rt, A64_X(0)); a64_add_imm(m, a64_asw(d), a64_asw(a), simm); a64_sxtw(m, d, a64_asw(d)); FinishDst(m, gpr, rt, d); }
			} return true; /* ADDIU */
		case 0x18: /* DADDI */
		case 0x19: if (rt) { /* C.57 (same source-before-destination rule as ADDIU) */
			if (!rs) { const a64r d = DstGpr(m, gpr, rt, A64_X(0)); a64_mov_imm(m, d, simm64); FinishDst(m, gpr, rt, d); }
			else { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), d = DstGpr(m, gpr, rt, A64_X(0)); a64_add_imm(m, d, a, simm64); FinishDst(m, gpr, rt, d); }
			} return true; /* DADDIU */
		case 0x0a: if (rt) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), d = DstGpr(m, gpr, rt, A64_X(0)); a64_mov_imm(m, A64_X(1), simm64); a64_cmp(m, a, A64_X(1)); a64_cset(m, d, A64_LT); FinishDst(m, gpr, rt, d); } return true; /* SLTI */
		case 0x0b: if (rt) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), d = DstGpr(m, gpr, rt, A64_X(0)); a64_mov_imm(m, A64_X(1), simm64); a64_cmp(m, a, A64_X(1)); a64_cset(m, d, A64_LO); FinishDst(m, gpr, rt, d); } return true; /* SLTIU */
		case 0x0c: if (rt) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), d = DstGpr(m, gpr, rt, A64_X(0)); a64_and_imm(m, d, a, (uint64_t)zimm); FinishDst(m, gpr, rt, d); } return true; /* ANDI (a mask an immediate encodes is one instruction) */
		case 0x0d: if (rt) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), d = DstGpr(m, gpr, rt, A64_X(0)); a64_mov_imm(m, A64_X(1), (uint64_t)zimm); a64_orr(m, d, a, A64_X(1)); FinishDst(m, gpr, rt, d); } return true; /* ORI */
		case 0x0e: if (rt) { const a64r a = SrcGpr(m, gpr, rs, A64_X(0)), d = DstGpr(m, gpr, rt, A64_X(0)); a64_mov_imm(m, A64_X(1), (uint64_t)zimm); a64_eor(m, d, a, A64_X(1)); FinishDst(m, gpr, rt, d); } return true; /* XORI */
		case 0x0f: if (rt) { const a64r d = DstGpr(m, gpr, rt, A64_X(0)); a64_mov_imm(m, a64_asw(d), zimm << 16); a64_sxtw(m, d, a64_asw(d)); FinishDst(m, gpr, rt, d); } return true; /* LUI */

		/* REGIMM (0x01): only MTSAB/MTSAH here -- the branches (BLTZ/BGEZ/
		 * B*ZAL/likely) are handled by EmitBranch. MTSAB/MTSAH write the
		 * shift-amount register cpuRegs.sa (read by QFSRV). rt selects the op. */
		case 0x01:
		{
			const u32 rtf = (insn >> 16) & 31;
			if (rtf == 0x18) /* MTSAB: sa = (rs.UL[0] & 0xF) ^ (imm & 0xF) */
			{
				LoadGpr(m, A64_X(0), gpr, rs); a64_and_imm(m, A64_W(0), A64_W(0), 0xF);
				a64_eor_imm(m, A64_W(0), A64_W(0), (u32)(zimm & 0xF));
				a64_str(m, A64_W(0), RegsField(&cpuRegs.sa));
				return true;
			}
			if (rtf == 0x19) /* MTSAH: sa = ((rs.UL[0] & 0x7) ^ (imm & 0x7)) << 1 */
			{
				LoadGpr(m, A64_X(0), gpr, rs); a64_and_imm(m, A64_W(0), A64_W(0), 0x7);
				a64_eor_imm(m, A64_W(0), A64_W(0), (u32)(zimm & 0x7));
				a64_lsl_imm(m, A64_W(0), A64_W(0), 1);
				a64_str(m, A64_W(0), RegsField(&cpuRegs.sa));
				return true;
			}
			return false; /* branches -> EmitBranch */
		}

		/* Loads (LB/LBU/LH/LHU/LW/LWU/LD). Address = rs.UL[0] + simm (32-bit).
		 * The interpreter cancels (fastjmp) on a misaligned LH/LW/LD, so do the
		 * same; reads run even when rt==0 (side effects). Memory goes through
		 * the EE vtlb wrappers. gpr (x19) is callee-saved across the calls. */
		case 0x20: case 0x24: case 0x21: case 0x25: case 0x23: case 0x27: case 0x37:
		{
			u32 amask;
			uint64_t fn;
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			amask = (op == 0x37) ? 7 : (op == 0x23 || op == 0x27) ? 3 : (op == 0x21 || op == 0x25) ? 1 : 0;
			EmitMisalignGuard(m, amask); /* C.53: cold path lives out of line */
			fn = (op == 0x37) ? ((uint64_t)(&eeRead64_arm64))
			            : (op == 0x23 || op == 0x27) ? ((uint64_t)(&eeRead32_arm64))
			            : (op == 0x21 || op == 0x25) ? ((uint64_t)(&eeRead16_arm64))
			            : ((uint64_t)(&eeRead8_arm64));
			if (FastmemOk(s_emit_pc))
			{
				/* One-instruction access; the stub after it is dead code
				 * until a fault patches the access into `b stub`. Ldrb/Ldrh/
				 * Ldr w0 zero-extend into x0 exactly like the u32-returning
				 * wrappers, so the value semantics are unchanged. */
				{
				const size_t fm_site = FmSiteBegin(m);
				switch (op)
					{
						case 0x20: case 0x24: a64_ldrb(m, A64_W(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* LB/LBU */
						case 0x21: case 0x25: a64_ldrh(m, A64_W(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* LH/LHU */
						case 0x23: case 0x27: a64_ldr(m, A64_W(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* LW/LWU */
						default:              a64_ldr(m, A64_X(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* LD */
					}
				FmSiteEnd(fm_site);
			}
				DeferFastmemStub(m, fn, 0, 0);
			}
			else if (InlineVmapEnabled())
			{
				/* Inline vtlb direct case; handlers (hw regs) fall back to
				 * the wrapper call. Same value semantics: Ldrb/Ldrh/Ldr w0
				 * zero-extend into x0 exactly like the u32-returning
				 * wrappers. */
				VmSlow* v = VmSlowBegin();
				EmitVmapLookup(m, &v->slow);
				switch (op)
				{
					case 0x20: case 0x24: a64_ldrb(m, A64_W(0), a64_mem_off(A64_X(10), 0)); break; /* LB/LBU */
					case 0x21: case 0x25: a64_ldrh(m, A64_W(0), a64_mem_off(A64_X(10), 0)); break; /* LH/LHU */
					case 0x23: case 0x27: a64_ldr(m, A64_W(0), a64_mem_off(A64_X(10), 0)); break; /* LW/LWU */
					default:              a64_ldr(m, A64_X(0), a64_mem_off(A64_X(10), 0)); break; /* LD */
				}
				VmSlowEnd(m, v, fn, 0, 0);
			}
			else { a64_mov_imm(m, A64_X(16), fn); a64_blr(m, A64_X(16)); EmitTlbCheck(m); } /* result in x0 (u32 returns are zero-extended in x0) */
			if (rt)
			{
				switch (op)
				{
					case 0x20: a64_sxtb(m, A64_X(0), A64_W(0)); break; /* LB */
					case 0x21: a64_sxth(m, A64_X(0), A64_W(0)); break; /* LH */
					case 0x23: a64_sxtw(m, A64_X(0), A64_W(0)); break; /* LW */
					default: break; /* LBU/LHU/LWU (zero-extended), LD (full 64) */
				}
				StoreGpr(m, A64_X(0), gpr, rt);
			}
			return true;
		}
		/* Unaligned load family (LWL/LWR/LDL/LDR): merge with the existing rt
		 * contents at the aligned address, no misalign exception -- a plain
		 * helper call that mirrors the interpreter op exactly (C.16). These
		 * were the top handoff cause in GT3's attract (LDL+LDR alone ~865M
		 * interpreted ops / 10500 frames). */
		case 0x22: case 0x26: case 0x1a: case 0x1b:
		{
			uint64_t fn;
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_mov_imm(m, A64_W(1), rt);
			RcFlushReg(&s_rc, m, gpr, rt); /* the helper READS GPR[rt] for the merge */
			fn = (op == 0x22) ? ((uint64_t)(&eeLWL_arm64))
			                  : (op == 0x26) ? ((uint64_t)(&eeLWR_arm64))
			                  : (op == 0x1a) ? ((uint64_t)(&eeLDL_arm64))
			                  :                ((uint64_t)(&eeLDR_arm64));
			a64_mov_imm(m, A64_X(16), fn); a64_blr(m, A64_X(16)); EmitTlbCheck(m);
			RcInvalidate(&s_rc, rt); /* ...and then writes it directly */
			return true;
		}
		/* Unaligned store family (SWL/SWR/SDL/SDR): read-modify-write of the
		 * aligned word/dword, same helper-call pattern. */
		case 0x2a: case 0x2e: case 0x2c: case 0x2d:
		{
			uint64_t fn;
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_mov_imm(m, A64_W(1), rt);
			RcFlushReg(&s_rc, m, gpr, rt); /* the helper reads GPR[rt] from memory */
			fn = (op == 0x2a) ? ((uint64_t)(&eeSWL_arm64))
			                  : (op == 0x2e) ? ((uint64_t)(&eeSWR_arm64))
			                  : (op == 0x2c) ? ((uint64_t)(&eeSDL_arm64))
			                  :                ((uint64_t)(&eeSDR_arm64));
			a64_mov_imm(m, A64_X(16), fn); a64_blr(m, A64_X(16)); EmitTlbCheck(m);
			return true;
		}
		/* Stores (SB/SH/SW/SD). */
		case 0x28: case 0x29: case 0x2b: case 0x3f:
		{
			u32 amask;
			uint64_t fn;
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			amask = (op == 0x3f) ? 7 : (op == 0x2b) ? 3 : (op == 0x29) ? 1 : 0;
			EmitMisalignGuard(m, amask); /* C.53: cold path lives out of line */
			LoadGpr(m, A64_X(1), gpr, rt); /* value (low bits used by the wrapper) */
			fn = (op == 0x3f) ? ((uint64_t)(&eeWrite64_arm64))
			            : (op == 0x2b) ? ((uint64_t)(&eeWrite32_arm64))
			            : (op == 0x29) ? ((uint64_t)(&eeWrite16_arm64))
			            : ((uint64_t)(&eeWrite8_arm64));
			if (FastmemOk(s_emit_pc))
			{
				/* A store into a write-protected RAM page (one holding
				 * compiled blocks) SIGSEGVs into the fault handler's SMC
				 * branch, which unprotects the page and drops the stale
				 * blocks before the kernel retries this store -- it never
				 * reaches the backpatch path, exactly like the INLINE
				 * stores below. */
				{
				const size_t fm_site = FmSiteBegin(m);
				switch (op)
					{
						case 0x28: a64_strb(m, A64_W(1), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* SB */
						case 0x29: a64_strh(m, A64_W(1), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* SH */
						case 0x2b: a64_str(m, A64_W(1), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* SW */
						default:   a64_str(m, A64_X(1), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0)); break; /* SD */
					}
				FmSiteEnd(fm_site);
			}
				DeferFastmemStub(m, fn, 0, 0);
			}
			else if (InlineVmapEnabled())
			{
				/* Inline direct store. A store into a write-protected RAM
				 * page (holding compiled blocks) SIGSEGVs -> vtlb
				 * PageFaultHandler -> mmap_ClearCpuBlock unprotects and
				 * drops the stale blocks -> the kernel retries this Str;
				 * identical flow to interpreter stores. */
				VmSlow* v = VmSlowBegin();
				EmitVmapLookupStore(m, &v->slow);
				switch (op)
				{
					case 0x28: a64_strb(m, A64_W(1), a64_mem_off(A64_X(10), 0)); break; /* SB */
					case 0x29: a64_strh(m, A64_W(1), a64_mem_off(A64_X(10), 0)); break; /* SH */
					case 0x2b: a64_str(m, A64_W(1), a64_mem_off(A64_X(10), 0)); break; /* SW */
					default:   a64_str(m, A64_X(1), a64_mem_off(A64_X(10), 0)); break; /* SD */
				}
				VmSlowEnd(m, v, fn, 0, 0);
			}
			else { a64_mov_imm(m, A64_X(16), fn); a64_blr(m, A64_X(16)); EmitTlbCheck(m); }
			return true;
		}
		/* PREF (0x33): the interpreter's PREF() body is empty (like SYNC),
		 * so it translates to pure cycle bookkeeping (Default=9). */
		case 0x33: return true;

		/* LQ/SQ (128-bit; the hardware silently aligns -- addr & ~0xf, no
		 * misalign exception). Previously untranslated: every LQ/SQ ended
		 * the block with an interpreter handoff, and they are everywhere in
		 * compiler-generated 128-bit copies. */
		case 0x1e: /* LQ */
		{
			if (!rt) return false; /* rt==0: rare, leave to interp */
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_and_imm(m, A64_W(0), A64_W(0), 0xfffffff0);
			if (FastmemOk(s_emit_pc))
			{
				/* Only the fastmem load can fault; patching it into `b stub`
				 * also skips the Str below, and the stub's wrapper writes
				 * GPR[rt] itself (x1 = &GPR[rt]), so the result lands in the
				 * same place either way -- which is why the resume point is
				 * AFTER the Str. */
				{
				const size_t fm_site = FmSiteBegin(m);
				a64_ldr(m, A64_Q(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				FmSiteEnd(fm_site);
			}
				a64_str(m, A64_Q(0), a64_mem_off(gpr, rt * 16));
				DeferFastmemStub(m, ((uint64_t)(&eeRead128_arm64)), 1, rt);
			}
			else if (InlineVmapEnabled())
			{
				/* (the stub's wrapper writes GPR[rt] itself, so it resumes
				 * after the Str) */
				VmSlow* v = VmSlowBegin();
				EmitVmapLookup(m, &v->slow);
				a64_ldr(m, A64_Q(0), a64_mem_off(A64_X(10), 0));
				a64_str(m, A64_Q(0), a64_mem_off(gpr, rt * 16));
				VmSlowEnd(m, v, ((uint64_t)(&eeRead128_arm64)), 1, rt);
			}
			else
			{
				a64_add_imm(m, A64_X(1), gpr, rt * 16);
				a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeRead128_arm64))); a64_blr(m, A64_X(16)); EmitTlbCheck(m);
			}
			RcInvalidate(&s_rc, rt); /* 128-bit write bypasses StoreGpr (both paths) */
			return true;
		}
		case 0x1f: /* SQ */
		{
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_and_imm(m, A64_W(0), A64_W(0), 0xfffffff0);
			RcFlushReg(&s_rc, m, gpr, rt); /* the 128-bit source is read from memory */
			if (FastmemOk(s_emit_pc))
			{
				/* The GPR-side load can't fault; the fastmem store is the
				 * patch site (the wrapper re-reads GPR[rt] via x1). */
				a64_ldr(m, A64_Q(0), a64_mem_off(gpr, rt * 16)); /* GPR.r[0] is kept zero */
				{
				const size_t fm_site = FmSiteBegin(m);
				a64_str(m, A64_Q(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				FmSiteEnd(fm_site);
			}
				DeferFastmemStub(m, ((uint64_t)(&eeWrite128_arm64)), 1, rt);
			}
			else if (InlineVmapEnabled())
			{
				VmSlow* v = VmSlowBegin();
				EmitVmapLookupStore(m, &v->slow);
				a64_ldr(m, A64_Q(0), a64_mem_off(gpr, rt * 16)); /* GPR.r[0] is kept zero */
				a64_str(m, A64_Q(0), a64_mem_off(A64_X(10), 0));
				VmSlowEnd(m, v, ((uint64_t)(&eeWrite128_arm64)), 1, rt);
			}
			else
			{
				a64_add_imm(m, A64_X(1), gpr, rt * 16);
				a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeWrite128_arm64))); a64_blr(m, A64_X(16)); EmitTlbCheck(m);
			}
			return true;
		}

		/* COP1. Cop1RegSupported decides: the register moves
		 * (MFC1/MTC1/CFC1/CTC1), the S-format arithmetic and compares,
		 * and the conversions are all emitted here. BC1 is declined by
		 * that predicate but is not a handoff -- it is a branch, and
		 * EmitBranch picks it up below alongside BC0x and BC2x.
		 *
		 * The one conditional is soft-float rec mode: the native
		 * arithmetic mirrors the old fpuDouble interpreter rather than
		 * the ps2float model, so with EnableFpuSoftFloat set the
		 * arithmetic falls back and only the bit moves, compares and
		 * conversions stay native. That setting is off by default, so
		 * the arithmetic is normally emitted. */
		case 0x11:
			if (!Cop1RegSupported(insn)) return false;
			EmitCop1Reg(m, gpr, insn);
			return true;

		/* MMI (128-bit parallel integer) -> NEON, for the bit-exact subset. */
		case 0x1c:
			/* Pipeline-1 mult/div + HI1/LO1 moves: the funct encodings match
			 * the SPECIAL forms exactly, only HI/LO shift up by 8 bytes.
			 * MADD/MADDU (funct 0x00/0x01) are pipeline 0; MADD1/MADDU1
			 * (0x20/0x21) pipeline 1. */
			switch (funct)
			{
				case 0x10: case 0x11: case 0x12: case 0x13: /* MFHI1/MTHI1/MFLO1/MTLO1 */
				case 0x18: case 0x19: case 0x1a: case 0x1b: /* MULT1/MULTU1/DIV1/DIVU1 */
					EmitMulDiv(m, gpr, funct, rs, rt, rd, 8);
					return true;
				case 0x00: case 0x01: /* MADD/MADDU */
					EmitMadd(m, gpr, funct == 0x01, rs, rt, rd, 0);
					return true;
				case 0x20: case 0x21: /* MADD1/MADDU1 */
					EmitMadd(m, gpr, funct == 0x21, rs, rt, rd, 8);
					return true;
			}
			/* C.63: PLZCW -- rd.UL[0..1] = count_leading_sign_bits(rs.SL[0..1]) - 1,
			 * which is exactly what AArch64's CLS computes (it excludes the sign
			 * bit). Only the low 64 bits of rd are written, like the interpreter. */
			if ((insn & 0x3f) == 0x04)
			{
				const u32 rd = (insn >> 11) & 31, rs = (insn >> 21) & 31;
				if (rd)
				{
					a64r d;
					const a64r a = SrcGpr(m, gpr, rs, A64_X(0));
					a64_cls(m, A64_W(1), a64_asw(a)); /* low word */
					a64_lsr_imm(m, A64_X(2), a, 32);
					a64_cls(m, A64_W(2), A64_W(2)); /* high word */
					a64_bfi(m, A64_X(1), A64_X(2), 32, 32); /* rd = lo | (hi << 32) */
					d = DstGpr(m, gpr, rd, A64_X(0));
					a64_mov(m, d, A64_X(1));
					FinishDst(m, gpr, rd, d);
				}
				return true;
			}
			if (MmiSupported(insn)) { EmitMmi(m, gpr, insn); return true; }
			if (MmiHiLoAction(insn)) { EmitMmiHiLo(m, gpr, insn); return true; } /* C.79 */
			if (MmiDivAction(insn)) { EmitMmiDiv(m, gpr, insn); return true; }
			if (MmiPermAction(insn)) { EmitMmiPerm(m, gpr, insn); return true; }
			if (MmiMulAction(insn)) { EmitMmiMul(m, gpr, insn); return true; }
			if (MmiMaccAction(insn)) { EmitMmiMacc(m, gpr, insn); return true; }
			if (MmiHmaccAction(insn)) { EmitMmiHmacc(m, gpr, insn); return true; }
			/* PCPYH: broadcast halfword 0 of each 64-bit half of rt across
			 * that half. Scalar: (u16)half * 0x0001000100010001. */
			if (IsPcpyh(insn))
			{
				if (rd)
				{
					RcFlushReg(&s_rc, m, gpr, rt); /* low half is read from memory */
					a64_ldrh(m, A64_W(0), a64_mem_off(gpr, rt * 16)); /* rt.US[0] (r0 memory kept zero) */
					a64_ldrh(m, A64_W(1), a64_mem_off(gpr, rt * 16 + 8)); /* rt.US[4] */
					a64_mov_imm(m, A64_X(2), 0x0001000100010001ull);
					a64_mul(m, A64_X(0), A64_X(0), A64_X(2));
					a64_mul(m, A64_X(1), A64_X(1), A64_X(2));
					a64_str(m, A64_X(0), a64_mem_off(gpr, rd * 16));
					a64_str(m, A64_X(1), a64_mem_off(gpr, rd * 16 + 8));
					RcInvalidate(&s_rc, rd); /* direct write bypasses StoreGpr */
				}
				return true;
			}
			/* QFSRV (quadword funnel shift by the SA register): interpreter
			 * implementation called INLINE (C.18). */
			if (IsQfsrv(insn))
			{
				EmitInterpOpCall(m, gpr, insn, &intQFSRV);
				return true;
			}
			return false;

		/* CACHE (0x2f): emulated D$ maintenance, contained side effects ->
		 * COP2 / VU0 macro mode (0x12), C.29-1: everything except the BC2
		 * branches (rs=0x08, control flow -> EmitBranch) executes via the
		 * interpreter's top-level COP2() dispatcher called INLINE, so VU0
		 * macro ALU ops / VCALLMS(R) / Q(M)FC2/CTC2/CFC2 no longer BREAK
		 * the block into an interpreter tail. All contained: no EE pc use,
		 * no exceptions; VU0 timing reads cpuRegs.cycle which only
		 * advances at branch boundaries -- identical in both execution
		 * modes (same argument as MFC0 Count, C.18). EmitInterpOpCall's
		 * FlushDirty-before covers QMTC2/CTC2 reading GPR memory and its
		 * cache Reset-after covers QMFC2/CFC2 writing it. The whole COP2
		 * opcode space is charged Default(9) by R5900OpcodeTables (the
		 * class table is disabled upstream), which OpCycles already does. */
		case 0x12:
			if (rs == 0x08) return false; /* BC2F/T(L) -> EmitBranch */
			/* C.30-2: SPECIAL1/2 ALU ops emit natively via the microVU0
			 * single-op emitters. */
			if (rs >= 0x10 && EmitCop2Macro(m, gpr, insn))
				return true;
			/* C.58: the COP2 transfers (QMFC2/CFC2/QMTC2/CTC2) are register
			 * moves once the VU0 syncs are out of the way -- no reason to pay
			 * an interpreter call, which also has to flush and then drop the
			 * whole GPR register cache. */
			if (EmitCop2Transfer(m, gpr, insn))
				return true;
			EmitInterpOpCall(m, gpr, insn, &intCOP2);
			return true;

		/* interpreter implementation called INLINE (C.18). Top GT3 attract
		 * block-breaker (19.4M handoffs / 10500 frames). */
		case 0x2f:
			EmitInterpOpCall(m, gpr, insn, &intCACHE);
			return true;

		/* COP0 (0x10): MFC0/MTC0 via INLINE interpreter call (C.18) -- MFC0
		 * Count reads cpuRegs.cycle which only advances at branch boundaries,
		 * identical in both execution modes; MTC0 Status/Config side effects
		 * live inside the op. BC0x (branches) and CO/TLB/ERET stay handoffs. */
		case 0x10:
			if (rs == 0x00)
			{
				/* MFC0 rt, rd. rd is a compile-time constant, so most of
				 * COP0.c's switch collapses to a load here rather than a
				 * call into the interpreter:
				 *
				 * 24        reads nothing at all, a plain nop
				 * 12        Status, masked to its implemented bits
				 * default   the register, sign-extended
				 *
				 * 9 (Count) and 25 (PERF) keep the call. Count has to
				 * advance cpuRegs.cycle first and does it even when rt is
				 * zero, and PERF runs COP0_UpdatePCCR, so neither is a
				 * load -- emitting them would mean duplicating side
				 * effects that already exist in one place. */
				const u32 rd_ = (insn >> 11) & 31;
				/* COP0.c returns early when rt is zero unless rd is 9,
				 * the one register read for its side effect rather than
				 * its value, so nothing at all happens here either. */
				if (!rt && rd_ != 9)
					return true;
				if (rd_ == 9 || rd_ == 25)
				{
					EmitInterpOpCall(m, gpr, insn, &intMFC0);
					return true;
				}
				if (rd_ == 24)
					return true; /* reads nothing */
				a64_ldr(m, A64_W(0), RegsField(&cpuRegs.CP0.r[rd_]));
				if (rd_ == 12)
					a64_and_imm(m, A64_W(0), A64_W(0), 0xf0c79c1f);
				a64_sxtw(m, A64_X(0), A64_W(0));
				StoreGpr(m, A64_X(0), gpr, rt);
				return true;
			}
			if (rs == 0x04) { EmitInterpOpCall(m, gpr, insn, &intMTC0); return true; }
			/* CO-format EI/DI (funct 0x38/0x39), C.43: both just conditionally
			 * toggle the COP0 Status EIE bit -- no memory, no control flow. EI
			 * also lowers nextEventCycle, which the next branch's event gate
			 * (C.35) picks up, matching the interpreter (whose EI does the same
			 * and only checks events at the next branch). Unlike the x86 rec,
			 * the block is NOT force-ended after EI: the interpreter doesn't
			 * either. DI here is immediate (the interpreter's DI is too; the
			 * x86 rec's one-instruction delay is a rec-only quirk). ERET/TLB
			 * (control flow / TLB state) stay interpreter handoffs. */
			if (rs == 0x10 && funct == 0x38) { EmitInterpOpCall(m, gpr, insn, &intEI); return true; }
			if (rs == 0x10 && funct == 0x39) { EmitInterpOpCall(m, gpr, insn, &intDI); return true; }
			return false;

		/* LWC1 ft, off(base): fpr[ft].UL = read32(addr). Unlike integer LW, a
		 * misaligned address is *silently skipped* (no exception/cancel) -- match
		 * the interpreter's `if (addr & 3) return;`. */
		case 0x31:
		{
			a64_label skip = A64_LABEL_INIT;
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_tst_imm(m, A64_W(0), 3); a64_b_cond(m, &skip, A64_NE);
			/* C.56: the FP loads/stores were the last memory ops still paying a
			 * full wrapper call (a 4-instruction address materialization plus
			 * the blr) on every access -- they never even used the old INLINE
			 * vmap path. Give them fastmem like the integer ones: the access is
			 * one instruction, and a fault patches it into the stub that does
			 * the call. */
			if (FastmemOk(s_emit_pc))
			{
				{
				const size_t fm_site = FmSiteBegin(m);
				a64_ldr(m, A64_W(0), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				FmSiteEnd(fm_site);
			}
				DeferFastmemStub(m, ((uint64_t)(&eeRead32_arm64)), 0, 0);
			}
			else if (InlineVmapEnabled())
			{
				/* (without fastmem, the integer loads' inline lookup: these
				 * were a wrapper call on every access) */
				VmSlow* v = VmSlowBegin();
				EmitVmapLookup(m, &v->slow);
				a64_ldr(m, A64_W(0), a64_mem_off(A64_X(10), 0));
				VmSlowEnd(m, v, ((uint64_t)(&eeRead32_arm64)), 0, 0);
			}
			else { a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeRead32_arm64))); a64_blr(m, A64_X(16)); EmitTlbCheck(m); }
			a64_mov_imm(m, A64_X(1), ((uint64_t)(&fpuRegs))); a64_str(m, A64_W(0), a64_mem_off(A64_X(1), rt * 4));
			a64_bind(m, &skip);
			return true;
		}
		/* SWC1 ft, off(base): write32(addr, fpr[ft].UL); misalign silently skipped. */
		case 0x39:
		{
			a64_label skip = A64_LABEL_INIT;
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_tst_imm(m, A64_W(0), 3); a64_b_cond(m, &skip, A64_NE);
			a64_mov_imm(m, A64_X(1), ((uint64_t)(&fpuRegs))); a64_ldr(m, A64_W(1), a64_mem_off(A64_X(1), rt * 4));
			if (FastmemOk(s_emit_pc)) /* C.56 */
			{
				{
				const size_t fm_site = FmSiteBegin(m);
				a64_str(m, A64_W(1), a64_mem_ext(vmapbase, A64_W(0), A64_UXTW, 0));
				FmSiteEnd(fm_site);
			}
				DeferFastmemStub(m, ((uint64_t)(&eeWrite32_arm64)), 0, 0);
			}
			else if (InlineVmapEnabled())
			{
				VmSlow* v = VmSlowBegin();
				EmitVmapLookupStore(m, &v->slow);
				a64_str(m, A64_W(1), a64_mem_off(A64_X(10), 0));
				VmSlowEnd(m, v, ((uint64_t)(&eeWrite32_arm64)), 0, 0);
			}
			else { a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeWrite32_arm64))); a64_blr(m, A64_X(16)); EmitTlbCheck(m); }
			a64_bind(m, &skip);
			return true;
		}

		/* LQC2/SQC2 (0x36/0x3e): 128-bit VU0 register load/store. Both start
		 * with vu0Sync() (a VU0 state-machine catch-up that early-outs when
		 * VU0 is idle) then a 128-bit mem access to/from vuRegs[0].VF[ft]. The
		 * vu0Sync + alignment-exact memRead128/memWrite128 semantics are
		 * delicate, so these route through the INLINE interpreter-call path
		 * (like MFC0/EI) rather than a hand-emitted body -- the win is that the
		 * block no longer BREAKS here (top non-exception handoff cause in MMX7:
		 * LQC2 ~827K, SQC2 ~100K). C.45.
		 * C.59: emitted natively now. The op is vu0Sync() + a 128-bit access
		 * between memory and vuRegs[0].VF[ft], and the destination is a VU
		 * register, NOT a GPR -- so unlike the interpreter-call path this
		 * leaves the EE register cache alone instead of flushing it and then
		 * dropping it wholesale, on an op MMX7 executes ~827K times.
		 * Faithful to VU0.c: the address is NOT 16-byte aligned here (LQ/SQ
		 * mask it, LQC2/SQC2 hand the raw address to memRead128/memWrite128),
		 * and LQC2 with ft == 0 still performs the read -- the load can have
		 * side effects -- it just throws the value away. */
		/* Both inline now: vu0Sync is called only while VU0 runs (its own
		 * first test), out of line; and the access takes the vmap lookup
		 * when there is no fastmem, as memRead128/memWrite128's direct case
		 * does -- the raw address, unaligned -- with the wrapper out of
		 * line for a handler. */
		case 0x36: /* LQC2 */
		{
			static u128 s_lqc2_sink; /* ft == 0: the read happens, the value doesn't land */
			EmitVu0SyncIfRunning(m);
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_mov_imm(m, A64_X(1), rt ? ((uint64_t)(&vuRegs[0].VF[rt]))
			             : ((uint64_t)(&s_lqc2_sink)));
			if (InlineVmapEnabled())
			{
				VmSlow* v = VmSlowBegin();
				EmitVmapLookup(m, &v->slow);
				a64_ldr(m, A64_Q(0), a64_mem_off(A64_X(10), 0));
				a64_str(m, A64_Q(0), a64_mem_off(A64_X(1), 0));
				VmSlowEnd(m, v, ((uint64_t)(&eeRead128_arm64)), 0, 0);
			}
			else { a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeRead128_arm64))); a64_blr(m, A64_X(16)); EmitTlbCheck(m); }
			return true;
		}
		case 0x3e: /* SQC2 */
		{
			EmitVu0SyncIfRunning(m);
			{ const a64r a = SrcGpr(m, gpr, rs, A64_X(0)); a64_add_imm(m, A64_W(0), a64_asw(a), simm); }
			a64_mov_imm(m, A64_X(1), ((uint64_t)(&vuRegs[0].VF[rt]))); /* VF[0] is the (0,0,0,1) constant */
			if (InlineVmapEnabled())
			{
				VmSlow* v = VmSlowBegin();
				EmitVmapLookupStore(m, &v->slow);
				a64_ldr(m, A64_Q(0), a64_mem_off(A64_X(1), 0));
				a64_str(m, A64_Q(0), a64_mem_off(A64_X(10), 0));
				VmSlowEnd(m, v, ((uint64_t)(&eeWrite128_arm64)), 0, 0);
			}
			else { a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeWrite128_arm64))); a64_blr(m, A64_X(16)); EmitTlbCheck(m); }
			return true;
		}
		default: return false;
	}
}

/* Block epilogue with tail-chaining: restore the frame, then dispatch directly
 * to the next block (cpuRegs.pc) via the RAM LUT -- staying in JIT code instead
 * of returning to the C++ GAME_RUNNING loop. On a LUT miss (uncompiled block or
 * non-RAM pc) it returns to the dispatcher, which compiles it and re-enters.
 * x30 (the original return address into eeJitRunBlock) propagates through the
 * chain, so the final `ret` returns to the C++ caller. */
/* Set while a block from kseg0 or kseg1 (the kernel) is emitted, and for
 * an ERET: their chains check the pc's page (s_vpage) unless it is in
 * kseg0 to kseg3, as they can land in a TLB page another block cannot
 * reach without its own page's mapping. */
static bool s_chain_routed;

static void EmitChainEpilogue(a64_emit* m)
{
	if (s_chain_routed)
	{
		a64_label unrouted = A64_LABEL_INIT;
		a64_ldr(m, A64_W(1), RegsField(&cpuRegs.pc));
		a64_tbnz(m, A64_W(1), 31, &unrouted);
		a64_lsr_imm(m, A64_W(2), A64_W(1), 16);
		a64_mov_imm(m, A64_X(0), ((uint64_t)(s_vpage)));
		a64_ldrb(m, A64_W(2), a64_mem_ext(A64_X(0), A64_W(2), A64_UXTW, 0));
		if (!s_blk_keyed)
			s_blk_keyed = ExitLabelNew();
		a64_tbz(m, A64_W(2), 0, s_blk_keyed); /* not VPAGE_OK -> a keyed block, or the dispatcher */
		a64_bind(m, &unrouted);
	}
	/* C.40: try to chain FIRST, with the frame (and x19) still live --
	 * the successor's chain entry skips its prologue, so back-to-back
	 * blocks pay no frame pop/push or x19 rematerialization.
	 * C.52: the pc still has to be READ here -- an event test in the tail can
	 * redirect it (an interrupt/exception sets pc to the handler), and a
	 * chain that jumped to the compile-time successor instead would never
	 * deliver those. What can go is the arithmetic around it:
	 * * mask + RAM range check collapse into one Tst. np = pc & 0x1fffffff
	 * is in RAM when pc has no bits set in (0x20000000 - exposed RAM).
	 * * the index is then a plain bitfield extract of pc (bits 2..26).
	 * * s_lut never moves after eeJitReserve, so materialize its VALUE
	 * instead of the address of the pointer variable: same 4-instruction
	 * movz/movk chain, but the load of the pointer goes away. (A literal
	 * -pool load of the base was tried instead and is SLOWER: it trades
	 * 4 cheap ALU ops for a data-cache access, the same trap as C.49.)
	 * 15 instructions and 3 loads -> 12 instructions and 2 loads, on every
	 * block exit -- the hot EE loops are many tiny blocks, so their tails are
	 * a real part of what they execute. */
	a64_ldr(m, A64_W(1), RegsField(&cpuRegs.pc)); /* pc (may have been redirected by the event test) */
	a64_tst_imm(m, A64_W(1), (0x20000000u - ps2_exposed_ram)); /* outside exposed RAM? */
	a64_b_cond(m, s_blk_ret, A64_NE); /* -> return to the dispatcher */
	a64_mov_imm(m, A64_X(0), ((uint64_t)(s_lut))); /* the LUT base itself, materialized */
	a64_ubfx(m, A64_W(2), A64_W(1), 2, 25); /* index within the 128 MB backing */
	a64_ldr(m, A64_X(3), a64_mem_ext(A64_X(0), A64_W(2), A64_UXTW, 3)); /* fn = s_lut[idx] */
	a64_cbz(m, A64_X(3), s_blk_ret); /* uncompiled -> return */
	a64_add_imm(m, A64_X(3), A64_X(3), kChainEntryOffset); /* skip the successor's prologue */
	a64_br(m, A64_X(3)); /* tail-jump to next block's body */
}

/* C.54: the frame pop + ret, emitted ONCE per block in the stub area (every
 * exit used to carry its own copy: 8 instructions each, INLINE, cold). */
static void EmitFrameRet(a64_emit* m)
{
	a64_ldp(m, A64_X(19), A64_X(20), a64_mem_off(A64_SP, 0));
	a64_ldp(m, A64_X(21), A64_X(30), a64_mem_off(A64_SP, 16));
	a64_ldp(m, A64_X(22), A64_X(23), a64_mem_off(A64_SP, 32));
	a64_ldp(m, A64_X(24), A64_X(25), a64_mem_off(A64_SP, 48));
	a64_ldp(m, A64_X(26), A64_X(27), a64_mem_off(A64_SP, 64));
	a64_ldr(m, A64_X(28), a64_mem_off(A64_SP, 80));
	a64_add_imm(m, A64_SP, A64_SP, 96);
	a64_ret(m);
}

/* C.54: exit to a compile-time-known successor.
 *
 * cpuRegs.pc can only differ from that successor if the tail's event test
 * actually RAN -- an exception redirects pc to its handler (C.52 learned this
 * the hard way: chaining blindly to the assumed successor never delivers
 * interrupts and the EE just spins). But the test is GATED on cycle >=
 * nextEventCycle, so on the gate's not-due path -- the overwhelmingly common
 * one -- pc IS the constant. Then the LUT slot address is a compile-time
 * constant too: no pc load, no mirror mask, no range check, no index
 * computation. The due path (call the event test, then chain generically off
 * the possibly-redirected pc) is deferred to the block's stub area, so the
 * hot stream carries none of it -- same reasoning as C.51/C.53. */
/* A routed chain to a pc (w1) in a page not VPAGE_OK: the keyed block the
 * dispatcher last gave out for that pc under the page's key now, if its
 * record still holds it, else the dispatcher. Out of line, once a block. */
static void EmitKeyedLookup(a64_emit* m)
{
	a64_lsr_imm(m, A64_W(2), A64_W(1), 12);
	a64_mov_imm(m, A64_X(0), ((uint64_t)(s_vkey)));
	a64_ldr(m, A64_W(4), a64_mem_ext(A64_X(0), A64_W(2), A64_UXTW, 2)); /* key */
	a64_cbz(m, A64_W(4), s_blk_ret); /* unmapped, or not RAM */
	a64_lsr_imm(m, A64_W(2), A64_W(1), 2);
	a64_eor_shift(m, A64_W(2), A64_W(2), A64_W(4), A64_LSR, 12);
	a64_and_imm(m, A64_W(2), A64_W(2), kKeyCacheSize - 1); /* KeyCacheIdx */
	a64_mov_imm(m, A64_X(0), ((uint64_t)(s_kcache)));
	a64_ldr(m, A64_X(3), a64_mem_ext(A64_X(0), A64_W(2), A64_UXTW, 3));
	a64_cbz(m, A64_X(3), s_blk_ret);
	a64_ldr(m, A64_W(0), a64_mem_off(A64_X(3), offsetof(BlockRec, pc)));
	a64_cmp(m, A64_W(0), A64_W(1));
	a64_b_cond(m, s_blk_ret, A64_NE);
	a64_ldr(m, A64_W(0), a64_mem_off(A64_X(3), offsetof(BlockRec, key)));
	a64_cmp(m, A64_W(0), A64_W(4));
	a64_b_cond(m, s_blk_ret, A64_NE);
	a64_ldrb(m, A64_W(0), a64_mem_off(A64_X(3), offsetof(BlockRec, live)));
	a64_cbz(m, A64_W(0), s_blk_ret);
	a64_ldr(m, A64_X(3), a64_mem_off(A64_X(3), offsetof(BlockRec, fn)));
	a64_add_imm(m, A64_X(3), A64_X(3), kChainEntryOffset);
	a64_br(m, A64_X(3));
}

/* A keyed block's chain to a block on its own 4K page, under the same
 * mapping and so the same key: through the target's record, whose address
 * is baked in (records never move). A record freed and given to another
 * block, or killed, fails the check and the exit returns to the
 * dispatcher, as an uncompiled LUT slot does. */
static void EmitKeyedChain(a64_emit* m, const BlockRec* r, u32 target_pc)
{
	a64_mov_imm(m, A64_X(3), ((uint64_t)r));
	a64_ldr(m, A64_W(0), a64_mem_off(A64_X(3), offsetof(BlockRec, pc)));
	a64_mov_imm(m, A64_W(1), target_pc);
	a64_cmp(m, A64_W(0), A64_W(1));
	a64_b_cond(m, s_blk_ret, A64_NE);
	a64_ldr(m, A64_W(0), a64_mem_off(A64_X(3), offsetof(BlockRec, key)));
	a64_mov_imm(m, A64_W(1), s_blk_key);
	a64_cmp(m, A64_W(0), A64_W(1));
	a64_b_cond(m, s_blk_ret, A64_NE);
	a64_ldrb(m, A64_W(0), a64_mem_off(A64_X(3), offsetof(BlockRec, live)));
	a64_cbz(m, A64_W(0), s_blk_ret);
	a64_ldr(m, A64_X(3), a64_mem_off(A64_X(3), offsetof(BlockRec, fn)));
	a64_add_imm(m, A64_X(3), A64_X(3), kChainEntryOffset);
	a64_br(m, A64_X(3));
}

static void EmitKnownExit(a64_emit* m, u32 target_pc, uint64_t evt)
{
	const u32 np = Norm(target_pc);
	const BlockRec* kr = NULL;
	/* A keyed block chains only to a block of its own page that is listed
	 * already (or to itself): another page may map anything. */
	if (s_blk_key && !((target_pc ^ s_blk_pc) & ~0xfffu))
		kr = target_pc == s_blk_pc ? s_blk_rec : a64_blocks_find(&s_blocks, target_pc, s_blk_key);
	/* A target outside RAM has no LUT slot -> fall back to the generic tail;
	 * so does a keyed block's, but for the above. */
	if ((!s_lut || !InRam(np) || s_blk_key) && !kr)
	{
		if (evt) { a64_mov_imm(m, A64_X(16), evt); a64_blr(m, A64_X(16)); }
		EmitChainEpilogue(m);
		return;
	}
	if (evt)
	{
		a64_label* slow = ExitLabelNew();
		ExitPending* e = &s_exit_pending[s_exit_npending++];
		pxAssert(s_exit_npending <= kMaxBlockSites);
		a64_ldr(m, A64_X(0), RegsField(&cpuRegs.cycle));
		a64_ldr(m, A64_X(1), RegsField(&cpuRegs.nextEventCycle));
		a64_subs(m, A64_X(0), A64_X(0), A64_X(1)); /* (s64)(cycle - nextEventCycle) */
		a64_b_cond(m, slow, A64_PL); /* event due -> out-of-line stub */
		e->slow = slow;
		e->evt  = evt;
	}
	/* Not due (or no test at all): pc == target_pc, guaranteed. */
	if (kr)
	{
		EmitKeyedChain(m, kr, target_pc);
		return;
	}
	a64_mov_imm(m, A64_X(3), ((uint64_t)(&s_lut[np >> 2]))); /* the LUT slot itself */
	a64_ldr(m, A64_X(3), a64_mem_off(A64_X(3), 0));
	a64_cbz(m, A64_X(3), s_blk_ret); /* uncompiled -> return to the dispatcher */
	a64_add_imm(m, A64_X(3), A64_X(3), kChainEntryOffset); /* skip the successor's prologue */
	a64_br(m, A64_X(3));
}
/* Deferred: the event-due tails, then the block's single return path. */
static void EmitExitStubs(a64_emit* m)
{
	u32 i;
	for (i = 0; i < s_exit_npending; i++)
	{
		const ExitPending* e = &s_exit_pending[i];
		a64_bind(m, e->slow);
		a64_mov_imm(m, A64_X(16), e->evt);
		a64_blr(m, A64_X(16)); /* may redirect pc (exception/interrupt) */
		EmitChainEpilogue(m); /* ... so chain off the pc it left behind */
	}
	/* C.60: the manual block's source changed under it. It has just been
	 * discarded, so hand the guest pc (this block's, we are at its entry)
	 * back to the dispatcher, which compiles it again from live memory. */
	if (s_stale)
	{
		a64_bind(m, s_stale);
		a64_mov_imm(m, A64_W(0), s_stale_pc);
		a64_str(m, A64_W(0), RegsField(&cpuRegs.pc));
		a64_b(m, s_blk_ret);
	}
	if (s_blk_keyed)
	{
		a64_bind(m, s_blk_keyed);
		EmitKeyedLookup(m);
	}
	a64_bind(m, s_blk_ret);
	EmitFrameRet(m);
}

static bool IsTranslatable(u32 insn)
{
	const u32 op = insn >> 26, funct = insn & 0x3f;
	if (op == 0x00)
	{
		switch (funct)
		{
			case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07:
			case 0x21: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
			case 0x2a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: case 0x2f:
			case 0x14: case 0x16: case 0x17: case 0x38: case 0x3a: case 0x3b:
			case 0x3c: case 0x3e: case 0x3f:
				return true;
			case 0x10: case 0x11: case 0x12: case 0x13: /* MFHI/MTHI/MFLO/MTLO */
			case 0x18: case 0x19: case 0x1a: case 0x1b: /* MULT/MULTU/DIV/DIVU */
				return true;
			case 0x20: case 0x22: /* ADD/SUB (C.63, trap dropped) */
				return true;
			case 0x0f: return true; /* SYNC (empty body) */
			case 0x0a: case 0x0b: return true; /* MOVZ/MOVN */
			case 0x28: case 0x29: return true; /* MFSA/MTSA */
			default: return false;
		}
	}
	if (op == 0x11)
		return Cop1RegSupported(insn);
	if (op == 0x1c)
	{
		const u32 f = insn & 0x3f;
		if ((f >= 0x10 && f <= 0x13) || (f >= 0x18 && f <= 0x1b) /* pipeline-1 muldiv */
			|| f == 0x00 || f == 0x01 || f == 0x20 || f == 0x21) /* MADD/MADDU(1) */
			return true;
		if (f == 0x04) /* PLZCW (C.63) */
			return true;
		return MmiSupported(insn) || MmiHiLoAction(insn) || IsPcpyh(insn) || /* C.79 */
			MmiDivAction(insn) || MmiPermAction(insn) ||
			MmiMulAction(insn) || MmiMaccAction(insn) ||
			MmiHmaccAction(insn) || IsQfsrv(insn);
	}
	if (op == 0x01) /* REGIMM: MTSAB/MTSAH only (branches handled elsewhere) */
	{
		const u32 rtf = (insn >> 16) & 31;
		return rtf == 0x18 || rtf == 0x19;
	}
	if (op == 0x12) /* COP2: all but BC2 (branches -> EmitBranch) */
	{
		if (((insn >> 21) & 31) == 0x08) return false;
		if (Cop2XferSupported(insn)) return true; /* C.58: native */
		return true;
	}
if (op == 0x2f) return true; /* CACHE */
	if (op == 0x10) /* COP0: MFC0/MTC0 + CO-format EI/DI */
	{
		const u32 crs = (insn >> 21) & 31, cf = insn & 0x3f;
		return crs == 0x00 || crs == 0x04 || (crs == 0x10 && (cf == 0x38 || cf == 0x39));
	}
	switch (op)
	{
		case 0x08: case 0x18: /* ADDI/DADDI (overflow trap dropped, like the x86 rec) */
		case 0x09: case 0x19: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f:
		case 0x33: /* PREF (empty body) */
			return true;
		case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: case 0x27:
		case 0x22: case 0x26: case 0x1a: case 0x1b: /* LWL/LWR/LDL/LDR */
			return true;
		case 0x2a: case 0x2e: case 0x2c: case 0x2d: /* SWL/SWR/SDL/SDR */
			return true;
		case 0x1e: return ((insn >> 16) & 31) != 0; /* LQ (rt==0 -> interp) */
		case 0x36: case 0x3e: return true; /* LQC2/SQC2: native (C.59) */
		case 0x37: return true; /* LD */
		case 0x28: case 0x29: case 0x2b:
			return true;
		case 0x1f: return true; /* SQ */
		case 0x3f: return true; /* SD */
		case 0x31: case 0x39: return true; /* LWC1/SWC1 are COP1 moves */
		default: return false;
	}
}

/* cyc = raw sum of the block's per-op cycle costs (see OpCycles); the
 * (2 - CP0.Config[18]) factor is applied here, matching execI.
 *
 * C.55: cpuBlockCycles and the cycle-rate speedhack are ordinary globals,
 * far from cpuRegs (367 KB and 26 MB in the image), so the x19-base trick of
 * C.46 cannot reach them -- their addresses have to be materialized. What
 * CAN go is doing it twice: a branch exit ran this and then the cycle update,
 * each with its own 4-instruction movz/movk chain for &cpuBlockCycles, and
 * each round-tripping the value through memory. Fuse them: one
 * materialization, one load, one store, and the non-default-rate path (which
 * calls the helper) is a stub, not INLINE. */
static void EmitTailCycles(a64_emit* m, int cyc, bool with_update)
{
	a64_label slow = A64_LABEL_INIT, done = A64_LABEL_INIT;
	const uint64_t upd = ((uint64_t)(&eeUpdateCycles_arm64));
	a64_mov_imm(m, A64_X(10), ((uint64_t)(&cpuBlockCycles))); /* once, for both halves */
	a64_ldr(m, A64_W(1), RegsField(&cpuRegs.CP0.n.Config));
	a64_mov_imm(m, A64_W(2), cyc); a64_mov_imm(m, A64_W(3), cyc * 2);
	a64_tst_imm(m, A64_W(1), 1u << 18);
	a64_csel(m, A64_W(2), A64_W(2), A64_W(3), A64_NE);
	a64_ldr(m, A64_W(0), a64_mem_off(A64_X(10), 0));
	a64_add(m, A64_W(0), A64_W(0), A64_W(2)); /* cpuBlockCycles += cyc * (2 - CP0.Config[18]) */

	if (!with_update)
	{
		a64_str(m, A64_W(0), a64_mem_off(A64_X(10), 0));
		if (with_update) { a64_mov_imm(m, A64_X(16), upd); a64_blr(m, A64_X(16)); }
		return;
	}
	/* Default cycle rate: cycle += max(1, cpuBlockCycles >> 3); bc &= 7. */
	a64_mov_imm(m, A64_X(11), ((uint64_t)(&EmuConfig.Speedhacks.EECycleRate)));
	a64_ldrsb(m, A64_W(1), a64_mem_off(A64_X(11), 0));
	a64_cbnz(m, A64_W(1), &slow);
	a64_lsr_imm(m, A64_W(2), A64_W(0), 3);
	a64_cmp_imm(m, A64_W(2), 0);
	a64_csinc(m, A64_W(2), A64_W(2), A64_WZR, A64_NE); /* max(1, bc >> 3) */
	/* cpuRegs.cycle is 64 bits wide; the add has to carry out of the
	 * low word or the clock steps back 2^32 cycles when it crosses it. */
	a64_ldr(m, A64_X(3), RegsField(&cpuRegs.cycle));
	a64_add_ext(m, A64_X(3), A64_X(3), A64_W(2), A64_UXTW, 0);
	a64_str(m, A64_X(3), RegsField(&cpuRegs.cycle));
	a64_and_imm(m, A64_W(0), A64_W(0), 7);
	a64_str(m, A64_W(0), a64_mem_off(A64_X(10), 0));
	a64_b(m, &done);
	a64_bind(m, &slow);
	a64_str(m, A64_W(0), a64_mem_off(A64_X(10), 0)); /* the helper reads cpuBlockCycles from memory */
	a64_mov_imm(m, A64_X(16), upd);
	a64_blr(m, A64_X(16));
	a64_bind(m, &done);
}

static void EmitCycleBookkeeping(a64_emit* m, int cyc) { EmitTailCycles(m, cyc, false); }

static INLINE void StorePC(a64_emit* m, a64r wsrc)
{
	a64_str(m, wsrc, RegsField(&cpuRegs.pc));
}
static INLINE void StorePCImm(a64_emit* m, u32 v) { a64_mov_imm(m, A64_W(0), v); StorePC(m, A64_W(0)); }


/* Translate a branch/jump (ends the block via the chaining epilogue). EE: the
 * delay slot runs only when taken; intEventTest() runs on both paths; not-taken
 * continues at bpc+4. Likely branches / Goemon-HLE JAL / untranslatable delay
 * slot -> false (interpreter finishes the basic block). */
static void EmitEventTest(a64_emit* m)
{
	a64_label skip = A64_LABEL_INIT;
	a64_ldr(m, A64_X(0), RegsField(&cpuRegs.cycle));
	a64_ldr(m, A64_X(1), RegsField(&cpuRegs.nextEventCycle));
	a64_subs(m, A64_X(0), A64_X(0), A64_X(1)); /* (s64)(cycle - nextEventCycle) */
	a64_b_cond(m, &skip, A64_MI); /* not due yet */
	a64_mov_imm(m, A64_X(16), (uint64_t)&eeEventTest_arm64);
	a64_blr(m, A64_X(16));
	a64_bind(m, &skip);
}

static void EmitIdleSkip(a64_emit* m)
{
	a64_ldr(m, A64_X(0), RegsField(&cpuRegs.cycle));
	a64_ldr(m, A64_X(1), RegsField(&cpuRegs.nextEventCycle));
	a64_cmp(m, A64_X(1), A64_X(0));
	a64_csel(m, A64_X(0), A64_X(1), A64_X(0), A64_GT); /* (s64)(nextEventCycle - cycle) > 0 */
	a64_str(m, A64_X(0), RegsField(&cpuRegs.cycle));
}

static bool EmitBranch(a64_emit* m, a64r gpr, u32 bpc, u32 insn, int cyc_leading)
{
	u32 op, rs, rt, funct;
	int32_t simm;
	bool uncond = false, is_jr = false, two = false, one = false, likely = false;
	bool bc0;
	bool bc1;
	bool bc2;
	int link = -1;
	unsigned cond = A64_AL;
	u32 tconst = 0;
	u32 jtarget;
	u32 ds;
	bool ds_interp;
	int cyc_taken;
	int cyc_nt;
	uint64_t evt;
	bool idle_skip;
	RegCache fork_state;
	a64_label not_taken = A64_LABEL_INIT;
	bool nt_evt;
	s_rc.pinned = 0; /* new op: previous op's Register handles are dead */
	op = insn >> 26; rs = (insn >> 21) & 31; rt = (insn >> 16) & 31; funct = insn & 0x3f;
	simm = (int16_t)(insn & 0xffff);

	bc0 = false; /* condition = CPCOND0() (DMAC all-clear test), via helper call */
	bc1 = false; /* condition = FCR31 C flag (0x00800000), tested INLINE */
	bc2 = false; /* condition = CP2COND (VPU_STAT VU0-busy bit 0x100), tested INLINE */
	jtarget = (((bpc + 4) & 0xf0000000) | ((insn & 0x3ffffff) << 2));

	if      (op == 0x00 && funct == 0x08) { uncond = true; is_jr = true; }
	else if (op == 0x00 && funct == 0x09) { uncond = true; is_jr = true; link = (int)((insn >> 11) & 31); }
	else if (op == 0x02) { uncond = true; tconst = jtarget; }
	else if (op == 0x03) { uncond = true; link = 31; tconst = jtarget;
		if (jtarget == 0x3563b8 || jtarget == 0x35d628 || jtarget == 0x35c118) return false; }
	else if (op == 0x04) { two = true; cond = A64_EQ; tconst = bpc + 4 + simm * 4; }
	else if (op == 0x05) { two = true; cond = A64_NE; tconst = bpc + 4 + simm * 4; }
	else if (op == 0x06) { one = true; cond = A64_LE; tconst = bpc + 4 + simm * 4; }
	else if (op == 0x07) { one = true; cond = A64_GT; tconst = bpc + 4 + simm * 4; }
	/* Likely branches: taken == normal (delay slot INLINE); not-taken SKIPS
	 * the delay slot (continue at bpc+8) and, like the interpreter's
	 * BEQL/BNEL/BLEZL/BGTZL/BLTZL/BGEZL, calls intEventTest there. */
	else if (op == 0x14) { two = true; cond = A64_EQ; tconst = bpc + 4 + simm * 4; likely = true; }
	else if (op == 0x15) { two = true; cond = A64_NE; tconst = bpc + 4 + simm * 4; likely = true; }
	else if (op == 0x16) { one = true; cond = A64_LE; tconst = bpc + 4 + simm * 4; likely = true; }
	else if (op == 0x17) { one = true; cond = A64_GT; tconst = bpc + 4 + simm * 4; likely = true; }
	else if (op == 0x01)
	{
		const u32 t = bpc + 4 + simm * 4;
		if      (rt == 0x00) { one = true; cond = A64_LT; tconst = t; }
		else if (rt == 0x01) { one = true; cond = A64_GE; tconst = t; }
		else if (rt == 0x02) { one = true; cond = A64_LT; tconst = t; likely = true; } /* BLTZL */
		else if (rt == 0x03) { one = true; cond = A64_GE; tconst = t; likely = true; } /* BGEZL */
		else if (rt == 0x10) { one = true; cond = A64_LT; tconst = t; link = 31; }
		else if (rt == 0x11) { one = true; cond = A64_GE; tconst = t; link = 31; }
		else return false;
	}
	/* BC0F/BC0T(+L): branch on CPCOND0 == 0/1 (COP0.c: DMAC CIS|~CPC
	 * all-clear). Taken/not-taken semantics match the BLEZ class (interp
	 * BC0F does nothing on not-taken; the likely forms skip the delay
	 * slot + event test like the other likely branches). */
	else if (op == 0x10 && rs == 0x08)
	{
		const u32 t = bpc + 4 + simm * 4;
		if      (rt == 0x00) { bc0 = true; cond = A64_EQ; tconst = t; } /* BC0F */
		else if (rt == 0x01) { bc0 = true; cond = A64_NE; tconst = t; } /* BC0T */
		else if (rt == 0x02) { bc0 = true; cond = A64_EQ; tconst = t; likely = true; } /* BC0FL */
		else if (rt == 0x03) { bc0 = true; cond = A64_NE; tconst = t; likely = true; } /* BC0TL */
		else return false;
	}
	/* BC1F/BC1T(+L): branch on the FCR31 C flag (0x00800000) clear/set.
	 * Same not-taken semantics as BC0x: nothing on the non-likely forms,
	 * and the likely forms skip the delay slot WITHOUT an event test
	 * (FPU.c's BC1L macro only does `cpuRegs.pc += 4`). */
	else if (op == 0x11 && rs == 0x08)
	{
		const u32 t = bpc + 4 + simm * 4;
		if      (rt == 0x00) { bc1 = true; cond = A64_EQ; tconst = t; } /* BC1F */
		else if (rt == 0x01) { bc1 = true; cond = A64_NE; tconst = t; } /* BC1T */
		else if (rt == 0x02) { bc1 = true; cond = A64_EQ; tconst = t; likely = true; } /* BC1FL */
		else if (rt == 0x03) { bc1 = true; cond = A64_NE; tconst = t; likely = true; } /* BC1TL */
		else return false;
	}
	/* BC2F/BC2T(+L): branch on CP2COND = VPU_STAT's VU0-busy bit (0x100).
	 * Same not-taken semantics as BC0x/BC1x (COP2.cpp: BC2xL else pc+=4,
	 * no event test). NOTE the whole COP2 space is charged Default(9),
	 * not Branch(11) -- the upstream opcode table has no COP2 subclass. */
	else if (op == 0x12 && rs == 0x08)
	{
		const u32 t = bpc + 4 + simm * 4;
		if      (rt == 0x00) { bc2 = true; cond = A64_EQ; tconst = t; } /* BC2F */
		else if (rt == 0x01) { bc2 = true; cond = A64_NE; tconst = t; } /* BC2T */
		else if (rt == 0x02) { bc2 = true; cond = A64_EQ; tconst = t; likely = true; } /* BC2FL */
		else if (rt == 0x03) { bc2 = true; cond = A64_NE; tconst = t; likely = true; } /* BC2TL */
		else return false;
	}
	else return false;

	ds = memRead32(bpc + 4);
	/* C.64: a LIKELY branch executes its delay slot only when taken. The slots
	 * that were refusing translation here are BREAK -- GT3 is full of asserts
	 * shaped `beql <bad>, <expected>, panic; break` -- so the slot never runs,
	 * yet its presence used to send the branch, and with it the rest of the
	 * block, to the interpreter: 127k handoffs per 600 in-race frames on a path
	 * that never fires. Emit the not-taken path (the only one that happens)
	 * natively and hand the taken path back to the interpreter AT THE BRANCH,
	 * which then executes branch + slot exactly as before. Plain conditionals
	 * only: the COP condition forms and the linking forms keep the old bail. */
	ds_interp = !IsTranslatable(ds);
	if (ds_interp && !(likely && (two || one) && !bc0 && !bc1 && !bc2 && link < 0))
		return false;

	/* Taken/uncond runs the branch + its delay slot INLINE; not-taken runs only
	 * the branch (the delay slot at bpc+4 is executed by the continuation). */
	cyc_taken = cyc_leading + OpCycles(insn) + OpCycles(ds);
	cyc_nt = cyc_leading + OpCycles(insn);

	evt = ((uint64_t)(&eeEventTest_arm64));

	/* C.35: gate the event test on cycle >= nextEventCycle, the upstream
	 * x86 recompiler's dispatcher rule. The interpreter tests on EVERY
	 * taken branch, and mirroring that costs ~28% of CPU time in
	 * _cpuEventTest_Shared/iopEventTest bookkeeping (GT3 perf profile).
	 * This intentionally trades interpreter bit-identity (events fire at
	 * the next due branch, not the current one) for upstream-rec timing. */

	/* C.39: INLINE the default-cycle-rate body of intUpdateCPUCycles
	 * (cycle += max(1, cpuBlockCycles >> 3); cpuBlockCycles &= 7) into the
	 * block tail — it runs on every block exit and the call was 4.3% of
	 * CPU time. Any non-zero EECycleRate falls back to the helper, checked
	 * at runtime so settings changes need no block flush. */

	/* WaitLoop speedhack for the EE kernel idle loop at 0x81fc0 (6 nops +
	 * `beq zero,zero,-6`): on the taken path, after the cycle flush and
	 * before the event test, cycle = max(cycle, nextEventCycle) -- the
	 * x86 recompiler's rule. The next event then fires immediately instead
	 * of burning host time emulating millions of idle iterations. An event
	 * that is already overdue leaves the clock alone: the clock never runs
	 * backwards, since the counters derive their counts from the distance
	 * between it and the cycle they last synced at. */
	idle_skip = EmuConfig.Speedhacks.WaitLoop && !is_jr
		&& ((tconst & 0x1fffffff) == 0x00081fc0);

	/* JR/JALR target first: `jalr rd, rs` with rd == rs jumps to the old
	 * rs (JALR() in Interpreter.c reads it before _SetLink). */
	if (is_jr) LoadGpr(m, A64_X(20), gpr, rs);
	/* Link value is ZERO-extended to match the interpreter's _SetLink
	 * (R5900.h: UD[0] = u32 pc+4) -- NOT sign-extended as real MIPS64 would.
	 * Kernel return addresses (0x8xxxxxxx) otherwise get 0xffffffff upper
	 * halves that the interpreter path never produces. */
	if (link > 0) { a64_mov_imm(m, A64_W(0), bpc + 8); StoreGpr(m, A64_X(0), gpr, (u32)link); }

	if (uncond)
	{
		s_emit_pc = bpc + 4; /* delay slot */
		s_emit_branch_pc = bpc; s_emit_cyc = cyc_leading; /* a TLB exception reruns the branch */
		Cop2RunInvalidate(); s_emit_budget = 1; /* C.66 */
		EmitSimple(m, gpr, ds);
		s_emit_branch_pc = 0;
		if (is_jr) StorePC(m, A64_W(20)); else StorePCImm(m, tconst);
		RcFlushDirty(&s_rc, m, gpr); /* block exit: the next block reads GPR memory */
		EmitTailCycles(m, cyc_taken, true); /* C.55 (bookkeeping + update, fused) */
		if (idle_skip) EmitIdleSkip(m);
		if (is_jr) { EmitEventTest(m); EmitChainEpilogue(m); }
		else       EmitKnownExit(m, tconst, evt); /* C.54 */
		return true;
	}

	if (bc0)
	{
		/* CPCOND0 is a plain int() reading dmacRegs; call it directly. */
		a64_mov_imm(m, A64_X(16), ((uint64_t)(&intCPCOND0)));
		a64_blr(m, A64_X(16));
		a64_cmp_imm(m, A64_W(0), 0); /* eq -> CPCOND0()==0 (BC0F taken), ne -> ==1 (BC0T taken) */
	}
	else if (bc1)
	{
		/* FCR31 lives at fpuRegs.fprc[31] (byte offset 252). */
		a64_mov_imm(m, A64_X(10), ((uint64_t)(&fpuRegs)));
		a64_ldr(m, A64_W(0), a64_mem_off(A64_X(10), 252));
		a64_tst_imm(m, A64_W(0), 0x00800000); /* eq -> C clear (BC1F taken), ne -> C set (BC1T taken) */
	}
	else if (bc2)
	{
		a64_mov_imm(m, A64_X(10), ((uint64_t)(&vuRegs[0].VI[REG_VPU_STAT].UL)));
		a64_ldr(m, A64_W(0), a64_mem_off(A64_X(10), 0));
		a64_tst_imm(m, A64_W(0), 0x100); /* eq -> VU0 idle (BC2F taken), ne -> busy (BC2T taken) */
	}
	else
	{
		const a64r a = SrcGpr(m, gpr, rs, A64_X(0));
		/* C.57: beqz/bnez (rt == r0) is the common form -- compare against the
		 * immediate zero instead of materializing a zero into a scratch first. */
		if (two && rt) { const a64r b = SrcGpr(m, gpr, rt, A64_X(1)); a64_cmp(m, a, b); }
		else a64_cmp_imm(m, a, 0);
	}
	/* The taken/not-taken paths fork the compile-time cache state: the
	 * delay slot is only EXECUTED on the taken path, so its cache fills,
	 * stores and evictions must not leak into the not-taken emission.
	 * Snapshot here, emit the taken path (mutating), then restore for the
	 * not-taken path. Both paths flush before their chain epilogue. */
	fork_state = s_rc;
	a64_b_cond(m, &not_taken, A64_INVERT(cond));
	if (ds_interp)
	{
		/* C.64: hand the taken path to the INTERPRETER at the branch itself --
		 * not to a JIT block at bpc, which would start with this same branch and
		 * chain straight back here. It re-executes branch + slot exactly as a
		 * normal block break does, and only the ops BEFORE the branch are
		 * accounted here (the branch's own cycles are the interpreter's). */
		StorePCImm(m, bpc);
		EmitCycleBookkeeping(m, cyc_leading);
		RcFlushDirty(&s_rc, m, gpr);
		a64_mov_imm(m, A64_X(16), ((uint64_t)(&eeRunBasicBlock_arm64)));
		a64_blr(m, A64_X(16));
		RcReset(&s_rc);
		EmitChainEpilogue(m); /* continue from wherever the interpreter left pc */
	}
	else
	{
		s_emit_pc = bpc + 4; /* delay slot */
		s_emit_branch_pc = bpc; s_emit_cyc = cyc_leading; /* a TLB exception reruns the branch */
		Cop2RunInvalidate(); s_emit_budget = 1; /* C.66 */
		EmitSimple(m, gpr, ds);
		s_emit_branch_pc = 0;
		StorePCImm(m, tconst);
		RcFlushDirty(&s_rc, m, gpr); /* block exit (taken) */
		EmitTailCycles(m, cyc_taken, true); /* C.55 (bookkeeping + update, fused) */
		if (idle_skip) EmitIdleSkip(m);
		EmitKnownExit(m, tconst, evt); /* C.54 */
	}
	s_rc = fork_state;
	a64_bind(m, &not_taken);
	EmitCycleBookkeeping(m, cyc_nt);
	/* Likely branches skip their delay slot when not taken. */
	StorePCImm(m, bpc + (likely ? 8 : 4));
	RcFlushDirty(&s_rc, m, gpr); /* block exit (not taken) */
	/* Mirror the interpreter EXACTLY: of the non-likely conditionals, only
	 * BEQ/BNE call intEventTest() on the not-taken path (BGEZ/BGTZ/BLEZ/BLTZ
	 * and the AL forms do nothing there -- see Interpreter.c); the likely
	 * branches BEQL/BNEL/BLEZL/BGTZL/BLTZL/BGEZL do. EXCEPTION: BC0FL/BC0TL
	 * and BC1FL/BC1TL are likely (skip the delay slot) but do NOT call
	 * intEventTest on not-taken -- COP0.c's BC0xL and FPU.c's BC1L
	 * macro only do `cpuRegs.pc += 4`. Always
	 * WITHOUT intUpdateCPUCycles (no cpuBlockCycles flush). Deviating in
	 * either direction (extra/missing test points, or flushing first) shifts
	 * interrupt delivery (EPC) inside wait loops relative to the interpreter,
	 * which cascades into different kernel-scheduler decisions (MMX7 FMV
	 * loader wedge). */
	nt_evt = (op == 0x04 || op == 0x05 || (likely && !bc0 && !bc1 && !bc2));
	EmitKnownExit(m, bpc + (likely ? 8 : 4), nt_evt ? evt : 0); /* C.54 */
	return true;
}

/* C.77: ERET, the interrupt/exception return (COP0 CO space, funct 0x18),
 * was the single biggest remaining interpreter handoff: every interrupt
 * return broke its block (196k breakers per 600 in-race GT3 frames, 59% of
 * all remaining breakers, dragging the handler tails through the
 * interpreter with them). It is a branch with NO delay slot: pc <-
 * ErrorEPC/EPC selected by Status.ERL, that bit (ERL, else EXL) clears,
 * and nextEventCycle pulls to within 4 cycles -- COP0.c's ERET does the
 * pull BEFORE the branch flushes cpuBlockCycles into cpuRegs.cycle, so the
 * pull here reads the PRE-flush cycle to match the interpreter handoff
 * exactly. Then the usual taken-branch tail: fused cycle flush, gated
 * event test (this test is where an interrupt left pending while EXL
 * masked it fires -- pc must already hold the return address), chain off
 * cpuRegs.pc like JR. TLBR/TLBWI/TLBP and the rest of the CO space stay
 * interpreter handoffs (rare, TLB state machine). intSetBranch() is
 * interpreter-loop bookkeeping and has no JIT equivalent to mirror. */
static bool EmitEret(a64_emit* m, a64r gpr, u32 insn, int cyc_leading)
{
	a64_label no_pull = A64_LABEL_INIT;
	if ((insn >> 26) != 0x10 || ((insn >> 21) & 31) != 0x10 || (insn & 0x3f) != 0x18)
		return false;
	s_rc.pinned = 0; /* new op: previous op's Register handles are dead */
	a64_ldr(m, A64_W(0), RegsField(&cpuRegs.CP0.n.Status));
	a64_ldr(m, A64_W(1), RegsField(&cpuRegs.CP0.n.ErrorEPC));
	a64_ldr(m, A64_W(2), RegsField(&cpuRegs.CP0.n.EPC));
	a64_tst_imm(m, A64_W(0), 1u << 2); /* Status.ERL */
	a64_csel(m, A64_W(1), A64_W(1), A64_W(2), A64_NE); /* pc = ERL ? ErrorEPC : EPC */
	StorePC(m, A64_W(1));
	a64_bic_imm(m, A64_W(2), A64_W(0), 1u << 2); /* Status & ~ERL */
	a64_bic_imm(m, A64_W(3), A64_W(0), 1u << 1); /* Status & ~EXL */
	a64_csel(m, A64_W(0), A64_W(2), A64_W(3), A64_NE);
	a64_str(m, A64_W(0), RegsField(&cpuRegs.CP0.n.Status));
	/* if ((int)(nextEventCycle - cycle) > 4) nextEventCycle = cycle + 4 */
	a64_ldr(m, A64_X(0), RegsField(&cpuRegs.cycle));
	a64_ldr(m, A64_X(1), RegsField(&cpuRegs.nextEventCycle));
	a64_sub(m, A64_W(2), A64_W(1), A64_W(0));
	a64_cmp_imm(m, A64_W(2), 4);
	a64_b_cond(m, &no_pull, A64_LE);
	a64_add_imm(m, A64_X(0), A64_X(0), 4);
	a64_str(m, A64_X(0), RegsField(&cpuRegs.nextEventCycle));
	a64_bind(m, &no_pull);
	RcFlushDirty(&s_rc, m, gpr); /* block exit: the next block reads GPR memory */
	/* NO cycle flush and NO event test here -- mirror the interpreter
	 * handoff this replaces exactly: eeRunBasicBlock_arm64 is a plain
	 * `do execI while (!branch2)` loop, and ERET (unlike the branch ops,
	 * which go through intDoBranch) only sets pc and the branch flags, so
	 * the old path returned to the chain with cpuBlockCycles carrying the
	 * eret's cycles and cpuRegs.cycle still stale; the NEXT block's tail
	 * does the flush and its (C.35-gated) event test, and the pulled
	 * nextEventCycle makes that gate fire within a few cycles. Doing the
	 * flush + an event test here instead looks more faithful but shifts
	 * interrupt delivery by one block boundary, which snapped MMX7's FMV
	 * to a different frame phase (109232045 vs the 111415017 golden). */
	EmitCycleBookkeeping(m, cyc_leading + OpCycles(insn));
	{
		const bool routed = s_chain_routed;
		s_chain_routed = true; /* EPC can be in any page */
		EmitChainEpilogue(m); /* continue from EPC (the event test runs at the next tail) */
		s_chain_routed = routed;
	}
	return true;
}

/* Register a block on its source pages (dedup: revive cycles re-push after
 * eeJitClear erased only the WRITTEN page's list -- a spanning block's entry
 * on the other page survives) and write-protect them so ANY host write
 * (interpreter store, JIT wrapper store, SIF/IPU DMA memcpy, overlay load)
 * faults -> vtlb PageFaultHandler -> mmap_ClearCpuBlock -> Cpu->Clear ->
 * eeJitClear_arm64 drops the page's blocks. Without this nothing ever
 * invalidates EE blocks on self-modifying code / game overlay loads
 * (MMX7 loads an overlay ~frame 111 and later runs STALE translated
 * code at 0x105138 -> its FMV loader wedges -> post-logo black stall). */
static void RegisterPages(u32 pc, u32 ns, u32 ne)
{
	u32 pg;
	if (ne <= ns)
		return; /* no native-covered bytes -> content-independent block */
	for (pg = ns >> kPageShift; pg <= (ne - 1) >> kPageShift; pg++)
	{
		a64_blocks_list(&s_blocks, pg, pc);
		/* C.60: a manual page is deliberately left writable -- protecting it
		 * again is what the ping-pong was. Its blocks validate at entry. */
		if (InRam(pg << kPageShift) && !PageIsManual(pg))
			mmap_MarkCountedRamPage(pg << kPageShift);
	}
}


static BlockFn CompileBlock(u32 pc)
{
	u8* start;
	u32 startpg;
	bool manual;
	BlockRec* rec_ptr = NULL;
	BlockRec* rec;
	u32 q;
	a64_emit masm_e;
	a64_emit* masm;
	a64r gpr;
	int n = 0;
	u32 p;
	int cyc;
	bool done = false;
	bool branch_end;
	size_t sz;
	BlockFn fn;
	u32 ns, ne;
	if (s_code_pos + 8192 > kCodeCacheSize || !a64_blocks_room(&s_blocks, kBlockWords, kBlockPages) ||
	    s_fm_nsites + kMaxBlockSites > kMaxFmSites)
	{
		a64_blocks_clear(&s_blocks);
		LutClearAll();
		s_code_pos = 0;
		s_fm_nsites = 0; /* C.50: the code they point at gets overwritten */
		s_fm_npending = 0;
		s_vm_nslow = 0;
	}

	start = s_code + s_code_pos;
	s_chain_routed = s_blk_key || pc - 0x80000000u < 0x40000000u;
	/* C.60: decided before emission (the entry check is part of the code we are
	 * about to emit) from the pages the block can possibly cover; the exact
	 * range is re-checked once it is known, below. */
	startpg = BlkPhys(pc, s_blk_key, pc) >> kPageShift;
	manual = PageIsManual(startpg) || PageIsManual(startpg + 1);
	/* C.61: a manual block's check needs its record's address while it is being
	 * emitted, so the (empty) record goes in first and is filled in below. */
	if (manual)
	{
		rec_ptr = a64_blocks_get(&s_blocks, pc, s_blk_key);
		rec_ptr->fn     = NULL;
		rec_ptr->end    = BlkPhys(pc, s_blk_key, pc);
		rec_ptr->src    = 0;
		rec_ptr->nsrc   = 0;
		rec_ptr->live   = true;
		rec_ptr->manual = true;
	}
	s_blk_pc  = pc;
	s_blk_rec = s_blk_key ? (rec_ptr ? rec_ptr : a64_blocks_get(&s_blocks, pc, s_blk_key)) : NULL;
	s_fm_npending = 0; /* C.50/C.51: per-block site state */
	s_fm_nlabels = 0;
	s_vm_nslow = 0;
	s_ma_npending = 0; /* C.53 */
	s_exit_npending = 0; /* C.54 */
	s_exit_nlabels = 0;
	s_blk_ret = ExitLabelNew(); /* the block's one return tail */
	s_blk_keyed = NULL;
	memjit_write_begin(); /* W^X: code cache writable on this thread until the block is emitted */
	masm = &masm_e;
	a64_init_split(masm, start, JIT_WRITABLE(start), kCodeCacheSize - s_code_pos);
	/* The aVU macro emitters (C.30-2) hold RSCRATCHADDR (x17) and q31 across
	 * the emitter's macro expansions -- keep it from synthesizing into them
	 * (mirrors armStartBlock in AsmHelpers.c). */
	masm->scratch &= ~(1u << 17);
	masm->vscratch &= ~(1u << 31);

	gpr = A64_X(19);
	RcReset(&s_rc); /* fresh per-block register-cache state (C.27) */
	/* Uniform 96-byte frame across ALL blocks (the chain epilogue of any
	 * block must match any successor's prologue): x19/x20 (gpr base, jr
	 * target), x21..x27 (GPR register cache), x28 (vmap base), x30 (chain
	 * return). */
	a64_sub_imm(masm, A64_SP, A64_SP, 96);
	a64_stp(masm, A64_X(19), A64_X(20), a64_mem_off(A64_SP, 0));
	a64_stp(masm, A64_X(21), A64_X(30), a64_mem_off(A64_SP, 16));
	a64_stp(masm, A64_X(22), A64_X(23), a64_mem_off(A64_SP, 32));
	a64_stp(masm, A64_X(24), A64_X(25), a64_mem_off(A64_SP, 48));
	a64_stp(masm, A64_X(26), A64_X(27), a64_mem_off(A64_SP, 64));
	a64_str(masm, A64_X(28), a64_mem_off(A64_SP, 80));
	{
		/* Exactly 4 instructions so kChainEntryOffset stays constant
		 * (a64_mov_imm would shrink the sequence for compressible values). */
		const uint64_t gv = ((uint64_t)(&cpuRegs.GPR.r[0]));
		a64_movz(masm, gpr, gv & 0xffff, -1);
		a64_movk(masm, gpr, (gv >> 16) & 0xffff, 16);
		a64_movk(masm, gpr, (gv >> 32) & 0xffff, 32);
		a64_movk(masm, gpr, (gv >> 48) & 0xffff, 48);
	}
	{
		/* x28 = the fastmem area base (C.50) or, when fastmem is off, the
		 * vtlb vmap array base (C.49) -- in both cases the VALUE of the
		 * field, not its address. 4 fixed instructions for the address plus
		 * the load, so the prologue size stays constant for
		 * kChainEntryOffset. Every block agrees on which of the two it is
		 * (FastmemMode() is latched), which is what lets chained blocks
		 * inherit x28 without reloading it. */
		const uint64_t vv = FastmemMode()
			? ((uint64_t)(&vtlbdata.fastmem_base))
			: ((uint64_t)(&vtlbdata.vmap));
		a64_movz(masm, vmapbase, vv & 0xffff, -1);
		a64_movk(masm, vmapbase, (vv >> 16) & 0xffff, 16);
		a64_movk(masm, vmapbase, (vv >> 32) & 0xffff, 32);
		a64_movk(masm, vmapbase, (vv >> 48) & 0xffff, 48);
		a64_ldr(masm, vmapbase, a64_mem_off(vmapbase, 0));
	}

	/* C.60: a block on a manual page is not protected by anything -- check its
	 * source before running it. This sits at kChainEntryOffset (the prologue
	 * above has a fixed size), so the chained entry from another block runs it
	 * as well. x30 is clobbered by the call but the frame already holds it. */
	s_stale = NULL;
	if (manual)
	{
		s_stale_pc = pc;
		a64_mov_imm(masm, A64_X(0), ((uint64_t)(rec_ptr))); /* C.61: no lookup */
		a64_mov_imm(masm, A64_W(1), pc);
		a64_mov_imm(masm, A64_X(16), ((uint64_t)(&eeBlockValidate_arm64)));
		a64_blr(masm, A64_X(16));
		s_stale = ExitLabelNew();
		a64_cbz(masm, A64_W(0), s_stale); /* source changed -> discarded, back to dispatcher */
	}

	p = pc; /* guest pc cursor advanced across the translated run */
	cyc = 0; /* raw sum of the leading translated ops' cycle costs */
	branch_end = false; /* ended via EmitBranch: branch + delay slot baked */
	Cop2RunInvalidate(); /* C.66: liveness never crosses a block boundary */
	s_x19HeldVu = false; /* C.78: a bracket never outlives its block (every run's last op closes it) */
	while (n < kMaxInsns)
	{
		u32 insn;
		/* A keyed block stops at its page's last word: the interpreter
		 * tail runs it, and a delay slot past it, through the TLB. */
		if (s_blk_key && (p & 0xfffu) == 0xffcu)
			break;
		s_emit_budget = (int)(kMaxInsns - n); /* C.66: a COP2 run may not outlive the block */
		if (s_blk_key && s_emit_budget > (int)((0xffcu - (p & 0xfffu)) >> 2))
			s_emit_budget = (int)((0xffcu - (p & 0xfffu)) >> 2); /* nor its page */
		insn = memRead32(p);
		s_emit_pc = p; /* C.50: guest pc of the op being emitted (fastmem site bookkeeping) */
		s_emit_branch_pc = 0;
		s_emit_cyc = cyc; /* TLB exception cold paths book the ops before it */
		/* C.67: fuse the canonical unaligned pair into one host access. Both
		 * ops are consumed; the pair never straddles the block cap, and the
		 * second op is read from live memory exactly as EmitSimple would. */
		if (n + 2 <= kMaxInsns && !(s_blk_key && (p & 0xfffu) == 0xff8u))
		{
			UPair up;
			if (UnalignedPair(insn, memRead32(p + 4), &up))
			{
				EmitUnalignedPair(masm, gpr, &up);
				cyc += OpCycles(insn) + OpCycles(memRead32(p + 4));
				p += 8; n += 2;
				continue;
			}
		}
		/* A constant shift and a shift or mask on its result in one bitfield
		 * move (aR5900ShiftPair.h); the same block and page rules */
		if (n + 2 <= kMaxInsns && !(s_blk_key && (p & 0xfffu) == 0xff8u))
		{
			const u32 next = memRead32(p + 4);
			ee_shiftpair_field f;
			u32 src, dst;
			if (ee_shiftpair_match(insn, next, &f, &src, &dst))
			{
				a64r a, d;
				s_rc.pinned = 0; /* a new op: as EmitSimple starts */
				a = SrcGpr(masm, gpr, src, A64_X(0));
				d = DstGpr(masm, gpr, dst, A64_X(0));
				ee_shiftpair_emit(masm, d, a, &f);
				FinishDst(masm, gpr, dst, d);
				cyc += OpCycles(insn) + OpCycles(next);
				p += 8; n += 2;
				continue;
			}
		}
		if (EmitSimple(masm, gpr, insn))
		{
			cyc += OpCycles(insn); p += 4; n++;
			continue;
		}
		if (EmitBranch(masm, gpr, p, insn, cyc)) { done = true; branch_end = true; break; } /* emits bookkeeping + pc + eventtest + chain epilogue */
		/* C.77: ERET ends the block with no delay slot -- advance p past it so
		 * page coverage (ne = Norm(p)) includes the eret word itself. */
		if (EmitEret(masm, gpr, insn, cyc)) { p += 4; n++; done = true; break; }
		break; /* unsupported -> interpreter finishes the basic block */
	}

	/* C.44: the block-length cap (n == kMaxInsns) was reached with every op
	 * translated and no branch yet -- i.e. a straight-line run longer than
	 * kMaxInsns (unrolled copy/vector setup, common in MMX7). Don't hand the
	 * fully-translatable tail to the interpreter; end the block cleanly at p
	 * and let the chain continue translating from there. This was the #1
	 * "breaker" in the handoff stats (LD/SD/etc. sitting at position 64). */
	if (!done && n == kMaxInsns)
	{
		StorePCImm(masm, p);
		EmitCycleBookkeeping(masm, cyc);
		RcFlushDirty(&s_rc, masm, gpr);
		EmitKnownExit(masm, p, 0); /* C.54 */
		done = true;
	}

	if (!done)
	{
		if (n > 0)
		{
			a64_ldr(masm, A64_W(0), RegsField(&cpuRegs.pc)); a64_add_imm(masm, A64_W(0), A64_W(0), 4 * n); a64_str(masm, A64_W(0), RegsField(&cpuRegs.pc));
			EmitCycleBookkeeping(masm, cyc);
		}
		/* The interpreter tail reads AND writes guest GPR memory: flush the
		 * dirty cache before the call, and treat everything as unknown after
		 * (the block ends right away, but keep the invariant explicit). */
		RcFlushDirty(&s_rc, masm, gpr);
		a64_mov_imm(masm, A64_X(16), ((uint64_t)(&eeRunBasicBlock_arm64)));
		a64_blr(masm, A64_X(16));
		RcReset(&s_rc);
		EmitChainEpilogue(masm);
	}

	EmitFastmemStubs(masm); /* C.51: out of line, past the epilogue -- nothing falls into it */
	EmitMisalignStubs(masm, gpr); /* C.53: same, for the misalign cancels */
	EmitTlbStubs(masm, gpr); /* TLB exceptions from loads and stores */
	EmitExitStubs(masm); /* C.54: event-due tails + the block's single return path */
	memjit_write_end();

	sz = a64_offset(masm);
	memsync(((void*)(start)), (u8*)(((void*)(start))) + (sz));

	/* C.50: buffer offsets -> absolute addresses. Blocks are emitted at
	 * increasing s_code_pos and offsets grow within a block, so appending
	 * keeps s_fm_sites sorted by code address; the only thing that breaks
	 * that ordering is a code-cache wrap, which clears the list. */
	{
		u32 i;
		for (i = 0; i < s_fm_npending; i++)
		{
			FmSite* site = &s_fm_sites[s_fm_nsites++];
			site->code = (u32)(s_code_pos + s_fm_pending[i].site_off);
			site->stub = (u32)(s_code_pos + s_fm_pending[i].stub_off);
			site->pc   = s_fm_pending[i].pc;
		}
	}
	s_fm_npending = 0;
	s_fm_nlabels = 0; /* the labels are resolved; the block is finalized */
	s_ma_npending = 0;
	s_tlb_npending = 0;
	s_exit_npending = 0;
	s_exit_nlabels = 0;
	s_blk_ret = NULL;
	s_blk_keyed = NULL;
	s_code_pos += (sz + 15) & ~(size_t)15;

	fn = ((BlockFn)(start));
	/* Native code covers the leading translated run; a translated branch also
	 * bakes the branch + delay slot (p still points at the branch there). */
	ns = BlkPhys(pc, s_blk_key, pc); ne = BlkPhys(pc, s_blk_key, branch_end ? p + 8 : p);
	if (!manual && RangeIsManual(ns, ne))
	{
		if (s_blk_key) /* the record made for its own chains */
			a64_blocks_erase(&s_blocks, pc, s_blk_key);
		return fn; /* ran once, never cached: recompiled fresh on the next entry */
	}
	rec = a64_blocks_get(&s_blocks, pc, s_blk_key); /* overwrites a dead record after SMC */
	rec->fn     = fn;
	rec->end    = ne;
	rec->live   = true;
	rec->manual = manual;
	rec->nsrc   = ne > ns ? (ne - ns) >> 2 : 0;
	rec->src    = a64_blocks_src(&s_blocks, rec->nsrc);
	pxAssert(rec->nsrc <= kBlockWords);
	for (q = 0; q < rec->nsrc; q++)
		s_src[rec->src + q] = memRead32(pc + q * 4);
	if (!s_blk_key && LutMay(ns)) s_lut[ns >> 2] = fn;
	RegisterPages(pc, ns, ne);
	return fn;
}

/* Revive a dead block if its baked-in source words are unchanged in live
 * memory (the page-clearing write hit data, not this code). Reinstalls the
 * existing native code and re-protects the page; returns NULL when the
 * source really changed (caller erases + recompiles). */
static BlockFn Revive(u32 pc, BlockRec* r)
{
	u32 q;
	const u32 ns = BlkPhys(pc, r->key, pc);
	/* C.60: the page went manual under it -- recompile so it gets its check. */
	if (!r->manual && RangeIsManual(ns, r->end))
		return NULL;
	for (q = 0; q < r->nsrc; q++)
		if (memRead32(pc + q * 4) != s_src[r->src + q])
			return NULL;
	/* No room to list it on its pages again: recompile, which flushes. */
	if (s_blocks.nlinks + kBlockPages > kMaxLinks)
		return NULL;
	r->live = true;
	if (!r->key && LutMay(ns)) s_lut[ns >> 2] = r->fn;
	RegisterPages(pc, ns, r->end);
	return r->fn;
}

/* C.60: entry check for a block compiled from a manual (unprotected) page.
 * Emitted at kChainEntryOffset, so BOTH the dispatcher's call and a chained
 * jump from another block run it. Returns 0 when the source words changed --
 * the block is discarded here, and its code branches to the stale tail,
 * which hands the pc back to the dispatcher for a fresh compile.
 * C.61: the record is reached through the pointer baked into the block at
 * compile time. Looking it up by pc (a hash probe on every single block
 * entry, chained ones included) was 2.1% of the EE thread on its own --
 * more than the comparison it exists to perform. Records never move, so
 * the pointer stays good for the life of the block, and the block is
 * erased only from here or from a clear. */
u32 eeBlockValidate_arm64(BlockRec* r, u32 pc)
{
	const u32 np = BlkPhys(pc, r->key, pc);
	const u32* src = &s_src[r->src];
	const size_t bytes = r->nsrc * sizeof(u32);
	bool same;
	if (InRam(np) && eeMem && bytes <= kRamBytes - np)
		same = memcmp(eeMem->Main + np, src, bytes) == 0;
	else
	{
		u32 q;
		same = true;
		for (q = 0; same && q < r->nsrc; q++)
			same = memRead32(pc + q * 4) == src[q];
	}
	if (same)
		return 1;
	if (!r->key && InRam(np))
		s_lut[np >> 2] = NULL;
	a64_blocks_erase(&s_blocks, pc, r->key);
	return 0;
}

static INLINE BlockFn BlockForPC(u32 pc)
{
	const u32 np = Norm(pc);
	if (InRam(np))
	{
		BlockRec* r;
		BlockFn f = s_lut[np >> 2];
		if (f)
			return f;
		r = a64_blocks_find(&s_blocks, pc, 0);
		if (r && r->live)
			return r->fn; /* on a poisoned page s_lut does not hold it */
		if (r)
		{
			BlockFn g = Revive(pc, r);
			if (g)
				return g;
			a64_blocks_erase(&s_blocks, pc, 0); /* source changed -> compile fresh */
		}
		return CompileBlock(pc);
	}
	{
		const BlockRec* r = a64_blocks_find(&s_blocks, pc, 0);
		return (r && r->live) ? r->fn : CompileBlock(pc);
	}
}

/* A keyed block (see s_blk_key): pc in a page mapped onto the RAM page key
 * names. */
static BlockFn BlockForKeyed(u32 pc, u32 key)
{
	BlockFn f;
	BlockRec* r = a64_blocks_find(&s_blocks, pc, key);
	if (r && r->live)
	{
		s_kcache[KeyCacheIdx(pc, key)] = r;
		return r->fn;
	}
	if (r)
	{
		BlockFn g = Revive(pc, r);
		if (g)
		{
			s_kcache[KeyCacheIdx(pc, key)] = r;
			return g;
		}
		a64_blocks_erase(&s_blocks, pc, key);
	}
	s_blk_key = key;
	f = CompileBlock(pc);
	s_blk_key = 0;
	r = a64_blocks_find(&s_blocks, pc, key); /* none when it is run once only */
	if (r && r->live && r->fn == f)
		s_kcache[KeyCacheIdx(pc, key)] = r;
	return f;
}

void eeJitReserve_arm64(void)
{
	s_ok = EmitSelfTest();
	if (!s_code)
	{
		s_code = (u8*)memjit_alloc(kCodeCacheSize);
	}
	if (!s_lut)
	{
		s_lut = (BlockFn*)calloc(kRamWords, sizeof(BlockFn));
	}
	memset(s_page_clears, 0, (ps2_exposed_ram >> 12) * sizeof(s_page_clears[0])); /* C.60 */
	s_ok = s_ok && s_code && s_lut;
	log_cb(RETRO_LOG_INFO, "arm64 EE rec (C.7): %s.\n", s_ok ? "native ALU+mem+branch+FPU-mov+MMI+muldiv JIT (block-linking)" : "FAILED");
}

static void JitReset(bool full_lut)
{
	if (full_lut)
		LutClearAll();
	else if (s_lut)
	{
		/* Every LUT slot was set from a key-0 record's start, which
		 * is end less its snapshot; nulling those is the whole clear. */
		u32 i;
		for (i = 0; i < s_blocks.rec_top; i++)
		{
			const a64_block* r = &s_blocks.recs[i];
			const u32 ns = r->end - r->nsrc * 4;
			if (!r->key && InRam(ns))
				s_lut[ns >> 2] = NULL;
		}
	}
	a64_blocks_clear(&s_blocks);
	/* With the blocks gone, so is the protection RegisterPages put on their
	 * pages, as the x86 rec's reset does: a reset is what makes RAM
	 * writable for writers no fault handler serves, a state load or a
	 * machine reset on the frontend's thread among them. The pages that
	 * had gone manual start counting again. */
	mmap_ResetBlockTracking();
	memset(s_page_clears, 0, (ps2_exposed_ram >> 12) * sizeof(s_page_clears[0]));
	VPageRouteAll();
	s_code_pos = 0;
	/* C.50: the code these sites point at is about to be overwritten. Faulting
	 * pcs are kept -- they are guest addresses, still valid, and re-learning
	 * them would mean re-taking every fault. */
	s_fm_nsites = 0;
	s_fm_npending = 0;
}

void eeJitReset_arm64(void)
{
	JitReset(true);
}

/* The audit exports reset before every program; the whole-RAM LUT wipe
 * dominated them under qemu-user. */
void eeJitAuditReset_arm64(void)
{
	JitReset(false);
}

void eeJitClear_arm64(u32 addr, u32 size)
{
	/* The clear MUST cover every block on the touched pages: the fault handler
	 * unprotects the whole page, so later writes to it don't fault and any
	 * surviving block would go stale silently. Blocks are marked dead (records
	 * and native code kept); the next dispatch revalidates the source snapshot
	 * and revives the block without recompiling when the code bytes survived. */
	u32 a0, a1, pg;
	if (!s_blocks.nrecs)
		return;
	a0 = Norm(addr);
	a1 = Norm(addr + (size ? size : 1) * 4 - 1);
	for (pg = a0 >> kPageShift; pg <= a1 >> kPageShift; pg++)
	{
		if (!s_page_head[pg])
			continue;
		if (pg < kRamPages)
			s_page_clears[pg]++; /* C.60: enough of these and the page goes manual */
		while (s_page_head[pg])
		{
			const u32 spc = s_links[s_page_head[pg] - 1].pc;
			const u32 np = Norm(spc);
			/* every block at spc: a keyed one listed here may share its pc
			 * with others, on other pages, which revive if untouched */
			a64_blocks_kill(&s_blocks, spc);
			if (InRam(np)) s_lut[np >> 2] = NULL;
			a64_blocks_unlink(&s_blocks, &s_page_head[pg]);
		}
	}
}

void eeJitShutdown_arm64(void)
{
	vtlb_VMapChanged = NULL;
	a64_blocks_clear(&s_blocks);
	if (s_code) { memjit_free(s_code, kCodeCacheSize); s_code = NULL; }
	free(s_lut);
	s_lut = NULL;
	s_code_pos = 0;
}

/* C.50: a fastmem access touched a page the vtlb doesn't back with memory (a
 * hardware register, or an unmapped vaddr). Rewrite the faulting instruction
 * into a branch to the slow stub that was emitted next to it, so the kernel's
 * retry of the same pc takes the wrapper call instead, and blacklist the guest
 * pc so later compiles of that op don't use fastmem at all.
 *
 * Runs on the faulting (EE) thread from the SIGSEGV handler. It only reads a
 * sorted vector that is mutated by the same thread while COMPILING -- never
 * while executing, which is the only time a fault can arrive -- and writes 4
 * bytes of RWX code cache. Returns false for any fault we don't own, which
 * lets the handler fall through to its default (abort) path. */
bool eeFastmemFault_arm64(uptr code_address)
{
	u32 lo = 0, hi = s_fm_nsites, off;
	FmSite site;
	ptrdiff_t delta;
	u32* insn;
	if (!s_code || code_address < (uptr)s_code || code_address >= (uptr)s_code + kCodeCacheSize)
		return false;
	off = (u32)(code_address - (uptr)s_code);
	while (lo < hi)
	{
		const u32 mid = lo + ((hi - lo) >> 1);
		if (s_fm_sites[mid].code < off) lo = mid + 1; else hi = mid;
	}
	if (lo >= s_fm_nsites || s_fm_sites[lo].code != off)
		return false;

	site = s_fm_sites[lo];
	delta = ((ptrdiff_t)site.stub - (ptrdiff_t)site.code) >> 2; /* in instructions */
	if (delta < -(1 << 25) || delta >= (1 << 25))
		return false; /* out of B range -- impossible within one block, but don't corrupt code */

	insn = (u32*)(s_code + site.code);
	memjit_write_begin();
	*(u32*)JIT_WRITABLE(insn) = 0x14000000u | (((u32)(delta)) & 0x03ffffffu); /* B <stub> */
	memjit_write_end();
	memsync(insn, (u8*)(insn) + (sizeof(u32)));

	lo = 0;
	hi = s_fm_nfaulting;
	while (lo < hi)
	{
		const u32 mid = lo + ((hi - lo) >> 1);
		if (s_fm_faulting[mid] < site.pc) lo = mid + 1; else hi = mid;
	}
	if ((lo >= s_fm_nfaulting || s_fm_faulting[lo] != site.pc) && s_fm_nfaulting < kMaxFaulting)
	{
		memmove(&s_fm_faulting[lo + 1], &s_fm_faulting[lo], (s_fm_nfaulting - lo) * sizeof(u32));
		s_fm_faulting[lo] = site.pc;
		s_fm_nfaulting++;
	}

	return true;
}


void eeJitRunBlock_arm64(void)
{
	/* JIT code from here on: its accesses raise TLB exceptions through
	 * EmitTlbCheck, not the interpreter's way (an interpreter stretch that
	 * an exception cancelled out of has left this set). */
	vtlb_rec_exc.interp = 0;
	if (s_ok && (s_vpage[cpuRegs.pc >> 16] & VPAGE_OK))
	{
		BlockForPC(cpuRegs.pc)();
		return;
	}
	if (s_ok && s_vpage[cpuRegs.pc >> 16]) /* mapped elsewhere */
	{
		u32 phys;
		if (vtlb_VPagePhys(cpuRegs.pc, &phys) && InRam(phys))
		{
			BlockForKeyed(cpuRegs.pc, (phys & ~0xfffu) | 1u)();
			return;
		}
	}
	eeRunBasicBlock_arm64();
}
