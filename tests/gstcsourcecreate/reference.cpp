/* SPDX-License-Identifier: LGPL-3.0+ */
/* The texture cache's source creation as it was in C++ (GSTextureCache.cpp
 * before GSTCSourceCreate.c), names changed to the test's. */
#include "reference.h"

RefSource* RefTC::CreateSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, RefTarget* dst, bool half_right, int x_offset, int y_offset, const GSVector2i* lod, const GSVector4i* src_range, GSTexture* gpu_clut, GSTCSourceRegion region, int page_gather)
{
	const gs_psm_attr& psm = gs_psm[TEX0.PSM];
	RefSource* src;

	/* A source from local memory reads what parked targets drew there. */
	if (!dst)
		FlushParked(TEX0.TBP0, RefUnwrappedEnd(TEX0.TBP0, TEX0.TBW, TEX0.PSM,
			GSVector4i(0, 0, 1 << TEX0.TW, 1 << TEX0.TH)));
	src = NewSource(TEX0, TEXA);
	if (!src)
		return nullptr;

	// For debugging, we have an option to force copies instead of sampling the target directly.
	static constexpr bool force_target_copy = false;

	// Normally we wouldn't use the region with targets, but for the case where we're drawing UVs and the
	// clamp rectangle exceeds the TW/TH (which is now unused), we do need to use it. Timesplitters 2 does
	// its frame blending effect using a smaller TW/TH, *and* triangles instead of sprites just to be extra
	// annoying.
	// Be careful with offset targets as we can end up sampling the wrong part/not enough, but TW/TH can be nonsense, so we take the biggest one if there is an RT(dst).
	// DBZ BT3 uses a region clamp offset when processing 2 player split screen and they set it 1 pixel too wide, meaning this code gets triggered.
	// TS2 has junk small TW and TH, but the region makes more sense for the draw.
	int tw = pcsx2_max_i(region.IsFixedTEX0W(1 << TEX0.TW) ? static_cast<int>(region.GetWidth()) : (1 << TEX0.TW), dst ? (1 << TEX0.TW) : 0);
	int th = pcsx2_max_i(region.IsFixedTEX0H(1 << TEX0.TH) ? static_cast<int>(region.GetHeight()) : (1 << TEX0.TH), dst ? (1 << TEX0.TH) : 0);

	int tlevels = 1;
	if (lod)
	{
		// lod won't contain the full range when using basic mipmapping, only that
		// which is hashed, so we just allocate the full thing.
		tlevels = (g_ref_mipmap_mode >= GS_MIPMAP_ENABLED) ?
		pcsx2_min_i(lod->y - lod->x + 1, gs_device_mipmap_levels_for_size(tw, th)) : -1;
		src->m_lod = *lod;
	}

	bool hack = false;
	bool channel_shuffle = false;

	// An indexed read of a target is converted below, offset and all; only
	// a colour read (or a channel shuffle) can sample the target in place.
	const bool indexed_from_target = dst && (TEX0.PSM == PSMT8 || (TEX0.PSM == PSMT4 && g_ref_device.Features().indexed4_conversion)) &&
		!g_ref_renderer.TestChannelShuffle(dst);

	if (dst && page_gather)
	{
		/* Corrected partial-page oracle: never copy past the allocation.
		 * The read's pages, each copied from its place in the target to
		 * its place in the read. The texture runs from texel 0 to the end
		 * of the pages read; what is not a page of the target stays clear. */
		const GSVector2i& pgs = psm.pgs;
		const float scale = dst->m_scale;
		const GSVector4i& rr = *src_range;
		const u32 bw = pcsx2_max_u(TEX0.TBW, 1u);
		const u32 tbw = pcsx2_max_u(dst->m_TEX0.TBW, 1u);
		const int px1 = (ReadEndX(bw, TEX0.PSM, rr) - 1) / pgs.x, py1 = (rr.w - 1) / pgs.y;
		const int w = pcsx2_min_i((px1 + 1) * pgs.x, tw), h = pcsx2_min_i((py1 + 1) * pgs.y, th);
		const int sw = static_cast<int>(ceilf(scale * w)), sh = static_cast<int>(ceilf(scale * h));
		GSTexture* dTex = g_ref_device.CreateRenderTarget(sw, sh, GSTexture::Format::Color, true);
		int px, py;
		if (!dTex)
		{
			gs_tc_source_delete(src, &m_source_memory_usage);
			return nullptr;
		}
		m_source_memory_usage += dTex->GetMemUsage();
		dst->Update();
		for (py = rr.y / pgs.y; py <= py1; py++)
		{
			for (px = rr.x / pgs.x; px <= px1; px++)
			{
				const u32 block = TEX0.TBP0 + static_cast<u32>(py * static_cast<int>(bw) + px) * GS_BLOCKS_PER_PAGE;
				u32 n;
				int sx, sy;
				const int cw = pcsx2_min_i(pgs.x, w - px * pgs.x);
				const int ch = pcsx2_min_i(pgs.y, h - py * pgs.y);
				if (block < dst->m_TEX0.TBP0 || block >= dst->UnwrappedEndBlock() || px * pgs.x >= w || py * pgs.y >= h)
					continue;
				n = (block - dst->m_TEX0.TBP0) >> 5;
				sx = static_cast<int>((n % tbw) * pgs.x);
				sy = static_cast<int>((n / tbw) * pgs.y);
				if (sx + cw > dst->m_unscaled_size.x || sy + ch > dst->m_unscaled_size.y)
					continue;
				if (dst->m_rt_alpha_scale)
				{
					const GSVector4 sRectF = GSVector4(sx, sy, sx + cw, sy + ch) * GSVector4(scale) / GSVector4(dst->m_texture->GetWidth(), dst->m_texture->GetHeight()).xyxy();
					const GSVector4 dRect = GSVector4(px * pgs.x, py * pgs.y, px * pgs.x + cw, py * pgs.y + ch) * GSVector4(scale);
					g_ref_device.StretchRect(dst->m_texture, sRectF, dTex, dRect, ShaderConvert::RTA_DECORRECTION, false);
				}
				else
					g_ref_device.CopyRect(dst->m_texture, dTex, GSVector4i(GSVector4(sx, sy, sx + cw, sy + ch) * GSVector4(scale)),
						static_cast<int>(px * pgs.x * scale), static_cast<int>(py * pgs.y * scale));
			}
		}

		src->m_texture = dTex;
		src->m_unscaled_size = GSVector2i(w, h);
		src->m_scale = scale;
		src->m_end_block = dst->m_end_block;
		src->m_target = true;
		src->m_from_target = reinterpret_cast<GSTCTarget*>(static_cast<gs_tc_target*>(dst));
		src->m_from_target_TEX0 = dst->m_TEX0;
		src->m_32_bits_fmt = dst->m_32_bits_fmt;
		src->m_valid_alpha_minmax = true;
		src->m_alpha_minmax.min = dst->m_alpha_min;
		src->m_alpha_minmax.max = dst->m_alpha_max;
		if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
		{
			src->m_alpha_minmax.min = TEXA.AEM ? 0 : TEXA.TA0;
			src->m_alpha_minmax.max = TEXA.TA0;
		}
		if (g_ref_renderer.IsTBPFrameOrZ(dst->m_TEX0.TBP0))
			m_temporary_source = src;
	}
	else if (dst && (x_offset != 0 || y_offset != 0) && !indexed_from_target)
	{
		const float scale = dst->m_scale;
		const int x = static_cast<int>(scale * x_offset);
		const int y = static_cast<int>(scale * y_offset);
		const int w = static_cast<int>(ceilf(scale * tw));
		const int h = static_cast<int>(ceilf(scale * th));

		dst->Update();

		// If we have a source larger than the target (from tex-in-rt), texelFetch() for target region will return black.
		if constexpr (force_target_copy)
		{
			// If we have a source larger than the target, we need to clear it, otherwise we'll read junk
			const bool outside_target = ((x + w) > dst->m_texture->GetWidth() || (y + h) > dst->m_texture->GetHeight());
			GSTexture* sTex = dst->m_texture;
			/* A target when the copy is a draw (the alpha rescaled), which a
			 * plain texture cannot take on D3D. */
			GSTexture* dTex = (outside_target || dst->m_rt_alpha_scale) ?
								  g_ref_device.CreateRenderTarget(w, h, GSTexture::Format::Color, true) :
								  g_ref_device.CreateTexture(w, h, tlevels, GSTexture::Format::Color, true);
			if (!dTex)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += dTex->GetMemUsage();

			// copy the rt in
			const GSVector4i area(GSVector4i(x, y, x + w, y + h).rintersect(GSVector4i(sTex->GetSize()).zwxy()));
			if (!area.rempty())
			{
				if (dst->m_rt_alpha_scale)
				{
					/* The copy below, with the alpha rescaled: the area at the
					 * source's size, to the texture's origin. */
					const GSVector4 sRectF = GSVector4(area) / GSVector4(sTex->GetWidth(), sTex->GetHeight()).xyxy();
					g_ref_device.StretchRect(
						sTex, sRectF, dTex, GSVector4(area) - GSVector4(area).xyxy(), ShaderConvert::RTA_DECORRECTION, false);
				}
				else
					g_ref_device.CopyRect(sTex, dTex, area, 0, 0);
			}

			src->m_texture = dTex;
			src->m_unscaled_size = GSVector2i(tw, th);
		}
		else
		{
			if (x_offset < 0 && region.HasX())
				src->m_region.SetX(x_offset, region.GetMaxX() + x_offset);
			else
				src->m_region.SetX(x_offset, x_offset + tw);
			if (y_offset < 0 && region.HasY())
				src->m_region.SetY(y_offset, region.GetMaxY() + y_offset);
			else
				src->m_region.SetY(y_offset, y_offset + th);

			src->m_target_direct = true;
			src->m_texture = dst->m_texture;
			src->m_unscaled_size = dst->m_unscaled_size;
			src->m_shared_texture = true;

			channel_shuffle = g_ref_renderer.TestChannelShuffle(dst);
		}

		// Invalidate immediately on recursive draws, because if we don't here, InvalidateVideoMem() will.
		if (g_ref_renderer.IsTBPFrameOrZ(dst->m_TEX0.TBP0))
			m_temporary_source = src;

		// Keep a trace of origin of the texture
		src->m_scale = scale;
		src->m_end_block = dst->m_end_block;
		src->m_target = true;
		src->m_from_target = reinterpret_cast<GSTCTarget*>(static_cast<gs_tc_target*>(dst));
		src->m_from_target_TEX0 = dst->m_TEX0;

		src->m_valid_alpha_minmax = true;
		if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
		{
			src->m_alpha_minmax.min = TEXA.AEM ? 0 : TEXA.TA0;
			src->m_alpha_minmax.max = TEXA.TA0;
		}
		else
		{
			src->m_alpha_minmax.min = dst->m_alpha_min;
			src->m_alpha_minmax.max = dst->m_alpha_max;

			if (!dst->m_32_bits_fmt)
			{
				const bool using_both = (src->m_alpha_minmax.min ^ src->m_alpha_minmax.max) & 128;
				const bool using_ta1 = (src->m_alpha_minmax.max & 128);

				src->m_alpha_minmax.min = TEXA.AEM ? 0 : (using_both ? pcsx2_min_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
				src->m_alpha_minmax.max = (using_both ? pcsx2_max_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
			}
		}
		src->m_32_bits_fmt = dst->m_32_bits_fmt;

		if (psm.pal > 0)
		{
			// Attach palette for GPU texture conversion
			AttachPaletteToSource(src, psm.pal, true, true);
		}
	}
	else if (dst)
	{
		// TODO: clean up this mess

		ShaderConvert shader = dst->m_type != RenderTarget ? ShaderConvert::FLOAT32_TO_RGBA8 : ShaderConvert::COPY;
		channel_shuffle = g_ref_renderer.TestChannelShuffle(dst);

		/* A 4-bit read of a target comes here only where the device converts
		 * it (indexed4_conversion), through the same pass as an 8-bit one. */
		const bool is_8bits = (TEX0.PSM == PSMT8 || (TEX0.PSM == PSMT4 && g_ref_device.Features().indexed4_conversion)) && !channel_shuffle;
		if (is_8bits)
			shader = ShaderConvert::RGBA_TO_8I;

		if (gs_psm[TEX0.PSM].bpp > 8)
		{
			src->m_32_bits_fmt = dst->m_32_bits_fmt;
		}

		// Keep a trace of origin of the texture
		src->m_target = true;
		src->m_unscaled_size = GSVector2i(pcsx2_min_i(dst->m_unscaled_size.x, tw), pcsx2_min_i(dst->m_unscaled_size.y, th));
		src->m_from_target = reinterpret_cast<GSTCTarget*>(static_cast<gs_tc_target*>(dst));
		src->m_from_target_TEX0 = dst->m_TEX0;
		src->m_valid_rect = dst->m_valid;
		src->m_end_block = dst->m_end_block;

		// Do this first as we could be adding in alpha from an upgraded 24bit target.
		dst->Update();

		src->m_valid_alpha_minmax = true;
		if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
		{
			src->m_alpha_minmax.min = TEXA.AEM ? 0 : TEXA.TA0;
			src->m_alpha_minmax.max = TEXA.TA0;
		}
		else
		{
			src->m_alpha_minmax.min = dst->m_alpha_min;
			src->m_alpha_minmax.max = dst->m_alpha_max;

			if (!dst->m_32_bits_fmt)
			{
				const bool using_both = (src->m_alpha_minmax.min ^ src->m_alpha_minmax.max) & 128;
				const bool using_ta1 = (src->m_alpha_minmax.max & 128);

				src->m_alpha_minmax.min = TEXA.AEM ? 0 : (using_both ? pcsx2_min_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
				src->m_alpha_minmax.max = (using_both ? pcsx2_max_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
			}
		}
		src->m_32_bits_fmt = dst->m_32_bits_fmt;

		// Rounding up should never exceed the texture size (since it itself should be rounded up), but just in case.
		GSVector2i new_size(
			pcsx2_min_i(static_cast<int>(ceilf(static_cast<float>(src->m_unscaled_size.x) * dst->m_scale)), dst->m_texture->GetWidth()),
			pcsx2_min_i(static_cast<int>(ceilf(static_cast<float>(src->m_unscaled_size.y) * dst->m_scale)), dst->m_texture->GetHeight()));

		// The indexed conversion can carry an integer scale through, since a
		// texel of the 8-bit view is a fixed part of one target pixel.
		const bool scaled_8bits = is_8bits && dst->m_scale > 1.0f && floorf(dst->m_scale) == dst->m_scale;
		if (is_8bits)
		{
			src->m_unscaled_size.x = tw;
			src->m_unscaled_size.y = th;
			new_size.x = scaled_8bits ? static_cast<int>(tw * dst->m_scale) : tw;
			new_size.y = scaled_8bits ? static_cast<int>(th * dst->m_scale) : th;
		}

		// pitch conversion

		// FIXME: timesplitters blurs the render target by blending itself over a couple of times
		if (dst->m_TEX0.TBW == TEX0.TBW && tw < 1024)
			hack = true;
		// width/height conversion

		const float scale = (is_8bits && !scaled_8bits) ? 1.0f : dst->m_scale;
		src->m_scale = scale;
		src->m_scaled_indexed = scaled_8bits;

		GSVector4i sRect = GSVector4i::loadh(new_size);
		int destX = 0;
		int destY = 0;

		// Create a cleared RT if we somehow end up with an empty source rect (because the RT isn't large enough).
		const bool source_rect_empty = sRect.rempty();
		const bool use_texture = (shader == ShaderConvert::COPY && !source_rect_empty);
		GSVector4i region_rect = GSVector4i(0, 0, tw, th);

		if (half_right)
		{
			// You typically hit this code in snow engine game. Dstsize is the size of of Dx/GL RT
			// which is set to some arbitrary number. h/w are based on the input texture
			// so the only reliable way to find the real size of the target is to use the TBW value.
			const int half_width = static_cast<int>(dst->m_TEX0.TBW * (64 / 2));
			if (half_width < dst->m_unscaled_size.x)
			{
				const int copy_width = pcsx2_min_i(half_width, dst->m_unscaled_size.x - half_width);
				region_rect = GSVector4i(half_width, 0, half_width + copy_width, th);

				sRect = sRect.blend32<5>(GSVector4i(GSVector4(region_rect.rintersect(dst->GetUnscaledRect())) * GSVector4(dst->m_scale)));
				new_size.x = sRect.width();
				src->m_unscaled_size.x = copy_width;
			}
		}

		// Assuming everything matches up, instead of copying the target, we can just sample it directly.
		// It's the same as doing the copy first, except we save GPU time.
		// TODO: We still need to copy if the TBW is mismatched. Except when TBW <= 1 (Jak 2).
		const GSVector2i dst_texture_size = dst->m_texture->GetSize();
		if ((!half_right || region_rect.z >= dst->m_unscaled_size.x) && // not a smaller subsample
			use_texture && // not reinterpreting the RT
			!force_target_copy)
		{
			// sample the target directly
			src->m_texture = dst->m_texture;
			src->m_target_direct = true;
			src->m_scale = dst->m_scale;
			src->m_unscaled_size = dst->m_unscaled_size;
			src->m_shared_texture = true;
			src->m_32_bits_fmt = dst->m_32_bits_fmt;

			// kill source immediately if it's the RT/DS, because that'll get invalidated immediately
			if (g_ref_renderer.IsTBPFrameOrZ(dst->m_TEX0.TBP0) || channel_shuffle)
			{
				m_temporary_source = src;
			}
			else if (new_size != dst_texture_size)
			{
				// if the size doesn't match, we need to engage shader sampling.
				if (new_size.x != dst_texture_size.x)
					src->m_region.SetX(region_rect.x, region_rect.z);
				if (new_size.y != dst_texture_size.y)
					src->m_region.SetY(region_rect.y, region_rect.w);
			}
		}
		else
		{
			// Don't be fooled by the name. 'dst' is the old target (hence the input)
			// 'src' is the new texture cache entry (hence the output)
			GSTexture* sTex = dst->m_texture;
			/* (a target, too, when the alpha is rescaled: that copy is a draw) */
			GSTexture* dTex = (use_texture && !dst->m_rt_alpha_scale) ?
								  g_ref_device.CreateTexture(new_size.x, new_size.y, 1, GSTexture::Format::Color) :
								  g_ref_device.CreateRenderTarget(new_size.x, new_size.y, GSTexture::Format::Color,
									  source_rect_empty || destX != 0 || destY != 0);
			if (!dTex)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += dTex->GetMemUsage();
			src->m_texture = dTex;

			if (use_texture)
			{
				if (dst->m_rt_alpha_scale)
				{
					/* The copy below, with the alpha rescaled: sRect to destX,destY. */
					const GSVector4 sRectF = GSVector4(sRect) / GSVector4(sTex->GetWidth(), sTex->GetHeight()).xyxy();
					g_ref_device.StretchRect(
						sTex, sRectF, dTex, GSVector4(destX, destY, destX + sRect.width(), destY + sRect.height()), ShaderConvert::RTA_DECORRECTION, false);
				}
				else
					g_ref_device.CopyRect(sTex, dTex, sRect, destX, destY);
			}
			else if (!source_rect_empty)
			{
				if (is_8bits)
				{
					if (dst->m_rt_alpha_scale)
					{
						dst->UnscaleRTAlpha();
						sTex = dst->m_texture;
					}

					g_ref_device.ConvertToIndexedTexture(sTex, dst->m_scale, x_offset, y_offset,
						pcsx2_max_u(dst->m_TEX0.TBW, 1u) * 64, dst->m_TEX0.PSM, dTex,
						pcsx2_max_u(TEX0.TBW, 1u) * 64, TEX0.PSM);
				}
				else
				{
					if (dst->m_rt_alpha_scale && shader == ShaderConvert::COPY)
						shader = ShaderConvert::RTA_DECORRECTION;

					const GSVector4 sRectF = GSVector4(sRect) / GSVector4(1, 1, sTex->GetWidth(), sTex->GetHeight());
					g_ref_device.StretchRect(
						sTex, sRectF, dTex, GSVector4(destX, destY, new_size.x, new_size.y), shader, false);
				}

			}
		}

		// GH: by default (m_paltex == 0) GS converts texture to the 32 bit format
		// However it is different here. We want to reuse a Render Target as a texture.
		// Because the texture is already on the GPU, CPU can't convert it.
		if (psm.pal > 0)
		{
			AttachPaletteToSource(src, psm.pal, true, true);
		}

		dst->m_half_pixel_shift = hack;
	}
	else
	{
		if (GSUtil::GetChannelMask(TEX0.PSM) == 0xf && TEX0.TBP0 != g_ref_renderer.GetCachedCtx()->FRAME.Block() && TEX0.TBP0 != g_ref_renderer.GetCachedCtx()->ZBUF.Block())
		{
			// Kill any possible targets we missed, they might be wrong now.
			InvalidateVideoMemType(RenderTarget, TEX0.TBP0, TEX0.PSM, g_ref_renderer.GetCachedCtx()->FRAME.FBMSK, true);
			InvalidateVideoMemType(DepthStencil, TEX0.TBP0, TEX0.PSM, g_ref_renderer.GetCachedCtx()->FRAME.FBMSK, true);
		}

		// the clut, for the hash of a texture that is not indexed
		bool paltex = (g_ref_gpu_palette && psm.pal > 0) || gpu_clut;
		const u32* clut = (psm.pal > 0) ? static_cast<const u32*>(g_ref_clut) : nullptr;

		// adjust texture size to fit
		tw = region.HasX() ? region.GetWidth() : tw;
		th = region.HasY() ? region.GetHeight() : th;
		src->m_region = region;
		src->m_unscaled_size = GSVector2i(tw, th);
		src->m_scale = 1.0f;

		// try the hash cache
		if ((src->m_from_hash_cache = LookupHashCache(TEX0, TEXA, paltex, clut, lod, region)) != nullptr)
		{
			src->m_texture = src->m_from_hash_cache->texture;
			src->m_alpha_minmax = src->m_from_hash_cache->alpha_minmax;
			src->m_valid_alpha_minmax = src->m_from_hash_cache->valid_alpha_minmax;

			if (gpu_clut)
				AttachPaletteToSource(src, gpu_clut);
			else if (psm.pal > 0)
				AttachPaletteToSource(src, psm.pal, paltex, false);
		}
		else if (paltex)
		{
			src->m_texture = g_ref_device.CreateTexture(tw, th, tlevels, GSTexture::Format::UNorm8);
			if (!src->m_texture)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += src->m_texture->GetMemUsage();
			if (gpu_clut)
				AttachPaletteToSource(src, gpu_clut);
			else
				AttachPaletteToSource(src, psm.pal, true, true);
		}
		else
		{
			src->m_texture = g_ref_device.CreateTexture(tw, th, tlevels, GSTexture::Format::Color);
			if (!src->m_texture)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += src->m_texture->GetMemUsage();
			if (gpu_clut)
				AttachPaletteToSource(src, gpu_clut);
			else if (psm.pal > 0)
				AttachPaletteToSource(src, psm.pal, false, true);
		}

		// kill source immediately after the draw if it's the RT, because that'll get invalidated immediately.
		// Only a source that was made is kept for that; one that failed is gone.
		if (g_ref_renderer.IsTBPFrameOrZ(TEX0.TBP0, true) && g_ref_renderer.ChannelsSharedTEX0FRAME())
			m_temporary_source = src;
	}

	if (src != m_temporary_source)
	{
		src->SetPages();
		m_src.Add(src, TEX0);
	}

	return src;
}
