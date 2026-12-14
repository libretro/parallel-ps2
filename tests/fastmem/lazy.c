/*  Fastmem views (pcsx2/vtlb.c) go in the host window on first use.
 *
 *  Every guest page the TLB or the memory map gives a view of RAM was
 *  mapped into the 4 GB fastmem window there and then, one host mapping
 *  call per page: booting a game made over a hundred thousand, most of
 *  them for pages no compiled load or store ever reached. A view is now
 *  recorded when it is made and mapped when compiled code first touches
 *  it, which faults; the fault handler maps the page and the access
 *  runs again. A fault maps the aligned 64 KB around it as one view
 *  when all of it shows one stretch of RAM, else the page alone. Taking
 *  a view away unmaps only what was mapped.
 *
 *  Checked, by counting the window's map and unmap calls:
 *    - mapping 16 MB of RAM maps nothing yet;
 *    - a fault on one page maps its 64 KB chunk in one call, writable,
 *      and the access is to run again; a second fault there, or on
 *      another page of the chunk, is not taken for a first one;
 *    - a fault where no view is recorded maps nothing;
 *    - in a chunk with a RAM page under write protection (SMC
 *      detection), that page is protected once the chunk is mapped;
 *    - a page moved to other RAM takes its chunk out, and comes back on
 *      its next fault alone, as the chunk is no longer one stretch;
 *    - a view of protected RAM mapped alone is mapped read-only;
 *    - unmapping the 16 MB unmaps what is in the window only.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common.h"
#include "vtlb.h"
#include "HotConfig.h"
#include <faulthandler.h>
#include <memmap.h>

#define FAKE_FASTMEM_BASE ((uptr)0x700000000000ull)

extern retro_fault_handler_t fastmem_test_handler;
extern int fastmem_test_maps, fastmem_test_unmaps, fastmem_test_map_prot;

/* Nothing in the window is really mapped or protected; protections
 * are recorded by page. */
static int s_protects[64 * 1024];
static int s_last_protect_prot;
int __real_mprotect(void* addr, size_t len, int prot);
int __wrap_mprotect(void* addr, size_t len, int prot)
{
	const uptr a = (uptr)addr;
	(void)len;
	if (a >= FAKE_FASTMEM_BASE && a < FAKE_FASTMEM_BASE + 64 * 1024 * VTLB_PAGE_SIZE)
	{
		s_protects[(a - FAKE_FASTMEM_BASE) / VTLB_PAGE_SIZE]++;
		s_last_protect_prot = prot;
	}
	return 0;
}

static bool fault(u32 vaddr)
{
	retro_fault_info_t info;
	info.pc   = 0;
	info.addr = FAKE_FASTMEM_BASE + vaddr;
	return fastmem_test_handler(&info);
}

static int s_fail;
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL: %s\n", what); s_fail = 1; } } while (0)

int main(void)
{
	const u32 base  = 0x00100000;           /* guest virtual */
	const u32 size  = 16u * 1024u * 1024u;  /* of RAM from 0 */
	const u32 vaddr = base + 7 * VTLB_PAGE_SIZE;
	const u32 vprot = base + 9 * VTLB_PAGE_SIZE; /* shows RAM page 9 */
	const u32 ram_b = 0x01000000;

	eeMem  = (EEVM_MemoryAllocMess*)calloc(1, sizeof(*eeMem));
	iopMem = (IopVM_MemoryAllocMess*)calloc(1, sizeof(*iopMem));
	if (!eeMem || !iopMem)
		return 2;
	emu_hot = EMU_HOT_FASTMEM | EMU_HOT_EEREC;

	if (!vtlb_Core_Alloc() || vtlbdata.fastmem_base != FAKE_FASTMEM_BASE || !fastmem_test_handler)
	{
		printf("  FAIL: the fastmem window was not set up\n");
		return 1;
	}
	vtlb_MapBlock(eeMem->Main, 0, PS2MEM_MAIN_RAM, 0);

	fastmem_test_maps = fastmem_test_unmaps = 0;
	vtlb_VMap(base, 0, size);
	CHECK(fastmem_test_maps == 0, "mapping 16 MB of RAM maps no host page yet");

	CHECK(fault(vaddr), "the first fault on a view is handled");
	CHECK(fastmem_test_maps == 1, "the first fault maps its chunk in one call");
	CHECK((fastmem_test_map_prot & PROT_WRITE) != 0, "a chunk of unprotected RAM is mapped writable");
	CHECK(!fault(vaddr) && fastmem_test_maps == 1, "a fault on a mapped page maps nothing");
	CHECK(!fault(base + 15 * VTLB_PAGE_SIZE) && fastmem_test_maps == 1, "a fault elsewhere in a mapped chunk maps nothing");
	CHECK(!fault(0x7F000000) && fastmem_test_maps == 1, "a fault with no view maps nothing");

	/* RAM page 40, shown at base page 40: chunk 32..47 */
	mmap_MarkCountedRamPage(40 * VTLB_PAGE_SIZE);
	memset(s_protects, 0, sizeof(s_protects));
	CHECK(fault(base + 41 * VTLB_PAGE_SIZE) && fastmem_test_maps == 2, "a chunk holding protected RAM is mapped on its fault");
	CHECK(s_protects[(base >> 12) + 40] == 1 && !(s_last_protect_prot & PROT_WRITE), "the protected page in it is made read-only");
	CHECK(s_protects[(base >> 12) + 41] == 0, "the others are left writable");

	vtlb_VMap(vaddr, ram_b, VTLB_PAGE_SIZE);
	CHECK(fastmem_test_unmaps == 1, "moving a mapped view to other RAM takes its chunk out");
	CHECK(fault(vaddr) && fastmem_test_maps == 3, "the moved view is mapped again on its fault");
	CHECK(fault(base + 6 * VTLB_PAGE_SIZE) && fastmem_test_maps == 4, "its old neighbours come back one by one");

	/* RAM page 70 protected, shown at base page 70; its chunk is broken
	 * up first, so it goes in alone */
	vtlb_VMap(base + 64 * VTLB_PAGE_SIZE, ram_b + VTLB_PAGE_SIZE, VTLB_PAGE_SIZE);
	mmap_MarkCountedRamPage(70 * VTLB_PAGE_SIZE);
	CHECK(fault(base + 70 * VTLB_PAGE_SIZE) && fastmem_test_maps == 5, "a view of protected RAM is mapped alone on its fault");
	CHECK((fastmem_test_map_prot & PROT_WRITE) == 0, "a view of protected RAM mapped alone is read-only");

	fastmem_test_unmaps = 0;
	vtlb_VMapUnmap(base, size);
	CHECK(fastmem_test_unmaps == 4, "unmapping the 16 MB unmaps what is in the window only");

	printf("fastmem lazy: %s\n", s_fail ? "FAIL" : "ok");
	return s_fail;
}
