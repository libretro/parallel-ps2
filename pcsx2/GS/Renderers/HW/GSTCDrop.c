/* See GSTCDrop.h. C89. */
#include <string.h>

#include "GSTCDrop.h"
#include "GSTCTargets.h"
#include "GSTCTranslate.h"
#include "GSTCTargetFind.h"
#include "GSTargetBudget.h"
#include "../Common/GSTextureBase.h"
#include "../Common/GSTextureFormat.h"

#include <libretro.h>

extern retro_log_printf_t log_cb;
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

/* The cache's own */
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t);

static int tc_min(int a, int b) { return a < b ? a : b; }
static int tc_max(int a, int b) { return a > b ? a : b; }
static void tc_get(int out[4], gs_vec4i v) { gs_v4i_storeu(out, v); }
/* GSVector4i::rintersect: each edge clamped into b */
static void tc_isect(int out[4], const int a[4], const int b[4])
{
	out[0] = tc_min(tc_max(a[0], b[0]), b[2]);
	out[1] = tc_min(tc_max(a[1], b[1]), b[3]);
	out[2] = tc_min(tc_max(a[2], b[0]), b[2]);
	out[3] = tc_min(tc_max(a[3], b[1]), b[3]);
}
static bool tc_req(const int a[4], const int b[4]) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3]; }

gs_tc_drop* gs_tc_drop_begin(gs_tc_drop* d, const gs_tc_drop_env* env)
{
	u32 i;
	if (d->busy)
		return NULL;
	d->busy = true;
	env->read_init(env->ctx, env->reads);
	d->count = 0;
	d->upper_ready = false;
	for (i = 0; i < 4 * GS_MAX_PAGES; i++)
		d->page_draw[i >> 9][i & (GS_MAX_PAGES - 1)] = -1;
	return d;
}

void gs_tc_drop_end(gs_tc_drop* d)
{
	d->busy = false;
}

/* On the GS the memory under a target keeps what was drawn there until
 * something writes it again, and the game can read it at any later time.
 * A target leaving the cache takes the pages of what it drew since local
 * memory last had them along, unless they are now someone else's. */
void gs_tc_drop_queue(gs_tc_drop* d, gs_tc_target* t, const gs_tc_drop_env* env)
{
	const gs_int2 pgs = gs_psm[t->m_TEX0.PSM].pgs;
	u8 keep[2 * GS_MAX_PAGES];
	const bool expanded = t->m_block_shift == 15;
	const u32 page_limit = expanded ? 2u * GS_MAX_PAGES : GS_MAX_PAGES;
	int v[4], r[4], px, py, run, px0, px1, py0, py1, n;
	u32 run_channels, all;

	if (!env->download || !t->m_texture)
		return;
	tc_get(r, t->m_drawn_since_read);
	tc_get(v, t->m_valid);
	tc_isect(r, r, v);
	if (!(r[0] < r[2] && r[1] < r[3]))
		return;
	py0 = r[1] / pgs.y;
	py1 = (r[3] + pgs.y - 1) / pgs.y;
	px0 = r[0] / pgs.x;
	px1 = (r[2] + pgs.x - 1) / pgs.x;
	if ((py1 - py0) * (px1 - px0) > (int)page_limit)
		return;

	if (expanded && !d->upper_ready)
	{
		u32 i;
		for (i = 0; i < 4 * GS_MAX_PAGES; i++)
			d->upper_page_draw[i >> 9][i & (GS_MAX_PAGES - 1)] = -1;
		d->upper_ready = true;
	}

	/* Every page keeping the same channels goes in one read. */
	n = 0;
	all = 0xFFFFFFFFu;
	for (py = py0; py < py1; py++)
		for (px = px0; px < px1; px++)
		{
			const u32 tbw = t->m_TEX0.TBW ? t->m_TEX0.TBW : 1u;
			const u32 page = ((t->m_base_block >> 5) + (u32)py * tbw + (u32)px) & 1023u;
			const bool upper = expanded && (page & 512u);
			keep[n] = (u8)gs_tc_drop_keeps_page(env->lists, t, px, py,
				upper ? d->upper_page_draw : d->page_draw,
				upper ? env->upper_page_read_draw : env->page_read_draw);
			all = (n == 0) ? keep[n] : (all == keep[n] ? all : 0xFFFFFFFFu);
			n++;
		}
	if (all != 0xFFFFFFFFu)
	{
		if (all)
			env->read_queue(env->ctx, env->reads, t, r, all);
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
				int q[4], c[4];
				q[0] = run * pgs.x;
				q[1] = py * pgs.y;
				q[2] = px * pgs.x;
				q[3] = (py + 1) * pgs.y;
				tc_isect(c, q, r);
				env->read_queue(env->ctx, env->reads, t, c, run_channels);
				run = -1;
			}
			if (k && run < 0)
				run = px;
			run_channels = k;
		}
	}
}

void gs_tc_drop_target(gs_tc_drop* d, gs_tc_target* t, const gs_tc_drop_env* env)
{
	if (d->count == GS_TC_DROP_MAX)
		gs_tc_drop_flush(d, env);
	gs_tc_drop_queue(d, t, env);
	d->target[d->count++] = t;
}

void gs_tc_drop_flush(gs_tc_drop* d, const gs_tc_drop_env* env)
{
	u32 i;
	env->read_store(env->ctx, env->reads);
	for (i = 0; i < d->count; i++)
		env->destroy(env->ctx, d->target[i]);
	d->count = 0;
}

bool gs_tc_full_rect_dirty_mask(gs_tc_target* t, u32 mask)
{
	int v[4], dr[4], c[4];
	if (t->m_dirty.count != 1)
		return false;
	tc_get(dr, t->m_dirty.items[0].r);
	/* (one dirty rect over it all, not pieces: adding them joins them) */
	tc_get(v, t->m_valid);
	tc_isect(c, v, dr);
	if ((mask & t->m_dirty.items[0].rgba._u32) == mask && tc_req(c, v))
	{
		if (mask == 0x8 && t->m_TEX0.PSM == PSMCT32)
		{
			t->m_valid_alpha_high = false;
			t->m_valid_alpha_low = false;
			return false;
		}
		return true;
	}
	/* (or what a matched draw drew) */
	tc_get(v, t->m_drawn_since_read);
	tc_isect(c, v, dr);
	return t->m_was_dst_matched && tc_req(c, v);
}

bool gs_tc_full_rect_dirty(gs_tc_target* t)
{
	return t->m_age != 0 && gs_tc_full_rect_dirty_mask(t, gs_util_channel_mask(t->m_TEX0.PSM));
}

void gs_tc_park_target(gs_tc_park* p, gs_tc_drop* d, gs_tc_target* t, const gs_tc_drop_env* env)
{
	gs_tc_invalidate_sources_from_target(t);
	if (p->count < GS_TC_PARK_MAX)
	{
		p->target[p->count++] = t;
		return;
	}
	/* No room to keep it: what it drew goes now. */
	if (gs_tc_drop_begin(d, env))
	{
		gs_tc_drop_target(d, t, env);
		gs_tc_drop_flush(d, env);
		gs_tc_drop_end(d);
	}
	else
		env->destroy(env->ctx, t);
}

/* A newer parked target holding some of the same pages is not needed
 * with them: a read of those pages reaches it too, and its pixels, newer
 * than any written now, then go over them. */
void gs_tc_park_flush(gs_tc_park* p, gs_tc_drop* d, u32 bp, u32 end_bp, const gs_tc_drop_env* env)
{
	const u32 total = p->count;
	u32 i;

	if (!p->count)
		return;
	/* The ones taken move to the tail, [count, total). */
	for (i = 0; i < p->count;)
	{
		gs_tc_target* const t = p->target[i];
		if (gs_tc_check_overlap(t->m_base_block, gs_tc_surface_unwrapped_end((const gs_tc_surface*)t), bp, end_bp))
		{
			p->target[i] = p->target[--p->count];
			p->target[p->count] = t;
		}
		else
			i++;
	}
	if (p->count == total)
		return;
	if (!gs_tc_drop_begin(d, env))
	{
		/* No batch to write them back with: destroyed all the same, as
		 * they are out of the list. */
		for (i = p->count; i < total; i++)
			env->destroy(env->ctx, p->target[i]);
		return;
	}
	for (i = p->count; i < total; i++)
		gs_tc_drop_target(d, p->target[i], env);
	gs_tc_drop_flush(d, env);
	gs_tc_drop_end(d);
}

void gs_tc_park_retire(gs_tc_park* p, u32 bp, u32 bw, u32 psm, const int r[4], const gs_tc_drop_env* env)
{
	u32 i;
	for (i = 0; i < p->count;)
	{
		gs_tc_target* const t = p->target[i];
		if (gs_util_has_shared_bits(psm, t->m_TEX0.PSM) && gs_tc_surface_overlaps((const gs_tc_surface*)t, bp, bw, psm, r))
		{
			gs_tc_dirty_rect_by_page(bp, psm, bw, t, r);
			if (gs_tc_full_rect_dirty(t))
			{
				p->target[i] = p->target[--p->count];
				env->destroy(env->ctx, t);
				continue;
			}
		}
		i++;
	}
}

void gs_tc_park_delete(gs_tc_park* p, const gs_tc_drop_env* env)
{
	u32 i;
	for (i = 0; i < p->count; i++)
		env->destroy(env->ctx, p->target[i]);
	p->count = 0;
}

/* Every block of t dirty over its valid area */
static bool tc_all_dirty(const gs_tc_target* t)
{
	int v[4], d[4], c[4];
	tc_get(v, t->m_valid);
	tc_get(d, gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, t->m_TEX0.PSM, v[2] - v[0], v[3] - v[1]));
	tc_isect(c, d, v);
	return tc_req(c, v);
}

void gs_tc_age_targets(gs_tc_park* p, gs_tc_drop* d, int max_age, const gs_tc_drop_env* env)
{
	int type;
	for (type = 0; type < 2; type++)
	{
		gs_fast_list* const l = env->lists[type];
		u16 i = gs_fast_list_first(l);
		while (i)
		{
			gs_tc_target* const t = *(gs_tc_target**)gs_fast_list_data(l, i);
			const u16 next = gs_fast_list_next(l, i);
			if (++t->m_age > max_age)
			{
				const gs_tc_target* const over = gs_tc_find_overlapping(env->lists, t);
				if (tc_all_dirty(t))
				{
					gs_fast_list_erase(l, i);
					env->destroy(env->ctx, t);
				}
				else if (over)
				{
					/* Out of the lists, its texture kept until what it drew
					 * is read or the room is wanted. */
					gs_fast_list_erase(l, i);
					gs_tc_park_target(p, d, t, env);
				}
				else
					t->m_age = 10;
			}
			i = next;
		}
	}
}

static gs_target_info_t s_info[GS_TC_PARK_MAX];
static gs_tc_target* s_tgt[GS_TC_PARK_MAX];
static unsigned s_order[GS_TC_PARK_MAX];

void gs_tc_enforce_budget(gs_tc_park* p, gs_tc_drop* d, u64 budget, u64* warned_mb, const gs_tc_drop_env* env)
{
	unsigned n = 0, count, k;
	int type;

	if (*env->memory <= budget)
		return;
	/* Parked targets are the first to go. */
	if (p->count)
	{
		gs_tc_park_flush(p, d, 0, 0xFFFFFFFFu, env);
		if (*env->memory <= budget)
			return;
	}

	/* Over it: GSTargetBudget.c picks which go, from what each holds. */
	if (gs_tc_drop_begin(d, env))
	{
		for (type = 0; type < 2 && n < GS_TC_PARK_MAX; type++)
		{
			gs_fast_list* const l = env->lists[type];
			u16 i;
			/* (the pool's targets: never more) */
			for (i = gs_fast_list_first(l); i && n < GS_TC_PARK_MAX; i = gs_fast_list_next(l, i))
			{
				gs_tc_target* const t = *(gs_tc_target**)gs_fast_list_data(l, i);
				const gs_texture* const tex = (const gs_texture*)t->m_texture;
				s_info[n].bytes = tex ? (u64)(u32)(tex->m_size.x * tex->m_size.y * (tex->m_format == GS_TEX_UNORM8 ? 1 : 4)) : 0;
				s_info[n].age = t->m_age;
				/* Every block of it written since by a transfer; or, one not
				 * in use, drawn over by a newer target. A target in use that
				 * a newer one overlaps in part still holds the rest. */
				s_info[n].superseded = tc_all_dirty(t);
				if (!s_info[n].superseded && t->m_age > 1)
				{
					const gs_tc_target* const over = gs_tc_find_overlapping(env->lists, t);
					s_info[n].superseded = over && over->m_last_draw > t->m_last_draw;
				}
				s_tgt[n++] = t;
			}
		}
		count = gs_target_evict_order(s_info, n, *env->memory, budget, s_order);
		for (k = 0; k < count; k++)
		{
			gs_tc_target* const t = s_tgt[s_order[k]];
			gs_fast_list* const l = env->lists[t->m_type];
			u16 i;
			for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
				if (*(gs_tc_target**)gs_fast_list_data(l, i) == t)
				{
					gs_tc_invalidate_sources_from_target(t);
					gs_fast_list_erase(l, i);
					gs_tc_drop_target(d, t, env);
					break;
				}
		}
		gs_tc_drop_flush(d, env);
		gs_tc_drop_end(d);
	}

	/* Once for each size the live set settles at, not every frame. */
	if (*env->memory > budget && (*env->memory >> 20) != *warned_mb)
	{
		*warned_mb = *env->memory >> 20;
		if (log_cb)
			log_cb(RETRO_LOG_WARN, "GS: targets still over budget after dropping what could be dropped (%llu MB against %llu MB).\n",
				(unsigned long long)(*env->memory >> 20), (unsigned long long)(budget >> 20));
	}
}
