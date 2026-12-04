#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "common/Pcsx2Defs.h"
#include "pcsx2/Memory.h"

static void test_log(enum retro_log_level level, const char* fmt, ...)
{
	va_list ap;
	(void)level;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}
retro_log_printf_t log_cb = test_log;

int main(void)
{
	VirtualMemoryManager m;
	VirtualMemoryBumpAllocator bump;
	u8* ee;
	u8* iop;
	u8* vu;
	u8* vmap;
	u8* ppmap;
	unsigned i;

	assert(sizeof(EEVM_MemoryAllocMess) <= HOSTMEM_IOPMEM_OFFSET);
	assert(sizeof(IopVM_MemoryAllocMess) <= HOSTMEM_VUMEM_OFFSET - HOSTMEM_IOPMEM_OFFSET);
	for (i = 0; i < 3; i++)
	{
		memset(&m, 0, sizeof(m));
		assert(vmm_init(&m, "pcsx2", HOSTMEM_MAIN_SIZE));
		assert(!vmm_map(&m, __pagesize));
		assert(vmm_map(&m, 0));
		assert(((uptr)m.baseptr % __pagesize) == 0);
		assert(!vmm_map(&m, 0));
		ee = vmm_alloc(&m, HOSTMEM_EEMEM_OFFSET, sizeof(EEVM_MemoryAllocMess));
		iop = vmm_alloc(&m, HOSTMEM_IOPMEM_OFFSET, sizeof(IopVM_MemoryAllocMess));
		vu = vmm_alloc(&m, HOSTMEM_VUMEM_OFFSET, __pagesize);
		assert(ee && iop && vu);
		assert(!vmm_alloc(&m, HOSTMEM_EEMEM_OFFSET, __pagesize));
		vmm_bump_init(&bump, &m, HOSTMEM_BUMP_OFFSET, HOSTMEM_MAIN_SIZE - HOSTMEM_BUMP_OFFSET);
		vmap = vmm_bump_alloc(&bump, 8 * 1024 * 1024);
		assert(vmap && vmap + 8 * 1024 * 1024 <= m.baseptr + m.size);
		/* the ppmap fits beside it, and the block gives nothing past its end */
		ppmap = vmm_bump_alloc(&bump, 4 * 1024 * 1024);
		assert(ppmap && ppmap + 4 * 1024 * 1024 <= m.baseptr + m.size);
		assert(!vmm_bump_alloc(&bump, HOSTMEM_MAIN_SIZE - HOSTMEM_BUMP_OFFSET));
		ee[0] = 1;
		iop[0] = 2;
		vu[0] = 3;
		vmap[0] = 4;
		assert(ee[0] == 1 && iop[0] == 2 && vu[0] == 3 && vmap[0] == 4);
		vmm_destroy(&m);
		assert(!m.baseptr && !m.pageuse);
	}
	puts("Switch 2 memory allocation passed");
	return 0;
}
