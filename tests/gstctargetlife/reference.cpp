/* SPDX-License-Identifier: LGPL-3.0+ */
/* Targets made, destroyed, copied and kept in snapshots as the texture
 * cache had it in C++, kept as it was but for the names the test gives
 * its types and what it reaches. */
#include "reference.h"

RefTarget::RefTarget(GIFRegTEX0 TEX0, int type, const GSVector2i& unscaled_size, float scale, GSTexture* texture)
	: gs_tc_target()
{
	m_type = type;
	m_used = type == GS_TC_RENDER_TARGET; // FIXME
	m_TEX0 = TEX0;
	m_base_block = m_TEX0.TBP0;
	m_block_shift = 14;
	m_end_block = m_TEX0.TBP0;
	m_unscaled_size = unscaled_size;
	m_scale = scale;
	m_texture = texture;
	m_downscaled = scale == 1.0f && g_ref_upscale > 1.0f;

	if ((m_TEX0.PSM & 0xf) == PSMCT24)
	{
		m_alpha_min = 128;
		m_alpha_max = 128;
	}
	else
	{
		m_alpha_min = 0;
		m_alpha_max = 0;
	}
	m_32_bits_fmt |= (gs_psm[TEX0.PSM].trbpp != 16);
}

RefTarget::~RefTarget()
{
	// Targets should never be shared.
	if (m_texture)
	{
		g_ref_tc->m_target_memory_usage -= m_texture->GetMemUsage();
		g_ref_device->Recycle(m_texture);
	}
}

RefTarget* RefTarget::Create(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear)
{
	const int scaled_w = static_cast<int>(ceilf(static_cast<float>(w) * scale));
	const int scaled_h = static_cast<int>(ceilf(static_cast<float>(h) * scale));
	GSTexture* texture;
	void* const slot = g_ref_tc->TargetSlot(false);
	if (!slot)
		return nullptr;
	texture = (type == GS_TC_RENDER_TARGET) ?
				  g_ref_device->CreateRenderTarget(scaled_w, scaled_h, GSTexture::Format::Color, clear) :
				  g_ref_device->CreateDepthStencil(scaled_w, scaled_h, GSTexture::Format::DepthStencil, clear);
	if (!texture)
	{
		gs_object_pool_give(&g_ref_pool, slot);
		return nullptr;
	}

	RefTarget* t = ::new (slot) RefTarget(TEX0, type, GSVector2i(w, h), scale, texture);

	g_ref_tc->m_target_memory_usage += t->m_texture->GetMemUsage();

	g_ref_tc->m_dst[type].push_front(t);

	return t;
}

RefTarget* RefTarget::Clone() const
{
	const int w = m_texture->GetWidth();
	const int h = m_texture->GetHeight();
	RefTarget* t;
	GSTexture* texture;
	void* const slot = g_ref_tc->TargetSlot(true);
	if (!slot)
		return nullptr;
	texture = (m_type == GS_TC_RENDER_TARGET) ?
				  g_ref_device->CreateRenderTarget(w, h, m_texture->GetFormat(), false) :
				  g_ref_device->CreateDepthStencil(w, h, m_texture->GetFormat(), false);
	if (!texture)
	{
		gs_object_pool_give(&g_ref_pool, slot);
		return nullptr;
	}

	g_ref_device->CopyRect(m_texture, texture, GSVector4i(0, 0, w, h), 0, 0);

	t = ::new (slot) RefTarget(*this);
	t->m_texture = texture;
	return t;
}

void RefTarget::operator delete(void* p)
{
	if (p)
		gs_object_pool_give(&g_ref_pool, p);
}

void* RefTC::TargetSlot(bool for_snapshot)
{
	void* p = gs_object_pool_take(&g_ref_pool, sizeof(RefTarget));
	u32 slot;

	if (p || for_snapshot)
		return p;
	/* None left: the snapshots go, then the parked targets. */
	for (slot = 0; slot < TARGET_SNAPSHOTS && !p; slot++)
	{
		DiscardSnapshot(slot);
		p = gs_object_pool_take(&g_ref_pool, sizeof(RefTarget));
	}
	if (!p && m_park.count)
	{
		FlushParked(0, 0xFFFFFFFFu);
		p = gs_object_pool_take(&g_ref_pool, sizeof(RefTarget));
	}
	return p;
}

void RefTC::DiscardSnapshot(u32 slot)
{
	for (int type = 0; type < 2; type++)
	{
		for (RefTarget* t : m_snap[slot][type])
		{
			m_target_memory_usage += t->m_texture->GetMemUsage();
			delete t;
		}
		m_snap[slot][type].clear();
	}
	m_snap_used[slot] = false;
}

void RefTC::SnapshotTargets(u64 key)
{
	const u32 slot = m_snap_next;
	bool ok = true;

	m_snap_next = (m_snap_next + 1) % TARGET_SNAPSHOTS;
	DiscardSnapshot(slot);

	/* Back to front, each to the front: the order of the lists, which
	 * lookups walk, is kept. */
	for (int type = 0; type < 2 && ok; type++)
	{
		for (auto it = m_dst[type].rbegin(); it != m_dst[type].rend(); ++it)
		{
			RefTarget* const t = (*it)->Clone();
			if (!t)
			{
				ok = false;
				break;
			}
			m_snap[slot][type].push_front(t);
		}
	}

	/* A snapshot missing a target is no snapshot. */
	if (ok)
	{
		m_snap_key[slot]  = key;
		m_snap_used[slot] = true;
	}
	else
		DiscardSnapshot(slot);
}

bool RefTC::RestoreTargets(u64 key)
{
	u32 slot = TARGET_SNAPSHOTS, i;

	/* The newest with the key, should two have it. */
	for (i = 1; i <= TARGET_SNAPSHOTS; i++)
	{
		const u32 s = (m_snap_next + TARGET_SNAPSHOTS - i) % TARGET_SNAPSHOTS;
		if (m_snap_used[s] && m_snap_key[s] == key)
		{
			slot = s;
			break;
		}
	}
	if (slot == TARGET_SNAPSHOTS)
		return false;

	m_snap_keep = true;
	RemoveAll(true, true, false);
	m_snap_keep = false;

	/* The snapshot's targets become the cache's: the state is loaded once
	 * into what follows it, and a second load of it starts without. */
	for (int type = 0; type < 2; type++)
	{
		for (auto it = m_snap[slot][type].rbegin(); it != m_snap[slot][type].rend(); ++it)
		{
			RefTarget* const t = *it;
			m_target_memory_usage += t->m_texture->GetMemUsage();
			m_dst[type].push_front(t);
		}
		m_snap[slot][type].clear();
	}
	m_snap_used[slot] = false;
	return true;
}
