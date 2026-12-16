/* SPDX-License-Identifier: LGPL-3.0+ */

/* The mip table a TEX0 write loads when TEX1's MTBA is set (MSVC C89),
 * for GSState and paraLLEl-GS alike: levels 1 to 3's bases and widths
 * into MIPTBP1. Registers are their 64 bits. */

#ifndef GS_MIP_TABLE_H
#define GS_MIP_TABLE_H

#include <stdint.h>

#if defined(_MSC_VER)
#define GS_MIP_INLINE static __inline
#else
#define GS_MIP_INLINE static __inline__
#endif

/* The bits a pixel of @psm takes in memory, as GSPsm.c's table has them
 * (for a renderer without it): 16 for CT16, CT16S, Z16, Z16S and GPU24,
 * 8 for T8, 4 for T4, 32 for the rest. */
GS_MIP_INLINE uint32_t gs_mip_table_bpp(uint32_t psm)
{
	switch (psm)
	{
	case 0x02: case 0x0a: case 0x12: case 0x32: case 0x3a:
		return 16;
	case 0x13:
		return 8;
	case 0x14:
		return 4;
	default:
		return 32;
	}
}

/* For TEX0 @tex0 of a format of @bpp bits a pixel as it is laid out
 * (32 for the formats in the 32-bit layout, 8H and 4HL/4HH among them),
 * MIPTBP1 in *@miptbp1, its pad bits kept; 0 and nothing written when no
 * table is loaded: under 32 pixels wide, wider than the format allows
 * (512 in the 32-bit layout, else 1024) or a depth format.
 *
 * Levels follow each other with at least one block between them, even
 * for 4-bit textures under 16x16; everything comes from the width, TBW
 * and TH are not read (so non-square textures work), and each width is
 * at least 1. Cartoon Network Racing's menu sky depends on this. */
GS_MIP_INLINE int gs_mip_table_from_tex0(uint64_t tex0, uint32_t bpp, uint64_t *miptbp1)
{
	const uint32_t tw     = (uint32_t)(tex0 >> 26) & 15u;
	const uint32_t psm    = (uint32_t)(tex0 >> 20) & 63u;
	const uint32_t max_tw = bpp < 32 ? 10u : 9u;
	uint32_t bp = (uint32_t)tex0 & 0x3fffu;
	uint32_t bw, size, level;
	uint64_t mip;

	if (tw < 5 || tw > max_tw || (psm & 0x30u) == 0x30u)
		return 0;

	/* (in a 4-bit address space, w * w * bpp / 4, then 32-bit blocks:
	 * the width twice is not a typo) */
	/* (level 0's buffer width; each level's is half the last, at least 1) */
	bw   = (1u << tw) >> 6;
	size = ((1u << tw) * (1u << tw) * (bpp >> 2)) >> 9;
	mip  = *miptbp1 & ~(((uint64_t)1 << 60) - 1);
	for (level = 0; level < 3; level++)
	{
		bp  += size;
		bw   = bw >> 1 ? bw >> 1 : 1u;
		size = size >> 2 ? size >> 2 : 1u;
		mip |= ((uint64_t)(bp & 0x3fffu) | (uint64_t)(bw & 63u) << 14) << (20 * level);
	}
	*miptbp1 = mip;
	return 1;
}

#endif
