/* SPDX-License-Identifier: LGPL-3.0+ */
/* Real wrapped mappings; the unrelated table pools have failure controls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>
#include "GS/GSLocalMemory.h"

void* gs_test_allocate_real(size_t size, size_t repeat);
void gs_test_free_real(void* ptr, size_t size, size_t repeat);

static unsigned checks, failures, allocs, frees, fail_at;
static unsigned cache_live, pool_live;
static size_t allocated_bytes, freed_bytes;
static gs_local_memory mem, before;

#define CHECK(c) do { checks++; if (!(c)) { failures++; \
 printf("gslmbacking line %d: %s\n", __LINE__, #c); } } while (0)

static void RETRO_CALLCONV quiet(enum retro_log_level level, const char* fmt, ...)
{
 (void)level;
 (void)fmt;
}
retro_log_printf_t log_cb = quiet;

int gs_p2t_cache_init(gs_p2t_cache* c)
{
 memset(c, 0, sizeof(*c));
 cache_live++;
 return fail_at != 1;
}
void gs_p2t_cache_free(gs_p2t_cache* c)
{
 (void)c;
 cache_live = 0;
}
int gs_po4_pool_init(gs_po4_pool* p)
{
 memset(p, 0, sizeof(*p));
 pool_live++;
 return fail_at != 2;
}
void gs_po4_pool_free(gs_po4_pool* p)
{
 CHECK(!p->entries);
 pool_live = 0;
}
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory* m, const gs_offset* o,
 const int r[4], u8* dst, int pitch, const GIFRegTEXA* texa)
{
 (void)m; (void)o; (void)r; (void)dst; (void)pitch; (void)texa;
 /* The allocation test must never enter a texture transfer. MinGW
  * retains this reference from the unrelated read-texture section. */
 abort();
}

void* GSAllocateWrappedMemory(size_t size, size_t repeat)
{
 void* ptr;
 allocs++;
 allocated_bytes = size;
 CHECK(repeat == 4);
 if (fail_at == 3)
  return NULL;
 ptr = gs_test_allocate_real(size, repeat);
 /* Prove initialization clears the whole backing, not just its lower bank. */
 if (ptr)
  memset(ptr, 0xa5, size);
 return ptr;
}
void GSFreeWrappedMemory(void* ptr, size_t size, size_t repeat)
{
 frees++;
 freed_bytes = size;
 CHECK(repeat == 4);
 gs_test_free_real(ptr, size, repeat);
}

static void mapping(u32 bytes, int legacy)
{
 size_t i;
 unsigned nonzero = 0, old_frees = frees;
 memset(&mem, 0xcc, sizeof(mem));
 CHECK(legacy ? gs_local_memory_init(&mem) : gs_local_memory_init_for_size(&mem, bytes));
 CHECK(mem.m_vm8 != NULL && mem.m_vm_bytes == bytes);
 CHECK(allocated_bytes == bytes);
 if (!mem.m_vm8)
  return;
 for (i = 0; i < bytes; i++)
  nonzero |= mem.m_vm8[i];
 CHECK(!nonzero);
 mem.m_vm8[0] = 0x11;
 mem.m_vm8[GS_LOCAL_MEMORY_SIZE - 1] = 0x22;
 if (bytes == GS_LOCAL_MEMORY_EXTENDED_SIZE)
 {
  mem.m_vm8[GS_LOCAL_MEMORY_SIZE] = 0x33;
  mem.m_vm8[bytes - 1] = 0x44;
  CHECK(mem.m_vm8[0] == 0x11);
  CHECK(mem.m_vm8[GS_LOCAL_MEMORY_SIZE - 1] == 0x22);
  CHECK(mem.m_vm8[GS_LOCAL_MEMORY_SIZE] == 0x33);
  CHECK(mem.m_vm8[bytes - 1] == 0x44);
 }
#if !defined(__SWITCH2__) && !defined(GS_TEST_SINGLE_VRAM)
 for (i = 1; i < 4; i++)
 {
  CHECK(mem.m_vm8[i * bytes] == 0x11);
  mem.m_vm8[i * bytes + bytes - 1] = (u8)(0x50 + i);
  CHECK(mem.m_vm8[bytes - 1] == (u8)(0x50 + i));
 }
#endif
 gs_local_memory_deinit(&mem);
 CHECK(frees == old_frees + 1 && freed_bytes == bytes);
 CHECK(!mem.m_vm8 && !mem.m_vm_bytes && !cache_live && !pool_live);
 gs_local_memory_deinit(&mem);
 CHECK(frees == old_frees + 1);
}

int main(void)
{
 unsigned i, old_allocs;
 CHECK(gs_local_memory_boot_size() == GS_LOCAL_MEMORY_SIZE);
 CHECK(!gs_local_memory_set_boot_size(0));
 CHECK(!gs_local_memory_set_boot_size(GS_LOCAL_MEMORY_SIZE + 4096));
 CHECK(gs_local_memory_boot_size() == GS_LOCAL_MEMORY_SIZE);
 CHECK(gs_local_memory_set_boot_size(GS_LOCAL_MEMORY_EXTENDED_SIZE));
 mapping(GS_LOCAL_MEMORY_EXTENDED_SIZE, 1);
 mapping(GS_LOCAL_MEMORY_SIZE, 0);
 CHECK(gs_local_memory_boot_size() == GS_LOCAL_MEMORY_EXTENDED_SIZE);
 CHECK(gs_local_memory_set_boot_size(GS_LOCAL_MEMORY_SIZE));
 mapping(GS_LOCAL_MEMORY_SIZE, 1);
 mapping(GS_LOCAL_MEMORY_EXTENDED_SIZE, 0);
 mapping(GS_LOCAL_MEMORY_SIZE, 0);
 memset(&mem, 0x6b, sizeof(mem));
 memcpy(&before, &mem, sizeof(mem));
 old_allocs = allocs;
 CHECK(!gs_local_memory_init_for_size(&mem, 0));
 CHECK(!gs_local_memory_init_for_size(&mem, GS_LOCAL_MEMORY_SIZE + 4096));
 CHECK(!gs_local_memory_init_for_size(NULL, GS_LOCAL_MEMORY_EXTENDED_SIZE));
 CHECK(!memcmp(&before, &mem, sizeof(mem)) && allocs == old_allocs);
 for (i = 1; i <= 3; i++)
 {
  fail_at = i;
  memset(&mem, 0xcc, sizeof(mem));
  CHECK(!gs_local_memory_init_for_size(&mem, GS_LOCAL_MEMORY_EXTENDED_SIZE));
  CHECK(!mem.m_vm8 && !mem.m_vm_bytes && !cache_live && !pool_live);
  gs_local_memory_deinit(&mem);
  CHECK(!cache_live && !pool_live);
 }
 fail_at = 0;
 mapping(GS_LOCAL_MEMORY_EXTENDED_SIZE, 0);
 printf("gslmbacking: %u checks, %u failures\n", checks, failures);
 return failures != 0;
}
