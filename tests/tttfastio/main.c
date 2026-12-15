#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#include "../../patch_manager/ttt/fast_io_expansion.h"
#include "../../patch_manager/ttt/fast_io_profile.h"
#include "../../patch_manager/ttt/fast_io_builds.h"
#define HAVE_NO_LANGEXTRA
#include "../../libretro/libretro_core_options.h"

/* Owned synthetic MIPS/rodata fixture, not a game executable dump. */
static unsigned char original[0x2400], relocated[0x2400];
static void put(unsigned char* code, uint32_t off, uint32_t word)
{
 memcpy(code + off, &word, 4);
}
static void regional_policy_checks(void)
{
 static const struct { const char* serial; uint32_t crc; } builds[] = {
  {"SLUS-20001",0x67454C1Eu}, {"SLUS-20001",0xE84C9242u},
  {"SCES-50001",0x0DD8941Cu}, {"SCES-50001",0xD07E8F35u},
  {"SLPS-20015",0x06979F19u}, {"SLPS-20015",0x40DA9BB8u}, {"SLPS-20015",0x844B58EEu},{"SCPS-56002",0xD73A8856u}
 };
 size_t i, j;
 for (i = 0; i < sizeof(builds)/sizeof(builds[0]); i++)
 {
  const TttFastIOIdentity* identity = ttt_fastio_identity(builds[i].crc);
  assert(identity && identity->code_hash && identity->image_hash);
  for (j = 0; j < i; j++)
  {
   const TttFastIOIdentity* other = ttt_fastio_identity(builds[j].crc);
   assert(identity->code_hash != other->code_hash);
   assert(identity->image_hash != other->image_hash);
  }
  assert(lrps2_patch_manager_ttt_fast_io_supported(builds[i].serial,builds[i].crc));
  assert(lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,"Auto","test.iso"));
  assert(!lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,"Auto",NULL));
  assert(lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,"Auto","test.cue"));
  assert(lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,"Auto","test.chd"));
  assert(!lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,"Auto",""));
  assert(!lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,"Auto","cdrom://drive"));
  assert(!lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,"OFF","test.iso"));
  assert(!lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc,NULL,"test.iso"));
  assert(!lrps2_patch_manager_ttt_fast_io("WRONG",builds[i].crc,"Auto","test.iso"));
  assert(!lrps2_patch_manager_ttt_fast_io(builds[i].serial,builds[i].crc^1u,"Auto","test.iso"));
 }
}

static void korean_offset_checks(void)
{
 TttFastIOProfile p;uint64_t h;
 memset(&p,0,sizeof(p));p.size=sizeof(original);p.imports_begin=p.imports_end=p.size;
 memset(original,0,sizeof(original));put(original,0x20f4,TTT_FASTIO_OLD_CHECK);put(original,0x2100,TTT_FASTIO_OLD_LIMIT);
 h=ttt_fastio_fingerprint_geometry_at(original,0,&p,0,0x20f4,0x2100);
 assert(ttt_fastio_matches_hash_at(original,0,&p,h,0x20f4,0x2100));
 put(original,0x20f4,TTT_FASTIO_NEW_CHECK);put(original,0x2100,TTT_FASTIO_NEW_LIMIT);
 assert(ttt_fastio_matches_hash_at(original,0,&p,h,0x20f4,0x2100));
 assert(!ttt_fastio_matches_hash(original,0,&p,h));
 put(original,0x2100,TTT_FASTIO_OLD_LIMIT);assert(!ttt_fastio_matches_hash_at(original,0,&p,h,0x20f4,0x2100));
 put(original,0x20f4,TTT_FASTIO_OLD_CHECK);put(original,0x20e0,1);assert(!ttt_fastio_matches_hash_at(original,0,&p,h,0x20f4,0x2100));
}
static void relocation_checks(void)
{
 static const uint32_t hi[] = {0x00100014u};
 static const uint16_t lo[] = {0x14u}, j26[] = {0x18u}, r32[] = {0x1cu};
 static const uint16_t imports[] = {0x100u}, stubs[] = {0x114u};
 TttFastIOProfile profile = {sizeof(original), sizeof(original), sizeof(original), 0,
  hi, 1, lo, 1, j26, 1, r32, 1, imports, 1, stubs, 1};
 uint32_t base, address, word, i, seed = 0xabcdef01u;
 size_t k;
 uint64_t expected = 14695981039346656037ULL;
 memset(original, 0, sizeof(original));
 put(original, 0x10, 0x3c020001u); /* LUI/ADDIU: address0x8000, signed low half. */
 put(original, 0x14, 0x24428000u);
 put(original, 0x18, 0x08000010u);
 put(original, 0x1c, 0x120u);
 put(original, 0x100, 0x41e00000u);
 put(original, 0x108, 0x101u);
 put(original, 0x10c, 0x63666973u); /* sifcmd */
 put(original, 0x110, 0x0000646du);
 put(original, 0x114, 0x03e00008u);
 put(original, 0x118, 0x24000011u);
 put(original, TTT_FASTIO_CHECK, TTT_FASTIO_OLD_CHECK);
 put(original, TTT_FASTIO_LIMIT, TTT_FASTIO_OLD_LIMIT);
 for (i = 0; i < sizeof(original); i += 4)
  expected = (expected ^ ttt_fastio_word(original + i)) * 1099511628211ULL;
 profile.hash = expected;
 for (i = 0; i < 1000; i++)
 {
  seed = seed * 1664525u + 1013904223u;
  base = (seed & 0x007ffffcu);
  memcpy(relocated, original, sizeof(original));
  address = base + 0x8000u;
  put(relocated, 0x10, 0x3c020000u | ((address + 0x8000u) >> 16));
  put(relocated, 0x14, 0x24420000u | (address & 0xffffu));
  put(relocated, 0x18, 0x08000000u | ((base + 0x40u) >> 2));
  put(relocated, 0x1c, base + 0x120u);
  put(relocated, 0x104, 0x123456u); /* loader link */
  put(relocated, 0x108, 0x00020101u); /* loader flags, same ABI */
  put(relocated, 0x114, 0x08001000u); /* resolved kernel J */
  assert(ttt_fastio_matches(relocated, base, &profile));
  assert(ttt_fastio_matches_hash(relocated, base, &profile, expected));
  assert(!ttt_fastio_matches_hash(relocated, base, &profile, expected ^ 1u));
  assert(!ttt_fastio_matches_hash(relocated, base, &profile, 0));
  put(relocated, TTT_FASTIO_CHECK, TTT_FASTIO_NEW_CHECK);
  assert(!ttt_fastio_matches(relocated, base, &profile)); /* partial/unknown patch */
  put(relocated, TTT_FASTIO_LIMIT, TTT_FASTIO_NEW_LIMIT);
  assert(ttt_fastio_matches(relocated, base, &profile)); /* state with patch */
  put(relocated, 0x10c, 0x63666972u);
  assert(!ttt_fastio_matches(relocated, base, &profile));
  put(relocated, 0x10c, 0x63666973u);
  put(relocated, 0x108, 0x00020102u);
  assert(!ttt_fastio_matches(relocated, base, &profile));
  put(relocated, 0x108, 0x00020101u);
  put(relocated, 0x118, 0x24000012u);
  assert(!ttt_fastio_matches(relocated, base, &profile));
  put(relocated, 0x118, 0x24000011u);
  put(relocated, 0x114, 0x0c001000u); /* JAL is not a resolved import J. */
  assert(!ttt_fastio_matches(relocated, base, &profile));
  put(relocated, 0x114, 0x08001000u);
  put(relocated, 0x11c, 1);
  assert(!ttt_fastio_matches(relocated, base, &profile));
  put(relocated, 0x11c, 0);
  put(relocated, 0x20, 1);
  assert(!ttt_fastio_matches(relocated, base, &profile));
  put(relocated, 0x20, 0);
  word = ttt_fastio_word(relocated + 0x14);
  put(relocated, 0x14, word + 4);
  assert(!ttt_fastio_matches(relocated, base, &profile)); /* changed relocation addend */
 }
 /* Trusted production metadata has ordered, bounded relocation entries. */
 for (k = 0; k < ttt_fastio_profile.nhi; k++)
 {
  uint32_t h = ttt_fastio_profile.hi[k] >> 16;
  uint32_t l = ttt_fastio_profile.hi[k] & 0xffffu;
  assert(!(h & 3) && !(l & 3) && h < l && l < ttt_fastio_profile.imports_begin);
  if (k) assert((ttt_fastio_profile.hi[k - 1] >> 16) < h);
 }
 for (k = 0; k < ttt_fastio_profile.nlo; k++)
 {
  assert(!(ttt_fastio_profile.lo[k] & 3) && ttt_fastio_profile.lo[k] < ttt_fastio_profile.imports_begin);
  if (k) assert(ttt_fastio_profile.lo[k - 1] < ttt_fastio_profile.lo[k]);
 }
 for (k = 0; k < ttt_fastio_profile.nj26; k++)
 {
  assert(!(ttt_fastio_profile.j26[k] & 3) && ttt_fastio_profile.j26[k] < ttt_fastio_profile.imports_begin);
  if (k) assert(ttt_fastio_profile.j26[k - 1] < ttt_fastio_profile.j26[k]);
 }
 for (k = 0; k < ttt_fastio_profile.nr32; k++)
 {
  assert(!(ttt_fastio_profile.r32[k] & 3) && ttt_fastio_profile.r32[k] >= ttt_fastio_profile.imports_end && ttt_fastio_profile.r32[k] + 4 <= ttt_fastio_profile.size);
  if (k) assert(ttt_fastio_profile.r32[k - 1] < ttt_fastio_profile.r32[k]);
 }
 for (k = 0; k < ttt_fastio_profile.nimports; k++)
 {
  assert(!(ttt_fastio_profile.imports[k] & 3) && ttt_fastio_profile.imports[k] >= ttt_fastio_profile.imports_begin && ttt_fastio_profile.imports[k] + 20 <= ttt_fastio_profile.imports_end);
  if (k) assert(ttt_fastio_profile.imports[k - 1] < ttt_fastio_profile.imports[k]);
 }
 for (k = 0; k < ttt_fastio_profile.nstubs; k++)
 {
  assert(!(ttt_fastio_profile.stubs[k] & 3) && ttt_fastio_profile.stubs[k] >= ttt_fastio_profile.imports_begin && ttt_fastio_profile.stubs[k] + 8 <= ttt_fastio_profile.imports_end);
  if (k) assert(ttt_fastio_profile.stubs[k - 1] < ttt_fastio_profile.stubs[k]);
 }
 assert(144u * 2048u == 0x48000u); /* no bank-layout change */
}

static unsigned char ownership_ram[8u * 1024u * 1024u];
static void module_header(uint32_t node, uint32_t next, uint32_t text)
{
 put(ownership_ram, node, next);
 put(ownership_ram, node + 4, node + 0x100);
 memcpy(ownership_ram + node + 0x100, "ZsRspu2Driver", 13);
 put(ownership_ram, node + 8, 0x101);
 put(ownership_ram, node + 16, text);
 put(ownership_ram, node + 24, text);
 put(ownership_ram, node + 28, 0x9af0);
 put(ownership_ram, node + 32, 0xd00);
 put(ownership_ram, node + 36, 0x112484);
}
static void ownership_checks(void)
{
 uint32_t bases[TTT_FASTIO_MAX_MODULES];
 put(ownership_ram, 0x800, 0x3000);
 put(ownership_ram, 0x804, 0x900);
 put(ownership_ram, 0x808, 0x101);
 put(ownership_ram, 0x818, 0x830);
 put(ownership_ram, 0x81c, 16);
 memcpy(ownership_ram + 0x900, "System_Memory_Manager", 22);
 module_header(0x3000, 0x4000, 0x100000);
 module_header(0x4000, 0, 0x280000);
 module_header(0x6000, 0, 0x500000); /* stale/unlinked copy: never returned */
 assert(ttt_fastio_owned_modules(ownership_ram, sizeof(ownership_ram), bases) == 2);
 assert(bases[0] == 0x100000 && bases[1] == 0x280000);
 put(ownership_ram, 0x808, 0x00020101u);
 put(ownership_ram, 0x3008, 0x00030101u);
 assert(ttt_fastio_owned_modules(ownership_ram, sizeof(ownership_ram), bases) == 2);
 put(ownership_ram, 0x4000, sizeof(ownership_ram) - 16);
 assert(!ttt_fastio_owned_modules(ownership_ram, sizeof(ownership_ram), bases));
 put(ownership_ram, 0x4000, 0x3000); /* cycle fails before any caller mutation */
 assert(!ttt_fastio_owned_modules(ownership_ram, sizeof(ownership_ram), bases));
 put(ownership_ram, 0x4000, 0);
 put(ownership_ram, 0x808, 0x102); /* unknown head/layout */
 assert(!ttt_fastio_owned_modules(ownership_ram, sizeof(ownership_ram), bases));
 put(ownership_ram, 0x808, 0x101);
 ownership_ram[0x900] ^= 1;
 assert(!ttt_fastio_owned_modules(ownership_ram, sizeof(ownership_ram), bases));
 ownership_ram[0x900] ^= 1;
 assert(!ttt_fastio_owned_modules(ownership_ram, 0x800, bases));
}

static void loader_identity_checks(void)
{
 uint64_t expected;
 memset(original, 0, sizeof(original));
 put(original, 0x100, 0x41e00000u);
 put(original, 0x108, 0x101u);
 put(original, 0x10c, 0x6d737973u); /* sysmem */
 put(original, 0x110, 0x00006d65u);
 put(original, 0x114, 0x03e00008u);
 put(original, 0x118, 0x24000004u);
 expected = ttt_fastio_loader_hash(original);
 put(original, 0x104, 0x10203040u);
 put(original, 0x108, 0x00020101u);
 put(original, 0x114, 0x080002c7u);
 assert(ttt_fastio_loader_hash(original) == expected);
 put(original, 0x10c, 0x6d737972u);
 assert(ttt_fastio_loader_hash(original) != expected);
 put(original, 0x10c, 0x6d737973u);
 put(original, 0x108, 0x00020102u);
 assert(ttt_fastio_loader_hash(original) != expected);
 put(original, 0x108, 0x00020101u);
 put(original, 0x118, 0x24000005u);
 assert(ttt_fastio_loader_hash(original) != expected);
 put(original, 0x118, 0x24000004u);
 put(original, 0x114, 0x0c0002c7u);
 assert(ttt_fastio_loader_hash(original) != expected);
 put(original, 0x114, 0x080002c7u);
 put(original, 0x11c, 1u);
 assert(ttt_fastio_loader_hash(original) != expected);
}

static uint32_t descriptor(uint32_t start, uint32_t bytes, unsigned allocated)
{
 return ((bytes >> 8) << 17) | ((start >> 8) << 1) | allocated;
}
static void expansion_checks(void)
{
 uint32_t largest = 0, bank = 0x208000u;
 unsigned i;
 TttFastIOProfile profile = {sizeof(original), sizeof(original), sizeof(original), 0,
  NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0};
 memset(ownership_ram, 0, sizeof(ownership_ram));
 put(ownership_ram, 0x1504, 0x150c);
 put(ownership_ram, 0x1508, descriptor(0, 0x10000, 1));
 put(ownership_ram, 0x150c, 0x1514);
 put(ownership_ram, 0x1510, descriptor(0x10000, TTT_FASTIO_EXPANDED_BLOCK, 1));
 put(ownership_ram, 0x1518, descriptor(0x22cd00, 0x7fff00 - 0x22cd00, 0));
 assert(ttt_fastio_heap_layout(ownership_ram, sizeof(ownership_ram),
  0x10000, TTT_FASTIO_EXPANDED_BLOCK, &largest));
 assert(largest == 0x7fff00 - 0x22cd00);
 assert(!ttt_fastio_heap_layout(ownership_ram, sizeof(ownership_ram),
  0x10000, TTT_FASTIO_ORIGINAL_BLOCK, NULL));
 put(ownership_ram, 0x1510, descriptor(0x10000, TTT_FASTIO_EXPANDED_BLOCK, 0));
 assert(!ttt_fastio_heap_layout(ownership_ram, sizeof(ownership_ram),
  0x10000, TTT_FASTIO_EXPANDED_BLOCK, NULL));
 put(ownership_ram, 0x1510, descriptor(0x10100, TTT_FASTIO_EXPANDED_BLOCK, 1));
 assert(!ttt_fastio_heap_layout(ownership_ram, sizeof(ownership_ram), 0, 0, NULL));
 put(ownership_ram, 0x1510, descriptor(0x10000, TTT_FASTIO_EXPANDED_BLOCK, 1));
 put(ownership_ram, 0x1514, 0x1504);
 assert(!ttt_fastio_heap_layout(ownership_ram, sizeof(ownership_ram), 0, 0, NULL));
 put(ownership_ram, 0x1514, sizeof(ownership_ram) - 4u);
 assert(!ttt_fastio_heap_layout(ownership_ram, sizeof(ownership_ram), 0, 0, NULL));
 assert(!ttt_fastio_kernel_profile(ownership_ram, sizeof(ownership_ram)));
 memset(original, 0, sizeof(original));
 put(original, TTT_FASTIO_CHECK, TTT_FASTIO_OLD_CHECK);
 put(original, TTT_FASTIO_LIMIT, TTT_FASTIO_OLD_LIMIT);
 for (i = 0; i < 15u; i++) put(original, ttt_fastio_bank_offsets[i], ttt_fastio_old_bank_words[i]);
 profile.hash = ttt_fastio_fingerprint(original, 0, &profile);
 memcpy(relocated, original, sizeof(original));
 for (i = 0; i < 15u; i++) put(relocated, ttt_fastio_bank_offsets[i], ttt_fastio_bank_word(i, bank));
 put(relocated, TTT_FASTIO_CHECK, TTT_FASTIO_WIDE_CHECK);
 put(relocated, TTT_FASTIO_LIMIT, TTT_FASTIO_WIDE_LIMIT);
 assert(ttt_fastio_bank_geometry(relocated, bank));
 assert(!ttt_fastio_bank_geometry(relocated, bank + 256u));
 assert(ttt_fastio_fingerprint_geometry(relocated, 0, &profile, 1) == profile.hash);
 assert(!ttt_fastio_matches(relocated, 0, &profile)); /* wide cap needs owned wide banks */
 for (i = 0; i < 15u; i++)
 {
  put(relocated, ttt_fastio_bank_offsets[i], ttt_fastio_bank_word(i, bank) ^ 1u);
  assert(!ttt_fastio_bank_geometry(relocated, bank));
  put(relocated, ttt_fastio_bank_offsets[i], ttt_fastio_bank_word(i, bank));
 }
 assert((TTT_FASTIO_BANK_BYTES >> 4) <= 0xffffu);
 assert(TTT_FASTIO_EXTRA_BYTES == 2u * TTT_FASTIO_BANK_BYTES);
}

int main(void)
{
 int index = lrps2_patch_manager_find("SLUS-20001", 0x67454c1eu);
 const struct retro_core_option_v2_definition* def;
 unsigned g;
 int found = 0;
 assert(index >= 0);
 for (def = option_defs_us; def->key; def++)
  if (!strcmp(def->key, "pcsx2_patch_ttt_fast_io"))
  {
   found++;
   assert(!strcmp(def->desc_categorized, "Fast I/O"));
   assert(!strcmp(def->category_key, "patch_manager"));
   assert(!strcmp(def->default_value, "Auto"));
   assert(!strcmp(def->values[0].value, "Auto"));
   assert(!strcmp(def->values[1].value, "OFF"));
   assert(!def->values[2].value);
  }
 assert(found == 1);
 assert(lrps2_patch_manager_fast_io(index, "Auto","test.iso"));
 assert(!lrps2_patch_manager_fast_io(index, "Auto",NULL));
 assert(!lrps2_patch_manager_fast_io(index, "OFF","test.iso"));
 assert(!lrps2_patch_manager_fast_io(index, NULL,"test.iso"));
 assert(!lrps2_patch_manager_fast_io(index, "enabled","test.iso"));
 assert(!lrps2_patch_manager_fast_io(-1, "Auto","test.iso"));
 assert(!lrps2_patch_manager_fast_io(9999, "Auto","test.iso"));
 assert(!lrps2_patch_manager_fast_io(lrps2_patch_manager_find("SLUS-20001", 0x67454c1fu), "Auto","test.iso"));
 for (g = 0; g < lrps2_patch_manager_games(); g++)
 {
  uint32_t crc;
  const char* serial=lrps2_patch_manager_game(g,&crc);
  assert(lrps2_patch_manager_fast_io((int)g,"Auto","test.iso")==lrps2_patch_manager_ttt_fast_io_supported(serial,crc));
 }
 regional_policy_checks();
 korean_offset_checks();
 relocation_checks();
 ownership_checks();
 expansion_checks();
 loader_identity_checks();
 puts("tttfastio: policy, relocation/import identity, cap restoration, module/heap ownership and expanded geometry passed");
 return 0;
}
