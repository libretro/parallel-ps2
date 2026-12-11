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

#include "../../Common.h"
#include "../../HostMem.h"
#include "../../vtlb.h"
#include "../iCore.h"
#include "../iR5900.h"
#include "common/emitter/c89ops.h"
#include "../../Config.h"

/* we need enough for a 32-bit jump forwards (5 bytes) */
static const u32 LOADSTORE_PADDING = 5;

static u32 GetAllocatedGPRBitmask(void)
{
	u32 mask = 0;
	u32 i;
	for (i = 0; i < iREGCNT_GPR; i++)
	{
		if (x86regs[i].inuse)
			mask |= (1u << i);
	}
	return mask;
}

static u32 GetAllocatedXMMBitmask(void)
{
	u32 mask = 0;
	u32 i;
	for (i = 0; i < iREGCNT_XMM; i++)
	{
		if (xmmregs[i].inuse)
			mask |= (1u << i);
	}
	return mask;
}

/* ---- TLB exceptions from recompiled loads and stores ----
 *
 * A load or store whose page is unmapped (or a store to a page mapped with
 * D clear) has to raise the exception at that instruction, with the guest
 * state as it stood before it: registers the block keeps in host registers,
 * constants it has not written yet, the cycles it has run. Every access
 * that can reach a vtlb handler gets a site record at compile time saying
 * where that state is -- which guest register each host register holds,
 * whether it is dirty, which constants are pending -- plus the guest pc, the
 * delay-slot flag and the cycles so far. The record is data, interned so
 * that sites with the same allocation share it; the code at the site is a
 * test of vtlb_rec_exc.pending after the slow-path call (or nothing at all,
 * for a fastmem access, until it faults and is backpatched).
 *
 * When the test fires, the shared exit stub (iR5900-32.c) stores every host
 * register into recTlbHost and calls recTlbRaise, which writes the guest
 * state back from it, raises the exception and returns to the stub, which
 * goes on to the event test and the dispatcher at the vector. Nothing is
 * paid on the path that does not fault but the test after a slow call. */

#define RECTLB_NO_SITE 0xFFFFFFFFu

/* Where the guest registers are: per host register, the guest register it
 * holds and whether it is dirty. Few distinct ones per block. */
typedef struct recTlbRegs
{
	u8  x86_type[iREGCNT_GPR];
	s8  x86_reg[iREGCNT_GPR];
	u8  xmm_type[iREGCNT_XMM];
	s8  xmm_reg[iREGCNT_XMM];
	u32 x86_dirty; /* host registers to write back */
	u32 xmm_dirty;
} recTlbRegs;

/* Constants the block has not written to the GPRs yet; empty at most
 * sites. Values of GPRs outside the mask are zero. */
typedef struct recTlbConsts
{
	u32 mask;
	u32 pad;
	u64 val[32];
} recTlbConsts;

typedef struct recTlbState
{
	recTlbRegs   regs;
	recTlbConsts consts;
} recTlbState;

typedef struct recTlbSite
{
	u32 pc_after; /* the access's pc + 4, as the interpreter leaves it */
	u32 cycles;   /* block cycles run before it */
	u32 regs;
	u32 consts;
	u16 delay;    /* in a branch delay slot */
	u16 store;    /* a store instruction: a miss on its read is TLBS */
} recTlbSite;

PCSX2_ALIGN(16) recTlbHostRegs recTlbHost;

/* An interning pool: records stored once, found again by hash. */
typedef struct recTlbPool
{
	u8*    items;
	size_t item_size;
	u32    count;
	u32    cap;
	u32*   hash; /* item index + 1; 0 is empty */
	u32    hash_cap;
} recTlbPool;

static recTlbPool  s_rectlb_regs   = { NULL, sizeof(recTlbRegs), 0, 0, NULL, 0 };
static recTlbPool  s_rectlb_consts = { NULL, sizeof(recTlbConsts), 0, 0, NULL, 0 };
static recTlbSite* s_rectlb_sites;
static u32         s_rectlb_site_count;
static u32         s_rectlb_site_cap;

static void recTlbPoolRelease(recTlbPool* pool)
{
	if (pool->items)
		host_munmap(pool->items, pool->cap * pool->item_size);
	if (pool->hash)
		host_munmap(pool->hash, pool->hash_cap * sizeof(u32));
	pool->items = NULL;
	pool->hash  = NULL;
	pool->count = pool->cap = pool->hash_cap = 0;
}

static bool recTlbPoolReserve(recTlbPool* pool, u32 cap)
{
	const PageProtectionMode rw = {true, true, false};
	pool->cap      = cap;
	pool->hash_cap = 2 * cap;
	pool->items    = (u8*)host_mmap(NULL, pool->cap * pool->item_size, rw);
	pool->hash     = (u32*)host_mmap(NULL, pool->hash_cap * sizeof(u32), rw);
	return pool->items && pool->hash;
}

static void recTlbPoolClear(recTlbPool* pool)
{
	if (pool->hash && pool->count)
		memset(pool->hash, 0, pool->hash_cap * sizeof(u32));
	pool->count = 0;
}

static u32 recTlbPoolIntern(recTlbPool* pool, const void* item, u32 h)
{
	u32 slot;
	if (!pool->hash)
		return RECTLB_NO_SITE;
	slot = h & (pool->hash_cap - 1);
	for (;;)
	{
		const u32 e = pool->hash[slot];
		if (!e)
			break;
		if (!memcmp(pool->items + (size_t)(e - 1) * pool->item_size, item, pool->item_size))
			return e - 1;
		slot = (slot + 1) & (pool->hash_cap - 1);
	}
	if (pool->count == pool->cap)
		return RECTLB_NO_SITE;
	memcpy(pool->items + (size_t)pool->count * pool->item_size, item, pool->item_size);
	pool->hash[slot] = ++pool->count;
	return pool->count - 1;
}

static u32 recTlbFnv(u32 h, const void* p, size_t n)
{
	const u8* b = (const u8*)p;
	size_t i;
	for (i = 0; i < n; i++)
		h = (h ^ b[i]) * 16777619u;
	return h;
}

void recTlbSitesRelease(void)
{
	recTlbPoolRelease(&s_rectlb_regs);
	recTlbPoolRelease(&s_rectlb_consts);
	if (s_rectlb_sites)
		host_munmap(s_rectlb_sites, s_rectlb_site_cap * sizeof(recTlbSite));
	s_rectlb_sites      = NULL;
	s_rectlb_site_cap   = 0;
	s_rectlb_site_count = 0;
}

/* Reserved with the recompiler; the pages are only touched as records are
 * added, so the reservation costs address space, not memory. */
bool recTlbSitesReserve(size_t max_sites)
{
	const PageProtectionMode rw = {true, true, false};
	if (s_rectlb_site_cap >= max_sites)
		return true;
	recTlbSitesRelease();
	s_rectlb_site_cap = (u32)max_sites;
	s_rectlb_sites    = (recTlbSite*)host_mmap(NULL, s_rectlb_site_cap * sizeof(recTlbSite), rw);
	if (!s_rectlb_sites || !recTlbPoolReserve(&s_rectlb_regs, 65536) || !recTlbPoolReserve(&s_rectlb_consts, 65536))
	{
		recTlbSitesRelease();
		return false;
	}
	return true;
}

/* With the code cache: every record is dropped together. */
void recTlbSitesClear(void)
{
	recTlbPoolClear(&s_rectlb_regs);
	recTlbPoolClear(&s_rectlb_consts);
	s_rectlb_site_count = 0;
}

/* The allocation as it stands. */
static void recTlbCapture(recTlbState* st)
{
	u32 i;
	memset(&st->regs, 0, sizeof(st->regs));
	for (i = 0; i < iREGCNT_GPR; i++)
	{
		if (!x86regs[i].inuse || x86regs[i].type == X86TYPE_TEMP)
			continue;
		st->regs.x86_type[i] = x86regs[i].type;
		st->regs.x86_reg[i]  = x86regs[i].reg;
		if (x86regs[i].mode & MODE_WRITE)
			st->regs.x86_dirty |= 1u << i;
	}
	for (i = 0; i < iREGCNT_XMM; i++)
	{
		if (!xmmregs[i].inuse || xmmregs[i].type == XMMTYPE_TEMP)
			continue;
		st->regs.xmm_type[i] = xmmregs[i].type;
		st->regs.xmm_reg[i]  = xmmregs[i].reg;
		if (xmmregs[i].mode & MODE_WRITE)
			st->regs.xmm_dirty |= 1u << i;
	}
	st->consts.mask = g_cpuHasConstReg & ~g_cpuFlushedConstReg & ~1u;
	st->consts.pad  = 0;
	if (st->consts.mask)
	{
		memset(st->consts.val, 0, sizeof(st->consts.val));
		for (i = 1; i < 32; i++)
			if (st->consts.mask & (1u << i))
				st->consts.val[i] = g_cpuConstRegs[i].UD[0];
	}
}

static u32 recTlbAddSite(const recTlbState* st)
{
	static const recTlbConsts no_consts; /* zero */
	u32 regs, consts, i, h;
	recTlbSite* site;
	if (!s_rectlb_sites || s_rectlb_site_count == s_rectlb_site_cap)
		return RECTLB_NO_SITE;
	regs = recTlbPoolIntern(&s_rectlb_regs, &st->regs, recTlbFnv(2166136261u, &st->regs, sizeof(st->regs)));
	if (!st->consts.mask)
		consts = recTlbPoolIntern(&s_rectlb_consts, &no_consts, 2166136261u);
	else
	{
		h = recTlbFnv(2166136261u, &st->consts.mask, sizeof(u32));
		for (i = 1; i < 32; i++)
			if (st->consts.mask & (1u << i))
				h = recTlbFnv(h, &st->consts.val[i], sizeof(u64));
		consts = recTlbPoolIntern(&s_rectlb_consts, &st->consts, h);
	}
	if (regs == RECTLB_NO_SITE || consts == RECTLB_NO_SITE)
		return RECTLB_NO_SITE;
	site = &s_rectlb_sites[s_rectlb_site_count];
	/* In a delay slot the recompiler's pc is the slot itself, not past it. */
	site->pc_after = g_recompilingDelaySlot ? pc + 4 : pc;
	site->cycles   = recBlockCyclesSoFar();
	site->regs     = regs;
	site->consts   = consts;
	site->delay    = g_recompilingDelaySlot ? 1u : 0u;
	site->store    = (u16)cpuInsnIsStore(cpuRegs.code);
	return s_rectlb_site_count++;
}

/* A site for the allocation as it stands. */
static u32 recTlbSiteHere(void)
{
	recTlbState st;
	recTlbCapture(&st);
	return recTlbAddSite(&st);
}

/* A fastmem load allocates its destination before the access, so on a
 * fault the destination register no longer says what it held: the state
 * is taken before the allocation (recTlbBeforeLoad) and after it, and
 * merged. The destination guest register keeps its old value -- the load
 * did not happen -- which is in the host register that held it before,
 * untouched until the access: the destination itself when the allocator
 * reused it, or a register it dropped without writing back. Registers the
 * allocator evicted for the destination were written back by the code it
 * emitted, and a newly allocated destination holds nothing. Constants are
 * as they stood before: allocating the destination deletes its own. The
 * returned masks are host registers the backpatch thunk has to preserve
 * on top of the allocated ones. */
static recTlbState s_rectlb_before;

static void recTlbBeforeLoad(void)
{
	recTlbCapture(&s_rectlb_before);
}

static int recTlbHoldsGuest(u8 type, s8 reg, int dest_is_xmm, u8 dest_type, s8 dest_reg)
{
	/* the same guest register, in either register file */
	if (type == 0 || reg != dest_reg)
		return 0;
	if (dest_type == XMMTYPE_FPREG && dest_is_xmm)
		return type == XMMTYPE_FPREG;
	return type == X86TYPE_GPR || type == XMMTYPE_GPRREG;
}

static u32 recTlbSiteAfterLoad(int dest, int dest_is_xmm, u32* extra_gprs, u32* extra_xmms)
{
	recTlbState after, st;
	const recTlbRegs* before = &s_rectlb_before.regs;
	u8 dest_type;
	s8 dest_reg;
	u32 i;

	recTlbCapture(&after);
	st.regs   = after.regs;
	st.consts = s_rectlb_before.consts;
	*extra_gprs = 0;
	*extra_xmms = 0;

	dest_type = dest_is_xmm ? after.regs.xmm_type[dest] : after.regs.x86_type[dest];
	dest_reg  = dest_is_xmm ? after.regs.xmm_reg[dest]  : after.regs.x86_reg[dest];
	if (dest_type == 0)
		return recTlbAddSite(&st); /* not a guest register: nothing to keep */

	for (i = 0; i < iREGCNT_GPR; i++)
	{
		const int was = recTlbHoldsGuest(before->x86_type[i], before->x86_reg[i], dest_is_xmm, dest_type, dest_reg);
		if (!dest_is_xmm && (int)i == dest)
		{
			st.regs.x86_dirty &= ~(1u << i);
			if (was && before->x86_type[i] == after.regs.x86_type[i] && (before->x86_dirty & (1u << i)))
				st.regs.x86_dirty |= 1u << i;
		}
		else if (was && (before->x86_dirty & (1u << i)) &&
			(after.regs.x86_type[i] != before->x86_type[i] || after.regs.x86_reg[i] != before->x86_reg[i]))
		{
			st.regs.x86_type[i] = before->x86_type[i];
			st.regs.x86_reg[i]  = before->x86_reg[i];
			st.regs.x86_dirty  |= 1u << i;
			*extra_gprs        |= 1u << i;
		}
	}
	for (i = 0; i < iREGCNT_XMM; i++)
	{
		const int was = recTlbHoldsGuest(before->xmm_type[i], before->xmm_reg[i], dest_is_xmm, dest_type, dest_reg);
		if (dest_is_xmm && (int)i == dest)
		{
			st.regs.xmm_dirty &= ~(1u << i);
			if (was && before->xmm_type[i] == after.regs.xmm_type[i] && (before->xmm_dirty & (1u << i)))
				st.regs.xmm_dirty |= 1u << i;
		}
		else if (was && (before->xmm_dirty & (1u << i)) &&
			(after.regs.xmm_type[i] != before->xmm_type[i] || after.regs.xmm_reg[i] != before->xmm_reg[i]))
		{
			st.regs.xmm_type[i] = before->xmm_type[i];
			st.regs.xmm_reg[i]  = before->xmm_reg[i];
			st.regs.xmm_dirty  |= 1u << i;
			*extra_xmms        |= 1u << i;
		}
	}
	return recTlbAddSite(&st);
}

/* After a dispatcher call: leave through the exception exit if the access
 * faulted. Without a site record the exception is dropped, as before. */
static void recTlbEmitCheck(u32 site)
{
	uint8_t* skip;
	if (site == RECTLB_NO_SITE)
	{
		xe_mov32_mi(&vtlb_rec_exc.pending, 0);
		return;
	}
	xe_cmp32_mi(&vtlb_rec_exc.pending, 0);
	xe_fwd_jcc8(Jcc_Equal, skip);
	xe_mov32_mi(&vtlb_rec_exc.site, site);
	xe_jmp_to(recTlbExceptionExit);
	xe_fwd_set8(skip);
}

/* A constant address the TLB leaves unmapped, or a constant store to a
 * page mapped with D clear: the exception is certain (the TLB clears the
 * code when it changes), so the access is the exception exit. Returns
 * false where there is no site record, to compile the old call instead. */
static int recTlbEmitConstRaise(u32 vaddr, u32 code)
{
	const u32 site = recTlbSiteHere();
	if (site == RECTLB_NO_SITE)
		return 0;
	xe_mov32_mi(&vtlb_rec_exc.vaddr, vaddr);
	xe_mov32_mi(&vtlb_rec_exc.code, code);
	xe_mov32_mi(&vtlb_rec_exc.site, site);
	xe_jmp_to(recTlbExceptionExit);
	return 1;
}

/* Called by the exception exit with every host register in recTlbHost. */
void recTlbRaise(void)
{
	const recTlbSite*   site;
	const recTlbRegs*   st;
	const recTlbConsts* consts;
	u32 i;

	vtlb_rec_exc.pending = 0;
	site   = &s_rectlb_sites[vtlb_rec_exc.site];
	st     = (const recTlbRegs*)(s_rectlb_regs.items + (size_t)site->regs * sizeof(recTlbRegs));
	consts = (const recTlbConsts*)(s_rectlb_consts.items + (size_t)site->consts * sizeof(recTlbConsts));

	for (i = 1; i < 32; i++)
		if (consts->mask & (1u << i))
			cpuRegs.GPR.r[i].UD[0] = consts->val[i];

	for (i = 0; i < iREGCNT_GPR; i++)
	{
		const u64 v = recTlbHost.gpr[i];
		if (!(st->x86_dirty & (1u << i)))
			continue;
		switch (st->x86_type[i])
		{
			case X86TYPE_GPR:         _eeGetGPRPtr(st->x86_reg[i])->UD[0] = v; break;
			case X86TYPE_FPRC:        fpuRegs.fprc[st->x86_reg[i]] = (u32)v; break;
			case X86TYPE_VIREG:       vuRegs[0].VI[st->x86_reg[i]].US[0] = (u16)v; break;
			case X86TYPE_PCWRITEBACK: cpuRegs.pcWriteback = (u32)v; break;
			default: break;
		}
	}

	for (i = 0; i < iREGCNT_XMM; i++)
	{
		const u32* q = recTlbHost.xmm[i];
		const int  r = st->xmm_reg[i];
		if (!(st->xmm_dirty & (1u << i)))
			continue;
		switch (st->xmm_type[i])
		{
			case XMMTYPE_VFREG:
				if (r == 33)
					vuRegs[0].VI[REG_I].UL = q[0];
				else if (r == 32)
					memcpy(vuRegs[0].ACC.UL, q, 16);
				else if (r > 0)
					memcpy(vuRegs[0].VF[r].UL, q, 16);
				break;
			case XMMTYPE_GPRREG: memcpy(_eeGetGPRPtr(r)->UL, q, 16); break;
			case XMMTYPE_FPREG:  fpuRegs.fpr[r].UL = q[0]; break;
			case XMMTYPE_FPACC:  fpuRegs.ACC.UL = q[0]; break;
			default: break;
		}
	}

	cpuRegs.cycle += site->cycles;
	cpuRegs.pc     = site->pc_after;
	if (vtlb_rec_exc.code == EXC_CODE_Mod)
		cpuTlbMod(vtlb_rec_exc.vaddr, site->delay);
	else
		cpuTlbMiss(vtlb_rec_exc.vaddr, site->delay, site->store ? EXC_CODE_TLBS : vtlb_rec_exc.code);
}

	/* ------------------------------------------------------------------------
	 * Prepares eax, ecx, and, ebx for Direct or Indirect operations.
	 * Returns the writeback pointer for ebx (return address from indirect handling)
	 */
	static void DynGen_PrepRegs(int addr_reg, int value_reg, u32 sz, int xmm)
	{
		_freeX86reg(XE_ARG1);
		xe_mov32_rr(XE_ARG1, addr_reg);

		if (value_reg >= 0)
		{
			if (sz == 128)
			{
#if PCSX2_MINGW_R128_BY_PTR
				/* MinGW GCC silently drops __vectorcall and passes r128 */
				/* (16-byte aggregate) by-value via the MS x64 ABI's hidden */
				/* pointer in rdx. To match that, spill the value to a 16-byte */
				/* aligned scratch slot at [rsp] (within the dispatcher's */
				/* shadow space on Win64, which we own at this call boundary) */
				/* and pass that pointer in arg2reg. */
				{ struct e_mem xm; E_MEM(xm, XE_SP, E_NOREG, 0, 0); xe_movaps_memxg(xm, value_reg); }
				_freeX86reg(XE_ARG2);
				xe_mov64_rr(XE_ARG2, XE_SP);
#else
				_freeXMMreg(XE_XMM_ARG(1, 0));
				xe_movaps_xx(XE_XMM_ARG(1, 0), value_reg);
#endif
			}
			else if (xmm)
			{
				/* 32bit xmms are passed in GPRs */
				_freeX86reg(XE_ARG2);
				xe_movd_rx(XE_ARG2, value_reg);
			}
			else
			{
				_freeX86reg(XE_ARG2);
				xe_mov64_rr(XE_ARG2, value_reg);
			}
		}

		xe_mov32_rr(XE_AX, XE_ARG1);
		xe_shr32_ri(XE_AX, VTLB_PAGE_BITS);
		{ struct e_mem xm; xe_complexaddr_si(xm, XE_ARG3, vtlbdata.vmap, XE_AX, XE_WORDSIZE); xe_mov64_rmemg(XE_AX, xm); }
		xe_add64_rr(XE_ARG1, XE_AX);
	}

	/* ------------------------------------------------------------------------ */
	static void DynGen_DirectRead(u32 bits, int sign)
	{
		switch (bits)
		{
			case 8:
				if (sign)
					{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movsx64_rmemg8(XE_AX, xm); }
				else
					{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movzx32_mem8(XE_AX, xm); }
				break;

			case 16:
				if (sign)
					{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movsx64_rmemg16(XE_AX, xm); }
				else
					{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movzx32_mem16(XE_AX, xm); }
				break;

			case 32:
				if (sign)
					{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movsxd_rmemg(XE_AX, xm); }
				else
					{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_mov32_rmem(XE_AX, xm); }
				break;

			case 64:
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_mov64_rmemg(XE_AX, xm); }
				break;

			case 128:
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movaps_xmemg(0, xm); }
				break;
			default:
				break;
		}
	}

	/* ------------------------------------------------------------------------ */
	static void DynGen_DirectWrite(u32 bits)
	{
		switch (bits)
		{
			case 8:
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_mov8_memgr(xm, XE_ARG2); }
				break;

			case 16:
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_mov16_memgr(xm, XE_ARG2); }
				break;

			case 32:
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_mov32_memgr(xm, XE_ARG2); }
				break;

			case 64:
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_mov64_memgr(xm, XE_ARG2); }
				break;

			case 128:
#if PCSX2_MINGW_R128_BY_PTR
				/* Value was spilled to [rsp] by PrepRegs (see comment there). */
				{ struct e_mem xm; E_MEM(xm, XE_SP, E_NOREG, 0, 0); xe_movaps_xmemg(0, xm); }
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movaps_memxg(xm, 0); }
#else
				{ struct e_mem xm; E_MEM(xm, XE_ARG1, E_NOREG, 0, 0); xe_movaps_memxg(xm, XE_XMM_ARG(1, 0)); }
#endif
				break;
		}
	}

/* ------------------------------------------------------------------------ */
/* allocate one page for our naked indirect dispatcher function. */
/* this *must* be a full page, since we'll give it execution permission later. */
/* If it were smaller than a page we'd end up allowing execution rights on some */
/* other vars additionally (bad!). */

PCSX2_ALIGN(__pagesize) static u8 m_IndirectDispatchers[__pagesize];

/* ------------------------------------------------------------------------ */
/* mode        - 0 for read, 1 for write! */
/* operandsize - 0 thru 4 represents 8, 16, 32, 64, and 128 bits. */

static u8* GetIndirectDispatcherPtr(int mode, int operandsize, int sign)
{
	/* Each dispatcher is aligned to 64 bytes.  The actual dispatchers are only like */
	/* 20-some bytes each, but 64 byte alignment on functions that are called */
	/* more frequently than a hot sex hotline at 1:15am is probably a good thing. */

	/* 7*64? 5 widths with two sign extension modes for 8 and 16 bit reads */

	/* Gregory: a 32 bytes alignment is likely enough and more cache friendly */
	/* 128 since the dispatchers mark the access for TLB exceptions: they run
	 * to about 64 bytes. 2 modes x 8 slots x 128 is a quarter of the page. */
	const int A = 128;
	return &m_IndirectDispatchers[(mode * (8 * A)) + (sign * 5 * A) + (operandsize * A)];
}

/* ------------------------------------------------------------------------ */
/* Generates a JS instruction that targets the appropriate templated instance of */
/* the vtlb Indirect Dispatcher. */

/* Which direct-path generator the caller wants; replaces the lambda the
 * old template took, so this is a plain function again. */
typedef enum DynGenDirect
{
	DYNGEN_DIRECT_READ = 0,
	DYNGEN_DIRECT_WRITE = 1
} DynGenDirect;

static void DynGen_HandlerTest(int direct_kind, u32 direct_bits, int direct_sign, int mode, int bits, int sign)
{
	int szidx = 0;
	uint8_t* to_handler;
	uint8_t* done;
	switch (bits)
	{
		case   8: szidx = 0; break;
		case  16: szidx = 1; break;
		case  32: szidx = 2; break;
		case  64: szidx = 3; break;
		case 128: szidx = 4; break;
		default:
			  break;
	}
	 xe_fwd_jcc8(Jcc_Signed, to_handler);
	if (direct_kind == DYNGEN_DIRECT_WRITE)
		DynGen_DirectWrite(direct_bits);
	else
		DynGen_DirectRead(direct_bits, direct_sign);
	 xe_fwd_jcc8(Jcc_Unconditional, done);
	xe_fwd_set8(to_handler);
	xe_fastcall0(GetIndirectDispatcherPtr(mode, szidx, sign));
	xe_fwd_set8(done);
}

/* ------------------------------------------------------------------------ */
/* Generates the various instances of the indirect dispatchers */
/* In: arg1reg: vtlb entry, arg2reg: data ptr (if mode >= 64), rbx: function return ptr */
/* Out: eax: result (if mode < 64) */
static void DynGen_IndirectTlbDispatcher(int mode, int bits, int sign)
{
	sptr table;
	/* fixup stack */
#ifdef _WIN32
	xe_sub64_ri(XE_SP, 32 + 8);
#else
	xe_sub64_ri(XE_SP, 8);
#endif

	/* Mark the access as recompiled, with its virtual address (arg1 is
	 * vaddr + the vmap entry, which rax holds), for a handler that has to
	 * raise a TLB exception; see vtlb_rec_exc. r11 is scratch. */
	xe_mov64_rr(11, XE_ARG1);
	xe_sub64_rr(11, XE_AX);
	xe_mov32_mr(&vtlb_rec_exc.rec_vaddr, 11);
	xe_mov32_mi(&vtlb_rec_exc.rec_access, 1);

	xe_movzx32_rr8(XE_AX, XE_AX);
	if (XE_WORDSIZE != 8)
		xe_sub32_ri(XE_ARG1, 0x80000000);
	xe_sub32_rr(XE_ARG1, XE_AX);

	/* jump to the indirect handler, which is a C++ function. */
	/* [ecx is address, edx is data] */
	table = (sptr)vtlbdata.RWFT[bits][mode];
	if (table == (s32)table)
	{
		{ struct e_mem xm; E_MEM(xm, E_NOREG, XE_AX, XE_WORDSIZE, (intptr_t)table); xe_call_memg(xm); }
	}
	else
	{
		xe_lea64_m(XE_ARG3, (void*)table);
		{ struct e_mem xm; E_MEM(xm, XE_ARG3, XE_AX, XE_WORDSIZE, 0); xe_call_memg(xm); }
	}

	xe_mov32_mi(&vtlb_rec_exc.rec_access, 0);

	if (!mode)
	{
		if (bits == 0)
		{
			if (sign)
				xe_movsx64_rr8(XE_AX, XE_AX);
			else
				xe_movzx32_rr8(XE_AX, XE_AX);
		}
		else if (bits == 1)
		{
			if (sign)
				xe_movsx64_rr16(XE_AX, XE_AX);
			else
				xe_movzx32_rr16(XE_AX, XE_AX);
		}
		else if (bits == 2)
		{
			if (sign)
				xe_cdqe();
		}
	}

#ifdef _WIN32
	xe_add64_ri(XE_SP, 32 + 8);
#else
	xe_add64_ri(XE_SP, 8);
#endif

	xe_ret();
}

/* One-time initialization procedure.  Multiple subsequent calls during the lifespan of the */
/* process will be ignored. */

void vtlb_DynGenDispatchers(void)
{
	PageProtectionMode mode;
	int dmode;
	static int hasBeenCalled = 0;
	if (hasBeenCalled)
		return;
	hasBeenCalled = 1;

	mode.m_read   = 1;
	mode.m_write  = 1;
	mode.m_exec   = 0;
	/* In case init gets called multiple times: */
	mprotect(m_IndirectDispatchers, __pagesize, host_prot(mode));

	/* clear the buffer to 0xcc (easier debugging). */
	memset(m_IndirectDispatchers, 0xcc, __pagesize);

	for (dmode = 0; dmode < 2; ++dmode)
	{
		int bits;
		for (bits = 0; bits < 5; ++bits)
		{
			int sign;
			for (sign = 0; sign < (!dmode && bits < 3 ? 2 : 1); sign++)
			{
				x86Ptr = (u8*)(GetIndirectDispatcherPtr(dmode, bits, !!sign));

				DynGen_IndirectTlbDispatcher(dmode, bits, !!sign);
			}
		}
	}

	mode.m_write  = 0;
	mode.m_exec   = 1;
	mprotect(m_IndirectDispatchers, __pagesize, host_prot(mode));
}

/*                            Dynarec Load Implementations */
/* ------------------------------------------------------------------------ */
/* Recompiled input registers: */
/*   ecx - source address to read from */
/*   Returns read value in eax. */
int vtlb_DynGenReadNonQuad(u32 bits, int sign, int xmm, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	int x86_dest_reg;
	const u8* codeStart;
	int x86addr;
	u32 padding;
	u32 i;
	if (!CHECK_FASTMEM || vtlb_IsFaultingPC(pc))
	{
		iFlushCall(FLUSH_FULLVTLB);

		DynGen_PrepRegs(addr_reg, -1, bits, xmm);
		DynGen_HandlerTest(DYNGEN_DIRECT_READ, bits, sign, 0, bits, sign && bits < 64);
		recTlbEmitCheck(recTlbSiteHere());

		if (!xmm)
		{
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(XE_AX), XE_AX);
			xe_mov64_rr(x86_dest_reg, XE_AX);
		}
		else
		{
			/* we shouldn't be loading any FPRs which aren't 32bit.. */
			/* we use MOVD here despite it being floating-point data, because we're going int->float reinterpret. */
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
			xe_movdzx_xr(x86_dest_reg, XE_AX);
		}

		return x86_dest_reg;
	}

	x86addr = addr_reg;
	recTlbBeforeLoad();
	if (!xmm)
	{
		int x86reg;
		x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(XE_AX), XE_AX);
		codeStart = x86Ptr;
		x86reg = x86_dest_reg;
		switch (bits)
		{
		case 8:
			{ struct e_mem xm; E_MEM(xm, 5, x86addr, 1, 0); if (sign) xe_movsx64_rmemg8(x86reg, xm); else xe_movzx32_mem8(x86reg, xm); }
			break;
		case 16:
			{ struct e_mem xm; E_MEM(xm, 5, x86addr, 1, 0); if (sign) xe_movsx64_rmemg16(x86reg, xm); else xe_movzx32_mem16(x86reg, xm); }
			break;
		case 32:
			{ struct e_mem xm; E_MEM(xm, 5, x86addr, 1, 0); if (sign) xe_movsxd_rmemg(x86reg, xm); else xe_mov32_rmem(x86reg, xm); }
			break;
		case 64:
			{ struct e_mem xm; E_MEM(xm, 5, x86addr, 1, 0); xe_mov64_rmemg(x86reg, xm); }
			break;
		default:
			break;
		}
	}
	else
	{
		int xmmreg;
		x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
		codeStart = x86Ptr;
		xmmreg = x86_dest_reg;
		{ struct e_mem xm; E_MEM(xm, 5, x86addr, 1, 0); xe_movss_xmemg(xmmreg, xm); }
	}

	padding = LOADSTORE_PADDING - MIN_U32((u32)(x86Ptr - codeStart), 5);
	for (i = 0; i < padding; i++)
		xe_nop();

	{
		u32 extra_gprs, extra_xmms;
		const u32 site = recTlbSiteAfterLoad(x86_dest_reg, xmm, &extra_gprs, &extra_xmms);
		vtlb_AddLoadStoreInfo((uptr)codeStart, (u32)(x86Ptr - codeStart),
			pc, GetAllocatedGPRBitmask() | extra_gprs, GetAllocatedXMMBitmask() | extra_xmms,
			(u8)(addr_reg), (u8)(x86_dest_reg),
			(u8)(bits), sign, 1, xmm, site);
	}

	return x86_dest_reg;
}

/* ------------------------------------------------------------------------ */
/* Recompiled input registers: */
/*   ecx - source address to read from */
/*   Returns read value in eax. */

/* TLB lookup is performed in const, with the assumption that the COP0/TLB will clear the */
/* recompiler if the TLB is changed. */

int vtlb_DynGenReadNonQuad_Const(u32 bits, int sign, int xmm, u32 addr_const, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	int x86_dest_reg;
	const vtlb_virt_t vmv = vtlbdata.vmap[addr_const >> VTLB_PAGE_BITS];
	if (!vtlb_virt_is_handler(vmv, addr_const))
	{
		const uptr ppf = vtlb_virt_ptr(vmv, addr_const);
		if (!xmm)
		{
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(XE_AX), XE_AX);
			switch (bits)
			{
			case 8:
				if (sign) xe_movsx64_rm8(x86_dest_reg, (u8*)ppf); else xe_movzx32_rm8(x86_dest_reg, (u8*)ppf);
				break;

			case 16:
				if (sign) xe_movsx64_rm16(x86_dest_reg, (u16*)ppf); else xe_movzx32_rm16(x86_dest_reg, (u16*)ppf);
				break;

			case 32:
				if (sign) xe_movsxd_rm(x86_dest_reg, (u32*)ppf); else xe_mov32_rm(x86_dest_reg, (u32*)ppf);
				break;

			case 64:
				xe_mov64_rm(x86_dest_reg, (u64*)ppf);
				break;
			}
		}
		else
		{
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
			xe_movss_xm(x86_dest_reg, (float*)ppf);
		}
	}
	else
	{
		/* has to: translate, find function, call function */
		u32 paddr = vtlb_virt_paddr(vmv, addr_const);

		int szidx = 0;
		if (vtlb_virt_is_unmapped(vmv, addr_const))
			recTlbEmitConstRaise(addr_const, EXC_CODE_TLBL);
		switch (bits)
		{
			case  8: break;
			case 16: szidx = 1; break;
			case 32: szidx = 2; break;
			case 64: szidx = 3; break;
		}

		/* Shortcut for the INTC_STAT register, which many games like to spin on heavily. */
		if ((bits == 32) && !EmuConfig.Speedhacks.IntcStat && (paddr == INTC_STAT))
		{
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(XE_AX), XE_AX);
			if (!xmm)
			{
				if (sign)
					xe_movsxd_rm(x86_dest_reg, &psHu32(INTC_STAT));
				else
					xe_mov32_rm(x86_dest_reg, &psHu32(INTC_STAT));
			}
			else
			{
				{ struct e_mem xm; XE_MEM_ABS(xm, &psHu32(INTC_STAT)); xe_movdzx_xmemg(x86_dest_reg, xm); }
			}
		}
		else
		{
			iFlushCall(FLUSH_FULLVTLB);
			xe_fastcall1_i(vtlb_virt_handler_raw(vmv, szidx, 0), paddr);

			if (!xmm)
			{
				x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(XE_AX), XE_AX);
				switch (bits)
				{
					/* save REX prefix by using 32bit dest for zext */
				case 8:
					if (sign) xe_movsx64_rr8(x86_dest_reg, XE_AX); else xe_movzx32_rr8(x86_dest_reg, XE_AX);
					break;

				case 16:
					if (sign) xe_movsx64_rr16(x86_dest_reg, XE_AX); else xe_movzx32_rr16(x86_dest_reg, XE_AX);
					break;

				case 32:
					if (sign) xe_movsxd_rr(x86_dest_reg, XE_AX); else xe_mov32_rr(x86_dest_reg, XE_AX);
					break;

				case 64:
					xe_mov64_rr(x86_dest_reg, XE_AX);
					break;
				}
			}
			else
			{
				x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
				xe_movdzx_xr(x86_dest_reg, XE_AX);
			}
		}
	}

	return x86_dest_reg;
}

int vtlb_DynGenReadQuad(u32 bits, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	int reg;
	if (!CHECK_FASTMEM || vtlb_IsFaultingPC(pc))
	{
		iFlushCall(FLUSH_FULLVTLB);

		DynGen_PrepRegs(XE_ARG1, -1, bits, 1);
		DynGen_HandlerTest(DYNGEN_DIRECT_READ, bits, 0, 0, bits, 0);
		recTlbEmitCheck(recTlbSiteHere());

		/* The call here needs to be after the above function calls. */
		reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0); /* Handler returns in xmm0 */

		if (reg >= 0)
			xe_movaps_xx(reg, 0);
	}
	else
	{
		const u8* codeStart = x86Ptr;
		u32 padding;
		u32 i;

		recTlbBeforeLoad();
		reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0); /* Handler returns in xmm0 */

		{ struct e_mem xm; E_MEM(xm, 5, XE_ARG1, 1, 0); xe_movaps_xmemg(reg, xm); }

		padding = LOADSTORE_PADDING - MIN_U32((u32)(x86Ptr - codeStart), 5);
		for (i = 0; i < padding; i++)
			xe_nop();

		{
			u32 extra_gprs, extra_xmms;
			const u32 site = recTlbSiteAfterLoad(reg, 1, &extra_gprs, &extra_xmms);
			vtlb_AddLoadStoreInfo((uptr)codeStart, (u32)(x86Ptr - codeStart),
					pc, GetAllocatedGPRBitmask() | extra_gprs, GetAllocatedXMMBitmask() | extra_xmms,
					(u8)(XE_ARG1), (u8)(reg),
					(u8)(bits), 0, 1, 1, site);
		}
	}
	return reg;
}

/* ------------------------------------------------------------------------ */
/* TLB lookup is performed in const, with the assumption that the COP0/TLB will clear the */
/* recompiler if the TLB is changed. */
int vtlb_DynGenReadQuad_Const(u32 bits, u32 addr_const, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	int reg;
	const vtlb_virt_t vmv = vtlbdata.vmap[addr_const >> VTLB_PAGE_BITS];
	if (vtlb_virt_is_unmapped(vmv, addr_const))
		recTlbEmitConstRaise(addr_const, EXC_CODE_TLBL);
	reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
	if (!vtlb_virt_is_handler(vmv, addr_const))
	{
		void* ppf = (void*)(vtlb_virt_ptr(vmv, addr_const));
		if (reg >= 0)
			xe_movaps_xm(reg, ppf);
	}
	else
	{
		/* has to: translate, find function, call function */
		u32 paddr = vtlb_virt_paddr(vmv, addr_const);

		const int szidx = 4;
		iFlushCall(FLUSH_FULLVTLB);
		xe_fastcall1_i(vtlb_virt_handler_raw(vmv, szidx, 0), paddr);

		xe_movaps_xx(reg, 0);
	}

	return reg;
}

/*                            Dynarec Store Implementations */

void vtlb_DynGenWrite(u32 sz, int xmm, int addr_reg, int value_reg)
{
	if (!CHECK_FASTMEM || vtlb_IsFaultingPC(pc))
	{
		iFlushCall(FLUSH_FULLVTLB);

		DynGen_PrepRegs(addr_reg, value_reg, sz, xmm);
		DynGen_HandlerTest(DYNGEN_DIRECT_WRITE, sz, 0, 1, sz, 0);
		recTlbEmitCheck(recTlbSiteHere());
	}
	else
	{
		const u8* codeStart = x86Ptr;

		const int vaddr_reg = addr_reg;
		u32 padding;
		u32 i;
		if (!xmm)
		{
			switch (sz)
			{
				case 8:
					{ struct e_mem xm; E_MEM(xm, 5, vaddr_reg, 1, 0); xe_mov8_memgr(xm, value_reg); }
					break;
				case 16:
					{ struct e_mem xm; E_MEM(xm, 5, vaddr_reg, 1, 0); xe_mov16_memgr(xm, value_reg); }
					break;
				case 32:
					{ struct e_mem xm; E_MEM(xm, 5, vaddr_reg, 1, 0); xe_mov32_memgr(xm, value_reg); }
					break;
				case 64:
					{ struct e_mem xm; E_MEM(xm, 5, vaddr_reg, 1, 0); xe_mov64_memgr(xm, value_reg); }
					break;
				default:
					break;
			}
		}
		else
		{
			switch (sz)
			{
				case 32:
					{ struct e_mem xm; E_MEM(xm, 5, vaddr_reg, 1, 0); xe_movss_memxg(xm, value_reg); }
					break;
				case 128:
					{ struct e_mem xm; E_MEM(xm, 5, vaddr_reg, 1, 0); xe_movaps_memxg(xm, value_reg); }
					break;
				default:
					break;
			}
		}

		padding = LOADSTORE_PADDING - MIN_U32((u32)(x86Ptr - codeStart), 5);
		for (i = 0; i < padding; i++)
			xe_nop();

		vtlb_AddLoadStoreInfo((uptr)codeStart, (u32)(x86Ptr - codeStart),
				pc, GetAllocatedGPRBitmask(), GetAllocatedXMMBitmask(),
				(u8)(addr_reg), (u8)(value_reg),
				(u8)(sz), 0, 0, xmm, recTlbSiteHere());
	}
}

/* ------------------------------------------------------------------------ */
/* Generates code for a store instruction, where the address is a known constant. */
/* TLB lookup is performed in const, with the assumption that the COP0/TLB will clear the */
/* recompiler if the TLB is changed. */
void vtlb_DynGenWrite_Const(u32 bits, int xmm, u32 addr_const, int value_reg)
{
	const vtlb_virt_t vmv = vtlbdata.vmap[addr_const >> VTLB_PAGE_BITS];
	if (!vtlb_virt_is_handler(vmv, addr_const))
	{
		const uptr ppf = vtlb_virt_ptr(vmv, addr_const);
		if (!xmm)
		{
			switch (bits)
			{
				case 8:
					xe_mov8_mr((void*)ppf, value_reg);
					break;

				case 16:
					xe_mov16_mr((void*)ppf, value_reg);
					break;

				case 32:
					xe_mov32_mr((void*)ppf, value_reg);
					break;

				case 64:
					xe_mov64_mr((void*)ppf, value_reg);
					break;
				default:
					break;
			}
		}
		else
		{
			switch (bits)
			{
				case 32:
					xe_movss_mx((void*)ppf, value_reg);
					break;

				case 128:
					xe_movaps_mx((void*)ppf, value_reg);
					break;
				default:
					break;
			}
		}
	}
	else
	{
		/* has to: translate, find function, call function */
		u32 paddr = vtlb_virt_paddr(vmv, addr_const);

		int szidx = 0;
		switch (bits)
		{
			case 8:
				break;
			case 16:
				szidx = 1;
				break;
			case 32:
				szidx = 2;
				break;
			case 64:
				szidx = 3;
				break;
			case 128:
				szidx = 4;
				break;
		}

		if (vtlb_virt_is_unmapped(vmv, addr_const))
			recTlbEmitConstRaise(addr_const, EXC_CODE_TLBS);
		else if (vtlb_virt_is_read_only(vmv, addr_const))
			recTlbEmitConstRaise(addr_const, EXC_CODE_Mod);

		iFlushCall(FLUSH_FULLVTLB);

		_freeX86reg(XE_ARG1);
		xe_mov32_ri(XE_ARG1, paddr);
		if (bits == 128)
		{
#if PCSX2_MINGW_R128_BY_PTR
			/* MinGW: spill to [rsp] and pass pointer in arg2reg. See */
			/* DynGen_PrepRegs for rationale. */
			{ struct e_mem xm; E_MEM(xm, XE_SP, E_NOREG, 0, 0); xe_movaps_memxg(xm, value_reg); }
			_freeX86reg(XE_ARG2);
			xe_mov64_rr(XE_ARG2, XE_SP);
#else
			const int argreg = XE_XMM_ARG(1, 0);
			_freeXMMreg(argreg);
			xe_movaps_xx(argreg, value_reg);
#endif
		}
		else if (xmm)
		{
			_freeX86reg(XE_ARG2);
			xe_movd_rx(XE_ARG2, value_reg);
		}
		else
		{
			_freeX86reg(XE_ARG2);
			xe_mov64_rr(XE_ARG2, value_reg);
		}

		xe_fastcall0(vtlb_virt_handler_raw(vmv, szidx, 1));
	}
}

/* 							Extra Implementations */

/*   ecx - virtual address */
/*   Returns physical address in eax. */
/*   Clobbers edx */
void vtlb_DynV2P(void)
{
	xe_mov32_rr(XE_AX, XE_CX);
	xe_and32_ri(XE_CX, VTLB_PAGE_MASK); /* vaddr & VTLB_PAGE_MASK */

	xe_shr32_ri(XE_AX, VTLB_PAGE_BITS);
	{ struct e_mem xm; xe_complexaddr_si(xm, XE_DX, vtlbdata.ppmap, XE_AX, 4); xe_mov32_rmem(XE_AX, xm); } /* vtlbdata.ppmap[vaddr >> VTLB_PAGE_BITS]; */

	xe_or32_rr(XE_AX, XE_CX);
}

/* Which live registers the backpatch thunk keeps across its call: the
 * caller-saved ones (and the argument registers, which the call setup
 * overwrites). A load's destination is kept too: the call does not write
 * it, but a TLB exception has to find its old value there. */
static int BackpatchSavesGPR(u32 i, u32 gpr_bitmask)
{
	return (gpr_bitmask & (1u << i)) &&
		((int)i == XE_ARG1 || (int)i == XE_ARG2 || (int)i == XE_ARG3 || XE_IS_CALLER_SAVED(i));
}

static int BackpatchSavesXMM(u32 i, u32 fpr_bitmask)
{
	return (fpr_bitmask & (1u << i)) && XE_XMM_CALLER_SAVED(i);
}

/* Restores what BackpatchSavesGPR/XMM kept; with skip_data, not a load's
 * destination, which the result has been moved into. */
static void BackpatchRestore(u32 gpr_bitmask, u32 fpr_bitmask, u32 shadow_size, u32 stack_size,
	int skip_data, u8 data_register, int is_xmm)
{
	u32 stack_offset = shadow_size;
	u32 i;
	if (!stack_size)
		return;
	for (i = 0; i < iREGCNT_XMM; i++)
	{
		if (!BackpatchSavesXMM(i, fpr_bitmask))
			continue;
		if (!(skip_data && is_xmm && data_register == i))
		{ struct e_mem xm; E_MEM(xm, XE_SP, E_NOREG, 0, stack_offset); xe_movaps_xmemg(i, xm); }
		stack_offset += 16;
	}
	for (i = 0; i < iREGCNT_GPR; i++)
	{
		if (!BackpatchSavesGPR(i, gpr_bitmask))
			continue;
		if (!(skip_data && !is_xmm && data_register == i))
		{ struct e_mem xm; E_MEM(xm, XE_SP, E_NOREG, 0, stack_offset); xe_mov64_rmemg(i, xm); }
		stack_offset += 8;
	}
	xe_add64_ri(XE_SP, stack_size);
}

void vtlb_DynBackpatchLoadStore(uptr code_address, u32 code_size, u32 guest_pc, u32 guest_addr, u32 gpr_bitmask, u32 fpr_bitmask, u8 address_register, u8 data_register, u8 size_in_bits, int is_signed, int is_load, int is_xmm, u32 exc_site)
{
	static const u32 GPR_SIZE = 8;
	static const u32 XMM_SIZE = 16;

	/* on win32, we need to reserve an additional 32 bytes shadow space when calling out to C */
#ifdef _WIN32
	static const u32 SHADOW_SIZE = 32;
#else
	static const u32 SHADOW_SIZE = 0;
#endif
	u8* thunk = recBeginThunk();

	/* save regs */
	u32 num_gprs = 0;
	u32 num_fprs = 0;
	u32 i;
	u32 stack_size;
	uint8_t* no_exception = NULL;

	for (i = 0; i < iREGCNT_GPR; i++)
		if (BackpatchSavesGPR(i, gpr_bitmask))
			num_gprs++;
	for (i = 0; i < iREGCNT_XMM; i++)
		if (BackpatchSavesXMM(i, fpr_bitmask))
			num_fprs++;

	stack_size = (((num_gprs + 1) & ~1u) * GPR_SIZE) + (num_fprs * XMM_SIZE) + SHADOW_SIZE;

	if (stack_size > 0)
	{
		u32 stack_offset;
		xe_sub64_ri(XE_SP, stack_size);

		stack_offset = SHADOW_SIZE;
		for (i = 0; i < iREGCNT_XMM; i++)
		{
			if (BackpatchSavesXMM(i, fpr_bitmask))
			{
				{ struct e_mem xm; E_MEM(xm, XE_SP, E_NOREG, 0, stack_offset); xe_movaps_memxg(xm, i); }
				stack_offset += XMM_SIZE;
			}
		}

		for (i = 0; i < iREGCNT_GPR; i++)
		{
			if (BackpatchSavesGPR(i, gpr_bitmask))
			{
				{ struct e_mem xm; E_MEM(xm, XE_SP, E_NOREG, 0, stack_offset); xe_mov64_memgr(xm, i); }
				stack_offset += GPR_SIZE;
			}
		}
	}

	if (is_load)
	{
		DynGen_PrepRegs(address_register, -1, size_in_bits, is_xmm);
		DynGen_HandlerTest(DYNGEN_DIRECT_READ, size_in_bits, is_signed, 0, size_in_bits, is_signed && size_in_bits <= 32);
	}
	else
	{
		if (address_register != XE_ARG1)
			xe_mov32_rr(XE_ARG1, address_register);

		if (size_in_bits == 128)
		{
#if !PCSX2_MINGW_R128_BY_PTR
			const int argreg = XE_XMM_ARG(1, 0);
			if (data_register != argreg)
				xe_movaps_xx(argreg, data_register);
#endif
		}
		else
		{
			if (is_xmm)
			{
				xe_movq_rx(XE_ARG2, data_register);
			}
			else
			{
				if (data_register != XE_ARG2)
					xe_mov64_rr(XE_ARG2, data_register);
			}
		}

		DynGen_PrepRegs(address_register, data_register, size_in_bits, is_xmm);
		DynGen_HandlerTest(DYNGEN_DIRECT_WRITE, size_in_bits, 0, 1, size_in_bits, 0);
	}

	/* A TLB exception: every register back as it was at the access, the
	 * destination of a load included, then the exception exit. */
	if (exc_site == 0xFFFFFFFFu)
		xe_mov32_mi(&vtlb_rec_exc.pending, 0);
	else
	{
		xe_cmp32_mi(&vtlb_rec_exc.pending, 0);
		xe_fwd_jcc32(Jcc_Equal, no_exception);
		BackpatchRestore(gpr_bitmask, fpr_bitmask, SHADOW_SIZE, stack_size, 0, data_register, is_xmm);
		xe_mov32_mi(&vtlb_rec_exc.site, exc_site);
		xe_jmp_to(recTlbExceptionExit);
		xe_fwd_set32(no_exception);
	}

	if (is_load)
	{
		if (size_in_bits == 128)
		{
			if (data_register != 0 /* xmm0 */)
				xe_movaps_xx(data_register, 0);
		}
		else
		{
			if (is_xmm)
			{
				xe_movq_xr(data_register, XE_AX);
			}
			else
			{
				if (data_register != 0 /* rax */)
					xe_mov64_rr(data_register, XE_AX);
			}
		}
	}

	/* restore regs */
	BackpatchRestore(gpr_bitmask, fpr_bitmask, SHADOW_SIZE, stack_size, is_load, data_register, is_xmm);

	xe_jmp_to((void*)(code_address + code_size));

	recEndThunk();

	/* backpatch to a jump to the slowmem handler */
	x86Ptr = (u8*)((u8*)code_address);
	xe_jmp_to(thunk);

	/* fill the rest of it with nops, if any */
	for (i = (u32)((uptr)x86Ptr - code_address); i < code_size; i++)
		xe_nop();
}
