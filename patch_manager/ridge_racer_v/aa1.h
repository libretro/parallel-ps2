/* SPDX-License-Identifier: GPL-3.0+ */
#ifndef LRPS2_RR5_CHARACTER_AA1_H
#define LRPS2_RR5_CHARACTER_AA1_H
#include "../patch_manager.h"

/* Native GIF-tag builders, independently mapped in each executable.
 * The intro builder assembles the high word from 0x303e; the menu mesh
 * builder shifts 0xc6f9 by 46. Each edit changes only GIF PRIM.AA1.
 * No new routine, per-packet scan or extra guest instruction is needed. */
#define RR5_JP_CHARACTER_AA1_OFF \
 {0x0021c0c8u, 0x3c02303eu}, {0x0022e614u, 0x3405c6f9u}
#define RR5_JP_CHARACTER_AA1_ON \
 {0x0021c0c8u, 0x3c02307eu}, {0x0022e614u, 0x3405c7f9u}
#define RR5_US_CHARACTER_AA1_OFF \
 {0x0021c0c0u, 0x3c02303eu}, {0x0022e5ccu, 0x3405c6f9u}
#define RR5_US_CHARACTER_AA1_ON \
 {0x0021c0c0u, 0x3c02307eu}, {0x0022e5ccu, 0x3405c7f9u}
#define RR5_PAL_CHARACTER_AA1_OFF \
 {0x0021c100u, 0x3c02303eu}, {0x0022e7e4u, 0x3405c6f9u}
#define RR5_PAL_CHARACTER_AA1_ON \
 {0x0021c100u, 0x3c02307eu}, {0x0022e7e4u, 0x3405c7f9u}

/* One reversible AA1 group, separate from the other graphics writes. */
static const lrps2_patch_write_t slps20001_aa1_off[] = { RR5_JP_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t slps20001_aa1[] = { RR5_JP_CHARACTER_AA1_ON };
static const lrps2_patch_write_t slus20002_aa1_off[] = { RR5_US_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t slus20002_aa1[] = { RR5_US_CHARACTER_AA1_ON };
static const lrps2_patch_write_t sces50000_aa1_off[] = { RR5_PAL_CHARACTER_AA1_OFF };
static const lrps2_patch_write_t sces50000_aa1[] = { RR5_PAL_CHARACTER_AA1_ON };
#endif
