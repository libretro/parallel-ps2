/* SPDX-License-Identifier: GPL-3.0+ */
#ifndef LRPS2_RR5_CHARACTER_AA1_H
#define LRPS2_RR5_CHARACTER_AA1_H
#include "../patch_manager.h"

/* Original native GIF-tag builder words. The previous AA1 edits were removed:
 * these restorations clear old enhanced states; no option can enable AA1. */
#define RR5_JP_CHARACTER_AA1_OFF \
 {0x0021c0c8u, 0x3c02303eu}, {0x0022e614u, 0x3405c6f9u}
#define RR5_US_CHARACTER_AA1_OFF \
 {0x0021c0c0u, 0x3c02303eu}, {0x0022e5ccu, 0x3405c6f9u}
#define RR5_PAL_CHARACTER_AA1_OFF \
 {0x0021c100u, 0x3c02303eu}, {0x0022e7e4u, 0x3405c6f9u}

/* Compatibility aliases contain only restoration words. No AA1 enable data. */
static const lrps2_patch_write_t slps20001_aa1_off[] = { RR5_JP_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t slps20001_aa1[] = { RR5_JP_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t slus20002_aa1_off[] = { RR5_US_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t slus20002_aa1[] = { RR5_US_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t sces50000_aa1_off[] = { RR5_PAL_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t sces50000_aa1[] = { RR5_PAL_CHARACTER_AA1_OFF };
#endif
