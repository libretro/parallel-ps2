/* SPDX-License-Identifier: LGPL-3.0+ */
/* The texture cache's source lookup as it was in C++ (GSTextureCache.cpp
 * before GSTCSourceLookup.c), names changed to the test's. */
#include "reference.h"

RefSource* RefTC::LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha)
{
	const gs_psm_attr& psm_s = gs_psm[TEX0.PSM];
	//const gs_psm_attr& cpsm = psm.pal > 0 ? gs_psm[TEX0.CPSM] : psm;

	const u32* const clut = g_ref_clut;
	const void* const gpu_clut = (psm_s.pal > 0) ? g_ref_gpu_clut : nullptr;

	const GSTCSourceRegion region = GSTCSourceRegion::Create(TEX0, CLAMP);

	// Prevent everything going to rubbish if a game somehow sends a TW/TH above 10, and region isn't being used.
	if ((TEX0.TW > 10 && !region.HasX()) || (TEX0.TH > 10 && !region.HasY()))
		return nullptr;

	const GSVector2i compare_lod(lod ? *lod : GSVector2i(0, 0));
	RefSource* src = nullptr;

	// Region textures might be placed in a different page, so check that first.
	const u32 lookup_page = TEX0.TBP0 >> 5;
	const bool is_fixed_tex0 = region.IsFixedTEX0(1 << TEX0.TW, 1 << TEX0.TH);
	if (region.GetMinX() != 0 || region.GetMinY() != 0)
	{
		const GSOffset offset(psm_s.info, TEX0.TBP0, TEX0.TBW, TEX0.PSM);
		const u32 region_page = offset.bn(region.GetMinX(), region.GetMinY()) >> 5;
		if (lookup_page != region_page)
			src = static_cast<RefSource*>(gs_tc_find_source(&m_src.m.map[region_page], &TEX0, &TEXA, clut, gpu_clut, compare_lod.v, region, is_fixed_tex0));
	}
	if (!src)
		src = static_cast<RefSource*>(gs_tc_find_source(&m_src.m.map[lookup_page], &TEX0, &TEXA, clut, gpu_clut, compare_lod.v, region, is_fixed_tex0));

	if (src && src->m_from_target && g_ref_tex_in_rt >= GS_TEXINRT_MERGE_TARGETS && RefUnwrappedEnd(TEX0.TBP0, TEX0.TBW, TEX0.PSM, r) > RefFT(src)->m_end_block)
	{
		m_src.RemoveAt(src);
		src = nullptr;
	}

	RefTarget* dst = nullptr;
	bool half_right = false;
	int x_offset = 0;
	int y_offset = 0;
	int page_gather = 0;

#ifdef DISABLE_HW_TEXTURE_CACHE
	if (0)
#else
	/* A 4-bit read looks at the targets only where something can make the
	 * 4-bit view of one: the CPU conversion, or a device whose indexed
	 * conversion has the PSMT4 layout. */
	if (!src && (g_ref_cpu_fb || TEX0.PSM != PSMT4 || g_ref_indexed4))
#endif
	{
		const u32 bp = TEX0.TBP0;
		const u32 psm = TEX0.PSM;
		const u32 bw = TEX0.TBW;

		GSVector4i req_rect = r;

		// The read area might be offset but the start of the texture is at the beginning of the space.
		req_rect.x = region.HasX() ? region.GetMinX() : 0;
		req_rect.y = region.HasY() ? region.GetMinY() : 0;

		GSVector4i block_boundary_rect = req_rect;
		// Round up to the nearst block boundary for lookup to avoid problems due to bilinear and inclusive rects.
		block_boundary_rect.z = pcsx2_max_i(req_rect.x + 1, (block_boundary_rect.z + (psm_s.bs.x - 2)) & ~(psm_s.bs.x - 1));
		block_boundary_rect.w = pcsx2_max_i(req_rect.y + 1, (block_boundary_rect.w + (psm_s.bs.y - 2)) & ~(psm_s.bs.y - 1));

		// Arc the Lad finds the wrong surface here when looking for a depth stencil.
		// Since we're currently not caching depth stencils (check ToDo in CreateSource) we should not look for it here.

		// (Simply not doing this code at all makes a lot of previsouly missing stuff show (but breaks pretty much everything
		// else.)

		bool found_t = false;
		bool tex_merge_rt = false;
		auto& list = m_dst[RenderTarget];
		for (auto i = list.begin(); i != list.end(); ++i)
		{
			RefTarget* t = *i;
			// Make sure it is page aligned, otherwise things get messy with the pixel order (Tomb Raider Legend).
			if (t->m_used)
			{
				// If the BP is block offset it's unlikely to be a target, but a target can be made by a HW move, so we need to check for a match.
				// Good for Baldurs Gate Dark Alliance (HW Move), bad for Tomb Raider Legends (just offset).
				// A read based at a block inside a page of a page-aligned
				// target, kept to that page, is looked at below.
				if (((bp & (GS_BLOCKS_PER_PAGE - 1)) != (t->m_TEX0.TBP0 & (GS_BLOCKS_PER_PAGE - 1))) && (bp & (GS_BLOCKS_PER_PAGE - 1)) &&
					!((t->m_TEX0.TBP0 & (GS_BLOCKS_PER_PAGE - 1)) == 0 && psm == t->m_TEX0.PSM && gs_psm[psm].bpp == 32 &&
						!possible_shuffle && req_rect.x >= 0 && req_rect.y >= 0 &&
						req_rect.z <= gs_psm[psm].pgs.x && req_rect.w <= gs_psm[psm].pgs.y))
					continue;

				/* Without the CPU conversion, a 4-bit read only looks at a
				 * target the GPU conversion can read: a 32-bit one holding
				 * the texture's first page. Any other is left as it was
				 * before 4-bit reads looked at targets at all. */
				if (psm == PSMT4 && !g_ref_cpu_fb &&
					(gs_psm[t->m_TEX0.PSM].bpp != 32 || bp < t->m_TEX0.TBP0 || bp >= t->UnwrappedEndBlock() ||
						((bp - t->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1))))
					continue;

				const bool overlaps = t->Overlaps(bp, bw, psm, block_boundary_rect);

				// Try to make sure the target has available what we need, be careful of self referencing frames with font in the alpha.
				// Also is we have already found a target which we had to offset in to by using a region or exact address,
				// it's probable that's more correct than being inside (Tomb Raider Legends + Project Snowblind)
				if (!overlaps || (found_t && dst->m_TEX0.TBP0 >= bp && (gs_state_n - dst->m_last_draw) < (gs_state_n - t->m_last_draw)))
					continue;

				const bool width_match = (pcsx2_max_i(64U, bw * 64U) >> gs_psm[psm].info.page_shift_x) ==
										 (pcsx2_max_i(64U, t->m_TEX0.TBW * 64U) >> gs_psm[t->m_TEX0.PSM].info.page_shift_x);

				if (bp == t->m_TEX0.TBP0 && !t->m_dirty.empty() && GSUtil::GetChannelMask(psm) == GSUtil::GetChannelMask(t->m_TEX0.PSM) && g_ref_renderer.DrawTransferCount() > 0)
				{
					bool can_use = true;

					if (!possible_shuffle && !(gs_psm[TEX0.PSM].bpp == 16 && gs_psm[t->m_TEX0.PSM].bpp == 32) && !width_match && t->m_dirty.size() >= 1 && !t->m_dirty.GetTotalRect(t->m_TEX0, t->m_unscaled_size).eq(t->m_valid))
					{
						const gs_upload_queue* const transfers = g_ref_renderer.DrawTransfers();
						const int start_draw = g_ref_renderer.LastDrawTransfer().draw;

						for (u32 n = g_ref_renderer.DrawTransferCount(); n-- > 0;)
						{
							const gs_upload_queue* const iter = &transfers[n];
							if (TEX0.TBP0 == iter->blit.DBP && GSUtil::HasCompatibleBits(iter->blit.DPSM, TEX0.PSM) && req_rect.rintersect(iter->rect).eq(req_rect))
							{
								can_use = false;
								break;
							}

							// Give up after checking recent draws
							if (start_draw - iter->draw > 0)
								break;
						}
					}

					if (!can_use)
					{
						InvalidateSourcesFromTarget(t);
						i = list.erase(i);
						RefDelete(t);
						continue;
					}
				}

				// Typical bug (MGS3 blue cloud):
				// 1/ RT used as 32 bits => alpha channel written
				// 2/ RT used as 24 bits => no update of alpha channel
				// 3/ Lookup of texture that used alpha channel as index, HasSharedBits will return false
				//    because of the previous draw call format
				//
				// Solution: consider the RT as 32 bits if the alpha was used in the past
				// We can render to the target as C32, but mask alpha, in which case, pretend like it doesn't have any.
				const u32 t_psm = t->HasValidAlpha() ? t->m_TEX0.PSM & ~0x1 : ((t->m_TEX0.PSM == PSMCT32) ? static_cast<u32>(PSMCT24) : t->m_TEX0.PSM);
				bool rect_clean = GSUtil::HasSameSwizzleBits(psm, t_psm) || (t_psm == PSMCT32 && gs_psm[psm].bpp == 16 && possible_shuffle);
				const bool tex_overlaps = bp >= t->m_TEX0.TBP0 && bp < t->UnwrappedEndBlock();
				const bool real_fmt_match = (gs_psm[psm].trbpp == 16) == (t->m_32_bits_fmt == false);
				if (rect_clean && tex_overlaps && !t->m_dirty.empty() && width_match)
				{
					GSVector4i new_rect = req_rect;

					if (linear)
					{
						new_rect.z -= 1;
						new_rect.w -= 1;
					}

					bool partial = false;
					// If it's compatible and page aligned, then handle it this way.
					// It's quicker, and Surface Offsets can get it wrong.
					// Example doing PSMT8H to C32, BP 0x1c80, TBP 0x1d80, incoming rect 0,128 -> 128,256
					// Surface offsets translates it to 0, 128 -> 128, 128, not 0, 0 -> 128, 128.
					if (bp > t->m_TEX0.TBP0)
					{
						const GSVector2i page_size = gs_psm[t->m_TEX0.PSM].pgs;
						const bool can_translate = CanTranslate(bp, bw, psm, new_rect, t->m_TEX0.TBP0, t->m_TEX0.PSM, t->m_TEX0.TBW);
						const bool swizzle_match = gs_psm[psm].depth == gs_psm[t->m_TEX0.PSM].depth;

						if (can_translate)
						{
							if (swizzle_match)
							{
								new_rect = TranslateAlignedRectByPage(t, bp, psm, bw, new_rect);
							}
							else
							{
								// If it's not page aligned, grab the whole pages it covers, to be safe.
								if (gs_psm[psm].bpp != gs_psm[t->m_TEX0.PSM].bpp)
								{
									const GSVector2i dst_page_size = gs_psm[psm].pgs;
									new_rect = GSVector4i(new_rect.x / page_size.x, new_rect.y / page_size.y, (new_rect.z + (page_size.x - 1)) / page_size.x, (new_rect.w + (page_size.y - 1)) / page_size.y);
									new_rect = GSVector4i(new_rect.x * dst_page_size.x, new_rect.y * dst_page_size.y, new_rect.z * dst_page_size.x, new_rect.w * dst_page_size.y);
								}
								else
								{
									new_rect.x &= ~(page_size.x - 1);
									new_rect.y &= ~(page_size.y - 1);
									new_rect.z = (new_rect.z + (page_size.x - 1)) & ~(page_size.x - 1);
									new_rect.w = (new_rect.w + (page_size.y - 1)) & ~(page_size.y - 1);
								}
								new_rect = TranslateAlignedRectByPage(t, bp & ~((1 << 5) - 1), psm, bw, new_rect);
							}

							rect_clean = !new_rect.eq(GSVector4i::zero());
						}
						else
						{
							const SurfaceOffset so = SurfaceOffsetOf(bp, bw, psm, new_rect,
								t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, t->m_valid);
							if (so.is_valid)
							{
								new_rect = so.b2a_offset;
							}
						}
					}

					if (rect_clean)
					{
						for (auto& dirty : t->m_dirty)
						{
							GSVector4i dirty_rect = dirty.GetDirtyRect(t->m_TEX0, true);
							if (!dirty_rect.rintersect(new_rect).rempty())
							{
								rect_clean = false;
								partial |= !new_rect.rintersect(dirty_rect).eq(new_rect) || dirty_rect.eq(new_rect);
								break;
							}
						}
					}

					const u32 channel_mask = GSUtil::GetChannelMask(psm);
					const u32 channels = t->m_dirty.GetDirtyChannels() & channel_mask;

					// If the source is reading the rt, make sure it's big enough.
					if (!possible_shuffle && t && GSUtil::HasCompatibleBits(psm, t->m_TEX0.PSM) && real_fmt_match)
					{
						if (t->Overlaps(bp, bw, psm, new_rect))
							ResizeTarget(t, new_rect, bp, psm, bw);
					}
					// If not all channels are clean/dirty or only part of the rect is dirty, we need to update the target.
					if (((channels & channel_mask) != channel_mask || partial))
					{
						t->Update();
						rect_clean = true;
					}

					if (linear)
					{
						new_rect.z += 1;
						new_rect.w += 1;
					}
				}
				else
				{
					rect_clean = t->m_dirty.empty();
					if (!possible_shuffle && frame_fbp != t->m_TEX0.TBP0 && rect_clean && bp == t->m_TEX0.TBP0 && t && GSUtil::HasCompatibleBits(psm, t->m_TEX0.PSM) && width_match && real_fmt_match)
					{
						if (!tex_merge_rt && t->Overlaps(bp, bw, psm, req_rect))
							ResizeTarget(t, req_rect, bp, psm, bw);
					}
				}

				if (t->m_TEX0.TBP0 != frame_fbp && !possible_shuffle && bp > t->m_TEX0.TBP0 && t->Overlaps(bp, bw, psm, req_rect) && GSUtil::GetChannelMask(psm) == GSUtil::GetChannelMask(t->m_TEX0.PSM) && !width_match)
				{
					GSVector4i new_rect = req_rect;

					if (linear)
					{
						new_rect.z -= 1;
						new_rect.w -= 1;
					}

					const gs_psm_attr* src_info = &gs_psm[psm];
					const int block_offset = static_cast<int>(bp) - static_cast<int>(t->m_TEX0.TBP0);
					const int page_offset = (block_offset) >> 5;
					const int start_page = page_offset + (new_rect.x / src_info->pgs.x) + ((new_rect.y / src_info->pgs.y) * pcsx2_max_i(static_cast<int>(bw), 1));
					const int src_page_width = pcsx2_max_i(static_cast<int>((bw * 64) / src_info->pgs.x), 1);
					const int dst_page_width = pcsx2_max_i(static_cast<int>((t->m_TEX0.TBW * 64) / gs_psm[t->m_TEX0.PSM].pgs.x), 1);
					if (((start_page % dst_page_width) + src_page_width) > dst_page_width)
					{
						const u32 read_start = RefStartBlock(bp, bw, psm, new_rect);
						const u32 read_end = RefEndBlock(bp, bw, psm, new_rect);

						if (read_start > t->m_TEX0.TBP0 && read_end < t->m_end_block)
						{
							// Probably a bad overlapping target.
							InvalidateSourcesFromTarget(t);
							i = list.erase(i);
							RefDelete(t);
							continue;
						}
					}
				}

				bool overlapping_dirty = true;

				if (!rect_clean)
				{
					const u32 read_start = RefStartBlock(bp, bw, psm, block_boundary_rect);
					const u32 read_end = RefUnwrappedEnd(bp, bw, psm, block_boundary_rect);
					const GSVector4i dirty_rect = t->m_dirty.GetTotalRect(t->m_TEX0, t->m_unscaled_size);
					const u32 dirty_start = RefStartBlock(t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, dirty_rect);
					const u32 dirty_end = RefUnwrappedEnd(t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, dirty_rect);

					overlapping_dirty = read_start <= dirty_end && read_end >= dirty_start;

					if (overlapping_dirty && (psm == PSMT8 || psm == PSMT4))
						continue;
				}

				const bool t_clean = ((t->m_dirty.GetDirtyChannels() & GSUtil::GetChannelMask(psm)) == 0) || rect_clean;
				const u32 color_psm = ((psm & 0x30) == 0x30) ? (psm & ~0x30) : psm;
				const u32 tex_color_psm = ((t->m_TEX0.PSM & 0x30) == 0x30) ? (t->m_TEX0.PSM & ~0x30) : t->m_TEX0.PSM;
				const bool can_convert = (GSUtil::HasCompatibleBits(psm, t_psm) && ((bw == t->m_TEX0.TBW) || (bw <= 1 && req_rect.w <= gs_psm[psm].pgs.y))) ||
										 (possible_shuffle && ((bw == t->m_TEX0.TBW) || (bw == (t->m_TEX0.TBW * 2) || bw <= 2)) && gs_psm[t->m_TEX0.PSM].bpp == 32);

				if (t->m_was_dst_matched)
				{
					// If we don't need alpha, or the alpha is valid
					const bool indexed_format = psm_s.trbpp < 16;
					const bool alpha_ok = (!indexed_format && (!req_alpha || req_alpha == (t->m_valid_alpha_low || t->m_valid_alpha_high))) || (indexed_format && (t->m_valid_alpha_low || t->m_valid_alpha_high));
					if (((!indexed_format && req_color) || (psm == PSMT8 || psm == PSMT4)) && alpha_ok && !t->m_valid_rgb)
					{
						for (RefTarget* dst_match : m_dst[DepthStencil])
						{
							if (dst_match->m_TEX0.TBP0 != t->m_TEX0.TBP0 || !dst_match->m_valid_rgb)
								continue;

							if (!CopyRGBFromDepthToColor(t, dst_match))
							{
								// If we can't update it, then just read back the valid data.
							}
							t->m_valid_rgb = true;
							break;
						}
					}
				}

				// Match if we haven't already got a tex in rt
				if (((!t_clean && can_convert) || t_clean || !overlapping_dirty) && GSUtil::HasSharedBits(bp, psm, t->m_TEX0.TBP0, t_psm))
				{
					bool match = true;
					if (found_t && (bw != t->m_TEX0.TBW || t->m_TEX0.PSM != psm))
						match = false;

					if (match)
					{
						// It is a complex to convert the code in shader. As a reference, let's do it on the CPU, it will be slow but
						// 1/ it just works :)
						// 2/ even with upscaling
						// 3/ for both Direct3D and OpenGL
						if (g_ref_cpu_fb && (psm == PSMT4 || psm == PSMT8))
						{
							// Forces 4-bit and 8-bit frame buffer conversion to be done on the CPU instead of the GPU, but performance will be slower.
							// Stuntman has been confirmed to use 4-bit. Only Vulkan has the 4-bit conversion shader; elsewhere
							// a 4-bit read gets here only with the hack, as the lookup is skipped for it otherwise.
							// Direct3D10/11 and OpenGL support 8-bit fb conversion but don't render some corner cases properly (Harry Potter games).
							// The hack can fix glitches in some games.
							if (!t->m_drawn_since_read.rempty())
							{
								t->UnscaleRTAlpha();

								// Retire the region only once it has actually reached local
								// memory; otherwise the drawn contents are lost and the
								// indexed source is built from whatever was there before.
								if (Read(t, t->m_drawn_since_read))
									t->m_drawn_since_read = GSVector4i::zero();
							}
						}
						else
						{
							const bool outside_target = !t->Overlaps(bp, bw, psm, r);

							// We don't have a shader for this.
							if (!possible_shuffle && TEX0.PSM == PSMT8 && ((gs_psm[t->m_TEX0.PSM].bpp != 32) || outside_target))
								continue;

							/* The 4-bit view is of a 32-bit target from its first
							 * page (a later page is the branch for pages inside). */
							if (TEX0.PSM == PSMT4 && (possible_shuffle || gs_psm[t->m_TEX0.PSM].bpp != 32 || outside_target ||
								bp != t->m_TEX0.TBP0))
								continue;

							{
								if (!t->HasValidBitsForFormat(psm, req_color, req_alpha) && !(possible_shuffle && gs_psm[psm].bpp == 16 && gs_psm[t->m_TEX0.PSM].bpp == 32) &&
									!(possible_shuffle && psm == PSMT8 && gs_psm[t->m_TEX0.PSM].bpp == 32 && t->m_valid_rgb))
									continue;

								dst = t;

								found_t = true;
								x_offset = 0;
								y_offset = 0;
								/* A read at the target's base in the target's format but
								 * another width takes its pages where the target's width put
								 * them: the first page row, up to the target's width, is the
								 * target's own; any page past it is gathered. A frame halved
								 * into two page columns side by side and read back at half the
								 * width, the second column under the first, is one. It needs the
								 * target's last draw to have laid the pages out at the target's
								 * width. A 16-bit target's pages read as 16-bit are its own
								 * pixels whatever the draw, so a possible shuffle does not stop
								 * it: a shuffle reads a 32-bit target. */
								page_gather = (bp == t->m_TEX0.TBP0 && psm == t->m_TEX0.PSM && bw != t->m_TEX0.TBW && bw > 0 &&
									t->m_drawn_at_width &&
									gs_psm[psm].bpp >= 16 && (!possible_shuffle || !t->m_32_bits_fmt) &&
									((r.w - 1) / gs_psm[psm].pgs.y > 0 || (ReadEndX(bw, psm, r) - 1) / gs_psm[psm].pgs.x >= static_cast<int>(t->m_TEX0.TBW)) &&
									PagesInTarget(t, bp, bw, psm, r)) ? 1 : 0;

								if (g_ref_tex_in_rt >= GS_TEXINRT_MERGE_TARGETS && RefUnwrappedEnd(bp, bw, psm, req_rect) > dst->m_end_block)
									continue;
								else
								{
									tex_merge_rt = false;
									break;
								}
							}
						}
					}
				}
				else if ((t->m_TEX0.TBW >= 16) && GSUtil::HasSharedBits(bp, psm, t->m_TEX0.TBP0 + t->m_TEX0.TBW * 0x10, t->m_TEX0.PSM) &&
					(psm != PSMT4 || g_ref_cpu_fb)) /* (the 4-bit conversion reads from a page, not a half) */
				{
					// Detect half of the render target (fix snow engine game)
					// Target Page (8KB) have always a width of 64 pixels
					// Half of the Target is TBW/2 pages * 8KB / (1 block * 256B) = 0x10
					if (!t->HasValidBitsForFormat(psm, req_color, req_alpha) && !(possible_shuffle && gs_psm[psm].bpp == 16 && gs_psm[t->m_TEX0.PSM].bpp == 32))
						continue;

					half_right = true;
					dst = t;
					found_t = true;
					tex_merge_rt = false;
					x_offset = 0;
					y_offset = 0;
					break;
				}
				// A read of pages of the target at the target's own layout,
				// through another base: what is read is those pages, wherever
				// the base is. Ridge Racer V draws its lamp glows into a
				// scratch buffer at the lamp's screen position and reads them
				// back through the display buffer's address, several page rows
				// down (the base before the target, the coordinates high).
				// Haunting Ground blurs its glow in a half-height buffer whose
				// two halves are also its own buffers, and reads each half by
				// its own base (the base inside the target). The rect's first
				// page is a page of the target; the offset takes the texel there.
				else if (bp != t->m_TEX0.TBP0 && psm == t->m_TEX0.PSM && bw == t->m_TEX0.TBW && bw > 0 &&
					gs_psm[psm].bpp == 32 &&
					t->m_age <= 1 && (!found_t || t->m_last_draw > dst->m_last_draw))
				{
					const GSVector2i& pgs = gs_psm[psm].pgs;
					const GSOffset offset(gs_psm[psm].info, bp, bw, psm);
					const int page_x = r.x & ~(pgs.x - 1);
					const int page_y = r.y & ~(pgs.y - 1);
					const u32 rect_bp = page_y >= 0 && page_x >= 0 ? offset.bn(page_x, page_y) : 0;
					if (rect_bp < t->m_TEX0.TBP0 || rect_bp >= t->UnwrappedEndBlock() || ((rect_bp - t->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1)))
						continue;
					if (!t->HasValidBitsForFormat(psm, req_color, req_alpha))
						continue;

					const u32 page = (rect_bp - t->m_TEX0.TBP0) >> 5;
					const int tx = static_cast<int>((page % bw) * pgs.x) - page_x;
					const int ty = static_cast<int>((page / bw) * pgs.y) - page_y;
					const GSVector4i in_target = r + GSVector4i(tx, ty).xyxy();
					if (in_target.z > t->m_unscaled_size.x || in_target.w > t->m_unscaled_size.y)
						continue;
					if (!t->m_dirty.empty() && !t->m_dirty.GetTotalRect(t->m_TEX0, t->m_unscaled_size).rintersect(in_target).rempty())
						continue;

					x_offset = tx;
					y_offset = ty;
					page_gather = 0;
					dst = t;
					tex_merge_rt = false;
					found_t = true;
					continue;
				}
				// A read based at a block inside a page of the target, kept to
				// that page: the GS adds the block of each texel to the base,
				// so when none of the read's blocks share a bit with the
				// base's block in the page, the read's texels sit in the page
				// at the base block's place, moved by their own. The width of
				// the read does not matter within one page. A sky gradient
				// drawn into half a page and read by its own base is one.
				else if (bp > t->m_TEX0.TBP0 && bp < t->UnwrappedEndBlock() && psm == t->m_TEX0.PSM &&
					((bp - t->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1)) != 0 && gs_psm[psm].bpp == 32 &&
					t->m_age <= 1 && (!found_t || t->m_last_draw > dst->m_last_draw) && !possible_shuffle)
				{
					const gs_psm_attr& info = gs_psm[psm];
					const GSVector2i& pgs = info.pgs;
					const GSVector2i& bs = info.bs;
					const u32 boff = (bp - t->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1);
					const u32 page = (bp - t->m_TEX0.TBP0) >> 5;
					const u32 tbw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
					int ox = -1, oy = 0, x, y, tx, ty;
					bool clear = r.x >= 0 && r.y >= 0 && r.z <= pgs.x && r.w <= pgs.y;
					GSVector4i in_target;
					for (y = 0; y < pgs.y && ox < 0; y += bs.y)
					{
						for (x = 0; x < pgs.x; x += bs.x)
						{
							if ((gs_swizzle_bn(&info.info, x, y, 0, 1) & (GS_BLOCKS_PER_PAGE - 1)) == boff)
							{
								ox = x;
								oy = y;
								break;
							}
						}
					}
					for (y = r.y & ~(bs.y - 1); clear && y < r.w; y += bs.y)
						for (x = r.x & ~(bs.x - 1); x < r.z; x += bs.x)
							if (gs_swizzle_bn(&info.info, x, y, 0, 1) & boff)
							{
								clear = false;
								break;
							}
					if (ox < 0 || !clear)
						continue;
					if (!t->HasValidBitsForFormat(psm, req_color, req_alpha))
						continue;
					tx = static_cast<int>((page % tbw) * (u32)pgs.x) + ox;
					ty = static_cast<int>((page / tbw) * (u32)pgs.y) + oy;
					in_target = r + GSVector4i(tx, ty).xyxy();
					if (in_target.z > t->m_unscaled_size.x || in_target.w > t->m_unscaled_size.y)
						continue;
					if (!t->m_dirty.empty() && !t->m_dirty.GetTotalRect(t->m_TEX0, t->m_unscaled_size).rintersect(in_target).rempty())
						continue;

					x_offset = tx;
					y_offset = ty;
					page_gather = 0;
					dst = t;
					tex_merge_rt = false;
					found_t = true;
					continue;
				}
				// A read of pages of the target at another width: page n of
				// the read is a page of the target, at the place the target's
				// width puts it, so the read is those pages gathered at the
				// read's width. A bloom pyramid drawn two pages wide and read
				// back one page wide, a level at a time, is one; read through
				// the target's own layout it was a different picture.
				else if (bp != t->m_TEX0.TBP0 && psm == t->m_TEX0.PSM && bw != t->m_TEX0.TBW && bw > 0 &&
					gs_psm[psm].bpp >= 16 && (!possible_shuffle || !t->m_32_bits_fmt) &&
					t->m_age <= 1 && (!found_t || t->m_last_draw > dst->m_last_draw) &&
					PagesInTarget(t, bp, bw, psm, r))
				{
					if (!t->HasValidBitsForFormat(psm, req_color, req_alpha))
						continue;

					x_offset = 0;
					y_offset = 0;
					page_gather = 1;
					dst = t;
					tex_merge_rt = false;
					found_t = true;
					continue;
				}
				// Make sure the texture actually is INSIDE the RT, it's possibly not valid if it isn't.
				// Also check BP >= TBP, create source isn't equpped to expand it backwards and all data comes from the target. (GH3)
				else if (g_ref_tex_in_rt >= GS_TEXINRT_INSIDE_TARGETS &&
					(gs_psm[color_psm].bpp >= 16 || (possible_shuffle && gs_psm[color_psm].bpp == 8 && gs_psm[t->m_TEX0.PSM].bpp == 32)) && // Channel shuffles or non indexed lookups.
					t->m_age <= 1 && (!found_t || t->m_last_draw > dst->m_last_draw) && CanTranslate(bp, bw, psm, block_boundary_rect, t->m_TEX0.TBP0, t->m_TEX0.PSM, t->m_TEX0.TBW))
				{

					if (!t->HasValidBitsForFormat(psm, req_color, req_alpha) && !(possible_shuffle && gs_psm[psm].bpp == 16 && gs_psm[t->m_TEX0.PSM].bpp == 32))
						continue;

					// PSM equality needed because CreateSource does not handle PSM conversion.
					// Only inclusive hit to limit false hits.
					GSVector4i rect = req_rect;
					int src_bw = bw;
					int src_psm = psm;

					// If the input is C16 and it's actually a shuffle of 32bits we need to correct the size.
					if ((tex_color_psm & 0xF) <= PSMCT24 && (psm & 0x7) == PSMCT16 && possible_shuffle)
					{
						src_psm = t->m_TEX0.PSM;
						// If it's taking double width for the shuffle, half that.
						if (src_bw == (t->m_TEX0.TBW * 2))
						{
							src_bw = t->m_TEX0.TBW;

							rect.x /= 2;
							rect.z /= 2;
						}
						else
						{
							rect.y /= 2;
							rect.w /= 2;
						}
					}
					if (bp > t->m_TEX0.TBP0)
					{
						GSVector4i new_rect = possible_shuffle ? block_boundary_rect : rect;
						if (linear)
						{
							new_rect.z -= 1;
							new_rect.w -= 1;
						}
						// Check if it is possible to hit with valid <x,y> offset on the given Target.
						// Fixes Jak eyes rendering.
						// Fixes Xenosaga 3 last dungeon graphic bug.
						// Fixes Pause menu in The Getaway.
						const bool can_translate = CanTranslate(bp, bw, src_psm, new_rect, t->m_TEX0.TBP0, t->m_TEX0.PSM, t->m_TEX0.TBW);
						if (can_translate)
						{
							const bool swizzle_match = gs_psm[src_psm].depth == gs_psm[t->m_TEX0.PSM].depth;
							const GSVector2i& page_size = gs_psm[t->m_TEX0.PSM].pgs;
							const GSVector4i page_mask(GSVector4i((page_size.x - 1), (page_size.y - 1)).xyxy());
							rect = new_rect & ~page_mask;

							if (swizzle_match)
							{
								rect = TranslateAlignedRectByPage(t, bp, src_psm, bw, new_rect);
								rect.x -= new_rect.x;
								rect.y -= new_rect.y;
							}
							else
							{
								// If it's not page aligned, grab the whole pages it covers, to be safe.
								if (gs_psm[psm].bpp != gs_psm[t->m_TEX0.PSM].bpp)
								{
									const GSVector2i& dst_page_size = gs_psm[t->m_TEX0.PSM].pgs;
									new_rect = GSVector4i(new_rect.x / page_size.x, new_rect.y / page_size.y, (new_rect.z + (page_size.x - 1)) / page_size.x, (new_rect.w + (page_size.y - 1)) / page_size.y);
									new_rect = GSVector4i(new_rect.x * dst_page_size.x, new_rect.y * dst_page_size.y, new_rect.z * dst_page_size.x, new_rect.w * dst_page_size.y);
								}
								else
								{
									new_rect.x &= ~(page_size.x - 1);
									new_rect.y &= ~(page_size.y - 1);
									new_rect.z = (new_rect.z + (page_size.x - 1)) & ~(page_size.x - 1);
									new_rect.w = (new_rect.w + (page_size.y - 1)) & ~(page_size.y - 1);
								}
								rect = TranslateAlignedRectByPage(t, bp & ~((1 << 5) - 1), src_psm, bw, new_rect);
								rect.x -= new_rect.x & ~(page_size.x - 1);
								rect.y -= new_rect.y & ~(page_size.y - 1);
							}

							rect = rect.rintersect(t->m_valid);

							if (rect.rempty())
								continue;

							if (!t->m_dirty.empty())
							{
								const GSVector4i dirty_rect = t->m_dirty.GetTotalRect(t->m_TEX0, GSVector2i(rect.z, rect.w)).rintersect(rect);
								if (dirty_rect.eq(rect))
									continue;
							}

							x_offset = rect.x;
							y_offset = rect.y;
							dst = t;
							tex_merge_rt = false;
							found_t = true;
							if (dst->m_TEX0.TBP0 == frame_fbp && possible_shuffle)
								break;
							else
								continue;
						}
						else
						{
							SurfaceOffset so = ComputeSurfaceOffset(bp, bw, src_psm, new_rect, t);
							if (!so.is_valid && t->Wraps())
							{
								// Improves Beyond Good & Evil shadow.
								const u32 bp_unwrap = bp + 0x3fff + 0x1;
								so = ComputeSurfaceOffset(bp_unwrap, bw, src_psm, new_rect, t);
							}
							if (so.is_valid)
							{
								dst = t;
								// Offset from Target to Source in Target coords.
								x_offset = so.b2a_offset.x;
								y_offset = so.b2a_offset.y;
								tex_merge_rt = false;
								found_t = true;
								// Keep looking, just in case there is an exact match (Situation: Target frame drawn inside target frame, current makes a separate texture)
								if (dst->m_TEX0.TBP0 == frame_fbp && possible_shuffle)
									break;
								else
									continue;
							}
						}
					}
					else
					{
						// Some games, such as Tomb Raider: Underworld, and Destroy All Humans shift the texture pointer
						// back behind the framebuffer, but then offset their texture coordinates to compensate. Why they
						// do this, I have no idea... but it's usually only a page wide/high of an offset. Thankfully,
						// they also seem to set region clamp with the offset as well, so we can use that to find the target
						// that they're expecting to read from. Example from Tomb Raider: TBP0 0xee0 with a TBW of 8, MINU/V
						// of 64,32, which means 9 pages down, or 0x1000, which lines up with the main framebuffer. Originally
						// I had a check on the end block too, but since the game's a bit rude, it channel shuffles into new
						// targets that it never regularly draws to, which means the end block for them won't be correct.
						// Omitting that check here seemed less risky than blowing CS targets out...
						const GSVector2i& page_size = gs_psm[src_psm].pgs;
						const GSOffset offset(gs_psm[src_psm].info, bp, bw, psm);
						if (bp < t->m_TEX0.TBP0 && region.HasX() && region.HasY() &&
							(region.GetMinX() & (page_size.x - 1)) == 0 && (region.GetMinY() & (page_size.y - 1)) == 0 &&
							offset.bn(region.GetMinX(), region.GetMinY()) == t->m_TEX0.TBP0)
						{
							x_offset = -region.GetMinX();
							y_offset = -region.GetMinY();
							dst = t;
							tex_merge_rt = false;
							found_t = true;

							// Catwoman offsets the RT as well as the texture.
							if (g_ref_renderer.GetCachedCtx()->FRAME.Block() == TEX0.TBP0)
							{
								// Should be page aligned.
								const s32 page_offset = (t->m_TEX0.TBP0 - TEX0.TBP0) >> 5;
								g_ref_renderer.OffsetDraw(page_offset, page_offset, x_offset, y_offset);
								break;
							}

							if (dst->m_TEX0.TBP0 == frame_fbp && possible_shuffle)
								break;
							else
								continue;
						}

						// Strictly speaking this path is no longer needed, but I'm leaving it here for now because Guitar
						// Hero III needs it to merge crowd textures.
						else if (g_ref_tex_in_rt >= GS_TEXINRT_MERGE_TARGETS && !tex_merge_rt)
						{
							dst = t;
							x_offset = 0;
							y_offset = 0;
							tex_merge_rt = true;

							// Prefer a target inside over a target outside.
							found_t = false;
							if (dst->m_TEX0.TBP0 == frame_fbp && possible_shuffle)
								break;
							else
								continue;
						}
					}
				}
				// An 8-bit read of a page inside a 32-bit target: the indexed
				// conversion works in page addresses, so it only needs to know
				// which page of the target the texture starts on. A 4-bit read
				// is the same, where the device can convert it.
				else if (!g_ref_cpu_fb &&
					(psm == PSMT8 || (psm == PSMT4 && !possible_shuffle && g_ref_indexed4)) &&
					gs_psm[t->m_TEX0.PSM].bpp == 32 && bp > t->m_TEX0.TBP0 && bp < t->UnwrappedEndBlock() &&
					((bp - t->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1)) == 0 &&
					t->m_age <= 1 && (!found_t || t->m_last_draw > dst->m_last_draw))
				{
					/* A shuffle fetches one colour channel of the page; the
					 * page's alpha need not be there for it. */
					if (possible_shuffle ? !t->m_valid_rgb : !t->HasValidBitsForFormat(psm, req_color, req_alpha))
						continue;

					const u32 pgw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
					const u32 first_page = (bp - t->m_TEX0.TBP0) >> 5;
					const u32 last_page = (pcsx2_min_u(RefUnwrappedEnd(bp, bw, psm, req_rect), t->UnwrappedEndBlock()) - t->m_TEX0.TBP0) >> 5;
					const GSVector4i pages_rect(0, static_cast<int>((first_page / pgw) * 32), static_cast<int>(pgw * 64), static_cast<int>((last_page / pgw + 1) * 32));

					if (!t->m_dirty.empty() && !t->m_dirty.GetTotalRect(t->m_TEX0, t->m_unscaled_size).rintersect(pages_rect).rempty())
						continue;

					x_offset = static_cast<int>((first_page % pgw) * 64);
					y_offset = static_cast<int>((first_page / pgw) * 32);
					dst = t;
					tex_merge_rt = false;
					found_t = true;
					continue;
				}
			}
		}

		// Pure depth texture format will be fetched by LookupDepthSource.
		// However guess what, some games (GoW) read the depth as a standard
		// color format (instead of a depth format). All pixels are scrambled
		// (because color and depth don't have same location). They don't care
		// pixel will be several draw calls later.
		//
		// Sigh... They don't help us.

		if (!found_t && !dst && !g_ref_no_depth)
		{
			GSVector4i new_rect = req_rect;

			// Just in case the TextureMinMax trolls us as it does, when checking if inside the target.
			new_rect.z -= 2;
			new_rect.w -= 2;

			// Let's try a trick to avoid to use wrongly a depth buffer
			// Unfortunately, I don't have any Arc the Lad testcase
			//
			// 1/ Check only current frame, I guess it is only used as a postprocessing effect
			if (is_color)
			{
				for (RefTarget* t : m_dst[DepthStencil])
				{
					if (t->m_age <= 1 && t->m_used && t->m_dirty.empty() && GSUtil::HasSharedBits(psm, t->m_TEX0.PSM) && t->Inside(bp, bw, psm, new_rect))
					{
						// Let's fetch a depth format texture. Rational, it will avoid the texture allocation and the
						// rescaling of the current function.
						if (psm_s.bpp > 8)
						{
							GIFRegTEX0 depth_TEX0;
							depth_TEX0.U32[0] = TEX0.U32[0] | (0x30u << 20u);
							depth_TEX0.U32[1] = TEX0.U32[1];
							src = LookupDepthSource(false, depth_TEX0, TEXA, CLAMP, req_rect, possible_shuffle, linear, frame_fbp, req_color, req_alpha);

							if (src != nullptr)
							{
								// Attach palette for GPU texture conversion
								if (TEX0.PSM == PSMT8H)
									AttachPaletteToSource(src, psm_s.pal, true, true);

								return src;
							}
						}
						else
						{
							/* (no 4-bit view of a depth buffer) */
							if ((!possible_shuffle && TEX0.PSM == PSMT8 && gs_psm[t->m_TEX0.PSM].bpp != 32) || (TEX0.PSM == PSMT4 && !g_ref_cpu_fb))
							{
								continue;
							}
							else
							{
								src = LookupDepthSource(false, TEX0, TEXA, CLAMP, req_rect, possible_shuffle, linear, frame_fbp, req_color, req_alpha, true);

								if (src != nullptr)
								{
									// Attach palette for GPU texture conversion
									if (TEX0.PSM == PSMT8H)
										AttachPaletteToSource(src, psm_s.pal, true, true);

									return src;
								}
							}
						}
					}
				}
			}
		}

		if (tex_merge_rt)
			src = CreateMergedSource(TEX0, TEXA, region, dst->m_scale);
	}

	if (!src)
	{
		src = CreateSource(TEX0, TEXA, dst, half_right, x_offset, y_offset, lod, &r, gpu_clut, region, page_gather);
		if (!src)
			return nullptr;
	}
	else
	{
		// If it's an old source made from target make sure it isn't a palette,
		// alphas need to be used from the palette then.
		// If it's from a target, we need to make sure the alpha information is up to date,
		// especially in 16/24 bit formats where it can change draw to draw.
		// Guard against merged targets which don't actually link.
		if (!src->m_palette && src->m_target && src->m_from_target)
		{
			src->m_valid_alpha_minmax = true;
			if (src->m_target_direct)
				src->m_scale = RefFT(src)->GetScale();

			if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
			{
				src->m_alpha_minmax.min = TEXA.AEM ? 0 : TEXA.TA0;
				src->m_alpha_minmax.max = TEXA.TA0;
			}
			else
			{
				src->m_alpha_minmax.min = RefFT(src)->m_alpha_min;
				src->m_alpha_minmax.max = RefFT(src)->m_alpha_max;

				if (!src->m_32_bits_fmt)
				{
					const bool using_both = (src->m_alpha_minmax.min ^ src->m_alpha_minmax.max) & 128;
					const bool using_ta1 = (src->m_alpha_minmax.max & 128);

					src->m_alpha_minmax.min = TEXA.AEM ? 0 : (using_both ? pcsx2_min_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
					src->m_alpha_minmax.max = (using_both ? pcsx2_max_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
				}
			}
		}

		if (gpu_clut)
			AttachPaletteToSource(src, gpu_clut);
		else if (src->m_palette && (!src->m_palette_obj || !src->ClutMatch(clut, psm_s.pal)))
			AttachPaletteToSource(src, psm_s.pal, true, true);
	}

	src->Update(r);
	return src;
}
