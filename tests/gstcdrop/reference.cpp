/* SPDX-License-Identifier: LGPL-3.0+ */
/* Dropping and parking targets as the texture cache had it in C++, kept
 * as it was but for the names the test gives its types and what it
 * reaches. */
#include "reference.h"

bool RefTC::FullRectDirty(RefTarget* target, u32 rgba_mask)
{
	// One complete dirty rect, not pieces (Add dirty rect function should be able to join these all together).
	if (target->m_dirty.size() == 1 && (rgba_mask & target->m_dirty[0].rgba._u32) == rgba_mask && target->m_valid.rintersect(target->m_dirty[0].r).eq(target->m_valid))
	{
		if (rgba_mask == 0x8 && target->m_TEX0.PSM == PSMCT32)
		{
			target->m_valid_alpha_high = false;
			target->m_valid_alpha_low = false;
			return false;
		}
		return true;
	}

	// Check drawn areas on dst matches.
	if (target->m_was_dst_matched && target->m_dirty.size() == 1 && target->m_drawn_since_read.rintersect(target->m_dirty[0].r).eq(target->m_drawn_since_read))
		return true;

	return false;
}

bool RefTC::FullRectDirty(RefTarget* target)
{
	// Why?
	if (target->m_age == 0)
		return false;

	return FullRectDirty(target, gs_util_channel_mask(target->m_TEX0.PSM));
}

RefTC::DropBatch* RefTC::DropBegin()
{
	DropBatch* d;

	if (!m_drop_busy)
	{
		m_drop_busy = true;
		d = &m_drop;
	}
	else
		return NULL; /* (no drop starts another) */
	DropInit(d);
	return d;
}

void RefTC::DropEnd(DropBatch* d)
{
	if (d == &m_drop)
		m_drop_busy = false;
}

void RefTC::DropInit(DropBatch* d)
{
	u32 i;

	RefReadInit();
	d->count             = 0;
	for (i = 0; i < 4 * GS_MAX_PAGES; i++)
		d->page_draw[i >> 9][i & (GS_MAX_PAGES - 1)] = -1;
}

/* The channels of the page (px, py) of t that go to local memory when t
 * is dropped: none where newer pixels of it were read into memory;
 * otherwise those neither a transfer wrote since (a dirty rect takes the
 * channels it was written with: a 24-bit write leaves the alpha) nor any
 * target drawn later holds over it: a 24-bit target, or one drawn with
 * its alpha masked, leaves the page's alpha to t. */
/* On the GS the memory under a target keeps what was drawn there until
 * something writes it again, and the game can read it at any later time.
 * A target leaving the cache takes the pages of what it drew since local
 * memory last had them along, unless they are now someone else's. */
void RefTC::DropQueue(DropBatch* d, RefTarget* t)
{
	const GSVector2i pgs = RefPgs(t->m_TEX0.PSM);
	u8 keep[GS_MAX_PAGES];
	GSVector4i r;
	int px, py, run, px0, px1, py0, py1, n;
	u32 run_channels;
	u32 all;

	if (!g_ref_download || !t->m_texture)
		return;
	r = t->m_drawn_since_read.rintersect(t->m_valid);
	if (r.rempty())
		return;
	py0 = r.y / pgs.y;
	py1 = (r.w + pgs.y - 1) / pgs.y;
	px0 = r.x / pgs.x;
	px1 = (r.z + pgs.x - 1) / pgs.x;
	if ((py1 - py0) * (px1 - px0) > (int)GS_MAX_PAGES)
		return;

	/* Every page keeping the same channels goes in one read. */
	n = 0;
	all = 0xFFFFFFFFu;
	for (py = py0; py < py1; py++)
		for (px = px0; px < px1; px++)
		{
			keep[n] = (u8)DropKeepsPage(d, t, px, py);
			all = (n == 0) ? keep[n] : (all == keep[n] ? all : 0xFFFFFFFFu);
			n++;
		}
	if (all != 0xFFFFFFFFu)
	{
		if (all)
			RefReadQueue(t, r, all);
		return;
	}
	n = 0;
	for (py = py0; py < py1; py++)
	{
		run = -1;
		run_channels = 0;
		for (px = px0; px <= px1; px++)
		{
			const u32 k = (px < px1) ? keep[n++] : 0;
			if (k != run_channels && run >= 0)
			{
				RefReadQueue(t,
					GSVector4i(run * pgs.x, py * pgs.y, px * pgs.x, (py + 1) * pgs.y).rintersect(r), run_channels);
				run = -1;
			}
			if (k && run < 0)
				run = px;
			run_channels = k;
		}
	}
}

void RefTC::DropTarget(DropBatch* d, RefTarget* t)
{
	if (d->count == DROP_BATCH_MAX)
		DropFlush(d);
	DropQueue(d, t);
	d->target[d->count++] = t;
}

void RefTC::DropFlush(DropBatch* d)
{
	u32 i;

	RefReadStore();
	for (i = 0; i < d->count; i++)
		RefDestroy(d->target[i]);
	d->count = 0;
}

void RefTC::ParkTarget(RefTarget* t)
{
	DropBatch* drop;

	RefInvalidate(t);
	if (m_parked_count == TARGET_POOL_SIZE)
	{
		/* No room to keep it: what it drew goes now. */
		if ((drop = DropBegin()))
		{
			DropTarget(drop, t);
			DropFlush(drop);
			DropEnd(drop);
		}
		else
			RefDestroy(t);
		return;
	}
	m_parked[m_parked_count++] = t;
}

/* The parked targets over [bp, end_bp] go to local memory by the drop
 * rule, then are deleted. A newer parked target holding some of the same
 * pages is not needed with them: a read of those pages reaches it too, and
 * its pixels, newer than any written now, then go over them. */
void RefTC::FlushParked(u32 bp, u32 end_bp)
{
	DropBatch* drop;
	const u32 total = m_parked_count;
	u32 i;
	RefTarget* t;

	if (!m_parked_count)
		return;

	/* The ones taken move to the tail, [m_parked_count, total). */
	for (i = 0; i < m_parked_count;)
	{
		t = m_parked[i];
		if (gs_tc_check_overlap(t->m_TEX0.TBP0, t->UnwrappedEndBlock(), bp, end_bp))
		{
			m_parked[i] = m_parked[--m_parked_count];
			m_parked[m_parked_count] = t;
		}
		else
			i++;
	}
	if (m_parked_count == total)
		return;

	if (!(drop = DropBegin()))
	{
		/* No batch to write them back with: deleted all the same, as
		 * they are out of the list. */
		for (i = m_parked_count; i < total; i++)
			RefDestroy(m_parked[i]);
		return;
	}
	for (i = m_parked_count; i < total; i++)
		DropTarget(drop, m_parked[i]);
	DropFlush(drop);
	DropEnd(drop);
}

void RefTC::FlushParkedRect(const GSOffset& off, const GSVector4i& r)
{
	if (!m_parked_count || r.rempty())
		return;
	FlushParked(gs_psm_start_block(off.bp(), off.bw(), off.psm(), r.x, r.y),
		gs_psm_end_block_unwrapped(off.bp(), off.bw(), off.psm(), r.z, r.w));
}

/* A write over parked targets' pages: those pages are the write's now, and
 * a target with nothing left that local memory lacks goes. */
void RefTC::RetireParked(const GSOffset& off, const GSVector4i& r)
{
	const u32 bp = off.bp();
	const u32 bw = off.bw();
	const u32 psm = off.psm();
	u32 i;
	RefTarget* t;

	for (i = 0; i < m_parked_count;)
	{
		t = m_parked[i];
		if (gs_util_has_shared_bits(psm, t->m_TEX0.PSM) && gs_tc_surface_overlaps(reinterpret_cast<const gs_tc_surface*>(t), bp, bw, psm, r.v))
		{
			gs_tc_dirty_rect_by_page(bp, psm, bw, t, r.v);
			if (FullRectDirty(t))
			{
				m_parked[i] = m_parked[--m_parked_count];
				RefDestroy(t);
				continue;
			}
		}
		i++;
	}
}

void RefTC::DeleteParked()
{
	u32 i;
	for (i = 0; i < m_parked_count; i++)
		RefDestroy(m_parked[i]);
	m_parked_count = 0;
}

void RefTC::AgeTargets(int max_rt_age)
{
	for (int type = 0; type < 2; type++)
	{
		auto& list = m_dst[type];
		for (auto i = list.begin(); i != list.end();)
		{
			RefTarget* t = *i;

			if (++t->m_age > max_rt_age)
			{
				const RefTarget* overlapping_tgt = FindOverlappingTarget(t);
				const bool all_dirty = t->m_dirty.GetTotalRect(t->m_TEX0, GSVector2i(t->m_valid.width(), t->m_valid.height())).rintersect(t->m_valid).eq(t->m_valid);
				if (all_dirty)
				{
					i = list.erase(i);
					RefDestroy(t);
				}
				else if (overlapping_tgt != nullptr)
				{
					/* Out of the lists, its texture kept until what it drew
					 * is read or the room is wanted. */
					i = list.erase(i);
					ParkTarget(t);
				}
				else
				{
					t->m_age = 10;
					++i;
				}
			}
			else
			{
				++i;
			}
		}
	}
}

static gs_target_info_t s_budget_info[RefTC::TARGET_POOL_SIZE];
static RefTarget* s_budget_target[RefTC::TARGET_POOL_SIZE];
static unsigned s_budget_order[RefTC::TARGET_POOL_SIZE];

void RefTC::EnforceTargetBudget(u64 budget_in)
{
	const u64 budget = budget_in;
	DropBatch* drop;
	gs_target_info_t* const info = s_budget_info;
	RefTarget** const tgt = s_budget_target;
	unsigned* const order = s_budget_order;
	unsigned n = 0;
	unsigned count;
	unsigned i;
	int type;

	if (m_target_memory_usage <= budget)
		return;

	/* Parked targets are the first to go. */
	if (m_parked_count)
	{
		FlushParked(0, 0xFFFFFFFFu);
		if (m_target_memory_usage <= budget)
			return;
	}

	/* Over it: GSTargetBudget.c picks which go, from what each holds. */
	if ((drop = DropBegin()))
	{
		for (type = 0; type < 2; type++)
		{
			for (RefTarget* t : m_dst[type])
			{
				const RefTarget* over;

				/* (the pool's targets: never more) */
				if (n == TARGET_POOL_SIZE)
					break;

				info[n].bytes = t->m_texture ? t->m_texture->GetMemUsage() : 0;
				info[n].age = t->m_age;
				/* Every block of it written since by a transfer; or, one not
				 * in use, drawn over by a newer target. A target in use that
				 * a newer one overlaps in part still holds the rest. */
				info[n].superseded = t->m_dirty.GetTotalRect(t->m_TEX0, GSVector2i(t->m_valid.width(), t->m_valid.height())).rintersect(t->m_valid).eq(t->m_valid);
				if (!info[n].superseded && t->m_age > 1)
				{
					over = FindOverlappingTarget(t);
					info[n].superseded = over && over->m_last_draw > t->m_last_draw;
				}
				tgt[n++] = t;
			}
		}

		count = gs_target_evict_order(info, n, m_target_memory_usage, budget, order);
		for (i = 0; i < count; i++)
		{
			RefTarget* t = tgt[order[i]];
			auto& list = m_dst[t->m_type];

			for (auto it = list.begin(); it != list.end(); ++it)
			{
				if (*it == t)
				{
					RefInvalidate(t);
					list.erase(it);
					DropTarget(drop, t);
					break;
				}
			}
		}
		DropFlush(drop);
		DropEnd(drop);
	}

	/* Once for each size the live set settles at, not every frame. */
	if (m_target_memory_usage > budget && (m_target_memory_usage >> 20) != m_budget_warned_mb)
	{
		m_budget_warned_mb = m_target_memory_usage >> 20;
		log_cb(RETRO_LOG_WARN,
			"GS: targets still over budget after dropping what could be dropped "
			"(%llu MB against %llu MB).\n",
			(unsigned long long)(m_target_memory_usage >> 20),
			(unsigned long long)(budget >> 20));
	}
}
