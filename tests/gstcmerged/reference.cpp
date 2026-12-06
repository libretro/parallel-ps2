/* SPDX-License-Identifier: LGPL-3.0+ */
/* The texture cache's merged source as it was in C++ (GSTextureCache.cpp
 * before GSTCSourceCreate.c's), names changed to the test's, with the two
 * fixes made since marked. */
#include "reference.h"

static struct gs_scratch s_scratch_merged_done;
static struct gs_scratch s_scratch_merged_queue;
void RefMergedInit()
{
	gs_scratch_get(&s_scratch_merged_done, 4096 / 8);
	gs_scratch_get(&s_scratch_merged_queue, sizeof(gs_multi_stretch_rect) * 4096 * 2);
}
void RefMergedFree()
{
	gs_scratch_free(&s_scratch_merged_done);
	gs_scratch_free(&s_scratch_merged_queue);
}

RefSource* RefTC::CreateMergedSource(GIFRegTEX0 TEX0, GIFRegTEXA TEXA, GSTCSourceRegion region, float scale)
{
	// We *should* be able to use the TBW here as an indicator of size... except Destroy All Humans 2 sets
	// TBW to 10, and samples from 64 through 703... which means it'd be grabbing the next row at the end.
	const int tex_width = pcsx2_max_i(64 * TEX0.TBW, region.GetMaxX());
	const int tex_height = region.HasY() ? region.GetHeight() : (1 << TEX0.TH);
	const int scaled_width = static_cast<int>(static_cast<float>(tex_width) * scale);
	const int scaled_height = static_cast<int>(static_cast<float>(tex_height) * scale);

	// Compute new end block based on size.
	const u32 end_block = gs_swizzle_bn(&gs_psm[TEX0.PSM].info, tex_width - 1, tex_height - 1, TEX0.TBP0, TEX0.TBW);

	const gs_psm_attr& psm = gs_psm[TEX0.PSM];
	const int page_width = psm.pgs.x;
	const int page_height = psm.pgs.y;
	constexpr int page_blocks = 32;

	// Number of pages to increment by for each row. This may be smaller than tex_width.
	const int row_page_increment = TEX0.TBW;
	const int page_block_increment = row_page_increment * page_blocks;
	const int width_in_pages = (tex_width + (page_width - 1)) / page_width;
	const int height_in_pages = (tex_height + (page_height - 1)) / page_height;
	const int num_pages = width_in_pages * height_in_pages;
	const GSVector4i page_rect(GSVector4i(psm.pgs).zwxy());

	// Temporary texture for preloading local memory.
	const GSOffset lm_off(psm.info, TEX0.TBP0, TEX0.TBW, TEX0.PSM);
	GSTexture* lmtex = nullptr;
	GSTexture::GSMap lmtex_map;
	bool lmtex_mapped = false;

	u8* pages_done = static_cast<u8*>(gs_scratch_at(&s_scratch_merged_done, (num_pages + 7) / 8));

	// Queue of rectangles to copy, we try to batch as many at once as possible.
	// Multiply by 2 in case we need to preload.
	gs_multi_stretch_rect* copy_queue = static_cast<gs_multi_stretch_rect*>(
		gs_scratch_at(&s_scratch_merged_queue, sizeof(gs_multi_stretch_rect) * num_pages * 2));
	if (!pages_done || !copy_queue)
		return nullptr;
	memset(pages_done, 0, (num_pages + 7) / 8);
	u32 copy_count = 0;

	// Page counters.
	u32 start_TBP0 = TEX0.TBP0;
	u32 current_TBP0 = start_TBP0;
	int page_x = 0;
	int page_y = 0;

	// Helper to preload a page.
	auto preload_page = [&TEXA, scale, &psm, &lm_off, &lmtex, &lmtex_map, &lmtex_mapped,
							page_width, page_height, tex_width, tex_height, copy_queue, &copy_count](int dst_x, int dst_y) {
		if (!lmtex)
		{
			lmtex = g_ref_device.CreateTexture(tex_width, tex_height, 1, GSTexture::Format::Color, false);
			if (!lmtex)
				return;

			lmtex_mapped = lmtex->Map(lmtex_map);
		}

		const GSVector4i rect(
			dst_x, dst_y, pcsx2_min_i(dst_x + page_width, tex_width), pcsx2_min_i(dst_y + page_height, tex_height));

		if (lmtex_mapped)
		{
			RefRtx(lm_off, rect, lmtex_map.bits + dst_y * lmtex_map.pitch + dst_x * sizeof(u32),
				lmtex_map.pitch, TEXA);
		}
		else
		{
			// Slow for DX11... page_width * 4 should still be 32 byte aligned for AVX.
			const int pitch = page_width * sizeof(u32);
			RefRtx(lm_off, rect, g_ref_scratch, pitch, TEXA);
			lmtex->Update(rect, g_ref_scratch, pitch);
		}

		// Upload texture -> render target.
		const bool linear = (scale != 1.0f);
		copy_queue[copy_count++] = {GSVector4(rect) / GSVector4(lmtex->GetSize()).xyxy(),
			GSVector4(rect) * GSVector4(scale).xyxy(), lmtex, linear, 0xf};
	};

	// The idea: loop through pages that this texture covers, find targets which overlap, and copy them in.
	// For pages which don't have any targets covering, if preloading is enabled, load that page from local memory.
	// Try to batch as much as possible, ideally this shouldn't be more than a handful of draw calls.
	for (int page_num = 0; page_num < num_pages; page_num++)
	{
		const u32 this_start_block = current_TBP0;
		const u32 this_end_block = (current_TBP0 + page_blocks) - 1;
		bool found = false;

		if (pages_done[page_num / 8] & (1u << (page_num % 8)))
			goto next_page;

		for (auto i = m_dst[RenderTarget].begin(); i != m_dst[RenderTarget].end(); ++i)
		{
			RefTarget* const t = *i;
			if (this_start_block >= t->m_TEX0.TBP0 && this_end_block <= t->m_end_block && GSUtil::HasCompatibleBits(t->m_TEX0.PSM, TEX0.PSM))
			{
				// Can't copy multiple pages when we're past the TBW.. only grab one page at a time then.
				GSVector4i src_rect(page_rect);
				bool copy_multiple_pages = (t->m_TEX0.TBW == TEX0.TBW && page_x < row_page_increment);
				int available_pages_x = 1;
				int available_pages_y = 1;
				if (copy_multiple_pages)
				{
					// TBW matches, we can copy multiple pages.
					available_pages_x = (row_page_increment - page_x);
					available_pages_y = (height_in_pages - page_y);
					src_rect.z = available_pages_x * page_width;
					src_rect.w = available_pages_y * page_height;
				}

				// Why do we do this? Things go really haywire when we try to get surface offsets when
				// the valid rect isn't starting at 0. In most cases, the target has been cleared anyway,
				// so we really should be setting this to 0, not the draw...
				//
				// Guitar Hero needs it, the player meshes don't necessarily touch the corner, and so
				// does Aqua Teen Hunger Force.
				//
				const GSVector4i t_rect(t->m_valid.insert64<0>(0));

				SurfaceOffset so;
				if (this_start_block > t->m_TEX0.TBP0)
				{
					so = SurfaceOffsetOf(this_start_block, TEX0.TBW, TEX0.PSM, src_rect,
						t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, t_rect);
					if (!so.is_valid)
						goto next_page;
				}
				else
				{
					so.is_valid = true;
					so.b2a_offset = src_rect.rintersect(t_rect);
				}

				// Adjust to what the target actually has.
				if (copy_multiple_pages)
				{
					// Min here because we don't want to go off the end of the target.
					available_pages_x = pcsx2_min_i(available_pages_x, (so.b2a_offset.width() + (psm.pgs.x - 1)) / psm.pgs.x);
					available_pages_y = pcsx2_min_i(available_pages_y, (so.b2a_offset.height() + (psm.pgs.y - 1)) / psm.pgs.y);
				}

				// We might not even have a full page valid..
				const bool linear = (scale != t->m_scale);
				const int src_x_end = so.b2a_offset.z;
				const int src_y_end = so.b2a_offset.w;
				int src_y = so.b2a_offset.y;
				int dst_y = page_y * page_height;
				int current_copy_page = page_num;

				for (int copy_page_y = 0; copy_page_y < available_pages_y; copy_page_y++)
				{
					if (src_y >= src_y_end)
						break;

					const int wanted_height = pcsx2_min_i(tex_height - dst_y, page_height);
					const int copy_height = pcsx2_min_i(src_y_end - src_y, wanted_height);
					int src_x = so.b2a_offset.x;
					int dst_x = page_x * page_width;
					int row_page = current_copy_page;

					for (int copy_page_x = 0; copy_page_x < available_pages_x; copy_page_x++)
					{
						if (src_x >= src_x_end)
							break;

						if ((pages_done[row_page / 8] & (1u << (row_page % 8))) == 0)
						{
							pages_done[row_page / 8] |= (1u << (row_page % 8));

							// In case a whole page isn't valid.
							const int wanted_width = pcsx2_min_i(tex_width - dst_x, page_width);
							const int copy_width = pcsx2_min_i(src_x_end - src_x, wanted_width);

							// Preload any missing parts. This will  happen when the valid rect isn't page aligned.
							if (g_ref_preload &&
								(copy_width < wanted_width || copy_height < wanted_height))
								preload_page(dst_x, dst_y);

							copy_queue[copy_count++] = {
								(GSVector4(src_x, src_y, src_x + copy_width, src_y + copy_height) *
									GSVector4(t->m_scale).xyxy()) /
									GSVector4(t->m_texture->GetSize()).xyxy(),
								GSVector4(dst_x, dst_y, dst_x + copy_width, dst_y + copy_height) *
									GSVector4(scale).xyxy(),
								t->m_texture, linear, 0xf};
						}

						row_page++;
						src_x += page_width;
						dst_x += page_width;
					}

					current_copy_page += width_in_pages;
					src_y += page_height;
					dst_y += page_height;
				}

				found = true;
				break;
			}
		}

		if (!found)
		{
			if (g_ref_preload)
			{
				pages_done[page_num / 8] |= (1u << (page_num % 8));

				const int dst_x = page_x * page_width;
				const int dst_y = page_y * page_height;
				preload_page(dst_x, dst_y);
			}
		}

	next_page:
		current_TBP0 += page_blocks;
		page_x++;
		if (page_x == width_in_pages)
		{
			start_TBP0 += page_block_increment;
			current_TBP0 = start_TBP0;
			page_x = 0;
			page_y++;
		}
	}

	// If we didn't find anything, abort.
	if (copy_count == 0)
		return nullptr;

	// Actually do the drawing.
	if (lmtex_mapped)
		lmtex->Unmap();

	// Allocate our render target for drawing everything to.
	GSTexture* dtex = g_ref_device.CreateRenderTarget(scaled_width, scaled_height, GSTexture::Format::Color, true);
	if (!dtex)
	{
		/* (fixed since: local memory's texture was left behind) */
		if (lmtex)
			g_ref_device.Recycle(lmtex);
		return nullptr;
	}

	m_source_memory_usage += dtex->GetMemUsage();

	// Sort rect list by the texture, we want to batch as many as possible together.
	g_ref_device.SortMultiStretchRects(copy_queue, copy_count);
	g_ref_device.DrawMultiStretchRects(copy_queue, copy_count, dtex, ShaderConvert::COPY);

	if (lmtex)
		g_ref_device.Recycle(lmtex);

	RefSource* src = NewSource(TEX0, TEXA);
	if (!src)
	{
		/* (fixed since: the texture stayed counted) */
		m_source_memory_usage -= dtex->GetMemUsage();
		g_ref_device.Recycle(dtex);
		return nullptr;
	}
	src->m_texture = dtex;
	src->m_scale = scale;
	src->m_unscaled_size = GSVector2i(tex_width, tex_height);
	src->m_end_block = end_block;
	src->m_target = true;

	// Can't use the normal SetPages() here, it'll try to use TW/TH, which might be bad.
	const GSOffset offset(gs_psm[TEX0.PSM].info, TEX0.TBP0, TEX0.TBW, TEX0.PSM);
	src->m_pages = offset.pageLooperForRect(GSVector4i(0, 0, tex_width, tex_height));
	m_src.Add(src, TEX0);

	return src;
}
