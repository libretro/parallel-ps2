/* The core's own allocations, counted by a test frontend (tests/vknegotiate,
 * tests/glnegotiate). Included once, after the frontend's own includes,
 * with _GNU_SOURCE defined first; it replaces malloc and its relatives, so
 * the frontend is linked with -rdynamic for the core's calls to come here.
 * Linux with glibc 2.33 or later, not under a sanitizer (which brings its
 * own allocator): elsewhere VN_ALLOC_COUNT is left undefined and nothing
 * here is built.
 *
 * VN_COUNT_ALLOCS=n turns it on from retro_run n (the frontend sets
 * vn_alloc_on), after vn_alloc_core() has found the core; vn_alloc_report()
 * prints what it counted. VN_POISON_ALLOCS (vn_alloc_poison) fills what
 * malloc and the aligned allocators hand back with 0xA5. */
#ifndef VN_COREALLOC_H
#define VN_COREALLOC_H

#if defined(__linux__) && defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)
#define VN_ALLOC_COUNT
#endif
#else
#define VN_ALLOC_COUNT
#endif
#endif
#endif

#ifdef VN_ALLOC_COUNT
#include <dlfcn.h>
#include <execinfo.h>
#include <link.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The core's threads that build ahead (pipelines, programs): they make
 * their storage when they start and allocate nothing after. */
static int vn_alloc_builder_name(const char* name)
{
	return !strcmp(name, "VK-Warm");
}

/* VN_COUNT_ALLOCS=n: from retro_run n on, every allocation the core
 * makes, on any thread - malloc, calloc, realloc, the aligned ones, and
 * operator new through them - is counted, with the core's innermost
 * frame it came from (an offset in the core, for addr2line) and the name
 * of the thread. Only the core's own: one the driver makes while the
 * core records into it, or this frontend makes, is not counted. Built
 * with -rdynamic, so the core's calls come here. */
extern void* __libc_malloc(size_t);
extern void* __libc_calloc(size_t, size_t);
extern void* __libc_realloc(void*, size_t);
extern void* __libc_memalign(size_t, size_t);
extern void  __libc_free(void*);
#define VN_ALLOC_SITES 512
static volatile int vn_alloc_on;
/* ...and from the core's loading on, whatever the window, the core's
 * allocations on its build-ahead threads (by name), which make their
 * storage when they start and allocate nothing after */
static volatile int vn_alloc_life;
static long vn_alloc_builders;
static uintptr_t vn_core_lo, vn_core_hi;
/* The allocator's own objects (the C library, libstdc++ for operator new),
 * whose frames are passed over: found once, as dladdr on every frame of
 * every allocation made loading slow */
#define VN_ALLOC_SKIPS 8
static uintptr_t vn_skip_lo[VN_ALLOC_SKIPS], vn_skip_hi[VN_ALLOC_SKIPS];
static int vn_skip_n;
/* a site: the core's innermost frame and the two above it, as the core's
 * own allocator wrappers name no caller by themselves */
static uintptr_t vn_alloc_key[VN_ALLOC_SITES];
static uintptr_t vn_alloc_at[VN_ALLOC_SITES][3];
static long vn_alloc_hits[VN_ALLOC_SITES];
static char vn_alloc_thread[VN_ALLOC_SITES][16];
static long vn_alloc_total;
static __thread int vn_alloc_inside;
/* VN_POISON_ALLOCS: what malloc and the aligned allocators hand back is
 * filled with 0xA5 first, so memory the core reads before it writes is
 * garbage on every run rather than whatever the heap held. */
static int vn_alloc_poison;
/* (not inlined: frame 0 is this, 1 the wrapper below, 2 its caller,
 * which the wrapper passes in as @caller) */
static __attribute__((noinline)) void vn_alloc_note(uintptr_t caller)
{
	void* bt[24];
	int n, i, s;
	if ((!vn_alloc_on && !vn_alloc_life) || vn_alloc_inside)
		return;
	/* The walk below stops at the first frame past the allocator; a
	 * caller that is neither the allocator nor the core is that frame,
	 * and not the core's: most allocations, the driver's and its
	 * compiler's among them, are done with here, without the unwind
	 * (which made the counted runs several times slower). */
	if (caller < vn_core_lo || caller >= vn_core_hi)
	{
		for (s = 0; s < vn_skip_n; s++)
			if (caller >= vn_skip_lo[s] && caller < vn_skip_hi[s])
				break;
		if (s == vn_skip_n)
			return;
	}
	/* Before play, only the build-ahead threads' count: the rest go by */
	if (!vn_alloc_on)
	{
		char name[16] = "";
		pthread_getname_np(pthread_self(), name, sizeof(name));
		if (!vn_alloc_builder_name(name))
			return;
	}
	vn_alloc_inside = 1;
	n = backtrace(bt, 24);
	for (i = 2; i < n; i++)
	{
		const uintptr_t a = (uintptr_t)bt[i];
		const uintptr_t up0 = (i + 1 < n) ? (uintptr_t)bt[i + 1] : 0;
		const uintptr_t up1 = (i + 2 < n) ? (uintptr_t)bt[i + 2] : 0;
		const uintptr_t key = a ^ (up0 * 31u) ^ (up1 * 131u);
		unsigned k, h;
		int skip = 0;
		/* past the allocator (operator new and the C library's own);
		 * the first frame after it is the core's, or the allocation is
		 * another library's - the driver's while the core records */
		for (s = 0; s < vn_skip_n; s++)
			if (a >= vn_skip_lo[s] && a < vn_skip_hi[s])
				skip = 1;
		if (skip)
			continue;
		if (a < vn_core_lo || a >= vn_core_hi)
			break;
		{
			char name[16] = "";
			pthread_getname_np(pthread_self(), name, sizeof(name));
			if (vn_alloc_builder_name(name))
				__sync_fetch_and_add(&vn_alloc_builders, 1);
		}
		if (!vn_alloc_on)
			break;
		__sync_fetch_and_add(&vn_alloc_total, 1);
		h = (unsigned)(((key >> 2) * 2654435761u) % VN_ALLOC_SITES);
		for (k = 0; k < VN_ALLOC_SITES; k++)
		{
			const unsigned j = (h + k) % VN_ALLOC_SITES;
			if (!vn_alloc_key[j] && __sync_bool_compare_and_swap(&vn_alloc_key[j], 0, key))
			{
				vn_alloc_at[j][0] = a;
				vn_alloc_at[j][1] = up0;
				vn_alloc_at[j][2] = up1;
				pthread_getname_np(pthread_self(), vn_alloc_thread[j], sizeof(vn_alloc_thread[j]));
			}
			if (vn_alloc_key[j] == key)
			{
				__sync_fetch_and_add(&vn_alloc_hits[j], 1);
				break;
			}
		}
		break;
	}
	vn_alloc_inside = 0;
}
static void* vn_poisoned(void* p, size_t n)
{
	if (p && vn_alloc_poison)
		memset(p, 0xA5, n);
	return p;
}
#define VN_CALLER ((uintptr_t)__builtin_return_address(0))
void* malloc(size_t n) { vn_alloc_note(VN_CALLER); return vn_poisoned(__libc_malloc(n), n); }
void* calloc(size_t n, size_t m) { vn_alloc_note(VN_CALLER); return __libc_calloc(n, m); }
void* realloc(void* p, size_t n) { vn_alloc_note(VN_CALLER); return __libc_realloc(p, n); }
void free(void* p) { __libc_free(p); }
void* memalign(size_t a, size_t n) { vn_alloc_note(VN_CALLER); return vn_poisoned(__libc_memalign(a, n), n); }
void* aligned_alloc(size_t a, size_t n) { vn_alloc_note(VN_CALLER); return vn_poisoned(__libc_memalign(a, n), n); }
int posix_memalign(void** out, size_t a, size_t n)
{
	vn_alloc_note(VN_CALLER);
	*out = vn_poisoned(__libc_memalign(a, n), n);
	return *out ? 0 : 12; /* ENOMEM */
}
/* The core's mapping: the object that holds the address in @data. */
static int vn_core_range(struct dl_phdr_info* info, size_t size, void* data)
{
	const uintptr_t sym = *(const uintptr_t*)data;
	uintptr_t lo = UINTPTR_MAX, hi = 0;
	int i;
	(void)size;
	for (i = 0; i < info->dlpi_phnum; i++)
		if (info->dlpi_phdr[i].p_type == PT_LOAD)
		{
			const uintptr_t a = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
			if (a < lo)
				lo = a;
			if (a + info->dlpi_phdr[i].p_memsz > hi)
				hi = a + info->dlpi_phdr[i].p_memsz;
		}
	if (sym < lo || sym >= hi)
		return 0;
	vn_core_lo = lo;
	vn_core_hi = hi;
	return 1;
}
static void vn_alloc_report(void)
{
	unsigned j;
	printf("  allocations: %ld by the core during play\n", vn_alloc_total);
	printf("  allocations: %ld by the build-ahead threads from the core's loading on\n", vn_alloc_builders);
	for (j = 0; j < VN_ALLOC_SITES; j++)
		if (vn_alloc_key[j])
			printf("  allocation site: core+0x%lx 0x%lx 0x%lx on %s: %ld\n",
				(unsigned long)(vn_alloc_at[j][0] - vn_core_lo),
				(unsigned long)(vn_alloc_at[j][1] - vn_core_lo), (unsigned long)(vn_alloc_at[j][2] - vn_core_lo),
				vn_alloc_thread[j], vn_alloc_hits[j]);
}

/* The allocator's objects, by name: their mappings are passed over */
static int vn_skip_range(struct dl_phdr_info* info, size_t size, void* data)
{
	uintptr_t lo = UINTPTR_MAX, hi = 0;
	int i;
	(void)size;
	(void)data;
	if (!info->dlpi_name || (!strstr(info->dlpi_name, "libstdc++") && !strstr(info->dlpi_name, "libc.so"))
			|| vn_skip_n == VN_ALLOC_SKIPS)
		return 0;
	for (i = 0; i < info->dlpi_phnum; i++)
		if (info->dlpi_phdr[i].p_type == PT_LOAD)
		{
			const uintptr_t a = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
			if (a < lo)
				lo = a;
			if (a + info->dlpi_phdr[i].p_memsz > hi)
				hi = a + info->dlpi_phdr[i].p_memsz;
		}
	vn_skip_lo[vn_skip_n] = lo;
	vn_skip_hi[vn_skip_n] = hi;
	vn_skip_n++;
	return 0;
}

/* Finds the core by an address in it (one of its exports) and counts its
 * build-ahead threads from now on. */
static void vn_alloc_core(uintptr_t sym)
{
	void* bt[2];
	backtrace(bt, 2); /* (loads what it needs before counting starts) */
	dl_iterate_phdr(vn_core_range, &sym);
	dl_iterate_phdr(vn_skip_range, NULL);
	vn_alloc_life = 1;
}
#endif

#endif
