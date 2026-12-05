/* SPDX-License-Identifier: LGPL-3.0+ */
/* The target list queries as the texture cache had them in C++, kept as
 * they were but for the names the test gives its types. */
#include "reference.h"

RefTarget* RefTC::GetExactTarget(u32 BP, u32 BW, int type, u32 end_bp)
{
	auto& rts = m_dst[type];
	for (auto it = rts.begin(); it != rts.end(); ++it) // Iterate targets from MRU to LRU.
	{
		RefTarget* t = *it;

		if (t->m_TEX0.TBP0 == BP && t->m_TEX0.TBW == BW && t->UnwrappedEndBlock() >= end_bp)
		{
			rts.MoveFront(it.Index());
			return t;
		}
	}

	return nullptr;
}

bool RefTC::HasTargetAt(u32 BP, u32 BW) const
{
	for (int type = 0; type < 2; type++)
	{
		for (const RefTarget* t : m_dst[type])
		{
			if (t->m_TEX0.TBP0 == BP && t->m_TEX0.TBW == BW)
				return true;
		}
	}
	return false;
}

RefTarget* RefTC::GetTargetWithSharedBits(u32 BP, u32 PSM) const
{
	auto& rts = m_dst[gs_psm[PSM].depth ? DepthStencil : RenderTarget];
	for (auto it = rts.begin(); it != rts.end(); ++it) // Iterate targets from MRU to LRU.
	{
		RefTarget* t = *it;
		const u32 t_psm = (t->HasValidAlpha()) ? t->m_TEX0.PSM & ~0x1 : t->m_TEX0.PSM;
		if (gs_util_has_shared_bits_bp(BP, PSM, t->m_TEX0.TBP0, t_psm))
			return t;
	}

	return nullptr;
}

RefTarget* RefTC::FindDepthTarget(u32 BP) const
{
	const auto& dss = m_dst[DepthStencil];
	for (auto it = dss.begin(); it != dss.end(); ++it)
	{
		RefTarget* t = *it;
		if (t->m_TEX0.TBP0 == BP)
			return t;
	}

	return NULL;
}

RefTarget* RefTC::FindOverlappingTarget(RefTarget* target) const
{
	for (int i = 0; i < 2; i++)
	{
		for (RefTarget* tgt : m_dst[i])
		{
			if (tgt == target)
				continue;

			if (gs_tc_check_overlap(tgt->m_TEX0.TBP0, tgt->m_end_block, target->m_TEX0.TBP0, target->m_end_block))
				return tgt;
		}
	}

	return nullptr;
}

RefTarget* RefTC::FindOverlappingTarget(u32 BP, u32 end_bp) const
{
	for (int i = 0; i < 2; i++)
	{
		for (RefTarget* tgt : m_dst[i])
		{
			if (gs_tc_check_overlap(tgt->m_TEX0.TBP0, tgt->m_end_block, BP, end_bp))
				return tgt;
		}
	}

	return nullptr;
}

RefTarget* RefTC::FindOverlappingTarget(u32 BP, u32 BW, u32 PSM, GSVector4i rc) const
{
	const u32 end_bp = gs_psm_end_block_unwrapped(BP, BW, PSM, rc.z, rc.w);
	return FindOverlappingTarget(BP, end_bp);
}

RefTarget* RefTC::FindTargetOverlap(RefTarget* target, int type, int psm)
{
	for (auto t : m_dst[type])
	{
		// Only checks that the texure starts at the requested bp, which shares data. Size isn't considered.
		if (t != target && t->m_TEX0.TBW == target->m_TEX0.TBW && t->m_TEX0.TBP0 >= target->m_TEX0.TBP0 &&
			t->UnwrappedEndBlock() <= target->UnwrappedEndBlock() && gs_util_has_compatible_bits(t->m_TEX0.PSM, psm))
			return t;
	}
	return nullptr;
}
