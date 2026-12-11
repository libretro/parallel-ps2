/* SPDX-License-Identifier: LGPL-3.0+ */
/* Real swizzle tables, an independent block-address oracle and bank writes. */
#include <stdio.h>
#include <string.h>
#include "GS/GSLocalMemory.h"

static unsigned checks, failures;
static u32 backing_words[2u * VM_SIZE / 4u];
#define backing ((unsigned char*)backing_words)
#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) \
 printf("gsoffset8 line %d: %s\n", __LINE__, #c); } } while (0)

static void exercise(const gs_swizzle_info* s)
{
 static const u32 bases[] = {0, 31, 16352, 16384, 16415, 32736, 32767};
 unsigned k, size;
 int x, y;
 u32 bits = s->page_shift_x + s->page_shift_y;
 u32 per_block = 1u << (bits - 5);
 for (size = 1; size <= 2; size++)
  for (k = 0; k < sizeof(bases) / sizeof(bases[0]); k++)
  {
   gs_offset o = gs_offset_make(s, bases[k], 10, 0);
   u32 mask = ((size * VM_SIZE / GS_PAGE_SIZE) << bits) - 1;
   for (y = 0; y < 1024; y += 7)
   {
    gs_pa_memory_helper h, shifted;
    CHECK(gs_pa_init_for_memory(&h, &o, 0, y, size * VM_SIZE));
    CHECK(gs_pa_init_for_memory(&shifted, &o, 13, y, size * VM_SIZE));
    for (x = 0; x < 2048; x += 13)
    {
     u32 old = gs_offset_pa(&o, x, y);
     u32 expected = (gs_offset_bn_nowrap(&o, x, y) * per_block
       + (old & (per_block - 1))) & mask;
     CHECK(gs_pa_value_for_memory(&h, x) == expected);
     if (size == 1) CHECK(gs_pa_value_for_memory(&h, x) == (old & mask));
     if (x >= 13) CHECK(gs_pa_value_for_memory(&shifted, x - 13) == expected);
    }
   }
  }
 /* Same pixel in the lower and upper banks must remain independent.
  * Pixel units vary with the format, but the byte-bank distance does not. */
 {
  gs_offset lower = gs_offset_make(s, 0, 10, 0);
  gs_offset upper = gs_offset_make(s, 16384, 10, 0);
  gs_pa_memory_helper a, b;
  u32 pa, pb, pixel_bits = (GS_PAGE_SIZE * 8u) >> bits;
  CHECK(gs_pa_init_for_memory(&a, &lower, 0, 19, 2u * VM_SIZE));
  CHECK(gs_pa_init_for_memory(&b, &upper, 0, 19, 2u * VM_SIZE));
  pa = gs_pa_value_for_memory(&a, 37);
  pb = gs_pa_value_for_memory(&b, 37);
  CHECK(pb - pa == (VM_SIZE * 8u) / pixel_bits);
  pa = pa * pixel_bits / 8u; pb = pb * pixel_bits / 8u;
  CHECK(pb - pa == VM_SIZE);
  backing[pa] = 0x37; backing[pb] = 0xa9;
  CHECK(backing[pa] == 0x37 && backing[pb] == 0xa9);
 }
}

/* Exercise the actual Z24 store, including the preserved high byte, at
 * equal coordinates in both banks and across the end-of-memory wrap. */
static void depth_stores(void)
{
 gs_local_memory mem;
 gs_pa_memory_helper h[2];
 gs_offset o;
 unsigned i;
 u32 a[2];
 memset(&mem, 0, sizeof(mem));
 mem.m_vm8 = backing; mem.m_vm_bytes = 2u * VM_SIZE;
 for (i = 0; i < 2; i++)
 {
  o = gs_offset_make(&gs_swizzle32Z, i * 16384, 10, 0);
  CHECK(gs_pa_init_for_memory(&h[i], &o, 0, 479, mem.m_vm_bytes));
  a[i] = gs_pa_value_for_memory(&h[i], 639);
  gs_lm_write_pixel32(&mem, a[i], 0xab000000);
  gs_lm_write_pixel24(&mem, a[i], i ? 0x123456 : 0x654321);
 }
 CHECK(gs_lm_read_pixel32(&mem, a[0]) == 0xab654321);
 CHECK(gs_lm_read_pixel32(&mem, a[1]) == 0xab123456);
 CHECK(a[1] - a[0] == VM_SIZE / 4);
 o = gs_offset_make(&gs_swizzle32Z, 32736, 1, 0);
 CHECK(gs_pa_init_for_memory(&h[0], &o, 0, 32, mem.m_vm_bytes));
 a[0] = gs_pa_value_for_memory(&h[0], 0);
 CHECK(a[0] < GS_PAGE_SIZE / 4);
 gs_lm_write_pixel24(&mem, a[0], 0xabcdef);
 CHECK(gs_lm_read_pixel24(&mem, a[0]) == 0xabcdef);
}
/* USA TTT layout: compare every physical page reached through the real
 * swizzle, including padding in the 16-bit 480-line depth allocation. */
static void display_footprints(void)
{
 static unsigned char pages[5][1024];
 const gs_swizzle_info* formats[5];
 static const unsigned bases[5] = {210, 210, 0, 512, 512};
 static const unsigned widths[5] = {640, 512, 640, 640, 640};
 static const unsigned heights[5] = {448, 512, 480, 480, 480};
 static const unsigned first[5] = {210, 210, 0, 512, 512};
 static const unsigned last[5] = {279, 273, 149, 591, 661};
 unsigned i, x, y, page;
 formats[0] = &gs_swizzle16SZ; formats[1] = &gs_swizzle16S;
 formats[2] = &gs_swizzle32; formats[3] = &gs_swizzle16SZ;
 formats[4] = &gs_swizzle32Z;
 memset(pages, 0, sizeof(pages));
 for (i = 0; i < 5; i++)
 {
  gs_offset o = gs_offset_make(formats[i], bases[i] * 32u, widths[i] / 64u, 0);
  for (y = 0; y < heights[i]; y++)
   for (x = 0; x < widths[i]; x++)
   {
    page = gs_offset_bn_nowrap(&o, (int)x, (int)y) / 32u;
    CHECK(page < 1024);
    if (page < 1024) pages[i][page] = 1;
   }
  for (page = 0; page < 1024; page++)
   CHECK(pages[i][page] == (page >= first[i] && page <= last[i]));
 }
 for (page = 0; page < 1024; page++)
 {
  CHECK(!pages[1][page] || pages[0][page]);
  CHECK(!(pages[1][page] && pages[2][page]));
  CHECK(!(pages[1][page] && pages[3][page]));
  CHECK(!(pages[1][page] && pages[4][page]));
  CHECK(!(pages[2][page] && pages[3][page]));
  CHECK(!(pages[2][page] && pages[4][page]));
 }
}

int main(void)
{
 gs_pa_memory_helper h, before;
 gs_offset o;
 gs_tables_init();
 display_footprints();
 depth_stores();
 exercise(&gs_swizzle32); exercise(&gs_swizzle32Z);
 exercise(&gs_swizzle16); exercise(&gs_swizzle16S);
 exercise(&gs_swizzle16Z); exercise(&gs_swizzle16SZ);
 exercise(&gs_swizzle8); exercise(&gs_swizzle4);
 o = gs_offset_make(&gs_swizzle32, 0, 10, 0);
 memset(&h, 0xa5, sizeof(h)); before = h;
 CHECK(!gs_pa_init_for_memory(&h, &o, 0, 0, 0));
 CHECK(!memcmp(&h, &before, sizeof(h)));
 CHECK(!gs_pa_init_for_memory(&h, &o, 0, 0, VM_SIZE + 1));
 CHECK(!memcmp(&h, &before, sizeof(h)));
 CHECK(!gs_pa_init_for_memory(&h, &o, 0, 0, 4u * VM_SIZE));
 CHECK(!memcmp(&h, &before, sizeof(h)));
 printf("gsoffset8: %u checks, %u failures\n", checks, failures);
 return failures ? 1 : 0;
}
