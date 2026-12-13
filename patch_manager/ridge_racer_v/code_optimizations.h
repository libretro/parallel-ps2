#ifndef LRPS2_RR5_CODE_OPTIMIZATIONS_H
#define LRPS2_RR5_CODE_OPTIMIZATIONS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static uint32_t rr5_code_base(uint32_t crc)
{
 switch (crc) {
 case 0x4f9c7fcfu: return 0x221fd4u;
 case 0x06ad9ca0u: return 0x221f8cu;
 case 0x5bbc2f40u: return 0x221fccu;
 default: return 0;
 }
}

/* The streaming archive decoder's forward byte copy. Every region has
 * the same loop and independently located surrounding instructions.
 * Seven instructions per byte become five plus two per match. Keeping
 * byte loads/stores is essential when a match overlaps its destination. */
static int rr5_code_apply(uint32_t crc, int enabled, void *memory, size_t size,
 uint32_t pc, uint32_t exception_pc, void (*write_word)(uint32_t, uint32_t))
{
 static const uint32_t original[31] = {
  0x92040000u,0x0000302du,0x26100001u,0x92030000u,0x00042200u,
  0x26100001u,0x00641825u,0x00771024u,0x02c32007u,0x00e2100au,
  0x0184200au,0x10800008u,0x02222823u,0x90a30000u,0x24c60001u,
  0x24a50001u,0x00c4102bu,0xa2230000u,0x1440fffau,0x26310001u,
  0x0214102bu,0x10400003u,0x023e102bu,0x14400005u,0x2529ffffu,
  0x0c088768u,0x00000000u,0x1000000eu,0x0220102du,0x1d20ffd9u,
  0x32420001u
 };
 static const uint32_t optimized[7] = {
  0x00a43021u,0x90a30000u,0x24a50001u,0xa2230000u,
  0x14a6fffcu,0x26310001u,0x00000000u
 };
 unsigned char *ram = (unsigned char *)memory;
 uint32_t base, value, native_word, desired;
 unsigned i;
 int native = 1, current = 1;
 base = rr5_code_base(crc);
 if (!base) return 0;
 if (!ram || base > size || size - base < sizeof(original)) return 0;
 for (i = 0; i < 31; i++) {
  native_word = i == 25 ? (0x0c000000u | ((base - 0x234u) >> 2)) : original[i];
  memcpy(&value, ram + base + i * 4u, 4);
  if (value != native_word) native = 0;
  desired = i >= 13 && i < 20 ? optimized[i - 13] : native_word;
  if (value != desired) current = 0;
 }
 /* Whole representations only: a mixed or unknown decoder authorizes
  * neither enabling nor restoration. Validate before the first write. */
 if (!native && !current) return 0;
 if ((enabled && current) || (!enabled && native)) return 1;
 /* Imported states can stop within the decoder, or in its interrupt.
  * Its volatile registers describe the old loop until it returns. */
 pc &= 0x1fffffffu;
 exception_pc &= 0x1fffffffu;
 if ((pc >= base - 0x224u && pc < base + 0xd8u) ||
     (exception_pc >= base - 0x224u && exception_pc < base + 0xd8u)) return 2;
 if (!write_word) return 0;
 for (i = 13; i < 20; i++)
  write_word(base + i * 4u, enabled ? optimized[i - 13] : original[i]);
 return 1;
}

#endif
