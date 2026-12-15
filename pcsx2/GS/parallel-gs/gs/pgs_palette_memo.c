/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The render pass's palette memo (pgs_palette_memo.h). */

#include "pgs_palette_memo.h"

#define PGS_MEMO_NONE 0xffu

void pgs_palette_memo_reset(pgs_palette_memo *memo)
{
	unsigned i;
	memo->count = 0;
	memo->oldest = memo->newest = PGS_MEMO_NONE;
	for (i = 0; i < PGS_PALETTE_MEMO_SIZE; i++)
		memo->free_slots[i] = (uint8_t)(PGS_PALETTE_MEMO_SIZE - 1 - i);
}

static void pgs_memo_unlink(pgs_palette_memo *memo, unsigned slot)
{
	pgs_palette_memo_entry *e = &memo->entries[slot];
	if (e->older != PGS_MEMO_NONE)
		memo->entries[e->older].newer = e->newer;
	else
		memo->oldest = e->newer;
	if (e->newer != PGS_MEMO_NONE)
		memo->entries[e->newer].older = e->older;
	else
		memo->newest = e->older;
}

static void pgs_memo_link_newest(pgs_palette_memo *memo, unsigned slot)
{
	pgs_palette_memo_entry *e = &memo->entries[slot];
	e->older = memo->newest;
	e->newer = PGS_MEMO_NONE;
	if (memo->newest != PGS_MEMO_NONE)
		memo->entries[memo->newest].newer = (uint8_t)slot;
	else
		memo->oldest = (uint8_t)slot;
	memo->newest = (uint8_t)slot;
}

static void pgs_memo_remove(pgs_palette_memo *memo, unsigned slot)
{
	pgs_memo_unlink(memo, slot);
	memo->count--;
	memo->free_slots[PGS_PALETTE_MEMO_SIZE - 1 - memo->count] = (uint8_t)slot;
}

static int pgs_upload_same(const pgs_palette_upload *a, const pgs_palette_upload *b)
{
	return a->texclut == b->texclut && a->tex0 == b->tex0 && a->csm2_x_bias == b->csm2_x_bias &&
	       a->csm2_x_offsets[0] == b->csm2_x_offsets[0] && a->csm2_x_offsets[1] == b->csm2_x_offsets[1] &&
	       a->csm2_x_offsets[2] == b->csm2_x_offsets[2] && a->csm2_x_offsets[3] == b->csm2_x_offsets[3] &&
	       a->csm1_mask == b->csm1_mask && a->csm1_reference_base == b->csm1_reference_base;
}

uint32_t pgs_palette_memo_find(pgs_palette_memo *memo, const pgs_palette_upload *upload, uint32_t csa_mask)
{
	uint32_t punchthrough = UINT32_MAX;
	unsigned slot;

	for (slot = memo->newest; slot != PGS_MEMO_NONE; slot = memo->entries[slot].older)
	{
		pgs_palette_memo_entry *e = &memo->entries[slot];

		/* A later upload wrote entries this one does not: the history
		 * diverges. One 256-colour upload writing every entry can be
		 * passed over (the 256/16/256/16 pattern); any more, or one that
		 * leaves entries alone, ends the search. */
		if (e->csa_mask & ~csa_mask)
		{
			if (punchthrough != UINT32_MAX || e->csa_mask != UINT32_MAX)
				return UINT32_MAX;
			punchthrough = e->clut_instance;
			continue;
		}

		if (e->csa_mask == csa_mask && pgs_upload_same(&e->upload, upload))
		{
			/* passed over one: this must have been made on top of it */
			if (punchthrough != UINT32_MAX && punchthrough != e->upload.incoming_clut_instance)
				return UINT32_MAX;

			if (slot != memo->newest)
			{
				pgs_memo_unlink(memo, slot);
				pgs_memo_link_newest(memo, slot);
				e->upload = *upload;
			}
			return e->clut_instance;
		}
	}
	return UINT32_MAX;
}

void pgs_palette_memo_add(pgs_palette_memo *memo, pgs_palette_upload *upload, uint32_t csa_mask,
	uint32_t clut_instance, int replacing)
{
	unsigned slot;

	/* the entry made on the instance now replaced was never used: it
	 * goes, and its incoming instance is the true one */
	if (replacing)
		for (slot = memo->oldest; slot != PGS_MEMO_NONE; slot = memo->entries[slot].newer)
			if (memo->entries[slot].clut_instance == clut_instance)
			{
				upload->incoming_clut_instance = memo->entries[slot].upload.incoming_clut_instance;
				pgs_memo_remove(memo, slot);
				break;
			}

	if (memo->count == PGS_PALETTE_MEMO_SIZE)
		pgs_memo_remove(memo, memo->oldest);

	slot = memo->free_slots[PGS_PALETTE_MEMO_SIZE - 1 - memo->count];
	memo->count++;
	memo->entries[slot].upload = *upload;
	memo->entries[slot].clut_instance = clut_instance;
	memo->entries[slot].csa_mask = csa_mask;
	pgs_memo_link_newest(memo, slot);
}
