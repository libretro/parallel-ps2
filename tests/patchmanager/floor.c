/* Execute the shipped guest interpolation fragment, including its scalar
 * guard on the broken table. Synthetic projection coefficients cross zero
 * during a camera turn; all coefficients must describe the same instant. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"

static unsigned char memory[0x210000];
static uint64_t regs[32];
static uint32_t fp[32];
static uint32_t pc, next_pc;
static int condition;
static uint32_t read32(uint32_t a)
{
   uint32_t v;
   if (a > sizeof(memory) - 4) return 0;
   memcpy(&v, memory + a, 4);
   return v;
}
static void write32(uint32_t a, uint32_t v)
{
   if (a <= sizeof(memory) - 4) memcpy(memory + a, &v, 4);
}
static float as_float(uint32_t v)
{
   float f;
   memcpy(&f, &v, 4);
   return f;
}
static uint32_t as_bits(float f)
{
   uint32_t v;
   memcpy(&v, &f, 4);
   return v;
}
static int step(void)
{
   uint32_t at = pc, w = read32(pc), target, address;
   unsigned op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31;
   unsigned rd = (w >> 11) & 31, sa = (w >> 6) & 31, fn = w & 63;
   int32_t imm = (int16_t)(w & 65535);
   int take = 0, likely = 0, branch = 0;
   float a, b;
   pc = next_pc;
   next_pc += 4;
   target = at + 4 + (uint32_t)(imm * 4);
   address = (uint32_t)regs[rs] + (uint32_t)imm;
   switch (op)
   {
      case 0:
         switch (fn)
         {
            case 0: regs[rd] = (uint32_t)regs[rt] << sa; break;
            case 2: regs[rd] = (uint32_t)regs[rt] >> sa; break;
            case 8: next_pc = (uint32_t)regs[rs]; break;
            case 33: regs[rd] = (uint32_t)(regs[rs] + regs[rt]); break;
            case 35: regs[rd] = (uint32_t)(regs[rs] - regs[rt]); break;
            case 36: regs[rd] = regs[rs] & regs[rt]; break;
            case 37: regs[rd] = regs[rs] | regs[rt]; break;
            case 60: regs[rd] = regs[rt] << (sa + 32); break;
            case 62: regs[rd] = regs[rt] >> (sa + 32); break;
            default: return 0;
         }
         break;
      case 3: regs[31] = at + 8; next_pc = (w & 0x03FFFFFFu) << 2; break;
      case 4: case 5: case 20: case 21:
         branch = 1;
         likely = op >= 20;
         take = ((uint32_t)regs[rs] == (uint32_t)regs[rt]);
         if (op & 1) take = !take;
         break;
      case 9: regs[rt] = (uint32_t)(regs[rs] + (uint32_t)imm); break;
      case 11: regs[rt] = (uint32_t)regs[rs] < (uint32_t)imm; break;
      case 12: regs[rt] = regs[rs] & (w & 65535); break;
      case 13: regs[rt] = regs[rs] | (w & 65535); break;
      case 15: regs[rt] = (w & 65535) << 16; break;
      case 17:
         if (rs == 4) fp[rd] = (uint32_t)regs[rt];
         else if (rs == 8)
         {
            branch = 1;
            likely = (rt & 2) != 0;
            take = condition == (int)(rt & 1);
         }
         else if (rs == 16)
         {
            a = as_float(fp[rd]);
            b = as_float(fp[rt]);
            switch (fn)
            {
               case 0: fp[sa] = as_bits(a + b); break;
               case 1: fp[sa] = as_bits(a - b); break;
               case 2: fp[sa] = as_bits(a * b); break;
               case 6: fp[sa] = fp[rd]; break;
               case 7: fp[sa] = as_bits(-a); break;
               case 52: condition = a < b; break;
               case 54: condition = a <= b; break;
               default: return 0;
            }
         }
         else return 0;
         break;
      case 35: regs[rt] = read32(address); break;
      case 43: write32(address, (uint32_t)regs[rt]); break;
      case 49: fp[rt] = read32(address); break;
      case 57: write32(address, fp[rt]); break;
      case 63:
         write32(address, (uint32_t)regs[rt]);
         write32(address + 4, (uint32_t)(regs[rt] >> 32));
         break;
      default: return 0;
   }
   if (branch)
   {
      if (take) next_pc = target;
      else if (likely) { pc += 4; next_pc += 4; }
   }
   regs[0] = 0;
   return 1;
}
int check_ttt_floor(void)
{
   static const float older[16] = {
      -1, -600, 24, -0.28f, -50, -830, 2, -0.024f,
      -2120, -1950, 82, -0.96f, 10500000, 11500000, 16330000, 5250
   };
   static const float newer[16] = {
      -90, -680, 28, -0.32f, -60, -840, 3, -0.032f,
      -2110, -1920, 81, -0.95f, 10600000, 11600000, 16320000, 5300
   };
   static const unsigned rates[2] = {90, 120};
   static const float fractions[3] = {0.33333334f, 0.5f, 0.66666669f};
   const lrps2_patch_write_t *writes;
   size_t count, i;
   unsigned rate, part, word, steps;
   int failures = 0;
   int game = lrps2_patch_manager_find("SLUS-20001", 0x67454C1Eu);
   for (rate = 0; rate < 2; rate++)
   {
      memset(memory, 0, sizeof(memory));
      writes = lrps2_patch_manager_fps_unlock(game, rates[rate], &count);
      for (i = 0; i < count; i++)
         if (writes[i].address < sizeof(memory)) write32(writes[i].address, writes[i].value);
      for (part = 0; part < 3; part++)
         for (word = 0; word < 16; word++)
         {
            float expected, actual, error;
            memset(regs, 0, sizeof(regs));
            memset(fp, 0, sizeof(fp));
            memcpy(memory + 0x200100, older, sizeof(older));
            memcpy(memory + 0x200200, newer, sizeof(newer));
            regs[5] = 0x200200 + word * 4;
            regs[6] = as_bits(older[word]);
            regs[7] = as_bits(newer[word]);
            regs[20] = 0xCC000;
            regs[21] = word;
            regs[22] = 0x200100 + word * 4;
            regs[23] = 0x753900;
            regs[29] = 0x200800;
            fp[4] = as_bits(fractions[part]);
            pc = 0xF9588;
            next_pc = pc + 4;
            condition = 0;
            for (steps = 0; steps < 1000 && pc != 0xF95C8 && pc != 0xF95D0 && pc != 0xF94D8; steps++)
               if (!step()) { printf("floor: unsupported instruction at %08X\n", pc); return 1; }
            expected = older[word] + (newer[word] - older[word]) * fractions[part];
            actual = as_float(read32(0x200200 + word * 4));
            error = actual - expected;
            if (error < 0) error = -error;
            if (steps == 1000 || error > 0.00001f || regs[20] != 0xCC008 ||
                  read32(0xCC000) != 0x200200 + word * 4 || read32(0xCC004) != as_bits(newer[word]))
            {
               printf("floor: %u Hz fraction %u coefficient %u: got %.9g expected %.9g\n",
                     rates[rate], part, word, (double)actual, (double)expected);
               failures++;
            }
         }
   }
   return failures;
}

/* Camera turns may cross zero without being cuts. Run the shipped generic
 * interpolation loop over all four matrices, using its actual descriptor. */
int check_ttt_camera(void)
{
   static const unsigned rates[2] = {90, 120};
   static const float fractions[3] = {0.33333334f, 0.5f, 0.66666669f};
   const lrps2_patch_write_t *writes;
   size_t count, i;
   unsigned rate, part, word, steps;
   int failures = 0;
   int game = lrps2_patch_manager_find("SLUS-20001", 0x67454C1Eu);
   for (rate = 0; rate < 2; rate++)
   {
      memset(memory, 0, sizeof(memory));
      writes = lrps2_patch_manager_fps_unlock(game, rates[rate], &count);
      for (i = 0; i < count; i++)
         if (writes[i].address < sizeof(memory)) write32(writes[i].address, writes[i].value);
      if (read32(0xFA2E8) != 0x433400 || read32(0xFA2EC) != 16 ||
          read32(0xFA2F0) != 64 || read32(0xFA2F4) != 4)
      {
         printf("camera: %u Hz descriptor does not cover four complete matrices\n", rates[rate]);
         failures++;
      }
      for (part = 0; part < 3; part++)
      {
         memset(regs, 0, sizeof(regs));
         memset(fp, 0, sizeof(fp));
         for (word = 0; word < 64; word++)
         {
            float older = (word & 1) ? -380.0f : 186.0f;
            float newer = (word & 1) ? -463.0f : -94.0f;
            write32(0x200100 + word * 4, as_bits(older));
            write32(0x200500 + word * 4, as_bits(newer));
         }
         regs[13] = 0x200100;
         regs[14] = 0x200500;
         regs[15] = 0xFA2E8;
         regs[16] = 16;
         regs[19] = read32(0xFA2EC) * read32(0xFA2F4);
         regs[30] = 0xCC200;
         regs[29] = 0x200A00;
         fp[4] = as_bits(fractions[part]);
         pc = 0xF8C50;
         next_pc = pc + 4;
         condition = 0;
         for (steps = 0; steps < 10000 && pc != 0xF8D14; steps++)
            if (!step()) { printf("camera: unsupported instruction at %08X\n", pc); return 1; }
         for (word = 0; word < 64; word++)
         {
            float older = (word & 1) ? -380.0f : 186.0f;
            float newer = (word & 1) ? -463.0f : -94.0f;
            float expected = older + (newer - older) * fractions[part];
            float error = as_float(read32(0x200500 + word * 4)) - expected;
            if (error < 0) error = -error;
            if (steps == 10000 || error > 0.00001f || regs[30] != 0xCC400 ||
                read32(0x200100 + word * 4) != as_bits(newer) ||
                read32(0xCC200 + word * 8) != 0x200500 + word * 4 ||
                read32(0xCC204 + word * 8) != as_bits(newer))
            {
               printf("camera: %u Hz fraction %u coefficient %u is not a restorable common-phase blend\n",
                      rates[rate], part, word);
               failures++;
            }
         }
      }
   }
   return failures;
}
