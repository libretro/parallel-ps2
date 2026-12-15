/* SPDX-License-Identifier: LGPL-3.0+ */
/* Targets made and preloaded, and the display's, as the texture cache had
 * them in C++, kept as they were but for the names the test gives its
 * types (a source's target seen as the test's) and what they reach. */
#include <algorithm>
#include "reference.h"

RefTarget* RefTC::CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, float scale, int type,
	bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const GSVector4i draw_rect, RefSource* src)
{
	// Avoid making garbage targets (usually PCRTC).
	if (GSVector4i::loadh(size).rempty())
		return nullptr;

	RefTarget* dst = RefCreate(TEX0, size.x, size.y, scale, type, true);
	if (!dst)
		return nullptr;

	const bool was_clear = PreloadTarget(TEX0, size, valid_size, is_frame, preload, preserve_target, draw_rect, dst, src);

	dst->m_is_frame = is_frame;

	dst->m_used |= used;

	if (!is_frame)
	{
		// Not *strictly* correct if RGB is masked, but we won't use it as a texture if not..
		dst->m_valid_rgb = true;

		// If there is an opposite target without valid RGB, we need to match them up
		auto& rev_list = m_dst[1 - type];
		for (auto j = rev_list.begin(); j != rev_list.end();)
		{
			RefTarget* const rev_t = *j;
			if (rev_t->m_TEX0.TBP0 == dst->m_TEX0.TBP0 && gs_psm[rev_t->m_TEX0.PSM].bpp == gs_psm[dst->m_TEX0.PSM].bpp)
			{
				if(!rev_t->m_valid_rgb)
					rev_t->m_was_dst_matched = true;
				break;
			}
			++j;
		}

		const int bpp = gs_psm[TEX0.PSM].trbpp;
		const u32 mask = gs_psm[TEX0.PSM].fmsk;
		// If the alpha is masked and preloaded, we need to say it's valid else textures might fail to use the whole texture if RGB is valid.
		if (((fbmask & 0xFF000000) & mask) != (mask & 0xFF000000) && bpp != 24)
		{
			dst->m_valid_alpha_high = (~(fbmask & mask) & 0xf0000000) & mask;
			dst->m_valid_alpha_low = (~(fbmask & mask) & 0x0f000000) & mask;

			if (bpp == 16)
				dst->m_valid_alpha_low = dst->m_valid_alpha_high;
		}
		else if ((dst->m_dirty.GetDirtyChannels() & 0x8) && bpp != 24)
		{
			if (!preload || was_clear)
			{
				dst->m_valid_alpha_high = true;
				dst->m_valid_alpha_low = true;
			}
			else
			{
				const gs_upload_queue* const transfers = g_ref_hw->DrawTransfers();
				const int start_transfer = gs_state_transfer_n;
				const u32 tex_end = RefLM::GetUnwrappedEndBlockAddress(TEX0.TBP0, TEX0.TBW, TEX0.PSM, GSVector4i::loadh(size));
				for (u32 n = g_ref_hw->DrawTransferCount(); n-- > 0;)
				{
					const gs_upload_queue* const iter = &transfers[n];
					const u32 transfer_end = RefLM::GetUnwrappedEndBlockAddress(iter->blit.DBP, iter->blit.DBW, iter->blit.DPSM, iter->rect);
					// If the format, and location doesn't overlap
					if (TEX0.TBP0 == iter->blit.DBP && gs_util_has_compatible_bits(iter->blit.DPSM, TEX0.PSM) && (iter->blit.DBW == dst->m_TEX0.TBW || (transfer_end >= tex_end && (iter->blit.DBW * 64) == iter->rect.z)))
					{
						dst->m_valid_alpha_high = iter->blit.DPSM != PSMT4HL;
						dst->m_valid_alpha_low = iter->blit.DPSM != PSMT4HH;
						break;
					}

					if ((start_transfer - iter->draw) > 100)
						break;
				}
			}
		}
		if (was_clear)
			dst->m_dirty.clear();
	}

	dst->readbacks_since_draw = 0;

	dst->m_last_draw = gs_state_n;

	/* Scaled, with what the target already holds (pages taken from an
	 * older target) scaled along; not past an alpha of 0x80, which does
	 * not scale. */
	if (dst->m_dirty.empty() && gs_psm[TEX0.PSM].depth == 0 && (gs_util_channel_mask(TEX0.PSM) & 0x8) && dst->m_alpha_max <= 128)
		dst->ScaleRTAlpha();
	else
		dst->m_last_draw += 1; // If we preload and it needs to decorrect and we couldn't catch it early, we need to make sure it decorrects the data.

	return dst;
}

bool RefTC::PreloadTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, bool is_frame,
	bool preload, bool preserve_target, const GSVector4i draw_rect, RefTarget* dst, RefSource* src)
{
	// In theory new textures contain invalidated data. Still in theory a new target
	// must contains the content of the GS memory.
	// In practice, TC will wrongly invalidate some RT. For example due to write on the alpha
	// channel but colors is still valid. Unfortunately TC doesn't support the upload of data
	// in target.
	//
	// Cleaning the code here will likely break several games. However it might reduce
	// the noise in draw call debugging. It is the main reason to enable it on debug build.
	//
	// From a performance point of view, it might cost a little on big upscaling
	// but normally few RT are miss so it must remain reasonable.
	const gs_psm_attr& psm_s = gs_psm[TEX0.PSM];
	const bool supported_fmt = !g_ref_no_depth || psm_s.depth == 0;
	/* Whether the writes amount to a clear the GPU can do: unknown until
	 * a write is seen, then the conjunction of their zero_clear. */
	enum { HW_CLEAR_UNKNOWN, HW_CLEAR_NO, HW_CLEAR_YES } hw_clear = HW_CLEAR_UNKNOWN;
	const bool valid_draw_size = TEX0.TBW > 0 || (psm_s.pgs.x >= size.x && psm_s.pgs.y >= size.y);

	if (valid_draw_size && supported_fmt)
	{
		const GSVector4i newrect = GSVector4i::loadh(size);
		const u32 rect_end = RefLM::GetUnwrappedEndBlockAddress(TEX0.TBP0, TEX0.TBW, TEX0.PSM, newrect);

		RGBAMask rgba;
		rgba._u32 = gs_util_channel_mask(TEX0.PSM);
		dst->UpdateValidity(GSVector4i::loadh(valid_size));

		/* Over pages a savestate restored, local memory is what the GPU
		 * had: the target starts from it. */
		if (TakeRestoredPages(TEX0.TBP0, TEX0.TBW, TEX0.PSM, newrect))
			preload = true;

		if (!is_frame && !preload && !(src && src->m_TEX0.TBP0 == dst->m_TEX0.TBP0))
		{
			if ((preserve_target || !draw_rect.eq(dst->m_valid)) && g_ref_hw->DrawTransferCount() > 0)
			{
				RefHW* const hw = g_ref_hw;
				const gs_upload_queue* const transfers = hw->DrawTransfers();
				const int last_draw = hw->LastDrawTransfer().draw;
				GSVector4i eerect = GSVector4i::zero();

				for (u32 n = hw->DrawTransferCount(); n-- > 0;)
				{
					const gs_upload_queue* const iter = &transfers[n];
					// Would be nice to make this 100, but B-Boy seems to rely on data uploaded ~200 draws ago. Making it bigger for now to be safe.
					if (last_draw - iter->draw > 500)
						break;

					const u32 transfer_end = RefLM::GetUnwrappedEndBlockAddress(iter->blit.DBP, iter->blit.DBW, iter->blit.DPSM, iter->rect);

					const u32 transfer_start = RefLM::GetStartBlockAddress(iter->blit.DBP, iter->blit.DBW, iter->blit.DPSM, iter->rect);
					// If the format, and location doesn't overlap
					if (transfer_end >= TEX0.TBP0 && transfer_start <= rect_end && gs_util_has_compatible_bits(iter->blit.DPSM, TEX0.PSM))
					{
						GSVector4i targetr = {};
						const bool can_translate = CanTranslate(iter->blit.DBP, iter->blit.DBW, iter->blit.DPSM, iter->rect, TEX0.TBP0, TEX0.PSM, TEX0.TBW);
						const bool swizzle_match = gs_psm[iter->blit.DPSM].depth == gs_psm[TEX0.PSM].depth;
						if (can_translate)
						{
							if (swizzle_match)
								targetr = TranslateAlignedRectByPage(dst, iter->blit.DBP, iter->blit.DPSM, iter->blit.DBW, iter->rect, true);
							else
							{
								// If it's not page aligned, grab the whole pages it covers, to be safe.
								GSVector4i new_rect = iter->rect;
								const GSVector2i page_size(gs_psm[iter->blit.DPSM].pgs.x, gs_psm[iter->blit.DPSM].pgs.y);

								if (gs_psm[iter->blit.DPSM].bpp != gs_psm[TEX0.PSM].bpp)
								{
									const GSVector2i dst_page_size(gs_psm[iter->blit.DPSM].pgs.x, gs_psm[iter->blit.DPSM].pgs.y);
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
								targetr = TranslateAlignedRectByPage(dst, iter->blit.DBP & ~((1 << 5) - 1), iter->blit.DPSM, iter->blit.DBW, new_rect, true);
							}
						}
						else
						{
							// Calculate the rect offset if the BP doesn't match.
							targetr = (iter->blit.DBP == TEX0.TBP0) ? iter->rect :
								SurfaceOffsetOf(iter->blit.DBP, iter->blit.DBW, iter->blit.DPSM, iter->rect,
									TEX0.TBP0, TEX0.TBW, TEX0.PSM, newrect).b2a_offset;
						}

						if (eerect.rempty())
							eerect = targetr;
						else
							eerect = eerect.runion(targetr);

						// Later writes might be partial over a previously cleared area. We want to upload in these cases.
						hw_clear = (hw_clear == HW_CLEAR_UNKNOWN ? iter->zero_clear : (hw_clear == HW_CLEAR_YES && iter->zero_clear)) ? HW_CLEAR_YES : HW_CLEAR_NO;

						// When the write covers the entire target, don't bother checking any earlier writes.
						if (iter->blit.DBP <= TEX0.TBP0 && transfer_end >= rect_end)
						{
							// Some games clear RT and Z at the same time, only erase if it's specifically this target.
							if (iter->blit.DBP == TEX0.TBP0 && transfer_end == rect_end)
								hw->EraseDrawTransfer(n);

							break;
						}

						if (eerect.rintersect(newrect).eq(newrect))
							break;
					}
				}

				// It's possible some games (like Valkyrie Profile 2) will dirty an area outside of the valid area, which we don't care about.
				eerect = eerect.rintersect(newrect);

				if (!eerect.rempty())
				{
					const GSVector4i save_rect = preserve_target ? newrect : eerect;

					if (hw_clear == HW_CLEAR_UNKNOWN) /* (an optional with no value, as it was) */
						dst->UpdateValidity(save_rect);
					AddDirtyRectTarget(dst, save_rect, TEX0.PSM, TEX0.TBW, rgba);
				}
			}
		}
		else
		{
			if (g_ref_hw->DrawTransferCount() > 0)
			{
				const gs_upload_queue& last_draw = g_ref_hw->LastDrawTransfer();
				if (last_draw.zero_clear && last_draw.blit.DBP == TEX0.TBP0 && last_draw.blit.DBW == TEX0.TBW)
				{
					hw_clear = HW_CLEAR_YES;
					g_ref_hw->PopDrawTransfer();
				}
			}

			// Don't set valid here, because we have no guarantee this is the data we want.
			AddDirtyRectTarget(dst, newrect, TEX0.PSM, TEX0.TBW, rgba);
		}
	}

	// Can't do channel writes to depth targets, and DirectX can't partial copy depth targets.
	if (psm_s.depth == 0)
	{
		for (int type = 0; type < 2; type++)
		{
			auto& list = m_dst[type];
			for (auto i = list.begin(); i != list.end();)
			{
				auto j = i;
				RefTarget* t = *j;

				if (dst != t && t->m_TEX0.PSM == dst->m_TEX0.PSM/* && t->m_TEX0.TBW == dst->m_TEX0.TBW*/)
					if (t->Overlaps(dst->m_TEX0.TBP0, dst->m_TEX0.TBW, dst->m_TEX0.PSM, dst->m_valid))
					{
						const u32 buffer_width = pcsx2_max_u64(1U, dst->m_TEX0.TBW);

						// If the two targets are misaligned, it's likely a relocation, so we can just kill the old target.
						// Kill targets that are overlapping new targets, but ignore the copy if the old target is dirty  because we favour GS memory.
						if (((((t->m_TEX0.TBP0 - dst->m_TEX0.TBP0) >> 5) % buffer_width) != 0) && !t->m_dirty.empty())
						{
							/* What it drew stays in local memory for a read. */
							ParkTarget(t);
							i = list.erase(j);
							continue;
						}

						// could be overwriting a double buffer, so if it's the second half of it, just reduce the size down to half.
						if (((((t->UnwrappedEndBlock() + 1) - t->m_TEX0.TBP0) >> 1) + t->m_TEX0.TBP0) == dst->m_TEX0.TBP0)
						{
							GSVector4i new_valid = t->m_valid;
							new_valid.w /= 2;
							t->ResizeValidity(new_valid);
							return hw_clear == HW_CLEAR_YES;
						}
						// The new texture is behind it but engulfs the whole thing, shrink the new target so it grows in the HW Draw resize.
						else if (dst->m_TEX0.TBP0 < t->m_TEX0.TBP0 && (dst->UnwrappedEndBlock() + 1) > t->m_TEX0.TBP0)
						{
							const int rt_pages = ((t->UnwrappedEndBlock() + 1) - t->m_TEX0.TBP0) >> 5;
							const int overlapping_pages = pcsx2_min_i(rt_pages, static_cast<int>((dst->UnwrappedEndBlock() + 1) - t->m_TEX0.TBP0) >> 5);
							const int overlapping_pages_height = ((overlapping_pages + (buffer_width - 1)) / buffer_width) * gs_psm[t->m_TEX0.PSM].pgs.y;

							if (overlapping_pages_height == 0)
							{
								i++;
								continue;
							}
							if (overlapping_pages % buffer_width)
							{
								/* The widths don't match: the old target's
								 * pages go to where the new width puts them,
								 * page for page, and the old target goes. Not
								 * into a display target, which spans the
								 * buffers drawn inside it. */
								if (is_frame || (src && src->m_target && static_cast<void*>(src->m_from_target) == static_cast<void*>(t)))
								{
									i++;
									continue;
								}
								if (!CopyTargetPagesInto(t, dst, draw_rect, hw_clear == HW_CLEAR_UNKNOWN && (preserve_target || preload)))
								{
									i++;
									continue;
								}
								ParkTarget(t);
								i = list.erase(j);
								continue;
							}

							const int dst_offset_height = ((((t->m_TEX0.TBP0 - dst->m_TEX0.TBP0) >> 5) / buffer_width) * gs_psm[t->m_TEX0.PSM].pgs.y);
							// Need this later for the copy (PCSX2/pcsx2 ea17ec7)
							const int old_texture_height = (dst->m_TEX0.TBW == t->m_TEX0.TBW) ? (dst_offset_height + t->m_valid.w) : (dst_offset_height + overlapping_pages_height);
							const int texture_height = std::max(dst->m_valid.w, old_texture_height);
							const int texture_width = std::max(dst->m_valid.z, (dst->m_TEX0.TBW == t->m_TEX0.TBW) ? std::max(dst->m_unscaled_size.x, t->m_unscaled_size.x) : dst->m_unscaled_size.x);

							if ((texture_height > dst->m_unscaled_size.y || texture_width > dst->m_unscaled_size.x) && !dst->ResizeTexture(texture_width, texture_height, true))
							{
								// Resize failed, probably ran out of VRAM, better luck next time. Fall back to CPU.
								log_cb(RETRO_LOG_WARN, "Failed to resize target on preload? Draw %d\n", gs_state_n);
								i++;
								continue;
							}

							const int dst_offset_width = (((t->m_TEX0.TBP0 - dst->m_TEX0.TBP0) >> 5) % buffer_width) * gs_psm[t->m_TEX0.PSM].pgs.x;
							const int dst_offset_scaled_width = dst_offset_width * dst->m_scale;
							const int dst_offset_scaled_height = dst_offset_height * dst->m_scale;
							const GSVector4i dst_rect_scale = GSVector4i(t->m_valid.x, dst_offset_height, t->m_valid.z, texture_height);

							if (((hw_clear == HW_CLEAR_UNKNOWN && (preserve_target || preload)) || dst_rect_scale.rintersect(draw_rect).rempty()) && dst->GetScale() == t->GetScale())
							{
								int copy_width = ((t->m_texture->GetWidth()) > (dst->m_texture->GetWidth()) ? (dst->m_texture->GetWidth()) : t->m_texture->GetWidth()) - dst_offset_scaled_width;
								int copy_height = (old_texture_height - dst_offset_height) * t->m_scale;

								// Clear the dirty first
								t->Update();
								dst->Update();

								// Clamp it if it gets too small, shouldn't happen but stranger things have happened.
								if (copy_width < 0)
								{
									copy_width = 0;
								}
								// Invalidate has been moved to after DrawPrims(), because we might kill the current sources' backing.
								if (!t->m_valid_rgb || !(t->m_valid_alpha_high || t->m_valid_alpha_low) || t->m_scale != dst->m_scale)
								{
									const GSVector4 src_rect = GSVector4(0, 0, copy_width, copy_height) / (GSVector4(t->m_texture->GetSize()).xyxy());
									const GSVector4 dst_rect = GSVector4(dst_offset_scaled_width, dst_offset_scaled_height, dst_offset_scaled_width + copy_width, dst_offset_scaled_height + copy_height);
									g_ref_device->StretchRect(t->m_texture, src_rect, dst->m_texture, dst_rect, t->m_valid_rgb, t->m_valid_rgb, t->m_valid_rgb, t->m_valid_alpha_high || t->m_valid_alpha_low);
								}
								else
								{
									if ((copy_width + dst_offset_scaled_width) > (dst->m_unscaled_size.x * dst->m_scale) || (copy_height + dst_offset_scaled_height) > (dst->m_unscaled_size.y * dst->m_scale))
									{
										copy_width = pcsx2_min_i(copy_width, static_cast<int>((dst->m_unscaled_size.x * dst->m_scale) - dst_offset_scaled_width));
										copy_height = pcsx2_min_i(copy_height, static_cast<int>((dst->m_unscaled_size.y * dst->m_scale) - dst_offset_scaled_height));
									}

									g_ref_device->CopyRect(t->m_texture, dst->m_texture, GSVector4i(0, 0, copy_width, copy_height), dst_offset_scaled_width, dst_offset_scaled_height);
								}
							}

							// src is using this target, so point it at the new copy.
							if (src && src->m_target && static_cast<void*>(src->m_from_target) == static_cast<void*>(t))
							{
								src->m_from_target = reinterpret_cast<decltype(src->m_from_target)>(dst);
								src->m_texture = dst->m_texture;
								src->m_region.SetY(src->m_region.GetMinY() + dst_offset_height, src->m_region.GetMaxY() + dst_offset_height);
								src->m_region.SetX(src->m_region.GetMinX() + dst_offset_width, src->m_region.GetMaxX() + dst_offset_width);
							}

							/* The pages past the new target, which took none
							 * of them, stay in local memory for a read. */
							ParkTarget(t);
							i = list.erase(j);
							continue;
						}
					}
				i++;
			}
		}
	}

	return hw_clear == HW_CLEAR_YES;
}

RefTarget* RefTC::LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback)
{
	RefTarget* dst = LookupTarget(TEX0, size, scale, RenderTarget, true, 0, true);
	if (dst)
		return dst;

	/* None: a target for it if the frame was uploaded. */
	RefHW* const hw = g_ref_hw;
	const bool can_create = is_feedback || gs_tc_display_uploaded(hw->q, TEX0, size.x, size.y);
	return can_create ? CreateTarget(TEX0, size, size, scale, RenderTarget, true, 0, true) : nullptr;
}
