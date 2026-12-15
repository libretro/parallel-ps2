/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The render pass's memo of the palettes it has uploaded
 * (pgs_palette_memo.c, was the memoization in
 * GSInterface::handle_clut_upload): a game that uploads the same CLUT
 * over and over gets the palette it already has. */

#ifndef PGS_PALETTE_MEMO_H_
#define PGS_PALETTE_MEMO_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A palette upload (PaletteUploadDescriptor's layout): the registers as
 * their 64 bits, the offsets of forwarded uploads, and the CLUT instance
 * it was made on top of. */
typedef struct pgs_palette_upload
{
	uint64_t tex0;
	uint64_t texclut;
	uint32_t csm2_x_bias;
	uint32_t csm2_x_offsets[4];
	uint32_t csm1_reference_base;
	uint32_t csm1_mask;
	uint32_t incoming_clut_instance;
} pgs_palette_upload;

#define PGS_PALETTE_MEMO_SIZE 64

/* The uploads in the order they were last used, oldest first, as a list
 * through the slots: one that is used again moves to the end without the
 * others moving. */
typedef struct pgs_palette_memo_entry
{
	pgs_palette_upload upload;
	uint32_t clut_instance;
	uint32_t csa_mask; /* the CLUT entries it writes */
	uint8_t older, newer;
} pgs_palette_memo_entry;

typedef struct pgs_palette_memo
{
	pgs_palette_memo_entry entries[PGS_PALETTE_MEMO_SIZE];
	uint32_t count;
	uint8_t oldest, newest;
	uint8_t free_slots[PGS_PALETTE_MEMO_SIZE];
} pgs_palette_memo;

/* Empty (VRAM changed). */
void pgs_palette_memo_reset(pgs_palette_memo *memo);

/* The CLUT instance an upload of @upload, writing @csa_mask, already
 * made, or UINT32_MAX. Newest first, a 16-colour upload may land on top of
 * a 256-colour one it would not change (one such, writing every entry,
 * passed over). The one found is the newest again, with @upload as its
 * own. */
uint32_t pgs_palette_memo_find(pgs_palette_memo *memo, const pgs_palette_upload *upload, uint32_t csa_mask);

/* After a miss, the cache's instance for @upload kept: @replacing (the
 * cache gave the latest instance again) drops the entry that had it and
 * takes its incoming instance into @upload. The oldest goes past
 * PGS_PALETTE_MEMO_SIZE. */
void pgs_palette_memo_add(pgs_palette_memo *memo, pgs_palette_upload *upload, uint32_t csa_mask,
	uint32_t clut_instance, int replacing);

#ifdef __cplusplus
}
#endif

#endif
