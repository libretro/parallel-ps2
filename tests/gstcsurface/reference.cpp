/* SPDX-License-Identifier: LGPL-3.0+ */
/* The old bodies, verbatim but for where they read the psm tables and
 * block numbers: the same C functions GSLocalMemory and GSOffset called
 * (reference.h). */
#include "reference.h"

namespace
{
struct RefOffset
{
	gs_offset o;
	RefOffset(u32 bp, u32 bw, u32 psm) : o(gs_offset_make(&gs_psm[psm].info, bp, bw, psm)) {}
	u32 bnNoWrap(int x, int y) const { return gs_offset_bn_nowrap(&o, x, y); }
};
}

bool RefTarget::Inside(u32 bp, u32 bw, u32 psm, const GSVector4i& rect)
{
	// Valid only for color formats.
	const RefOffset off(bp, bw, psm);

	// The two corners are the blocks holding the rectangle's first and last
	// pixels, not the lowest and highest blocks it covers: inside a page the
	// swizzle scatters, so for a Z format the top-left corner of a page is
	// block 24 and the bottom-right is block 7. Taken raw they describe a
	// range narrower than the rectangle occupies, and this function answers
	// yes to a range that fits -- so it claimed a rectangle was held by a
	// surface that holds only part of it, and both callers answer a yes by
	// reading the surface: one as a depth texture, one as the frame to show.
	//
	// Widen each corner to its whole page. That is enough, and provably so:
	// the first pixel is in the lowest page the rectangle touches and the
	// last is in the highest, so the pages between those bounds contain
	// every block it covers. It can only make this function answer no more
	// often, which costs an allocation rather than wrong pixels.
	constexpr u32 page_mask = (1 << 5) - 1;
	const u32 start_block = off.bnNoWrap(rect.x, rect.y) & ~page_mask;
	const u32 end_block = off.bnNoWrap(rect.z - 1, rect.w - 1) | page_mask;
	return start_block >= m_TEX0.TBP0 && end_block <= UnwrappedEndBlock();
}

bool RefTarget::Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& rect)
{
	const RefOffset off(bp, bw, psm);

	// Computing the end block from the bottom-right pixel will not be correct for Z formats,
	// as the block swizzle is not sequential.
	u32 end_block = off.bnNoWrap(rect.z - 1, rect.w - 1);
	u32 start_block = off.bnNoWrap(rect.x, rect.y);

	// So, if the rectangle we're checking is page-aligned, round the block number up to the end of the page.
	const GSVector2i page_size(gs_psm[psm].pgs.x, gs_psm[psm].pgs.y);
	if ((rect.z & (page_size.x - 1)) == 0 && (rect.w & (page_size.y - 1)) == 0)
	{
		constexpr u32 page_mask = (1 << 5) - 1;
		end_block = (((end_block + page_mask) & ~page_mask)) - 1;

		// And the same at the other end. A rectangle that covers whole pages
		// covers every block of them, so the range is those pages entire --
		// which is what rounding the end up says, and the start needs saying
		// too. For a colour format this changes nothing, the swizzle putting
		// block 0 at the top-left corner already; for a Z format the top-left
		// corner of a page is block 24, so without it the range began three
		// quarters of the way through the first page and a write to the
		// blocks before that reported as missing a surface it had hit.
		// Rounding a start down only ever widens a range, so it cannot turn
		// a hit into a miss.
		start_block &= ~page_mask;
	}
	// Due to block ordering, end can be below start in a page, so if it's within a page, swap them.
	else if (end_block < start_block && ((start_block - end_block) < (1 << 5)))
	{
		const u32 was = start_block;
		start_block = end_block;
		end_block = was;
	}

	// Wrapping around to the beginning of memory.
	if (end_block > GS_MAX_BLOCKS && bp < m_end_block && m_end_block < m_TEX0.TBP0)
		bp += GS_MAX_BLOCKS;

	const bool overlap = CheckOverlap(m_TEX0.TBP0, UnwrappedEndBlock(), start_block, end_block);
	return overlap;
}

void RefTarget::UpdateValidChannels(u32 psm, u32 fbmsk)
{
	const gs_psm_attr& psm_s = gs_psm[psm];
	m_valid_alpha_low |= (psm_s.trbpp == 32 && (fbmsk & 0x0F000000) != 0x0F000000) || (psm_s.trbpp == 16);
	m_valid_alpha_high |= (psm_s.trbpp == 32 && (fbmsk & 0xF0000000) != 0xF0000000) || (psm_s.trbpp == 16);
	m_valid_rgb |= (psm_s.trbpp >= 24 && (fbmsk & 0x00FFFFFF) != 0x00FFFFFF) || (psm_s.trbpp == 16);
}

bool RefTarget::HasValidBitsForFormat(u32 psm, bool req_color, bool req_alpha)
{
	// Grab validities..
	bool alpha_valid = false;
	bool color_valid = false;

	switch (psm)
	{
		case PSMT4:
			return (m_valid_rgb && m_valid_alpha_low && m_valid_alpha_high);
		case PSMT8H:
			return m_valid_alpha_low || m_valid_alpha_high;
		case PSMT4HL:
			return m_valid_alpha_low;
		case PSMT4HH:
			return m_valid_alpha_high;
		case PSMT8: // Down here because of channel shuffles.
		default:
			alpha_valid = m_valid_alpha_low || m_valid_alpha_high;
			color_valid = m_valid_rgb;

			if (req_alpha && !alpha_valid && color_valid && (m_TEX0.PSM & 0xF) <= PSMCT24 && (psm & 0xF) == PSMCT32)
			{

				RGBAMask mask;
				mask._u32 = 0x8;
				m_TEX0.PSM &= ~PSMCT24;

				if (!(m_dirty.GetDirtyChannels() & 0x8))
					AddDirtyRectTarget(this, m_valid, m_TEX0.PSM, m_TEX0.TBW, mask);

				alpha_valid = true; // This is going to get resolved going forward.
			}
			break;
	}

	return (!req_color || color_valid) && (!req_alpha || alpha_valid);
}

void RefTarget::ResizeDrawn(const GSVector4i& rect)
{
	m_drawn_since_read = m_drawn_since_read.rintersect(rect);
}

void RefTarget::UpdateDrawn(const GSVector4i& rect, bool can_update_size)
{
	if (m_drawn_since_read.rempty())
	{
		m_drawn_since_read = rect.rintersect(m_valid);
	}
	else if (can_update_size)
	{
		m_drawn_since_read = m_drawn_since_read.runion(rect);
	}
}

void RefTarget::ResizeValidity(const GSVector4i& rect)
{
	if (!m_valid.eq(GSVector4i::zero()))
	{
		m_valid = m_valid.rintersect(rect);
		m_drawn_since_read = m_drawn_since_read.rintersect(rect);
		m_end_block = gs_psm_end_block(m_TEX0.TBP0, m_TEX0.TBW, m_TEX0.PSM, m_valid.z, m_valid.w);
	}
}

void RefTarget::UpdateValidity(const GSVector4i& rect, bool can_resize)
{
	if (m_valid.eq(GSVector4i::zero()))
	{
		m_valid = rect;

		m_end_block = gs_psm_end_block(m_TEX0.TBP0, m_TEX0.TBW, m_TEX0.PSM, m_valid.z, m_valid.w);
	}
	else if (can_resize)
	{
		m_valid = m_valid.runion(rect);

		m_end_block = gs_psm_end_block(m_TEX0.TBP0, m_TEX0.TBW, m_TEX0.PSM, m_valid.z, m_valid.w);
	}
}

void RefTarget::AddDirtyRectTarget(RefTarget* target, GSVector4i rect, u32 psm, u32 bw, RGBAMask rgba)
{
	bool skipdirty = false;
	bool canskip = true;

	if (rect.rempty())
		return;

	size_t n = target->m_dirty.size();
	while (n > 0)
	{
		GSDirtyRect& it = target->m_dirty[--n];
		if (it.bw == bw && it.psm == psm && it.rgba._u32 == rgba._u32)
		{
			if (it.r.rintersect(rect).eq(rect) && canskip)
			{
				skipdirty = true;
				break;
			}
			const GSVector4i new_dirty_rect = rect.rintersect(target->m_valid);
			const GSVector4i existing_dirty_rect = it.r.rintersect(target->m_valid);
			const int dirty_overlap_top = (existing_dirty_rect.wwww().gt32(new_dirty_rect.yyyy()) | existing_dirty_rect.wwww().eq32(new_dirty_rect.yyyy())).mask() & existing_dirty_rect.yyyy().lt32(new_dirty_rect.yyyy()).mask();
			const int dirty_overlap_bottom = (existing_dirty_rect.yyyy().lt32(new_dirty_rect.wwww()) | existing_dirty_rect.yyyy().eq32(new_dirty_rect.wwww())).mask() & existing_dirty_rect.wwww().gt32(new_dirty_rect.wwww()).mask();
			const int dirty_overlap_left = (existing_dirty_rect.zzzz().gt32(new_dirty_rect.xxxx()) | existing_dirty_rect.zzzz().eq32(new_dirty_rect.xxxx())).mask() & existing_dirty_rect.xxxx().lt32(new_dirty_rect.xxxx()).mask();
			const int dirty_overlap_right = (existing_dirty_rect.xxxx().lt32(new_dirty_rect.zzzz()) | existing_dirty_rect.xxxx().eq32(new_dirty_rect.zzzz())).mask() & existing_dirty_rect.zzzz().gt32(new_dirty_rect.zzzz()).mask();
			// Edges lined up so just expand the dirty rect
			if ((existing_dirty_rect.xzxz().eq(new_dirty_rect.xzxz()) && (dirty_overlap_top == 0xFFFF || dirty_overlap_bottom == 0xFFFF)) ||
				(existing_dirty_rect.ywyw().eq(new_dirty_rect.ywyw()) && (dirty_overlap_left == 0xFFFF || dirty_overlap_right == 0xFFFF)) ||
				existing_dirty_rect.rintersect(new_dirty_rect).eq(existing_dirty_rect)) // If the new rect completely envelops the old one.
			{
				rect = rect.runion(it.r);
				target->m_dirty.erase(n);
				canskip = false;
				continue;
			}
		}
	}

	if (!skipdirty)
	{
		target->m_dirty.push_back(GSDirtyRect(rect, psm, bw, rgba));

		if (!target->m_drawn_since_read.rempty())
		{
			// If we're covering the drawn area, clear it, in case of readback.
			if (target->m_dirty[0].rgba._u32 == gs_util_channel_mask(target->m_TEX0.PSM) && target->m_drawn_since_read.rintersect(target->m_dirty.GetTotalRect(target->m_TEX0, target->m_unscaled_size)).eq(target->m_drawn_since_read))
			{
				// Probably not completely covered and is still relevant, so don't wipe it.
				if (target->m_dirty.size() > 1 && target->m_age == 0)
					return;

				target->m_drawn_since_read = GSVector4i::zero();
			}
		}
	}
}
