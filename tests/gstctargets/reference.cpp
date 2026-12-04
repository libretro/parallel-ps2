/* The texture cache's target queries as GSTextureCache.cpp had them
 * before GSTCTargets.c, kept as the reference the C is held to: the
 * bodies as they were; a target dropped is noted, not deleted. */
#include "reference.h"

GSVector4i RefTC::relayout_rect(GSVector4i r, GSVector2i pgs, int old_tbw, int tbw)
{
	int px0, py0, px1, py1, py, px, n, x, y;
	int minx, miny, maxx, maxy;
	if (r.rempty())
		return GSVector4i::zero();
	px0 = r.x / pgs.x;
	py0 = r.y / pgs.y;
	px1 = (r.z - 1) / pgs.x;
	py1 = (r.w - 1) / pgs.y;
	minx = INT_MAX; miny = INT_MAX; maxx = 0; maxy = 0;
	for (py = py0; py <= py1; py++)
	{
		for (px = px0; px <= px1; px++)
		{
			n = py * old_tbw + px;
			x = (n % tbw) * pgs.x;
			y = (n / tbw) * pgs.y;
			if (x < minx) minx = x;
			if (y < miny) miny = y;
			if (x + pgs.x > maxx) maxx = x + pgs.x;
			if (y + pgs.y > maxy) maxy = y + pgs.y;
		}
	}
	return GSVector4i(minx, miny, maxx, maxy);
}

int RefTC::ReadEndX(u32 bw, u32 psm, const GSVector4i& r)
{
	const int w = static_cast<int>(bw) * RefLM::m_psm[psm].pgs.x;
	return (r.x < w && r.z == w + 1) ? w : r.z;
}

int RefTC::PagesInTarget(const RefTarget* t, u32 bp, u32 bw, u32 psm, const GSVector4i& r)
{
	const GSVector2i& pgs = RefLM::m_psm[psm].pgs;
	const u32 tbw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
	const int px0 = r.x / pgs.x, py0 = r.y / pgs.y;
	const int px1 = (ReadEndX(bw, psm, r) - 1) / pgs.x, py1 = (r.w - 1) / pgs.y;
	int px, py;

	if (r.z <= r.x || r.w <= r.y || r.x < 0 || r.y < 0)
		return 0;
	if (bp < t->m_TEX0.TBP0 && ((t->m_TEX0.TBP0 - bp) & (GS_BLOCKS_PER_PAGE - 1)))
		return 0;
	if (bp >= t->m_TEX0.TBP0 && ((bp - t->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1)))
		return 0;

	for (py = py0; py <= py1; py++)
	{
		for (px = px0; px <= px1; px++)
		{
			const u32 block = bp + static_cast<u32>(py * static_cast<int>(bw) + px) * GS_BLOCKS_PER_PAGE;
			u32 n;
			int sx, sy;
			if (block < t->m_TEX0.TBP0 || block >= t->UnwrappedEndBlock())
				return 0;
			n = (block - t->m_TEX0.TBP0) >> 5;
			sx = static_cast<int>((n % tbw) * pgs.x);
			sy = static_cast<int>((n / tbw) * pgs.y);
			if (sx + pgs.x > t->m_unscaled_size.x || sy + pgs.y > t->m_unscaled_size.y)
				return 0;
			if (!t->m_dirty.empty() && !t->m_dirty.GetTotalRect(t->m_TEX0, t->m_unscaled_size).rintersect(GSVector4i(sx, sy, sx + pgs.x, sy + pgs.y)).rempty())
				return 0;
		}
	}
	return 1;
}

bool RefTC::Has32BitTarget(u32 bp)
{
	// Look for 32-bit targets at the matching block.
	for (auto i = m_dst[RenderTarget].begin(); i != m_dst[RenderTarget].end(); ++i)
	{
		const RefTarget* const t = *i;
		if (bp == t->m_TEX0.TBP0 && t->m_32_bits_fmt)
		{
			// May as well move it to the front, because we're going to be looking it up again.
			m_dst[RenderTarget].MoveFront(i.Index());
			return true;
		}
	}

	// Try depth.
	for (auto i = m_dst[DepthStencil].begin(); i != m_dst[DepthStencil].end(); ++i)
	{
		const RefTarget* const t = *i;
		if (bp == t->m_TEX0.TBP0 && t->m_32_bits_fmt)
		{
			// May as well move it to the front, because we're going to be looking it up again.
			m_dst[DepthStencil].MoveFront(i.Index());
			return true;
		}
	}

	return false;
}

RefTarget* RefTC::FindColourUnderDepthWrite(u32 zbp, u32 bw, u32 zpsm, const GSVector4i& r)
{
	FastListIterator<RefTarget*> it = m_dst[RenderTarget].begin();
	const FastListIterator<RefTarget*> rt_end = m_dst[RenderTarget].end();
	FastListIterator<RefTarget*> dt = m_dst[DepthStencil].begin();
	const FastListIterator<RefTarget*> ds_end = m_dst[DepthStencil].end();
	RefTarget* found = NULL;

	for (; it != rt_end; ++it)
	{
		RefTarget* t = *it;
		if (!t->m_valid_rgb || (found && t->m_last_draw <= found->m_last_draw))
			continue;
		if (t->Overlaps(zbp, bw, zpsm, r))
			found = t;
	}

	if (!found)
		return NULL;

	for (; dt != ds_end; ++dt)
	{
		RefTarget* t = *dt;
		if (t->m_last_draw >= found->m_last_draw && t->Overlaps(zbp, bw, zpsm, r))
			return NULL;
	}

	return found;
}

RefTarget* RefTC::FindPageOwner(u32 BP, u32 BW, u32 PSM, int& x, int& y, int page_in_draw)
{
	auto& rts = m_dst[RenderTarget];
	RefTarget* owner = nullptr;
	for (auto it = rts.begin(); it != rts.end(); ++it)
	{
		RefTarget* t = *it;
		u32 page, tbw;
		const GSVector2i& pgs = RefLM::m_psm[PSM].pgs;
		/* A draw within one page has the same pixels in any layout, so it
		 * goes to the page's place in the target's own; a wider draw has to
		 * be laid out as the target is. */
		const bool one_page = page_in_draw >= 0;
		if (t->m_TEX0.PSM != PSM || BW == 0 || BP < t->m_TEX0.TBP0 || BP >= t->UnwrappedEndBlock())
			continue;
		if (!one_page && (t->m_TEX0.TBW != BW || BP == t->m_TEX0.TBP0))
			continue;
		if ((BP - t->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1))
			continue;

		page = ((BP - t->m_TEX0.TBP0) >> 5) + (one_page ? (u32)page_in_draw : 0u);
		if (one_page && t->m_TEX0.TBW == BW && page_in_draw == 0 && BP == t->m_TEX0.TBP0)
			continue;
		tbw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
		x = static_cast<int>((page % tbw) * pgs.x);
		y = static_cast<int>((page / tbw) * pgs.y);
		/* Past its width but within its buffer width is still its page:
		 * the caller widens it there. */
		if (x + pgs.x > (int)(tbw * (u32)pgs.x) || y + pgs.y > t->m_unscaled_size.y)
			continue;
		owner = t;
		break;
	}

	if (!owner)
		return nullptr;

	for (auto it = rts.begin(); it != rts.end(); ++it)
	{
		RefTarget* t = *it;
		if (t == owner || t->m_TEX0.TBP0 != BP)
			continue;
		if (t->m_TEX0.PSM != PSM || t->m_TEX0.TBW != BW || t->m_last_draw >= owner->m_last_draw)
			return nullptr;

		g_ref_dropped = t;
		rts.erase(it);
		break;
	}

	return owner;
}

u32 RefTC::DropKeepsPage(DropBatch* d, const RefTarget* t, int px, int py)
{
	const GSVector2i pgs = RefLM::m_psm[t->m_TEX0.PSM].pgs;
	const u32 tbw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
	const GSVector4i page_rect = GSVector4i(0, 0, pgs.x, pgs.y);
	const GSVector4i in_t = GSVector4i(px * pgs.x, py * pgs.y, (px + 1) * pgs.x, (py + 1) * pgs.y);
	const u32 page_bp = t->m_TEX0.TBP0 + ((u32)py * tbw + (u32)px) * GS_BLOCKS_PER_PAGE;
	/* The channels t holds: its format's, less any it has not drawn. */
	u32 channels = gs_util_channel_mask(t->m_TEX0.PSM) &
		((t->m_valid_rgb ? 0x7u : 0u) | ((t->m_valid_alpha_low || t->m_valid_alpha_high) ? 0x8u : 0u));
	int type;
	size_t i;

	for (i = 0; i < t->m_dirty.size() && channels; i++)
	{
		const GSDirtyRect& dr = t->m_dirty[i];
		if (!dr.GetDirtyRect(t->m_TEX0, false).rintersect(in_t).rempty())
			channels &= ~dr.rgba._u32;
	}
	if (!channels)
		return 0;

	for (type = 0; type < 2 && channels; type++)
	{
		FastListIterator<RefTarget*> it = m_dst[type].begin();
		const FastListIterator<RefTarget*> end = m_dst[type].end();
		for (; it != end; ++it)
		{
			RefTarget* o = *it;
			if (o != t && o->m_last_draw > t->m_last_draw && o->Overlaps(page_bp, 1, t->m_TEX0.PSM, page_rect))
			{
				/* The channels the later target holds: its format's, less
				 * any it has not written (a draw with its alpha masked). */
				channels &= ~(gs_util_channel_mask(o->m_TEX0.PSM) &
					((o->m_valid_rgb ? 0x7u : 0u) | ((o->m_valid_alpha_low || o->m_valid_alpha_high) ? 0x8u : 0u)));
				if (!channels)
					return 0;
			}
		}
	}

	{
		const u32 page = (page_bp >> 5) & (GS_MAX_PAGES - 1);
		u32 c;
		for (c = 0; c < 4; c++)
		{
			if (!(channels & (1u << c)))
				continue;
			if (d->page_draw[c][page] > t->m_last_draw || m_page_read_draw[c][page] > t->m_last_draw)
				channels &= ~(1u << c);
			else
				d->page_draw[c][page] = t->m_last_draw;
		}
	}
	return channels;
}

GSVector2i RefTC::GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand)
{
	TargetHeightElem search = {};
	search.bp = bp;
	search.fbw = fbw;
	search.psm = psm;
	search.width = min_width;
	search.height = min_height;

	for (auto it = m_target_heights.begin(); it != m_target_heights.end(); ++it)
	{
		TargetHeightElem& elem = const_cast<TargetHeightElem&>(*it);
		if (elem.bits == search.bits)
		{
			if (can_expand)
			{
				elem.width = pcsx2_max_i(elem.width, min_width);
				elem.height = pcsx2_max_i(elem.height, min_height);
			}

			m_target_heights.MoveFront(it.Index());
			elem.age = 0;
			return GSVector2i(elem.width, elem.height);
		}
	}

	m_target_heights.push_front(search);
	return GSVector2i(min_width, min_height);
}

bool RefTC::HasTargetInHeightCache(u32 bp, u32 fbw, u32 psm, u32 max_age, bool move_front)
{
	TargetHeightElem search = {};
	search.bp = bp;
	search.fbw = fbw;
	search.psm = psm;

	for (auto it = m_target_heights.begin(); it != m_target_heights.end(); ++it)
	{
		TargetHeightElem& elem = const_cast<TargetHeightElem&>(*it);
		if (elem.bits == search.bits)
		{
			if (elem.age > max_age)
				return false;

			if (move_front)
				m_target_heights.MoveFront(it.Index());

			return true;
		}
	}

	return false;
}

u32 RefTC::ConvertDepthToColor(float d, ShaderConvert convert)
{
	/* d is a normalised depth read back from a target, so d * 2^32 reaches
	 * exactly 2^32 at the far plane -- one past UINT32_MAX. Converting that
	 * with a plain cast is undefined, and the two hosts land at opposite
	 * ends of the range: 0 on x86 and UINT32_MAX on aarch64, so the usual
	 * far-plane clear came out black on one and white on the other. */
	const float mult = exp2f(g_ref_clip_control ? 32.0f : 24.0f);
	switch (convert)
	{
		case ShaderConvert::FLOAT16_TO_RGB5A1:
		{
			const u32 cc = f32_to_u32_sat(d * mult);

			// Truely awful.
			const GSVector4i vcc = GSVector4i(
				GSVector4(GSVector4i(cc & 0x1Fu, (cc >> 5) & 0x1Fu, (cc >> 10) & 0x1Fu, (cc >> 15) & 0x01u)) *
				GSVector4::cxpr(255.0f / 31.0f));
			return (vcc.r | (vcc.g << 8) | (vcc.b << 16) | (vcc.a << 24));
		}

		case ShaderConvert::FLOAT32_TO_RGBA8:
		default:
			break;
	}
	return f32_to_u32_sat(d * mult);
}

/* (IncAge's part for the sizes) */
void RefTC::AgeHeights()
{
	static constexpr int max_size_age = 120;
	for (auto it = m_target_heights.begin(); it != m_target_heights.end();)
	{
		TargetHeightElem& elem = const_cast<TargetHeightElem&>(*it);
		if (elem.age >= max_size_age)
			it = m_target_heights.erase(it);
		else
		{
			elem.age++;
			++it;
		}
	}
}
