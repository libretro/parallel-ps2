/* Explicit upper depth bank; hardware register widths stay unchanged. */
#include <stdio.h>
#include <string.h>
#include "GS/GSLocalMemoryMaps.h"
#include "GS/GSOffset.h"
#include "GS/GSDrawQuery.h"
#include "GS/GSUtil.h"
#include "GS/GSTransfer.h"
#include "GS/parallel-gs/gs/gs_registers.h"
static unsigned checks, failures;
static GSPixelOffset4 entries[GS_PO4_POOL];
#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) \
 printf("gsdepth8 line %d: %s\n", __LINE__, #c); } } while (0)

static void register_writes(void)
{
 GIFRegZBUF z;
 unsigned mode, bank, page;
 for(mode=0;mode<2;mode++)for(bank=0;bank<2;bank++)for(page=0;page<1024;page++)
 {
  const u32 bytes=mode?2u*VM_SIZE:VM_SIZE;
  const u32 mask=mode?1023u:511u;
  const u64 raw=((u64)0xfedcba98u<<32)|0x3a00a000u|(bank*512u);
  z.U64=raw;
  gs_zbuf_set_page_for_memory(&z,page,bytes);
  CHECK(z.U64==((raw&~(u64)mask)|(page&mask)));
  CHECK(z.ZBP==(page&511u));
  CHECK(gs_zbuf_page_for_memory(&z,bytes)==(page&mask));
  CHECK(gs_zbuf_block_for_memory(&z,bytes)==((page&mask)<<5));
 }
}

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
static void feedback_banks(void)
{
 gs_draw_query q;
 gs_drawing_regs c;
 GIFRegPRIM prim;
 unsigned page, bank;
 memset(&q, 0, sizeof(q)); memset(&c, 0, sizeof(c)); prim.U64 = 0;
 q.ctx = &c; q.prim = &prim; prim.TME = 1;
 c.FRAME.PSM = PSMCT32; c.FRAME.FBMSK = 0;
 c.TEX0.PSM = PSMZ32; c.ZBUF.PSM = PSMZ32;
 for (page = 0; page < 512; page++) for (bank = 0; bank < 2; bank++)
 {
  c.ZBUF.U32[0] = page | (bank << 9) | ((u32)PSMZ32 << 24);
  c.FRAME.FBP = page ^ 256u;
  c.TEX0.TBP0 = page << 5;
  CHECK(gs_draw_reads_own_target(&q));
  CHECK(gs_draw_reads_own_target_for_memory(&q, VM_SIZE));
  CHECK(gs_draw_reads_own_target_for_memory(&q, 2u * VM_SIZE) == !bank);
  c.ZBUF.ZMSK = 1;
  CHECK(!gs_draw_reads_own_target_for_memory(&q, 2u * VM_SIZE));
  c.ZBUF.ZMSK = 0;
  /* A genuine framebuffer feedback must survive an upper-bank ZBUF. */
  c.FRAME.FBP = page; c.FRAME.FBMSK = 0;
  c.TEX0.PSM = PSMCT32;
  CHECK(gs_draw_reads_own_target_for_memory(&q, 2u * VM_SIZE));
  c.TEX0.PSM = PSMZ32;
 }
}

static void mark_blocks(unsigned char* pages, u32 bp, u32 bw, u32 psm, const int* r)
{
 gs_offset o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
 int x, y, dx = 1 << o.swz.block_shift_x, dy = 1 << o.swz.block_shift_y;
 memset(pages, 0, 1024);
 for (y = r[1] & ~(dy - 1); y < r[3]; y += dy)
  for (x = r[0] & ~(dx - 1); x < r[2]; x += dx)
   pages[(gs_offset_bn_nowrap(&o, x, y) >> 5) & 1023u] = 1;
}
static u32 overlap_random(u32* seed)
{
 *seed = *seed * 1664525u + 1013904223u;
 return *seed;
}
static void physical_overlaps(void)
{
 static const u32 formats[] = {PSMCT32, PSMCT16S, PSMT8, PSMT4, PSMZ24, PSMZ16S};
 unsigned a, b, i, j;
 u32 seed = 0x8cacc001u;
 int page[4] = {0, 0, 64, 32}, wide[4] = {0, 0, 128, 32};
 for (a = 0; a < 1024; a++) for (b = 0; b < 1024; b++)
  CHECK(gs_psm_has_overlap_for_memory(a * 32u, 1, PSMCT32, page,
   b * 32u, 1, PSMZ24, page, 2u * VM_SIZE) == (a == b));
 CHECK(gs_psm_has_overlap_for_memory(1023u * 32u, 2, PSMCT32, wide, 0, 1, PSMZ24, page, 2u * VM_SIZE));
 CHECK(!gs_psm_has_overlap_for_memory(1023u * 32u, 2, PSMCT32, wide, 512u * 32u, 1, PSMZ24, page, 2u * VM_SIZE));
 for (i = 0; i < 2000; i++)
 {
  unsigned char ap[1024], bp[1024];
  u32 base[2], width[2], psm[2];
  int r[2][4], hit = 0;
  for (j = 0; j < 2; j++)
  {
   base[j] = overlap_random(&seed) & 32767u;
   width[j] = overlap_random(&seed) % 33u;
   psm[j] = formats[overlap_random(&seed) % 6u];
   r[j][0] = (int)(overlap_random(&seed) & 1023u);
   r[j][1] = (int)(overlap_random(&seed) & 1023u);
   r[j][2] = r[j][0] + 1 + (int)(overlap_random(&seed) & 255u);
   r[j][3] = r[j][1] + 1 + (int)(overlap_random(&seed) & 255u);
  }
  mark_blocks(ap, base[0], width[0], psm[0], r[0]);
  mark_blocks(bp, base[1], width[1], psm[1], r[1]);
  for (j = 0; j < 1024; j++) hit |= ap[j] && bp[j];
  a = (unsigned)gs_psm_has_overlap_for_memory(base[0], width[0], psm[0], r[0], base[1], width[1], psm[1], r[1], 2u * VM_SIZE);
  CHECK(!hit || a);
  CHECK(a == (unsigned)gs_psm_has_overlap_for_memory(base[1], width[1], psm[1], r[1], base[0], width[0], psm[0], r[0], 2u * VM_SIZE));
 }
}
static void transfer_banks(void)
{
 gs_transfer_overlap o;
 gs_drawing_regs c;
 GIFRegBITBLTBUF blit;
 GIFRegTRXPOS pos;
 GIFRegTRXREG reg;
 gs_recti rect;
 memset(&o, 0, sizeof(o)); memset(&c, 0, sizeof(c));
 blit.U64 = pos.U64 = reg.U64 = 0;
 rect.x = rect.y = 0; rect.z = 64; rect.w = 32;
 o.blit = &blit; o.pos = &pos; o.reg = &reg; o.prev_ctx = &c; o.draw_rect = &rect; o.index_count = 1;
 c.FRAME.FBW = 1; c.FRAME.PSM = PSMCT32; c.FRAME.FBMSK = 0xffffffffu;
 c.ZBUF.U64 = 512u | ((u64)PSMZ32 << 24);
 blit.DBW = 1; blit.DPSM = PSMZ32; reg.RRW = 64; reg.RRH = 32;
 CHECK(gs_transfer_overlap_flush(&o, true, false) == GS_FLUSH_UPLOADDIRTYZBUF);
 CHECK(gs_transfer_overlap_flush_for_memory(&o, true, false, VM_SIZE) == GS_FLUSH_UPLOADDIRTYZBUF);
 CHECK(gs_transfer_overlap_flush_for_memory(&o, true, false, 2u * VM_SIZE) == 0);
 blit.DBP = 511u * 32u; blit.DBW = 2; reg.RRW = 128;
 CHECK(gs_transfer_overlap_flush_for_memory(&o, true, false, 2u * VM_SIZE) == GS_FLUSH_UPLOADDIRTYZBUF);
 blit.DBP = 0; blit.DBW = 1; reg.RRW = 64;
 c.ZBUF.U32[0] = 1023u | ((u32)PSMZ32 << 24);
 rect.z = 128;
 CHECK(gs_transfer_overlap_flush_for_memory(&o, true, false, 2u * VM_SIZE) == GS_FLUSH_UPLOADDIRTYZBUF);
 o.index_count = 0;
 CHECK(gs_transfer_overlap_flush_for_memory(&o, true, false, 2u * VM_SIZE) == 0);
}

/* Tekken Cable's 720 visible pixels use FBW=12 (768 storage pixels).
 * Check physical pages rather than width*height byte estimates. */
static void cable720_layout(void)
{
 unsigned char colour[1024], depth[1024], shadow[1024];
 const int main_rect[4] = {0, 0, 720, 480};
 const int shadow_rect[4] = {0, 0, 512, 512};
 unsigned i, fmt, base;
 mark_blocks(colour, 0, 12, PSMCT24, main_rect);
 for (i = 0; i < 1024; i++) CHECK(colour[i] == (i < 180u));
 for (fmt = 0; fmt < 2; fmt++)
 {
  mark_blocks(depth, 512u * 32u, 12, fmt ? PSMZ24 : PSMZ16S, main_rect);
  for (i = 0; i < 1024; i++)
  {
   CHECK(depth[i] == (i >= 512u && i < (fmt ? 692u : 608u)));
   CHECK(!(depth[i] && colour[i]));
  }
  for (base = 210; base <= 220; base += 10)
  {
   mark_blocks(shadow, base * 32u, 8, PSMCT16S, shadow_rect);
   for (i = 0; i < 1024; i++)
   {
    CHECK(shadow[i] == (i >= base && i < base + 64u));
    CHECK(!(shadow[i] && (colour[i] || depth[i])));
   }
  }
 }
}

int main(void)
{
 GIFRegFRAME f;
 GIFRegZBUF z;
 unsigned p, fmt;
 gs_tables_init(); gs_psm_init(); gs_util_init();
 cable720_layout();
 feedback_banks();
 physical_overlaps(); transfer_banks();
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
  {
#ifdef __cplusplus
   using namespace ParallelGS;
#endif
   ZBUFReg a, b;
   a.bits = z.U64;
   b.bits = z.U64 ^ 512u;
   CHECK(sizeof(a) == 8 && a.desc.ZBP == p);
   CHECK(pgs_zbuf_bits_page(&a.desc, VM_SIZE) == p && pgs_zbuf_bits_page(&a.desc, 2u * VM_SIZE) == p + 512);
   CHECK(pgs_zbuf_bits_compatible(&a.desc, &b.desc, VM_SIZE));
   CHECK(!pgs_zbuf_bits_compatible(&a.desc, &b.desc, 2u * VM_SIZE));
   b.bits = a.bits ^ ((u64)1 << 32);
   CHECK(pgs_zbuf_bits_compatible(&a.desc, &b.desc, 2u * VM_SIZE));
   CHECK(a.bits == z.U64);
  }
 }
 register_writes();
 tables(PSMZ32, 10); tables(PSMZ32, 32);
 tables(PSMZ24, 10); tables(PSMZ24, 32);
 tables(PSMZ16, 10); tables(PSMZ16, 32);
 tables(PSMZ16S, 10); tables(PSMZ16S, 32);

 printf("gsdepth8: %u checks, %u failures\n", checks, failures);
 return failures ? 1 : 0;
}
