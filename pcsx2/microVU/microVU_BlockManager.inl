/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2010  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* Must be included after the backend-specific 'struct microVU' is defined, */
/* since the add() and search() methods access mVU->compareStateF. */

#pragma once


/* Per-startPC block table: the blocks are linked lists and quickLookup an
 * array grown by doubling, all in the VU's arena (microVU_Structs.h). */
struct microBlockManager
{
	microBlockLink *qBlockList, *qBlockEnd; /* Quick Search */
	microBlockLink *fBlockList, *fBlockEnd; /* Full  Search */
	struct microBlockLinkRef* quickLookup;
	u32 quickCount;
	u32 quickCapacity;
};

/* A new, empty manager from the arena. */
static struct microBlockManager* mVUbm_new(microArena* a)
{
	struct microBlockManager* m = (struct microBlockManager*)mvu_arena_take(a, sizeof(*m), 16);
	memset(m, 0, sizeof(*m));
	return m;
}

static __ri microBlock* mVUbm_search(struct microBlockManager* m, microVU* mVU, microRegInfo* pState)
{
	if (pState->needExactMatch) /* Needs Detailed Search (Exact Match of Pipeline State) */
	{
		microBlockLink* prevI = NULL;
		microBlockLink* linkI;
		for (linkI = m->fBlockList; linkI != NULL; prevI = linkI, linkI = linkI->next)
		{
			if (((u32(*)(void*, void*))mVU->compareStateF)(pState, &linkI->block.pState) == 0)
			{
				if (linkI != m->fBlockList)
				{
					prevI->next = linkI->next;
					linkI->next = m->fBlockList;
					m->fBlockList = linkI;
				}

				return &linkI->block;
			}
		}
	}
	else /* Can do Simple Search (Only Matches the Important Pipeline Stuff) */
	{
		const u64 quick64 = pState->quick64[0];
		u32 i;
		for (i = 0; i < m->quickCount; i++)
		{
			const struct microBlockLinkRef* ref = &m->quickLookup[i];
			/* If the flag hack is on, leave the MAC flags out of the
			 * quick match: which instance the last MAC is in (flagInfo
			 * bits 4-5, 0x3000 here) and whether the block was built to
			 * take them exactly (needExactMatch bit 1, 0x0002). A block
			 * entered without an exact match reads neither -- it starts
			 * with no MAC instance known -- so blocks that differ only
			 * there are one block (less recompilation / stuttering).
			 * The STATUS and CLIP instances (0x0C00, 0xC000) are read by
			 * the block, and have to match. */
			if (mVUsFlagHack)
			{
				if ((ref->quick & ~(u64)0x3002) != (quick64 & ~(u64)0x3002)) continue;
			}
			else if (ref->quick != quick64) continue;
			if (doConstProp && (ref->pBlock->pState.vi15 != pState->vi15))  continue;
			if (doConstProp && (ref->pBlock->pState.vi15v != pState->vi15v)) continue;
			return ref->pBlock;
		}
	}
	return NULL;
}

static microBlock* mVUbm_add(struct microBlockManager* m, microVU* mVU, microBlock* pBlock)
{
	microBlock* thisBlock = mVUbm_search(m, mVU, &pBlock->pState);
	if (!thisBlock)
	{
		const u8 fullCmp = pBlock->pState.needExactMatch;

		microBlockLink** blockList = fullCmp ? &m->fBlockList : &m->qBlockList;
		microBlockLink** blockEnd  = fullCmp ? &m->fBlockEnd  : &m->qBlockEnd;
		microBlockLink*  newBlock  = (microBlockLink*)mvu_arena_take(&mVU->arena, sizeof(microBlockLink), 32);
		newBlock->block.jumpCache  = NULL;
		newBlock->next             = NULL;

		if (*blockEnd)
		{
			(*blockEnd)->next = newBlock;
			*blockEnd         = newBlock;
		}
		else
			*blockEnd = *blockList = newBlock;

		memcpy(&newBlock->block, pBlock, sizeof(microBlock));
		thisBlock = &newBlock->block;

		m->quickLookup = (struct microBlockLinkRef*)mvu_list_grow(&mVU->arena, m->quickLookup,
				m->quickCount, &m->quickCapacity, m->quickCount + 1, sizeof(struct microBlockLinkRef));
		m->quickLookup[m->quickCount].pBlock = &newBlock->block;
		m->quickLookup[m->quickCount].quick  = pBlock->pState.quick64[0];
		m->quickCount++;
	}
	return thisBlock;
}
