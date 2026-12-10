/* See GSTCTargetFind.h. C89. */
#include "GSTCTargetFind.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"

#define TC_AT(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))
#define TC_END(t) gs_tc_surface_unwrapped_end((const gs_tc_surface*)(t))

gs_tc_target* gs_tc_get_exact_target(gs_fast_list* l, u32 BP, u32 BW, u32 end_bp)
{
	u16 i;
	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_target* const t = TC_AT(l, i);
		if (t->m_base_block == BP && t->m_TEX0.TBW == BW && TC_END(t) >= end_bp)
		{
			gs_fast_list_move_front(l, i);
			return t;
		}
	}
	return NULL;
}

bool gs_tc_has_target_at(gs_fast_list* const lists[2], u32 BP, u32 BW)
{
	int type;
	u16 i;
	for (type = 0; type < 2; type++)
		for (i = gs_fast_list_first(lists[type]); i; i = gs_fast_list_next(lists[type], i))
		{
			const gs_tc_target* const t = TC_AT(lists[type], i);
			if (t->m_base_block == BP && t->m_TEX0.TBW == BW)
				return true;
		}
	return false;
}

gs_tc_target* gs_tc_target_with_shared_bits(gs_fast_list* const lists[2], u32 BP, u32 PSM)
{
	gs_fast_list* const l = lists[gs_psm[PSM].depth ? 1 : 0];
	u16 i;
	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_target* const t = TC_AT(l, i);
		const u32 t_psm = (t->m_valid_alpha_low || t->m_valid_alpha_high) ? (t->m_TEX0.PSM & ~0x1u) : t->m_TEX0.PSM;
		if (gs_util_has_shared_bits_bp(BP, PSM, t->m_base_block, t_psm))
			return t;
	}
	return NULL;
}

gs_tc_target* gs_tc_find_depth_target(gs_fast_list* dss, u32 BP)
{
	u16 i;
	for (i = gs_fast_list_first(dss); i; i = gs_fast_list_next(dss, i))
		if (TC_AT(dss, i)->m_base_block == BP)
			return TC_AT(dss, i);
	return NULL;
}

/* The first of either list but skip overlapping bp..end */
static gs_tc_target* tc_overlapping(gs_fast_list* const lists[2], const gs_tc_target* skip, u32 bp, u32 end)
{
	int type;
	u16 i;
	for (type = 0; type < 2; type++)
		for (i = gs_fast_list_first(lists[type]); i; i = gs_fast_list_next(lists[type], i))
		{
			gs_tc_target* const t = TC_AT(lists[type], i);
			if (t != skip && gs_tc_surface_range_overlaps((const gs_tc_surface*)t, bp, end))
				return t;
		}
	return NULL;
}

gs_tc_target* gs_tc_find_overlapping(gs_fast_list* const lists[2], const gs_tc_target* target)
{
	return tc_overlapping(lists, target, target->m_base_block, target->m_end_block);
}

gs_tc_target* gs_tc_find_overlapping_range(gs_fast_list* const lists[2], u32 BP, u32 end_bp)
{
	return tc_overlapping(lists, NULL, BP, end_bp);
}

gs_tc_target* gs_tc_find_target_overlap(gs_fast_list* l, const gs_tc_target* target, u32 psm)
{
	/* (only that it starts in it, sharing data; not its size) */
	u16 i;
	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_target* const t = TC_AT(l, i);
		if (t != target && t->m_TEX0.TBW == target->m_TEX0.TBW && t->m_base_block >= target->m_base_block
			&& TC_END(t) <= TC_END(target) && gs_util_has_compatible_bits(t->m_TEX0.PSM, psm))
			return t;
	}
	return NULL;
}
