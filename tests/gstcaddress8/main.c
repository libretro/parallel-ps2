/* Physical target addresses must not collapse through TEX0's TBP0. */
#include <stdio.h>
#include <string.h>
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
static gs_tc_target targets[2];
static unsigned char saved[sizeof(gs_tc_target)];
static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) \
 printf("gstcaddress8 line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
 gs_fast_list low, depth;
 gs_fast_list* lists[2];
 gs_tc_target* t;
 unsigned page, bank, i, j;
 gs_tables_init(); gs_psm_init(); gs_util_init();
 gs_fast_list_init(&low, sizeof(t)); gs_fast_list_init(&depth, sizeof(t));
 lists[0] = &low; lists[1] = &depth;
 t = &targets[0]; CHECK(gs_fast_list_insert_front(&depth, &t));
 t = &targets[1]; CHECK(gs_fast_list_insert_front(&depth, &t));
 for (page = 0; page < 512; page++)
 {
  for (bank = 0; bank < 2; bank++)
  {
   t = &targets[bank];
   t->m_TEX0.TBP0 = page * 32u;
   t->m_TEX0.TBW = 1; t->m_TEX0.PSM = PSMZ32;
   CHECK(gs_tc_surface_set_backing(GS_TC_TARGET_SURFACE(t), (page + bank * 512u) * 32u, 2u * VM_SIZE));
   t->m_end_block = t->m_base_block + 31u;
   t->m_type = 1;
  }
  CHECK(targets[0].m_TEX0.U64 == targets[1].m_TEX0.U64);
  for (bank = 0; bank < 2; bank++)
  {
   u32 bp = (page + bank * 512u) * 32u;
   t = &targets[bank];
   CHECK(gs_tc_find_depth_target(&depth, bp) == t);
   CHECK(gs_tc_get_exact_target(&depth, bp, 1, bp + 31u) == t);
   CHECK(gs_tc_has_target_at(lists, bp, 1));
   CHECK(gs_tc_target_with_shared_bits(lists, bp, PSMZ32) == t);
   CHECK(gs_tc_find_overlapping_range(lists, bp, bp + 31u) == t);
   CHECK(!gs_tc_find_overlapping(lists, t));
   CHECK(!gs_tc_has_target_at(lists, (bp + 32u) & 32767u, 1));
  }
 }
 /* Endpoint geometry stays in the requested physical bank. */
 for (page = 0; page < 1024; page++)
 {
  unsigned bp = page * 32u;
  CHECK(gs_psm_start_block_for_memory(bp, 1, PSMZ24, 0, 0, 2u * VM_SIZE) == bp);
  CHECK(gs_psm_end_block_for_memory(bp, 1, PSMZ24, 64, 32, 2u * VM_SIZE) == bp + 31u);
  CHECK(gs_psm_end_block_unwrapped_for_memory(bp, 1, PSMZ24, 64, 32, 2u * VM_SIZE) == bp + 31u);
  CHECK(gs_psm_end_block_for_memory(bp, 1, PSMZ24, 64, 64, 2u * VM_SIZE) == ((bp + 63u) & 32767u));
  CHECK(gs_psm_end_block_unwrapped_for_memory(bp, 1, PSMZ24, 64, 64, 2u * VM_SIZE) == bp + 63u);
  if (page < 512)
  {
   CHECK(gs_psm_start_block_for_memory(bp, 1, PSMZ24, 3, 5, VM_SIZE) == gs_psm_start_block(bp, 1, PSMZ24, 3, 5));
   CHECK(gs_psm_end_block_for_memory(bp, 1, PSMZ24, 67, 45, VM_SIZE) == gs_psm_end_block(bp, 1, PSMZ24, 67, 45));
  }
 }
 /* Independently enumerate the real 640x480 depth footprint. */
 for (bank = 0; bank < 2; bank++)
 {
  unsigned psm = bank ? PSMZ24 : PSMZ16S;
  gs_offset off = gs_offset_make(&gs_psm[psm].info, 16384u, 10, psm);
  unsigned x, y, max_block = 0;
  for (y = 0; y < 480; y++) for (x = 0; x < 640; x++)
  {
   unsigned block = gs_offset_bn_nowrap(&off, (int)x, (int)y) & 32767u;
   if (block > max_block) max_block = block;
  }
  CHECK((max_block >> 5) == (bank ? 661u : 591u));
  CHECK(gs_psm_end_block_unwrapped_for_memory(16384u, 10, psm, 640, 480, 2u * VM_SIZE) >= max_block);
  CHECK(gs_psm_end_block_for_memory(16384u, 10, psm, 640, 480, 2u * VM_SIZE) == ((max_block >> 5) * 32u + 31u));
 }
 /* The wrapped tail is one eight-MiB period, not the legacy period. */
 t = &targets[1];
 t->m_base_block = 32736u; t->m_end_block = 31u; t->m_block_shift = 15;
 CHECK(gs_tc_surface_wraps(GS_TC_TARGET_SURFACE(t)));
 CHECK(gs_tc_surface_unwrapped_end(GS_TC_TARGET_SURFACE(t)) == 32799u);
 CHECK(gs_tc_get_exact_target(&depth, 32736u, 1, 32799u) == t);
 CHECK(!gs_tc_get_exact_target(&depth, 32736u, 1, 32800u));
 memcpy(saved, t, sizeof(*t));
 CHECK(!gs_tc_surface_set_backing(GS_TC_TARGET_SURFACE(t), 32736u, VM_SIZE));
 CHECK(!gs_tc_surface_set_backing(GS_TC_TARGET_SURFACE(t), 32737u, 2u * VM_SIZE));
 CHECK(!gs_tc_surface_set_backing(GS_TC_TARGET_SURFACE(t), 32768u, 2u * VM_SIZE));
 CHECK(!gs_tc_surface_set_backing(GS_TC_TARGET_SURFACE(t), 32736u, VM_SIZE + 8192u));
 CHECK(!gs_tc_surface_set_backing(GS_TC_TARGET_SURFACE(t), 32736u, 0));
 CHECK(!memcmp(saved, t, sizeof(*t)));
 CHECK(!gs_tc_surface_address_valid(NULL, 0, 2u * VM_SIZE));
 /* Independently enumerate short physical ranges across both bank edges.
  * The query is tested both as wrapped and as an unwrapped endpoint. */
 for (i = 0; i < 128; i++)
 {
  unsigned a = ((i & 1u) ? 32704u : 16320u) + i / 2u;
  unsigned alen = 1u + (i * 13u) % 97u;
  t->m_base_block = a; t->m_end_block = (a + alen - 1u) & 32767u;
  for (j = 0; j < 128; j++)
  {
   unsigned b = ((j & 1u) ? 32704u : 16320u) + j / 2u;
   unsigned blen = 1u + (j * 17u) % 103u;
   unsigned x, y; int hit = 0;
   for (x = 0; x < alen && !hit; x++)
    for (y = 0; y < blen; y++)
     if (((a + x) & 32767u) == ((b + y) & 32767u)) { hit = 1; break; }
   CHECK(gs_tc_surface_range_overlaps(GS_TC_TARGET_SURFACE(t), b, (b + blen - 1u) & 32767u) == hit);
   CHECK(gs_tc_surface_range_overlaps(GS_TC_TARGET_SURFACE(t), b, b + blen - 1u) == hit);
  }
 }
 CHECK(gs_tc_surface_range_overlaps(GS_TC_TARGET_SURFACE(t), 0, 32767u));
 CHECK(gs_tc_surface_range_overlaps(GS_TC_TARGET_SURFACE(t), 17, 17u + 32768u));
 CHECK(!gs_tc_surface_set_backing(NULL, 0, VM_SIZE));
 gs_fast_list_clear(&low); gs_fast_list_clear(&depth);
 printf("gstcaddress8: %u checks, %u failures\n", checks, failures);
 return failures ? 1 : 0;
}
