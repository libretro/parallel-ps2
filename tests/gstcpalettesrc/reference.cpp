/* SPDX-License-Identifier: LGPL-3.0+ */
/* Where a source's palette came from, as the texture cache had it in
 * C++, kept as it was but for the names the test gives what it reaches. */
#include "reference.h"

float RefTC::NativeSample(const RefTarget* t)
{
	const bool shifted = g_ref_hpo == GS_HPO_NATIVE ||
		(g_ref_hpo == GS_HPO_NORMAL && t->m_half_pixel_shift);
	return (t->m_scale != 1.0f && shifted) ? t->m_scale * 0.5f : 0.5f;
}

GSTexture* RefTC::LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size)
{
	// The palette is read from the target holding its blocks: one starting at
	// CBP first, then one containing it. The target must hold the palette's
	// area (its valid rect) with nothing the EE wrote since (its dirty rects),
	// and have drawn some of it since local memory last took its data: where
	// it did not, local memory holds the palette exactly and the target only
	// an upscaled copy, so the CPU palette stands.
	for (int pass = 0; pass < 2; pass++)
	{
		for (auto t : m_rts)
		{
			if (!t->m_used)
				continue;

			GSVector2i this_offset;
			if (pass == 0)
			{
				if (t->m_TEX0.TBP0 != CBP || t->m_TEX0.PSM != CPSM || (CBW != 0 && t->m_TEX0.TBW != CBW))
					continue;

				this_offset.x = 0;
				this_offset.y = 0;
			}
			else
			{
				// Read through the target's texture, the palette has to be laid
				// out as the target is. A target running past the end of memory
				// wraps, its end block below its base, so the palette is in it
				// up to its unwrapped end.
				if (!(t->m_TEX0.TBP0 < CBP && t->UnwrappedEndBlock() >= CBP) || !gs_util_has_same_swizzle_bits(CPSM, t->m_TEX0.PSM))
					continue;

				// The palette starts at its first block: that block's page on
				// the target's page grid, its place in the page by its number.
				// Its blocks must be the ones covering the palette's area there,
				// one after another, or the GPU copy would read other memory.
				const gs_psm_attr& info = gs_psm[t->m_TEX0.PSM];
				const u32 rel = CBP - t->m_TEX0.TBP0;
				const u32 page = rel >> 5;
				const u32 tbw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
				int px = -1, py = 0;
				for (int y = 0; y < info.pgs.y && px < 0; y += info.bs.y)
				{
					for (int x = 0; x < info.pgs.x; x += info.bs.x)
					{
						if ((gs_swizzle_bn(&info.info, x, y, 0, 1) & 31) == (rel & 31))
						{
							px = x;
							py = y;
							break;
						}
					}
				}
				if (px < 0 || px + size.x > info.pgs.x || py + size.y > info.pgs.y)
					continue;

				const u32 nblocks = static_cast<u32>(((size.x + info.bs.x - 1) / info.bs.x) * ((size.y + info.bs.y - 1) / info.bs.y));
				bool consecutive = true;
				for (int y = py; y < py + size.y && consecutive; y += info.bs.y)
				{
					for (int x = px; x < px + size.x; x += info.bs.x)
					{
						const u32 blk = gs_swizzle_bn(&info.info, x, y, 0, 1) & 31;
						if (blk < (rel & 31) || blk >= (rel & 31) + nblocks)
						{
							consecutive = false;
							break;
						}
					}
				}
				if (!consecutive)
					continue;

				this_offset.x = static_cast<int>(page % tbw) * info.pgs.x + px;
				this_offset.y = static_cast<int>(page / tbw) * info.pgs.y + py;
			}

			const GSVector4i clut_rc(this_offset.x, this_offset.y, this_offset.x + size.x, this_offset.y + size.y);
			if (!t->m_valid.rintersect(clut_rc).eq(clut_rc) || t->m_drawn_since_read.rintersect(clut_rc).rempty())
				continue;

			bool is_dirty = false;
			for (GSDirtyRect& dirty : t->m_dirty)
			{
				if (!dirty.GetDirtyRect(t->m_TEX0, false).rintersect(clut_rc).rempty())
				{
					is_dirty = true;
					break;
				}
			}
			if (is_dirty)
				continue;

			offset = this_offset;
			*scale = t->m_scale;
			*sample = NativeSample(t);

			t->UnscaleRTAlpha();

			return t->m_texture;
		}
	}

	return nullptr;
}

void RefTC::AttachPaletteToSource(RefSource* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax)
{
	if (s->m_palette_obj)
		gs_tc_palette_release(s->m_palette_obj);
	s->m_palette_obj = gs_tc_palette_map_lookup(&m_palette_map, g_ref_clut, pal, need_gs_texture);
	s->m_palette = need_gs_texture ? s->m_palette_obj->m_tex_palette : nullptr;
	if (update_alpha_minmax)
	{
		s->m_alpha_minmax = s->m_palette_obj->m_alpha_minmax;
		s->m_valid_alpha_minmax = true;

		// Pretty unlikely, but if we know the RT's alpha, we can reduce the range of the palette to only the alpha's RT range.
		if (s->m_TEX0.PSM == PSMT8H && s->m_from_target && RefFrom(s)->HasValidAlpha())
			s->m_alpha_minmax = gs_tc_palette_alpha_range(s->m_palette_obj, static_cast<u8>(RefFrom(s)->m_alpha_min), static_cast<u8>(RefFrom(s)->m_alpha_max));
	}
}

void RefTC::AttachPaletteToSource(RefSource* s, GSTexture* gpu_clut)
{
	if (s->m_palette_obj)
		gs_tc_palette_release(s->m_palette_obj);
	s->m_palette_obj = nullptr;
	s->m_palette = gpu_clut;

	// Unknown.
	s->m_valid_alpha_minmax = false;
	s->m_alpha_minmax.min = 0;
	s->m_alpha_minmax.max = 255;
}
