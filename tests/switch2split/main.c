/* Switch2Jit as the arm64 emitter uses it on Switch 2, on Linux: libounce's
 * JIT stood in for by one memfd mapped twice, a writable view and an
 * executable one that cannot be written. AsmHelpers emits through the
 * writable view (armStartBlock/armEndBlock), patches a branch the same way
 * (armEmitJmpPtr), and the code runs from the executable view. A write
 * that went to the executable view faults; code published without its
 * writable view's bytes returns the wrong answer. AArch64 only (the CI
 * lane runs it under qemu-user); elsewhere it reports itself skipped. */
#if defined(__aarch64__) && defined(__linux__)
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
/* (mmap and munmap are the Switch 2 build's own here, memmap.c's: the
 * kernel's are called below, and the header's declarations kept apart) */
#define mmap host_mmap
#include <sys/mman.h>
#undef mmap
#include <sys/syscall.h>
#include <unistd.h>

#include <kaihen.h>
#include <libretro.h>
#include "arm64/AsmHelpers.h"
#include "arm64/JitMemory.h"

static void quiet(enum retro_log_level level, const char* fmt, ...) { (void)level; (void)fmt; }
retro_log_printf_t log_cb = quiet;

static void* kernel_map(size_t size, int prot, int fd)
{
	return (void*)syscall(SYS_mmap, NULL, size, prot, MAP_SHARED, fd, 0);
}

Result jitCreate(Jit* j, size_t size)
{
	const long page = sysconf(_SC_PAGESIZE);
	int fd;
	size = (size + (size_t)page - 1) & ~((size_t)page - 1);
	memset(j, 0, sizeof(*j));
	if ((fd = memfd_create("switch2split", 0)) < 0 || ftruncate(fd, (off_t)size) != 0)
		return 1;
	j->type     = JitType_CodeMemory;
	j->size     = size;
	j->rw_addr  = kernel_map(size, PROT_READ | PROT_WRITE, fd);
	j->rx_addr  = kernel_map(size, PROT_READ | PROT_EXEC, fd);
	j->src_addr = j->rx_addr;
	close(fd);
	return j->rw_addr == MAP_FAILED || j->rx_addr == MAP_FAILED;
}
Result jitClose(Jit* j)
{
	syscall(SYS_munmap, j->rw_addr, j->size);
	syscall(SYS_munmap, j->rx_addr, j->size);
	return 0;
}
void* jitGetRxAddr(Jit* j) { return j->rx_addr; }
Result kaihenPublishJitAlias(Jit* j, size_t offset, const void* src, size_t size)
{ (void)j; (void)offset; (void)src; (void)size; return 1; }
void armDCacheFlush(void* addr, size_t size) { __builtin___clear_cache((char*)addr, (char*)addr + size); }
void armICacheInvalidate(void* addr, size_t size) { __builtin___clear_cache((char*)addr, (char*)addr + size); }

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL: %s\n", what); fails++; } } while (0)

typedef u64 (*fn_t)(u64);

int main(void)
{
	const size_t size = 64 * 1024;
	u8* code = (u8*)memjit_alloc(size);
	u8* add3;
	u8* add5;
	u8* entry;
	u8* end;

	CHECK(code != NULL, "a code cache from Switch2Jit");
	if (!code)
		return 1;
	CHECK((u8*)JIT_WRITABLE(code) != code, "the cache has a separate writable view");

	armSetAsmPtr(code, size);
	add3 = armStartBlock();
	a64_add_imm(armAsm, A64_X(0), A64_X(0), 3);
	a64_ret(armAsm);
	end = armEndBlock();
	CHECK(((fn_t)add3)(4) == 7, "a block emitted through the writable view runs");

	armSetAsmPtr(end, size - (size_t)(end - code));
	add5 = armStartBlock();
	a64_add_imm(armAsm, A64_X(0), A64_X(0), 5);
	a64_ret(armAsm);
	end = armEndBlock();

	/* a branch to add3, patched to add5 */
	armSetAsmPtr(end, size - (size_t)(end - code));
	entry = armStartBlock();
	armEmitJmp(add3);
	armEndBlock();
	CHECK(((fn_t)entry)(1) == 4, "a branch to a block runs it");
	armEmitJmpPtr(entry, add5, true);
	CHECK(((fn_t)entry)(1) == 6, "a branch patched through the writable view runs the new target");

	memjit_free(code, size);
	if (!fails)
		puts("switch2split: emitted and patched code runs from the executable view");
	return fails != 0;
}
#else
#include <stdio.h>
int main(void)
{
	puts("switch2split: skipped (AArch64 Linux only)");
	return 0;
}
#endif
