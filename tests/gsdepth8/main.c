/* Explicit upper depth bank; hardware register widths stay unchanged. */
#include <stdio.h>
#include <string.h>
#include "GS/GSLocalMemoryMaps.h"
#include "GS/GSOffset.h"
#ifdef __cplusplus
#include "GS/parallel-gs/gs/gs_registers.hpp"
#endif
static unsigned checks, failures;
static GSPixelOffset4 entries[GS_PO4_POOL];
#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) \
 printf("gsdepth8 line %d: %s\n", __LINE__, #c); } } while (0)

static void tables(u32 psm, u32 width)
{
 gs_po4_pool pool;
 GIFRegFRAME f;
 GIFRegZBUF z;
 GSPixelOffset4 *small, *large;
 u32 base[2], old[2], normalized_mask;
 gs_offset off;
 gs_pa_memory_helper scan;
 int y, x;
 unsigned shift = gs_psm[psm].bpp >> 5;
 memset(&pool, 0, sizeof(pool)); pool.entries = entries;
 f.U64 = 0; f.PSM = PSMCT24; f.FBW = width;
 z.U64 = 512u; z.PSM = psm;
 small = gs_pixel_offset4_get(&pool, &f, &z, old);
 large = gs_pixel_offset4_get_for_memory(&pool, &f, &z, base, 2u * VM_SIZE);
 CHECK(small && large && small != large);
 CHECK(base[1] - old[1] == ((VM_SIZE / GS_PAGE_SIZE)
  << (gs_psm[psm].info.page_shift_x + gs_psm[psm].info.page_shift_y)) << shift);
 CHECK(gs_pixel_offset4_get(&pool, &f, &z, old) == small);
 CHECK(gs_pixel_offset4_get_for_memory(&pool, &f, &z, base, 2u * VM_SIZE) == large);
 off = gs_offset_make(&gs_psm[psm].info, 16384, width, psm);
 normalized_mask = (((2u * VM_SIZE / GS_PAGE_SIZE)
  << (off.swz.page_shift_x + off.swz.page_shift_y)) << shift) - 1;
 for (y = 0; y < 2048; y += 7)
 {
  CHECK(gs_pa_init_for_memory(&scan, &off, 0, y, 2u * VM_SIZE));
  for (x = 0; x < 2048; x += 4)
   CHECK(((base[1] + (u32)large->row[y].y + (u32)large->col[x / 4].y) & normalized_mask)
    == (gs_pa_value_for_memory(&scan, x) << shift));
 }
 {
  gs_po4_pool before = pool;
  base[0] = 123; base[1] = 456;
  CHECK(!gs_pixel_offset4_get_for_memory(&pool, &f, &z, base, VM_SIZE + 1));
  CHECK(!memcmp(&pool, &before, sizeof(pool)) && base[0] == 123 && base[1] == 456);
 }
}
int main(void)
{
 GIFRegFRAME f;
 GIFRegZBUF z;
 unsigned p, fmt;
 gs_tables_init(); gs_psm_init();
 for (p = 0; p < 512; p++) for (fmt = 0; fmt < 64; fmt++)
 {
  u64 low, high;
  f.U64 = 0; f.FBP = 511; f.FBW = 63; f.PSM = fmt;
  z.U64 = p; z.PSM = 63 - fmt;
  low = gs_fzb_key_for_memory(&f, &z, 2u * VM_SIZE);
  CHECK(gs_zbuf_page_for_memory(&z, VM_SIZE) == p);
  CHECK(gs_zbuf_page_for_memory(&z, 2u * VM_SIZE) == p);
  CHECK(gs_fzb_key_for_memory(&f, &z, VM_SIZE) == gs_fzb_key(&f, &z));
  z.U64 |= 512u;
  high = gs_fzb_key_for_memory(&f, &z, 2u * VM_SIZE);
  CHECK(z.ZBP == p);
  CHECK(gs_zbuf_page_for_memory(&z, VM_SIZE) == p);
  CHECK(gs_zbuf_page_for_memory(&z, 2u * VM_SIZE) == p + 512);
  CHECK(gs_fzb_key_for_memory(&f, &z, VM_SIZE) == low);
  CHECK(high == (low | ((u64)1 << 36)));
  CHECK(gs_depth_compatible_decode(z.U32[0], z.U32[0] ^ 512u, VM_SIZE));
  CHECK(!gs_depth_compatible_decode(z.U32[0], z.U32[0] ^ 512u, 2u * VM_SIZE));
  CHECK(!gs_depth_compatible_decode(z.U32[0], z.U32[0] ^ 0x01000000u, VM_SIZE));
#ifdef __cplusplus
  {
   ParallelGS::Reg64<ParallelGS::ZBUFBits> a(z.U64), b(z.U64 ^ 512u);
   CHECK(sizeof(a) == 8 && a.desc.ZBP == p);
   CHECK(a.desc.page(VM_SIZE) == p && a.desc.page(2u * VM_SIZE) == p + 512);
   CHECK(a.desc.compat(b.desc) && a.desc.compat_for_memory(b.desc, VM_SIZE));
   CHECK(!a.desc.compat_for_memory(b.desc, 2u * VM_SIZE));
   b.bits = a.bits ^ ((u64)1 << 32);
   CHECK(a.desc.compat_for_memory(b.desc, 2u * VM_SIZE));
   CHECK(a.bits == z.U64);
  }
#endif
 }
 tables(PSMZ32, 10); tables(PSMZ32, 32);
 tables(PSMZ24, 10); tables(PSMZ24, 32);
 tables(PSMZ16, 10); tables(PSMZ16, 32);
 tables(PSMZ16S, 10); tables(PSMZ16S, 32);

 printf("gsdepth8: %u checks, %u failures\n", checks, failures);
 return failures ? 1 : 0;
}
