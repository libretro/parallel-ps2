/* SPDX-License-Identifier: LGPL-3.0+ */
/* The texture cache's display targets and their invalidation by writes
 * as it had them in C++, kept as they were but for the names the test
 * gives its types and what they reach. */
#include "reference.h"

void RefTC::SeedSubTargetFromEnclosing(RefTarget* rt)
{
	if (!rt || rt->m_TEX0.TBW == 0)
		return;

	const u32 buffer_width = pcsx2_max_i(rt->m_TEX0.TBW, 1U);
	const gs_int2& page_size = gs_psm[rt->m_TEX0.PSM].pgs;

	for (RefTarget* t : m_dst[RenderTarget])
	{
		if (t == rt)
			continue;

		// Enclosing target: starts before rt and covers rt's base, with an
		// identical layout so rows translate 1:1.
		if (t->m_TEX0.TBP0 >= rt->m_TEX0.TBP0 || rt->m_TEX0.TBP0 > t->UnwrappedEndBlock())
			continue;
		if (t->m_TEX0.TBW != rt->m_TEX0.TBW || t->m_TEX0.PSM != rt->m_TEX0.PSM)
			continue;
		// Only seed when the enclosing target has been drawn to more
		// recently: its aliased rows are the base the upcoming draw
		// composites onto. A stale enclosing target must not overwrite
		// the sub-target's newer content.
		if (t->m_last_draw <= rt->m_last_draw)
			continue;

		const u32 page_offset = (rt->m_TEX0.TBP0 - t->m_TEX0.TBP0) >> 5;
		if (page_offset % buffer_width)
			continue;

		const int y_offset = (page_offset / buffer_width) * page_size.y;
		const GSVector4i src_area = GSVector4i(0, y_offset, rt->m_unscaled_size.x, y_offset + rt->m_unscaled_size.y)
			.rintersect(GSVector4i(0, 0, t->m_unscaled_size.x, t->m_unscaled_size.y));
		if (src_area.rempty())
			continue;

		t->Update();
		rt->Update();

		if (t->m_scale == rt->m_scale)
			g_ref_device->CopyRect(t->m_texture, rt->m_texture,
				GSVector4i(GSVector4(src_area) * GSVector4(t->m_scale)), 0, 0);
		else
		{
			const GSVector4 src_rect = GSVector4(src_area) * GSVector4(t->m_scale) / GSVector4(t->m_texture->GetSize()).xyxy();
			const GSVector4 dst_rect = GSVector4(0, 0, rt->m_unscaled_size.x, src_area.w - src_area.y) * GSVector4(rt->m_scale);
			g_ref_device->StretchRect(t->m_texture, src_rect, rt->m_texture, dst_rect, ShaderConvert::COPY, false);
		}
		rt->m_last_draw = t->m_last_draw;
		return;
	}
}

void RefTC::SyncSubTargetsForDisplay(RefTarget* rt)
{
	if (!rt || rt->m_TEX0.TBW == 0)
		return;

	const u32 buffer_width = pcsx2_max_i(rt->m_TEX0.TBW, 1U);
	const gs_int2& page_size = gs_psm[rt->m_TEX0.PSM].pgs;

	for (RefTarget* t : m_dst[RenderTarget])
	{
		if (t == rt)
			continue;

		if (t->m_TEX0.TBP0 <= rt->m_TEX0.TBP0 || t->m_TEX0.TBP0 > rt->UnwrappedEndBlock())
			continue;
		if (t->m_TEX0.TBW != rt->m_TEX0.TBW || t->m_TEX0.PSM != rt->m_TEX0.PSM)
			continue;
		// Only if the sub-target's content is newer than the enclosing
		// target's: stale sub-targets must not overwrite fresh draws.
		if (t->m_last_draw <= rt->m_last_draw)
			continue;

		const u32 page_offset = (t->m_TEX0.TBP0 - rt->m_TEX0.TBP0) >> 5;
		if (page_offset % buffer_width)
			continue;

		const int y_offset = (page_offset / buffer_width) * page_size.y;
		const GSVector4i copy_rect = t->m_valid.rintersect(GSVector4i(0, 0, rt->m_unscaled_size.x, rt->m_unscaled_size.y - y_offset));
		if (copy_rect.rempty())
			continue;

		t->Update();

		if (t->m_scale == rt->m_scale)
			g_ref_device->CopyRect(t->m_texture, rt->m_texture,
				GSVector4i(GSVector4(copy_rect) * GSVector4(t->m_scale)),
				static_cast<u32>(copy_rect.x * rt->m_scale), static_cast<u32>((copy_rect.y + y_offset) * rt->m_scale));
		else
		{
			const GSVector4 src_rect = GSVector4(copy_rect) * GSVector4(t->m_scale) / GSVector4(t->m_texture->GetSize()).xyxy();
			const GSVector4 dst_rect = (GSVector4(copy_rect) + GSVector4(0.0f, static_cast<float>(y_offset), 0.0f, static_cast<float>(y_offset))) * GSVector4(rt->m_scale);
			g_ref_device->StretchRect(t->m_texture, src_rect, rt->m_texture, dst_rect, ShaderConvert::COPY, false);
		}
	}
}

RefTarget* RefTC::LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback)
{
	RefTarget* dst = LookupTarget(TEX0, size, scale, RenderTarget, true, 0, true);
	if (dst)
		return dst;

	// Didn't find a target, check if the frame was uploaded.

	bool can_create = is_feedback;

	if (!is_feedback && g_ref_hw->DrawTransferCount() > 0)
	{
		const GSVector4i newrect = GSVector4i::loadh(size);
		const u32 rect_end = RefLM::GetUnwrappedEndBlockAddress(TEX0.TBP0, TEX0.TBW, TEX0.PSM, newrect);

		RefHW* const hw = g_ref_hw;
		const gs_upload_queue* const transfers = hw->DrawTransfers();
		GSVector4i eerect = GSVector4i::zero();
		const int last_draw = hw->LastDrawTransfer().draw;

		/* (backwards; a transfer erased is the one just looked at, so the
		 * walk goes on with the one before it as it would) */
		for (u32 n = hw->DrawTransferCount(); n-- > 0;)
		{
			const gs_upload_queue* const iter = &transfers[n];
			// Would be nice to make this 100, but B-Boy seems to rely on data uploaded ~200 draws ago. Making it bigger for now to be safe.
			if (last_draw - iter->draw > 500)
				break;

			const u32 transfer_end = RefLM::GetUnwrappedEndBlockAddress(iter->blit.DBP, iter->blit.DBW, iter->blit.DPSM, iter->rect);

			// If the format, and location doesn't overlap
			if (transfer_end >= TEX0.TBP0 && iter->blit.DBP <= rect_end && gs_util_has_compatible_bits(iter->blit.DPSM, TEX0.PSM))
			{
				GSVector4i targetr = iter->rect;

				if (eerect.rempty())
					eerect = targetr;
				else
					eerect = eerect.runion(targetr);

				if (iter->zero_clear && iter->draw == last_draw)
				{
					can_create = false;
					break;
				}

				if (iter->blit.DBP == TEX0.TBP0 && transfer_end == rect_end)
					hw->EraseDrawTransfer(n);

				// In theory it might not be a full rect, but it should be enough to display *something*.
				// It's also possible we haven't saved enough of the transfers to fill the rect if the game draws the picture in lots of small transfers.
				can_create = true;
				break;
			}
		}
	}

	return can_create ? CreateTarget(TEX0, size, size, scale, RenderTarget, true, 0, true) : nullptr;
}

void RefTC::ScaleTargetForDisplay(RefTarget* t, const GIFRegTEX0& dispfb, int real_w, int real_h)
{
	// This handles a case where you have two images stacked on top of one another (usually FMVs), and
	// the size of the top framebuffer is larger than the height of the image. Usually happens when
	// conservative FB is on, as off it'll create a 1280 high framebuffer.

	// The game alternates DISPFB between the top image, where the block pointer matches the target,
	// but when it switches to the other buffer, LookupTarget() will score a partial match on the target
	// because e.g. 448 < 512, but the target doesn't actually contain the full image. This usually leads
	// to flickering. Test case: Neo Contra intro FMVs.

	// So, for these cases, we simply expand the target to include both images, based on the read height.
	// It won't affect normal rendering, since that doesn't go through this path.

	// Compute offset into the target that we'll start reading from.
	const int delta = dispfb.TBP0 - t->m_TEX0.TBP0;
	int y_offset = 0;
	if (delta > 0 && t->m_TEX0.TBW != 0)
	{
		const int pages = delta >> 5u;
		const int y_pages = pages / t->m_TEX0.TBW;
		y_offset = y_pages * gs_psm[t->m_TEX0.PSM].pgs.y;
	}

	// Take that into consideration to find the extent of the target which will be sampled.
	GSTexture* old_texture = t->m_texture;
	const float scale = t->m_scale;
	const int old_width = t->m_unscaled_size.x;
	const int old_height = t->m_unscaled_size.y;
	const int needed_height = pcsx2_min_i(real_h + y_offset, REF_MAX_FRAMEBUFFER_HEIGHT);
	const int needed_width = pcsx2_min_i(real_w, static_cast<int>(dispfb.TBW * 64));
	if (needed_height <= t->m_unscaled_size.y && needed_width <= t->m_unscaled_size.x)
		return;
	// We're expanding, so create a new texture.
	const int new_height = pcsx2_max_i(t->m_unscaled_size.y, needed_height);
	const int new_width = pcsx2_max_i(t->m_unscaled_size.x, needed_width);
	const int scaled_new_height = static_cast<int>(ceilf(static_cast<float>(new_height) * scale));
	const int scaled_new_width = static_cast<int>(ceilf(static_cast<float>(new_width) * scale));
	GSTexture* new_texture = g_ref_device->CreateRenderTarget(scaled_new_width, scaled_new_height, GSTexture::Format::Color, false);
	// Memory allocation failure, do our best to hobble along.
	if (!new_texture)
		return;

	// Fill the new texture with the old data, and discard the old texture.
	g_ref_device->StretchRect(old_texture, new_texture, GSVector4(old_texture->GetSize()).zwxy(), ShaderConvert::COPY, false);
	m_target_memory_usage = (m_target_memory_usage - old_texture->GetMemUsage()) + new_texture->GetMemUsage();
	g_ref_device->Recycle(old_texture);
	t->m_texture = new_texture;
	t->m_unscaled_size = GSVector2i(new_width, new_height);

	RGBAMask rgba;
	rgba._u32 = gs_util_channel_mask(t->m_TEX0.PSM);
	// We unconditionally preload the frame here, because otherwise we'll end up with blackness for one frame (when the expand happens).
	const int preload_width = t->m_TEX0.TBW * 64;
	if (old_width < preload_width && old_height < needed_height)
	{
		const GSVector4i right(old_width, 0, preload_width, needed_height);
		const GSVector4i bottom(0, old_height, old_width, needed_height);
		AddDirtyRectTarget(t, right, t->m_TEX0.PSM, t->m_TEX0.TBW, rgba);
		AddDirtyRectTarget(t, bottom, t->m_TEX0.PSM, t->m_TEX0.TBW, rgba);
	}
	else
	{
		const GSVector4i newrect = GSVector4i((old_height < new_height) ? 0 : old_width,
			(old_width < preload_width) ? 0 : old_height,
			preload_width, needed_height);
		AddDirtyRectTarget(t, newrect, t->m_TEX0.PSM, t->m_TEX0.TBW, rgba);
	}

	// Inject the new size back into the cache.
	GetTargetSize(t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, 0, static_cast<u32>(needed_height));
}

void RefTC::InvalidateContainedTargets(u32 start_bp, u32 end_bp, u32 write_psm)
{
	const bool preserve_alpha = (gs_psm[write_psm].trbpp == 24);
	for (int type = 0; type < 2; type++)
	{
		auto& list = m_dst[type];
		for (auto i = list.begin(); i != list.end();)
		{
			RefTarget* const t = *i;
			if (start_bp != t->m_TEX0.TBP0 && (t->m_TEX0.TBP0 < start_bp || t->UnwrappedEndBlock() > end_bp))
			{
				++i;
				continue;
			}

			RefInvalidateSources(t);

			t->m_valid_alpha_low &= preserve_alpha;
			t->m_valid_alpha_high &= preserve_alpha;
			t->m_valid_rgb = false;

			// Don't keep partial depth buffers around.
			if ((!t->m_valid_alpha_low && !t->m_valid_alpha_high && !t->m_valid_rgb) || type == DepthStencil)
			{
				auto& rev_list = m_dst[1 - type];
				for (auto j = rev_list.begin(); j != rev_list.end();)
				{
					RefTarget* const rev_t = *j;
					if (rev_t->m_TEX0.TBP0 == t->m_TEX0.TBP0 && gs_psm[rev_t->m_TEX0.PSM].bpp == gs_psm[t->m_TEX0.PSM].bpp)
					{
						rev_t->m_was_dst_matched = false;
						break;
					}
					++j;
				}

				i = list.erase(i);
				RefDestroy(t);
				continue;
			}

			++i;
		}
	}
}

void RefTC::InvalidateVideoMemType(int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only,
	const RefTarget* keep)
{
	auto& list = m_dst[type];
	for (auto i = list.begin(); i != list.end(); ++i)
	{
		RefTarget* const t = *i;
		// The caller's own target, which it has just drawn to, stays.
		if (bp != t->m_TEX0.TBP0 || (dirty_only && t->m_dirty.empty()) || t == keep)
			continue;

		const gs_psm_attr& psm_s = gs_psm[write_psm];
		const bool new_valid_alpha_low = t->m_valid_alpha_low && (psm_s.trbpp == 24 || (psm_s.trbpp == 32 && (write_fbmsk & 0x0F000000) == 0x0F000000));
		const bool new_valid_alpha_high = t->m_valid_alpha_high && (psm_s.trbpp == 24 || (psm_s.trbpp == 32 && (write_fbmsk & 0xF0000000) == 0xF0000000));
		const bool new_valid_rgb = t->m_valid_rgb && (psm_s.trbpp >= 24 && (write_fbmsk & 0x00FFFFFF) == 0x00FFFFFF);

		// Don't bother trying to keep partial depth buffers around.
		if ((new_valid_alpha_low || new_valid_alpha_high || new_valid_rgb) &&
			(type != DepthStencil || (gs_psm[t->m_TEX0.PSM].trbpp == 24 && new_valid_rgb)))
		{
			t->m_valid_alpha_low = new_valid_alpha_low;
			t->m_valid_alpha_high = new_valid_alpha_high;
			t->m_valid_rgb = new_valid_rgb;
			break;
		}


		// Need to also remove any sources which reference this target.
		RefInvalidateSources(t);

		// If we dst_matched and copied, no need to keep it marked as a copy if the original no longer exists.
		auto& rev_list = m_dst[1 - type];
		for (auto j = rev_list.begin(); j != rev_list.end();)
		{
			RefTarget* const rev_t = *j;
			if (rev_t->m_TEX0.TBP0 == t->m_TEX0.TBP0 && gs_psm[rev_t->m_TEX0.PSM].bpp == gs_psm[t->m_TEX0.PSM].bpp)
			{
				rev_t->m_was_dst_matched = false;
				break;
			}
			++j;
		}

		list.erase(i);
		RefDestroy(t);
		break;
	}
}
