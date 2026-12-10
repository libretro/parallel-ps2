/* SPDX-License-Identifier: LGPL-3.0+ */
/* The texture cache's source lookups and lifetime as they were in C++
 * (GSTextureCache.cpp before GSTCSources.c), names changed to the test's. */
#include "reference.h"
#include <libretro.h>

extern "C" retro_log_printf_t log_cb;

static RefSource* FindSourceInMap(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA,
	const gs_psm_attr& psm_s, const u32* clut, const void* gpu_clut, const GSVector2i& compare_lod,
	const GSTCSourceRegion& region, u32 fixed_tex0, FastList<RefSource*>& map)
{
	for (auto i = map.begin(); i != map.end(); ++i)
	{
		RefSource* s = *i;

		if (((TEX0.U32[0] ^ s->m_TEX0.U32[0]) | ((TEX0.U32[1] ^ s->m_TEX0.U32[1]) & 3)) != 0) // TBP0 TBW PSM TW TH
			continue;

		// Target are converted (AEM & palette) on the fly by the GPU. They don't need extra check
		if (!s->m_target)
		{
			if (psm_s.pal > 0)
			{
				// If we're doing GPU CLUT, we don't want to use the CPU-converted version.
				if (gpu_clut && !s->m_palette)
					continue;

				// We request a palette texture (psm_s.pal). If the texture was
				// converted by the CPU (!s->m_palette), we need to ensure
				// palette content is the same.
				if (!s->m_palette && !s->ClutMatch(clut, psm_s.pal))
					continue;
			}
			else
			{
				// We request a 24/16 bit RGBA texture. Alpha expansion was done by
				// the CPU.  We need to check that TEXA is identical
				if (psm_s.fmt > 0 && s->m_TEXA.U64 != TEXA.U64)
					continue;
			}

			// When fixed tex0 is used, we must find a matching region texture. The base likely
			// doesn't contain to the correct region. Bit cheeky here, avoid a logical or by
			// adding the invalid tex0 bit in.
			if (((s->m_region.bits | fixed_tex0) != 0) && s->m_region.bits != region.bits)
				continue;

			// Same base mip texture, but we need to check that MXL was the same as well.
			// When mipmapping is off, this will be 0,0 vs 0,0.
			if (s->m_lod != compare_lod)
				continue;
		}

		map.MoveFront(i.Index());
		return s;
	}

	return nullptr;
}

RefSource* RefTC::LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha, bool palette)
{
	if (g_ref_no_depth)
		return nullptr;

	const GSTCSourceRegion region = GSTCSourceRegion::Create(TEX0, CLAMP);
	const gs_psm_attr& psm_s = gs_psm[TEX0.PSM];
	// Yes, this can get called with color PSMs that have palettes
	const u32* const clut = g_ref_clut;
	const void* const gpu_clut = (psm_s.pal > 0) ? g_ref_gpu_clut : nullptr;
	RefSource* src = FindSourceInMap(TEX0, TEXA, psm_s, clut, gpu_clut, GSVector2i(0, 0), region,
		region.IsFixedTEX0(TEX0), m_src.Map(TEX0.TBP0 >> 5));
	if (src)
	{
		src->Update(r);
		return src;
	}

	RefTarget* dst = nullptr;

	// Check only current frame, I guess it is only used as a postprocessing effect
	const u32 bp = TEX0.TBP0;
	const u32 psm = TEX0.PSM;
	bool inside_target = false;
	GSVector4i target_rc(r);

	for (RefTarget* t : m_dst[DepthStencil])
	{
		if (!t->m_used || (!t->m_dirty.empty() && !is_depth))
			continue;

		if (GSUtil::HasSharedBits(bp, psm, t->m_TEX0.TBP0, t->m_TEX0.PSM))
		{
			if (t->m_age == 0)
			{
				// Perfect Match
				dst = t;
				inside_target = false;
				break;
			}
			else if (t->m_age == 1)
			{
				// Better than nothing (Full Spectrum Warrior)
				dst = t;
				inside_target = false;
			}
		}
		else if (!dst && bp >= t->m_TEX0.TBP0 && bp < t->m_end_block)
		{
			const GSVector2i page_size = gs_psm[t->m_TEX0.PSM].pgs;
			const bool can_translate = CanTranslate(bp, TEX0.TBW, psm, r, t->m_TEX0.TBP0, t->m_TEX0.PSM, t->m_TEX0.TBW);
			const bool swizzle_match = psm_s.depth == gs_psm[t->m_TEX0.PSM].depth;
			GSVector4i new_rect = r;

			if (linear)
			{
				new_rect.z -= 1;
				new_rect.w -= 1;
			}

			if (can_translate)
			{
				if (swizzle_match)
				{
					target_rc = TranslateAlignedRectByPage(t, bp, psm, TEX0.TBW, new_rect);
				}
				else
				{
					// If it's not page aligned, grab the whole pages it covers, to be safe.
					if (psm_s.bpp != gs_psm[t->m_TEX0.PSM].bpp)
					{
						const GSVector2i dst_page_size = psm_s.pgs;
						target_rc = GSVector4i(target_rc.x / page_size.x, target_rc.y / page_size.y,
							(target_rc.z + (page_size.x - 1)) / page_size.x,
							(target_rc.w + (page_size.y - 1)) / page_size.y);
						target_rc = GSVector4i(target_rc.x * dst_page_size.x, target_rc.y * dst_page_size.y,
							target_rc.z * dst_page_size.x, target_rc.w * dst_page_size.y);
					}
					else
					{
						target_rc.x &= ~(page_size.x - 1);
						target_rc.y &= ~(page_size.y - 1);
						target_rc.z = (new_rect.z + (page_size.x - 1)) & ~(page_size.x - 1);
						target_rc.w = (new_rect.w + (page_size.y - 1)) & ~(page_size.y - 1);
					}
					target_rc = TranslateAlignedRectByPage(t, bp & ~((1 << 5) - 1), psm, TEX0.TBW, target_rc);
				}

				if (!target_rc.rempty())
				{
					dst = t;
					inside_target = true;
				}
			}
			if (linear)
			{
				new_rect.z += 1;
				new_rect.w += 1;
			}
		}
	}

	if (dst && psm_s.trbpp != 24 && !dst->HasValidAlpha())
	{
		for (RefTarget* t : m_dst[RenderTarget])
		{
			if (t->m_age <= 1 && t->m_TEX0.TBP0 == bp && t->m_TEX0.TBW == TEX0.TBW && t->HasValidAlpha())
			{
				// Have to update here, because this is a source, it won't Update().
				if (FullRectDirty(t, 0x7))
					t->Update();
				else if (!t->m_valid_rgb || dst->m_unscaled_size != t->m_unscaled_size)
				{
					if (dst->m_unscaled_size != t->m_unscaled_size)
					{
						t->ResizeTexture(t->m_unscaled_size.x, t->m_unscaled_size.y);
						t->m_valid = dst->m_valid;
					}

					CopyRGBFromDepthToColor(t, dst);
				}

				dst = t;

				if (GSUtil::GetChannelMask(TEX0.PSM) & 0x8)
					t->UnscaleRTAlpha();

				inside_target = false;
				break;
			}
		}
	}

	if (!dst && is_depth)
	{
		// Retry on the render target (Silent Hill 4)
		for (RefTarget* t : m_dst[RenderTarget])
		{
			// FIXME: do I need to allow m_age == 1 as a potential match (as DepthStencil) ???
			if (t->m_age <= 1 && t->m_used && t->m_dirty.empty() && GSUtil::HasSharedBits(bp, psm, t->m_TEX0.TBP0, t->m_TEX0.PSM))
			{
				dst = t;
				inside_target = false;
				break;
			}
		}
	}

	if (dst)
	{
		// Create a shared texture source
		src = NewSource(TEX0, TEXA);
		if (!src)
			return nullptr;
		src->m_texture = dst->m_texture;
		src->m_scale = dst->m_scale;
		src->m_unscaled_size = dst->m_unscaled_size;
		src->m_shared_texture = true;
		src->m_target = true; // So renderer can check if a conversion is required
		src->m_target_direct = true;
		src->m_from_target = reinterpret_cast<GSTCTarget*>(static_cast<gs_tc_target*>(dst)); // avoid complex condition on the renderer
		src->m_from_target_TEX0 = dst->m_TEX0;
		src->m_32_bits_fmt = dst->m_32_bits_fmt;
		src->m_valid_rect = dst->m_valid;
		src->m_end_block = dst->m_end_block;

		if (inside_target)
		{
			// Need to set it up as a region target.
			src->m_region.SetX(target_rc.x, target_rc.z);
			src->m_region.SetY(target_rc.y, target_rc.w);
		}

		if (RefFrameOrZ(dst->m_TEX0.TBP0))
		{
			m_temporary_source = src;
		}
		else
		{
			src->SetPages();
			m_src.Add(src, TEX0);
		}

		if (palette)
		{
			AttachPaletteToSource(src, psm_s.pal, true, true);
		}
	}
	else
	{
		// This is a bit of a worry, since it could load junk from local memory... but it's better than skipping the draw.
		return is_depth ? LookupSource(false, TEX0, TEXA, CLAMP, r, nullptr, possible_shuffle, linear, frame_fbp, req_color, req_alpha) : nullptr;
	}

	return src;
}

void RefSource::Init(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA)
{
	/* Zero all but the page bits and the map positions, which are 3 KB
	 * the source clears or fills before it reads them. */
	gs_tc_source* const s = this;
	memset(static_cast<void*>(s), 0, offsetof(gs_tc_source, m_valid));
	memset(reinterpret_cast<u8*>(s) + offsetof(gs_tc_source, m_valid_init), 0,
		offsetof(gs_tc_source, m_erase_it) - offsetof(gs_tc_source, m_valid_init));
	m_surface_index = 0;
	m_end_block = GS_TC_MAX_BP;
	m_alive = ALIVE;
	m_alpha_minmax.max = 255u;
	m_TEX0 = TEX0;
	m_base_block = m_TEX0.TBP0;
	m_block_shift = 14;
	m_TEXA = TEXA;
}

void RefSource::Destroy()
{
	/* Before any free: is this still a RefSource? A destructor running on
	 * one that has already been destroyed - the same pointer freed twice,
	 * which a stale m_temporary_source would do - reads a cleared marker.
	 * One whose marker is neither ALIVE nor zero was overwritten by
	 * something else, which is a different bug with a different fix.
	 * Either way, say so and free nothing: leaking is recoverable and
	 * corrupting the heap is not. */
	if (m_alive != ALIVE)
	{
		/* Once. This fired thousands of times a second on one address and
		 * the log was the lockup as much as anything else was. */
		static bool said = false;
		if (!said)
		{
			said = true;
			log_cb(RETRO_LOG_ERROR,
				"GS: destroying a source that is %s (marker 0x%08x, source %p). "
				"Nothing freed; this is said once.\n",
				(m_alive == 0) ? "already destroyed" : "not a source at all",
				m_alive, (void*)this);
		}
		return;
	}
	m_alive = 0;

	gs_page2tile_map_put(m_p2t);
	m_p2t = nullptr;

	/* The reference taken in AttachPaletteToSource. The palette itself
	 * belongs to the map. */
	if (m_palette_obj)
	{
		gs_tc_palette_release(m_palette_obj);
		m_palette_obj = nullptr;
	}

	// Shared textures are pointers copy. Therefore no allocation
	// to recycle.
	if (!m_shared_texture && !m_from_hash_cache && m_texture)
	{
		g_ref_source_memory -= RefMemUsage(m_texture);
		RefRecycle(m_texture);
	}
}
