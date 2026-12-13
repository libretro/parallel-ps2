/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_HW_LOW_BANK_SPRITES_H
#define GS_HW_LOW_BANK_SPRITES_H

#include <stdint.h>

/* The software scanline path still wraps at four MiB. In eight-MiB mode
 * it may only handle these untextured, depth-free, one-page-wide data
 * writes, whose entire conservative footprint stays in the lower bank.
 * Allow a second page column for conservatively rounded sprite edges. */
static int gs_hw_low_bank_sprite_bounds(uint32_t bytes, uint64_t frame,
 uint64_t prim, uint64_t test, uint64_t zbuf, uint64_t scanmsk,
 int left, int top, int right, int bottom)
{
 uint32_t base_page;
 if (bytes != 8u * 1024u * 1024u || (prim & 255u) != 6u ||
     ((frame >> 16) & 63u) != 1u || ((frame >> 24) & 63u) != 0u ||
     (frame >> 32) != 0u || (test & 0x4001u) != 0u ||
     ((test & 0x10000u) != 0u && ((test >> 17) & 3u) != 1u) ||
     ((test & 0x10000u) != 0u && ((zbuf >> 32) & 1u) == 0u) ||
     (scanmsk & 3u) != 0u)
  return 0;
 if (left < 0 || top < 0 || right <= left || bottom <= top ||
     right > 128 || bottom > 2048)
  return 0;
 base_page = (uint32_t)frame & 1023u;
 /* Each 64x32 PSMCT32 page occupies exactly 8192 bytes. Include any
  * skipped leading rows rather than underestimating a sparse draw. */
 return base_page < 512u && base_page + ((uint32_t)bottom - 1u) / 32u +
  ((uint32_t)right - 1u) / 64u + 1u <= 512u;
}
#endif
