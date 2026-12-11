/* Decode the production floor bounds and execute the actual border stub.
 * The viewport/coverage oracle does not use the patch's coordinate words. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "patch_manager/patch_manager.h"
static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) printf("tttdisplayborders:%d %s\n", __LINE__, #c); } } while (0)
static uint32_t word(int mode, uint32_t address, uint32_t original)
{
 const lrps2_patch_write_t* p;
 size_t n, i;
 const int index = lrps2_patch_manager_find("SLUS-20001", 0x67454c1eu);
 p = lrps2_patch_manager_display_boot(index, mode, &n);
 for (i = 0; i < n; i++) if (p[i].address == address) return p[i].value;
 return original;
}
static void floor_bounds(int mode)
{
 static const uint32_t fp[4] = {0x340650u,0x3406b4u,0x340720u,0x340728u};
 static const uint32_t ip[4] = {0x340998u,0x3409a4u,0x340a2cu,0x340a38u};
 static const uint32_t original[4] = {0x28820720u,0x240208e0u,0x28820720u,0x240208e0u};
 unsigned i;
 int height, top, bottom, lo, hi, y;
 uint32_t value;
 union { uint32_t u; float f; } f;
 height = (int)(word(mode,0x50d0e4u,0x01bf0000u) >> 16) + 1;
 top = 2048 - height / 2; bottom = top + height;
 for (i = 0; i < 4; i++) {
  value = word(mode,fp[i],i & 1 ? 0x3c01450eu : 0x3c0144e4u);
  CHECK((value & 0xffff0000u) == 0x3c010000u);
  f.u = value << 16;
  CHECK(f.f == (float)(i & 1 ? bottom : top));
  value = word(mode,ip[i],original[i]);
  CHECK((value & 0xffff0000u) == (original[i] & 0xffff0000u));
  CHECK((int16_t)value == (i & 1 ? bottom : top));
 }
 /* Two separately inlined centre tests must both see every added row.
  * Also exercise edges whose entire visible span is outside the old box. */
 for (i = 0; i < 2; i++) {
  lo = (int16_t)word(mode,ip[i*2],original[i*2]);
  hi = (int16_t)word(mode,ip[i*2+1],original[i*2+1]);
  for (y = 1760; y <= 2336; y++) {
   int length;
   CHECK((y >= lo && y <= hi) == (y >= top && y <= bottom));
   for (length = 0; length < 33; length++)
    CHECK((y <= hi && y + length >= lo) == (y <= bottom && y + length >= top));
  }
 }
}
static int step(uint32_t instruction, uint64_t* r, uint64_t* saved, uint32_t stack)
{
 const unsigned op = instruction >> 26, rs = (instruction >> 21) & 31, rt = (instruction >> 16) & 31;
 const int32_t imm = (int16_t)instruction;
 const uint32_t address = (uint32_t)r[rs] + (uint32_t)imm;
 if (!instruction) return 1;
 if (op == 9) r[rt] = (uint64_t)(int64_t)(int32_t)address;
 else if (op == 13) r[rt] = r[rs] | (instruction & 65535u);
 else if (!op && (instruction & 63) == 45) r[(instruction >> 11) & 31] = r[rs] + r[rt];
 else if (op == 63 || op == 55) {
  if (address != stack - 16u) return 0;
  if (op == 63) *saved = r[rt]; else r[rt] = *saved;
 } else return 0;
 r[0] = 0; return 1;
}
static void borders(int mode, unsigned seed)
{
 uint64_t r[32], original[32], saved;
 unsigned char rows[480];
 uint32_t pc = 0xfddd0u, instruction, target, ret;
 const uint32_t stack = 0x01000000u + seed * 32u;
 unsigned i, count, calls = 0;
 int done = 0;
 for (i = 0; i < 32; i++) r[i] = ((uint64_t)(0x87654321u + seed + i) << 32) | (0xabcdef00u + i);
 r[0] = 0; r[29] = stack; r[31] = 0x3c400cu;
 memcpy(original,r,sizeof(r)); memset(rows,0,sizeof(rows)); saved = 0;
 CHECK(word(mode,0x3c4004u,0x0c0f3646u) == (0x0c000000u | (pc >> 2)));
 for (count = 0; count < 128 && !done; count++) {
  const unsigned op = (instruction = word(mode,pc,0xffffffffu)) >> 26;
  if (op == 2 || op == 3) {
   target = ((pc + 4u) & 0xf0000000u) | ((instruction & 0x03ffffffu) << 2);
   ret = pc + 8u;
   if (op == 3) r[31] = ret;
   CHECK(step(word(mode,pc+4u,0xffffffffu),r,&saved,stack));
   if (op == 3) {
    int y;
    const int first = calls == 0 ? 0 : 464;
    CHECK(target == 0x3dbcf0u && calls < 2);
    CHECK(r[4] == 0 && (int32_t)r[5] == first - 16);
    CHECK(r[6] == 640 && r[7] == 16 && r[8] == 65534 && r[9] == 128);
    for (y = 0; y < (int)r[7] && first + y < 480; y++) rows[first+y]++;
    calls++;
    /* A real helper may clobber every argument and caller-saved register. */
    for (i = 2; i < 16; i++) r[i] = ((uint64_t)seed << 32) | (0xf00d0000u+i);
    r[24] = r[25] = 0xbad; pc = ret;
   } else if (target == 0x3cd918u) {
    CHECK(calls == 2 && r[4] == 1 && r[5] == 1);
    CHECK(r[29] == stack && r[31] == original[31]);
    for (i = 16; i < 24; i++) CHECK(r[i] == original[i]);
    done = 1;
   } else pc = target;
  } else {
   CHECK(step(instruction,r,&saved,stack)); pc += 4;
  }
 }
 CHECK(done);
 for (i = 0; i < 480; i++) CHECK(rows[i] == (i < 16 || i >= 464));
}

#ifndef TTT_BORDER_NO_RESUME
#include "patch_manager/ttt/display_resume.h"
static unsigned char resume_ram[0x600000];
static unsigned resume_clears;
static void clear_code(uint32_t address, uint32_t bytes)
{
 size_t i;
 uint32_t current;
 int found = 0;
 CHECK(bytes == 4);
 memcpy(&current,resume_ram+address,4);
 for (i = 0; i < sizeof(ttt_display_resume_words)/sizeof(ttt_display_resume_words[0]); i++) {
  const ttt_display_resume_word* p = &ttt_display_resume_words[i];
  if (p->address == address) { CHECK(current == p->original); found = 1; }
 }
 CHECK(found); resume_clears++;
}
static void resume_reset(void)
{
 size_t i;
 uint32_t marker = 0xdeadbeefu;
 memset(resume_ram,0,sizeof(resume_ram)); resume_clears = 0;
 for (i = 0; i < sizeof(ttt_display_resume_words)/sizeof(ttt_display_resume_words[0]); i++) {
  const ttt_display_resume_word* p = &ttt_display_resume_words[i];
  memcpy(resume_ram+p->address,&p->original,4);
 }
 memcpy(resume_ram+0x518c04,&marker,4); /* Mutable XYOFFSET. */
 memcpy(resume_ram+0x5f5174,&marker,4); /* Mutable projection. */
 memcpy(resume_ram+0x5f6d38,&marker,4); /* Replay progress. */
}
static void resume_tests(void)
{
 const int index = lrps2_patch_manager_find("SLUS-20001",0x67454c1eu);
 const size_t count = sizeof(ttt_display_resume_words)/sizeof(ttt_display_resume_words[0]);
 int mode;
 size_t i, changed = 0;
 uint32_t current;
 for (i = 0; i < count; i++) changed += ttt_display_resume_words[i].original != ttt_display_resume_words[i].value;
 CHECK(lrps2_patch_manager_display_resume(index,0,NULL,0,NULL));
 CHECK(lrps2_patch_manager_display_resume(-1,1,NULL,0,NULL));
 CHECK(lrps2_patch_manager_display_resume(index,4,NULL,0,NULL));
 for (mode = 1; mode <= 3; mode++) {
  resume_reset();
  CHECK(!lrps2_patch_manager_display_resume(index,mode,NULL,sizeof(resume_ram),clear_code));
  CHECK(!lrps2_patch_manager_display_resume(index,mode,resume_ram,sizeof(resume_ram),NULL));
  CHECK(!lrps2_patch_manager_display_resume(index,mode,resume_ram,1,clear_code));
  resume_ram[ttt_display_resume_words[count-1].address] ^= 1;
  CHECK(!lrps2_patch_manager_display_resume(index,mode,resume_ram,sizeof(resume_ram),clear_code));
  CHECK(resume_clears == 0);
  for (i = 0; i + 1 < count; i++) {
   memcpy(&current,resume_ram+ttt_display_resume_words[i].address,4);
   CHECK(current == ttt_display_resume_words[i].original);
  }
  resume_reset();
  CHECK(lrps2_patch_manager_display_resume(index,mode,resume_ram,sizeof(resume_ram),clear_code));
  CHECK(resume_clears == changed);
  for (i = 0; i < count; i++) {
   const ttt_display_resume_word* p = &ttt_display_resume_words[i];
   memcpy(&current,resume_ram+p->address,4);CHECK(current == p->value);
   CHECK(word(mode,p->address,0xffffffffu) == p->value);
  }
  memcpy(&current,resume_ram+0x518c04,4); CHECK(current == 0xdeadbeefu);
  memcpy(&current,resume_ram+0x5f5174,4); CHECK(current == 0xdeadbeefu);
  memcpy(&current,resume_ram+0x5f6d38,4); CHECK(current == 0xdeadbeefu);
  resume_clears = 0;
  CHECK(lrps2_patch_manager_display_resume(index,mode,resume_ram,sizeof(resume_ram),clear_code));
  CHECK(resume_clears == 0);
 }
}
#endif

int main(void)
{
 int mode;
 unsigned seed;
#ifndef TTT_BORDER_NO_RESUME
 resume_tests();
#endif
 for (mode = 0; mode <= 3; mode++) {
  floor_bounds(mode);
  if (mode) for (seed = 0; seed < 128; seed++) borders(mode,seed);
 }
 printf("tttdisplayborders: %u checks, %u failures\n",checks,failures);
 return failures ? 1 : 0;
}
