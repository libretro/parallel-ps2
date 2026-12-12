/* Execute the shipped copy-loop words, including branch delay slots.
 * Synthetic input covers every legal distance/length, including overlap. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#define HAVE_NO_LANGEXTRA
#include "../../libretro/libretro_core_options.h"
static unsigned char actual[4096], expected[4096];
static uint32_t words[12], regs[32];
static uint32_t test_crc;
static uint32_t patch_word(int enabled, uint32_t address, uint32_t fallback)
{
 size_t n, i;
 int index = lrps2_patch_manager_find(test_crc==0x06979F19u?"SLPS-20015":test_crc==0x0DD8941Cu||test_crc==0xD07E8F35u?"SCES-50001":"SLUS-20001", test_crc);
 const lrps2_patch_write_t* w = lrps2_patch_manager_graphics(index, enabled, &n);
 if(test_crc==0xE84C9242u)address-=0x88u;
 if(test_crc==0x06979F19u)address-=0x9b8u;
 if(test_crc==0x0DD8941Cu||test_crc==0xD07E8F35u)address+=0x568u;
 for (i = 0; i < n; i++) if (w[i].address == address) return w[i].value;
 return fallback;
}
static void operation(uint32_t w)
{
 unsigned op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u;
 int imm = (int)(w & 65535u);
 if (imm >= 32768) imm -= 65536;
 if (!w) return;
 if (op == 9) regs[rt] = regs[rs] + imm;
 else if (op == 36) { assert(regs[rs] + imm < sizeof(actual)); regs[rt] = actual[regs[rs] + imm]; }
 else if (op == 40) { assert(regs[rs] + imm < sizeof(actual)); actual[regs[rs] + imm] = (unsigned char)regs[rt]; }
 else assert(0);
 regs[0] = 0;
}
int main(void)
{
 static const uint32_t original[8] = {0x91030000u,0x254a0001u,0x25080001u,0x0146102au,
  0xa0a30000u,0x24a50001u,0x1440fff9u,0u};
 unsigned dist, len, i, pc, steps, region, cases = 0;
 const struct retro_core_option_v2_definition* def;
 int found = 0;
 for (def = option_defs_us; def->key; def++)
  if (!strcmp(def->key, "pcsx2_patch_ttt_renderer_optimizations"))
  { assert(!strcmp(def->desc_categorized, "Code Optimizations")); found++; }
 assert(found == 1); /* Persistent option key keeps existing settings. */
 for(region=0;region<5;region++){
 test_crc=region==4?0x06979F19u:region==0?0x67454C1Eu:region==1?0xE84C9242u:region==2?0x0DD8941Cu:0xD07E8F35u;
 assert(patch_word(1, 0x3644bcu, 0) == 0x00a63021u); /* end = dst + len */
 assert(patch_word(0, 0x3644bcu, 0) == 0x10c0000eu);
 for (i = 0; i < 8; i++)
 {
  assert(patch_word(0, 0x3644d0u + i * 4, original[i]) == original[i]);
  words[i] = patch_word(1, 0x3644d0u + i * 4, original[i]);
 }
 for (dist = 1; dist <= 2048; dist++) for (len = 1; len <= 32; len++)
 {
  for (i = 0; i < sizeof(actual); i++) actual[i] = (unsigned char)((i * 197u + dist * 11u) ^ (i >> 3));
  memcpy(expected, actual, sizeof(actual));
  for (i = 0; i < len; i++) expected[2048 + i] = expected[2048 + i - dist];
  memset(regs, 0, sizeof(regs)); regs[5] = 2048; regs[6] = 2048 + len; regs[8] = 2048 - dist;
  pc = 0; steps = 0;
  while (pc != 5)
  {
   uint32_t w = words[pc];
   assert(pc < 5 && ++steps < 200);
   if (w >> 26 == 5)
   {
    int take = regs[(w >> 21) & 31u] != regs[(w >> 16) & 31u];
    int offset = (int)(w & 65535u); if (offset >= 32768) offset -= 65536;
    operation(words[pc + 1]); steps++;
    pc = take ? (unsigned)((int)pc + 1 + offset) : pc + 2;
   }
   else { operation(w); pc++; }
  }
  assert(steps == 5 * len);
  assert(regs[5] == 2048 + len && regs[8] == 2048 + len - dist);
  assert(!memcmp(actual, expected, sizeof(actual))); cases++;
 }
 }
 printf("tttlz: %u distance/length cases, byte guards, delay slots, undo and option name passed\n", cases);
 return 0;
}
