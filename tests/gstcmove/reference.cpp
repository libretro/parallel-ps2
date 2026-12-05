/* SPDX-License-Identifier: LGPL-3.0+ */
/* The texture cache's moves on targets as it had them in C++, kept as
 * they were but for the names the test gives its types and what they
 * reach. */
#include "reference.h"

bool RefTC::Move(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
{
	if (SBP == DBP && SPSM == DPSM && !gs_psm[SPSM].depth && ShuffleMove(SBP, SBW, SPSM, sx, sy, dx, dy, w, h))
		return true;

	if (SPSM == DPSM && SBW == 1 && SBW == DBW && PageMove(SBP, DBP, SBW, SPSM, sx, sy, dx, dy, w, h))
		return true;

	bool alpha_only = false;

	if (SPSM == PSMT8H && SPSM == DPSM)
		alpha_only = true;

	// TODO: In theory we could do channel swapping on the GPU, but we haven't found anything which needs it so far.
	// Not even going to go down the rabbit hole of palette formats on the GPU.. We shouldn't have any targets with P4/P8 anyway.
	const gs_psm_attr& spsm_s = gs_psm[SPSM];
	const gs_psm_attr& dpsm_s = gs_psm[DPSM];
	if (SPSM != DPSM || ((spsm_s.pal + dpsm_s.pal) != 0 && !alpha_only))
		return false;

	// DX11/12 is a bit lame and can't partial copy depth targets. We could do this with a blit instead,
	// but so far haven't seen anything which needs it.
	const bool renderer_is_directx = g_ref_directx;
	if (renderer_is_directx)
	{
		if (spsm_s.depth || dpsm_s.depth)
			return false;
	}

	if (m_expected_src_bp == static_cast<int>(SBP) && m_expected_dst_bp == static_cast<int>(DBP))
	{
		// Get the new position so we can work out the offset.
		const GSVector4i moved(sx, sy, sx + w, sy + h);
		GSVector4i rect_offset;
		gs_tc_translate_rect_by_page(rect_offset.v, m_remembered_src_bp, m_remembered_src_bp + 1, SBW, SPSM, SBP, SPSM, SBW, moved.v, false);
		rect_offset.x = rect_offset.x - sx;
		rect_offset.y = rect_offset.y - sy;
		sx += rect_offset.x;
		sy += rect_offset.y;
		dx += rect_offset.x;
		dy += rect_offset.y;

		SBP = m_remembered_src_bp;
		DBP = m_remembered_dst_bp;

		m_expected_src_bp = -1;
		m_remembered_src_bp = -1;
		m_expected_dst_bp = -1;
		m_remembered_dst_bp = -1;
	}
	// Look for an exact match on the targets.
	RefTarget* src = GetExactTarget(SBP, SBW, spsm_s.depth ? DepthStencil : RenderTarget, SBP);
	RefTarget* dst = GetExactTarget(DBP, DBW, dpsm_s.depth ? DepthStencil : RenderTarget, DBP);

	if (alpha_only && (!dst || gs_psm[dst->m_TEX0.PSM].bpp != 32))
		return false;

	// Beware of the case where a game might create a larger texture by moving a bunch of chunks around.
	// We use dx/dy == 0 and the TBW check as a safeguard to make sure these go through to local memory.
	// We can also recreate the target if it's previously been created in the height cache with a valid size.
	// Good test case for this is the Xenosaga I cutscene transitions, or Gradius V.
	if (src && !dst && ((dx == 0 && dy == 0 && ((static_cast<u32>(w) + 63) / 64) <= DBW) || HasTargetInHeightCache(DBP, DBW, DPSM, 10)))
	{
		GIFRegTEX0 new_TEX0 = {};
		new_TEX0.TBP0 = DBP;
		new_TEX0.TBW = DBW;
		new_TEX0.PSM = DPSM;

		const GSVector2i target_size = GetTargetSize(DBP, DBW, DPSM, pcsx2_align_up_pow2_u32(w, 64), h);
		dst = LookupTarget(new_TEX0, target_size, src->m_scale, src->m_type, src);
		if (!dst)
			dst = CreateTarget(new_TEX0, target_size, target_size, src->m_scale, src->m_type);
		if (!dst)
			return false;

		dst->UpdateValidity(GSVector4i(dx, dy, dx + w, dy + h));
		dst->m_half_pixel_shift = src->m_half_pixel_shift;
	}

	if (!src || !dst || src->m_scale != dst->m_scale)
		return false;

	// Scale coordinates.
	const float scale = src->m_scale;
	const int scaled_sx = static_cast<int>(sx * scale);
	const int scaled_sy = static_cast<int>(sy * scale);
	const int scaled_dx = static_cast<int>(dx * scale);
	const int scaled_dy = static_cast<int>(dy * scale);
	const int scaled_w = static_cast<int>(w * scale);
	const int scaled_h = static_cast<int>(h * scale);

	// The source isn't in our texture, otherwise it could falsely expand the texture causing a misdetection later, which then renders black.
	if ((scaled_sx + scaled_w) > src->m_texture->GetWidth() || (scaled_sy + scaled_h) > src->m_texture->GetHeight())
		return false;

	// We don't want to copy "old" data that the game has overwritten with writes,
	// so flush any overlapping dirty area.
	src->UpdateIfDirtyIntersects(GSVector4i(sx, sy, sx + w, sy + h));

	// The main point of HW moves is so GPU data can get used as sources. If we don't flush all writes,
	// we're not going to be able to use it as a source.
	dst->Update();

	// Expand the target when we used a more conservative size.
	const int required_dh = scaled_dy + scaled_h;
	if ((scaled_dx + scaled_w) <= dst->m_texture->GetWidth() && required_dh > dst->m_texture->GetHeight())
	{
		int new_height = dy + h;
		if (new_height > REF_MAX_FRAMEBUFFER_HEIGHT)
			return false;

		// Align height to page size, that way we don't do too many small resizes (Dark Cloud).
		new_height = pcsx2_align_up_pow2_u32(new_height, static_cast<unsigned>(gs_psm[DPSM].bs.y));

		// We don't recycle the old texture here, because the height cache will track the new size,
		// so the old size won't get created again.
		GetTargetSize(DBP, DBW, DPSM, 0, new_height);

		if (!dst->ResizeTexture(dst->m_unscaled_size.x, new_height, false))
		{
			// Resize failed, probably ran out of VRAM, better luck next time. Fall back to CPU.
			// We injected the new height into the cache, so hopefully won't happen again.
			return false;
		}
	}

	// Make sure the copy doesn't go out of bounds (it shouldn't).
	if ((scaled_dx + scaled_w) > dst->m_texture->GetWidth() || (scaled_dy + scaled_h) > dst->m_texture->GetHeight())
		return false;

	const bool cover_whole_target = dst->m_type == RenderTarget && GSVector4i(dx, dy, dx + w, dy + h).rintersect(dst->m_valid).eq(dst->m_valid);
	if (!cover_whole_target)
	{
		src->UnscaleRTAlpha();
		dst->UnscaleRTAlpha();
	}

	// If the copies overlap, this is a validation error, so we need to copy to a temporary texture first.
	// DirectX also can't copy to the same texture it's reading from (except potentially with enhanced barriers).
	if (SBP == DBP && (!(GSVector4i(sx, sy, sx + w, sy + h).rintersect(GSVector4i(dx, dy, dx + w, dy + h))).rempty() || renderer_is_directx))
	{
		GSTexture* tmp_texture = src->m_texture->IsDepthStencil() ?
									 g_ref_device->CreateDepthStencil(src->m_texture->GetWidth(), src->m_texture->GetHeight(), src->m_texture->GetFormat(), false) :
									 g_ref_device->CreateRenderTarget(src->m_texture->GetWidth(), src->m_texture->GetHeight(), src->m_texture->GetFormat(), false);
		if (!tmp_texture)
			return false;

		if (tmp_texture->IsDepthStencil())
		{
			const GSVector4 src_rect = GSVector4(scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h);
			const GSVector4 tmp_rect = src_rect / (GSVector4(tmp_texture->GetSize()).xyxy());
			const GSVector4 dst_rect = GSVector4(scaled_dx, scaled_dy, (scaled_dx + scaled_w), (scaled_dy + scaled_h));
			g_ref_device->StretchRect(src->m_texture, tmp_rect, tmp_texture, src_rect, ShaderConvert::DEPTH_COPY, false);
			g_ref_device->StretchRect(tmp_texture, tmp_rect, dst->m_texture, dst_rect, ShaderConvert::DEPTH_COPY, false);
		}
		else
		{
			if (SPSM == PSMT8H && SPSM == DPSM)
			{
				const GSVector4 src_rect = GSVector4(scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h);
				const GSVector4 tmp_rect = src_rect / (GSVector4(tmp_texture->GetSize()).xyxy());
				const GSVector4 dst_rect = GSVector4(scaled_dx, scaled_dy, (scaled_dx + scaled_w), (scaled_dy + scaled_h));
				g_ref_device->StretchRect(src->m_texture, tmp_rect, tmp_texture, src_rect, false, false, false, true);
				g_ref_device->StretchRect(tmp_texture, tmp_rect, dst->m_texture, dst_rect, false, false, false, true);
			}
			else
			{
				const GSVector4i src_rect = GSVector4i(scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h);
				// Fast memcpy()-like path for color targets.
				g_ref_device->CopyRect(src->m_texture, tmp_texture,
					src_rect,
					scaled_sx, scaled_sy);

				g_ref_device->CopyRect(tmp_texture, dst->m_texture,
					src_rect,
					scaled_dx, scaled_dy);
			}
		}

		g_ref_device->Recycle(tmp_texture);
	}
	else
	{
		if (SPSM == PSMT8H && SPSM == DPSM)
		{
			const GSVector4 src_rect = GSVector4(scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h) / (GSVector4(src->m_texture->GetSize()).xyxy());
			const GSVector4 dst_rect = GSVector4(scaled_dx, scaled_dy, (scaled_dx + scaled_w), (scaled_dy + scaled_h));
			g_ref_device->StretchRect(src->m_texture, src_rect, dst->m_texture, dst_rect, false, false, false, true);
		}
		else
		{
			g_ref_device->CopyRect(src->m_texture, dst->m_texture,
				GSVector4i(scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h),
				scaled_dx, scaled_dy);
		}
	}

	// You'd think we'd update to use the source valid bits, but it's not, because it might be copying some data which was uploaded and dirtied the target.
	// An example of this is Cross Channel - To All People where it renders a picture with 0x7f000000 FBMSK at 0x1180, which was all cleared to black on boot,
	// Then it moves it to 0x2e80, where some garbage has been loaded underneath, so we can't assume that's the only valid data.
	// We need to be cautious of the validity of the channels vs the format it's using, you don't want to set the alpha to true if it's only copying RGB.
	if (gs_util_channel_mask(DPSM) & 0x7)
		dst->m_valid_rgb |= src->m_valid_rgb;

	if (gs_util_channel_mask(DPSM) & 0x8)
	{
		if (DPSM != PSMT4HH)
			dst->m_valid_alpha_low |= src->m_valid_alpha_low;
		if (DPSM != PSMT4HL)
			dst->m_valid_alpha_high |= src->m_valid_alpha_high;
		dst->m_alpha_max = src->m_alpha_max;
		dst->m_alpha_min = src->m_alpha_min;
		dst->m_alpha_range |= src->m_alpha_range;
	}

	if (RefLM::IsPageAligned(src->m_TEX0.PSM, GSVector4i(sx, sy, sx + w, sy + h)) && (w == gs_psm[src->m_TEX0.PSM].pgs.x || h == gs_psm[src->m_TEX0.PSM].pgs.y))
	{
		// Vertical Strips
		if (w == gs_psm[src->m_TEX0.PSM].pgs.x)
		{
			m_expected_src_bp = RefLM::GetStartBlockAddress(src->m_TEX0.TBP0, src->m_TEX0.TBW, src->m_TEX0.PSM, GSVector4i(sx + w, 0, sx + w + w, h));
			m_expected_dst_bp = RefLM::GetStartBlockAddress(dst->m_TEX0.TBP0, dst->m_TEX0.TBW, dst->m_TEX0.PSM, GSVector4i(dx + w, 0, dx + w + w, h));
		}
		else
		{
			m_expected_src_bp = RefLM::GetStartBlockAddress(src->m_TEX0.TBP0, src->m_TEX0.TBW, src->m_TEX0.PSM, GSVector4i(0, sy + h, w, sy + h + h));
			m_expected_dst_bp = RefLM::GetStartBlockAddress(dst->m_TEX0.TBP0, dst->m_TEX0.TBW, dst->m_TEX0.PSM, GSVector4i(0, dy + h, w, dy + h + h));
		}

		if (static_cast<u32>(m_expected_src_bp) < src->UnwrappedEndBlock() && static_cast<u32>(m_expected_src_bp) >= src->m_TEX0.TBP0)
		{
			m_remembered_src_bp = src->m_TEX0.TBP0;
			m_remembered_dst_bp = dst->m_TEX0.TBP0;
		}
		else // If the expected BP is not inside the source, don't bother
		{
			m_expected_src_bp = -1;
			m_remembered_src_bp = -1;
			m_expected_dst_bp = -1;
			m_remembered_dst_bp = -1;
		}
	}
	dst->UpdateValidity(GSVector4i(dx, dy, dx + w, dy + h));
	dst->UpdateDrawn(GSVector4i(dx, dy, dx + w, dy + h));

	if (cover_whole_target)
		dst->m_rt_alpha_scale = src->m_rt_alpha_scale;

	// Invalidate any sources that overlap with the target (since they're now stale).
	RefInvalidate(DBP, DBW, DPSM, GSVector4i(dx, dy, dx + w, dy + h));
	return true;
}

/* A move between word targets, as a remap (GSTCMoveRemap.h) */
bool RefTC::MoveInTargets(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
{
	const unsigned s_nibbles = gs_tc_move_nibbles(SPSM), d_nibbles = gs_tc_move_nibbles(DPSM);
	if (w <= 0 || h <= 0 || sx < 0 || sy < 0 || dx < 0 || dy < 0 || !s_nibbles || !d_nibbles || d_nibbles > s_nibbles)
		return false;

	const u32 move[12] = {SBP, SBW, SPSM, static_cast<u32>(sx), static_cast<u32>(sy), DBP, DBW, DPSM,
		static_cast<u32>(dx), static_cast<u32>(dy), static_cast<u32>(w), static_cast<u32>(h)};
	m_move_remaps.clock++;

	const auto find_target = [this](int type, const u32 tex0[3]) -> RefTarget* {
		for (RefTarget* t : m_dst[type])
			if (t->m_TEX0.TBP0 == tex0[0] && t->m_TEX0.TBW == tex0[1] && t->m_TEX0.PSM == tex0[2] && gs_tc_move_word_target(t))
				return t;
		return nullptr;
	};

	gs_tc_move_remap* remap = nullptr;
	RefTarget* src = nullptr;
	RefTarget* dst = nullptr;
	for (size_t n = 0; n < m_move_remaps.count; n++)
	{
		gs_tc_move_remap& r = m_move_remaps.items[n];
		const GSVector4i r_src(r.src_rect[0], r.src_rect[1], r.src_rect[2], r.src_rect[3]);
		const GSVector4i r_dst(r.dst_rect[0], r.dst_rect[1], r.dst_rect[2], r.dst_rect[3]);
		if (memcmp(r.move, move, sizeof(move)) != 0)
			continue;
		src = find_target(r.src_type, r.src_tex0);
		dst = find_target(RenderTarget, r.dst_tex0);
		if (src && dst && src->m_valid.rintersect(r_src).eq(r_src) &&
			(!r.has_old || dst->m_valid.rintersect(r_dst).eq(r_dst)) &&
			r_dst.z <= dst->m_unscaled_size.x && r_dst.w <= dst->m_unscaled_size.y)
		{
			remap = &r;
			break;
		}
		src = dst = nullptr;
	}

	if (!remap)
	{
		/* The source: a word target holding every element read, depth
		 * first for a depth format; the destination a colour one. */
		const int first = gs_psm[SPSM].depth ? DepthStencil : RenderTarget;
		const auto try_pair = [&](RefTarget* d) -> bool {
			for (int k = 0; k < 2 && !remap; k++)
			{
				const int type = k ? (1 - first) : first;
				for (RefTarget* t : m_dst[type])
				{
					if (!gs_tc_move_word_target(t) || t->m_scale != d->m_scale)
						continue;
					remap = RefRemapBuild(&m_move_remaps, move, t, d);
					if (remap)
					{
						src = t;
						dst = d;
						break;
					}
				}
			}
			return remap != nullptr;
		};
		for (RefTarget* d : m_dst[RenderTarget])
		{
			if (gs_tc_move_word_target(d) && d->m_TEX0.PSM == PSMCT32 && try_pair(d))
				break;
		}

		/* A move to the start of a buffer no target holds yet makes one, as
		 * Move does for a copy between targets. */
		if (!remap && DPSM == PSMCT32 && dx == 0 && dy == 0 && ((static_cast<u32>(w) + 63) / 64) <= DBW)
		{
			RefTarget* any_src = nullptr;
			for (int type = 0; type < 2 && !any_src; type++)
				for (RefTarget* t : m_dst[type])
					if (gs_tc_move_word_target(t) && t->Overlaps(SBP, SBW, SPSM, GSVector4i(sx, sy, sx + w, sy + h)))
					{
						any_src = t;
						break;
					}
			if (any_src)
			{
				GIFRegTEX0 new_TEX0 = {};
				new_TEX0.TBP0 = DBP;
				new_TEX0.TBW = DBW;
				new_TEX0.PSM = DPSM;
				const GSVector2i size = GetTargetSize(DBP, DBW, DPSM, pcsx2_align_up_pow2_u32(w, 64), h);
				RefTarget* d = LookupTarget(new_TEX0, size, any_src->m_scale, RenderTarget);
				if (!d)
					d = CreateTarget(new_TEX0, size, size, any_src->m_scale, RenderTarget);
				if (d && gs_tc_move_word_target(d) && d->m_TEX0.PSM == PSMCT32)
				{
					try_pair(d);
				}
			}
		}
		if (!remap)
			return false;
	}
	remap->last_use = m_move_remaps.clock;

	const int scale = static_cast<int>(dst->m_scale);
	const GSVector4i drect(remap->dst_rect[0], remap->dst_rect[1], remap->dst_rect[2], remap->dst_rect[3]);
	const GSVector4i srect(remap->src_rect[0], remap->src_rect[1], remap->src_rect[2], remap->src_rect[3]);
	const GSVector4i d_scaled(drect.x * scale, drect.y * scale, drect.z * scale, drect.w * scale);
	const GSVector4i s_scaled(srect.x * scale, srect.y * scale, srect.z * scale, srect.w * scale);
	const int old_h = remap->has_old ? drect.height() * scale : 0;
	const int src_h = srect.height() * scale;
	const int remap_w = drect.width() * remap->entries;
	const int stage_w = pcsx2_max_i(pcsx2_max_i(drect.width() * scale, srect.width() * scale), remap_w);
	const int stage_h = old_h + src_h + drect.height();
	if (stage_w > 16384 || stage_h > 16384)
		return false;

	/* Data the EE left in local memory goes in first, and alpha is read as
	 * it is stored. */
	src->UpdateIfDirtyIntersects(srect);
	dst->Update();
	if (src->m_type == RenderTarget)
		src->UnscaleRTAlpha();
	dst->UnscaleRTAlpha();

	GSTexture* stage = g_ref_device->CreateRenderTarget(stage_w, stage_h, GSTexture::Format::Color, false);
	if (!stage)
		return false;
	if (remap->has_old)
		g_ref_device->CopyRect(dst->m_texture, stage, d_scaled, 0, 0);
	if (src->m_type == DepthStencil)
	{
		const GSVector4 sr = GSVector4(s_scaled) / GSVector4(src->m_texture->GetSize()).xyxy();
		g_ref_device->StretchRect(src->m_texture, sr, stage,
			GSVector4(0.0f, static_cast<float>(old_h), static_cast<float>(s_scaled.width()), static_cast<float>(old_h + src_h)),
			ShaderConvert::FLOAT32_TO_RGBA8, false);
	}
	else
	{
		g_ref_device->CopyRect(src->m_texture, stage, s_scaled, 0, old_h);
	}
	g_ref_device->CopyRect(static_cast<GSTexture*>(remap->texture), stage, GSVector4i(0, 0, remap_w, drect.height()), 0, old_h + src_h);

	MoveTexelsConstants cb = {};
	const auto pair = [](int x, int y) { return static_cast<u32>(x) | (static_cast<u32>(y) << 16); };
	cb.dst_origin = pair(drect.x, drect.y);
	cb.old_base = pair(0, 0);
	cb.src_base = pair(0, old_h);
	cb.remap_base = pair(0, old_h + src_h);
	cb.flags = static_cast<u32>(scale) | (static_cast<u32>(remap->nibbles) << 8) | (static_cast<u32>(remap->entries) << 16) |
			   (remap->has_old ? (1u << 24) : 0u);
	const bool done = g_ref_device->MoveTexels(stage, dst->m_texture, GSVector4(d_scaled), cb);
	g_ref_device->Recycle(stage);
	if (!done)
		return false;

	dst->UpdateValidity(drect);
	dst->UpdateDrawn(drect);
	dst->m_valid_rgb |= remap->writes_rgb;
	dst->m_valid_alpha_low |= remap->writes_alpha;
	dst->m_valid_alpha_high |= remap->writes_alpha;
	/* What a move puts in the alpha byte can be anything. */
	if (remap->writes_alpha)
	{
		dst->m_alpha_min = 0;
		dst->m_alpha_max = 255;
		dst->m_alpha_range = true;
	}

	/* Sources made from the destination's memory are stale now. */
	RefInvalidate(DBP, DBW, DPSM, GSVector4i(dx, dy, dx + w, dy + h));
	return true;
}

bool RefTC::ShuffleMove(u32 BP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h)
{
	// What are we doing here? Final Fantasy XII uses moves to copy the contents of the RG channels to the BA channels,
	// by rendering in PSMCT32, and doing a PSMCT16 move with an 8x0 offset on the destination. This effectively reads
	// from the original red/green channels, and writes to the blue/alpha channels. Who knows why they did it this way,
	// when they could've used sprites, but it means that they had to offset the block pointer for each move. So, we
	// need to use tex-in-rt here to figure out what the offset into the original PSMCT32 texture was, and HLE the move.
	if (PSM != PSMCT16)
		return false;

	RefTarget* tgt = nullptr;
	for (auto t : m_dst[RenderTarget])
	{
		if (t->m_TEX0.PSM == PSMCT32 && BP >= t->m_TEX0.TBP0 && BP <= t->m_end_block)
		{
			const SurfaceOffset so(ComputeSurfaceOffset(BP, BW, PSM, GSVector4i(sx, sy, sx + w, sy + h), t));
			if (so.is_valid)
			{
				tgt = t;
				sx += so.b2a_offset.x;
				sy += so.b2a_offset.y;
				dx += so.b2a_offset.x;
				dy += so.b2a_offset.y;
				break;
			}
		}
	}
	if (!tgt)
		return false;

	// Since we're only concerned with 32->16 shuffles, the difference should be 8x8 for this to work.
	const s32 diff_x = (dx - sx);
	if (abs(diff_x) != 8 || sy != dy)
		return false;

	const bool read_ba = (diff_x < 0);
	const bool write_rg = (diff_x < 0);

	const GSVector4i bbox = write_rg ? GSVector4i(dx, dy, dx + w, dy + h) : GSVector4i(sx, sy, sx + w, sy + h);

	if (read_ba || !write_rg)
		tgt->UnscaleRTAlpha();

	RefShuffleDraw(tgt, bbox, read_ba, write_rg);

	if (!write_rg)
	{
		// Because we don't know the new alpha value which came from green, just go full paranoid.
		tgt->m_alpha_min = 0;
		tgt->m_alpha_max = 255;
		tgt->m_alpha_range = true;
	}

	return true;
}

bool RefTC::PageMove(u32 SBP, u32 DBP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h)
{
	const GSVector4i src = GSVector4i(sx, sy, sx + w, sy + h);
	const GSVector4i drc = GSVector4i(dx, dy, dx + w, dy + h);
	if (!RefLM::IsPageAligned(PSM, src) || !RefLM::IsPageAligned(PSM, drc))
		return false;

	// How many pages are we dealing with?
	const gs_int2& pgs = gs_psm[PSM].pgs;
	const u32 num_pages = (h / pgs.y) * BW;
	const u32 src_page_offset = ((sy / pgs.y) * BW) + (sx / pgs.x);
	const u32 src_block_end = SBP + (((src_page_offset + num_pages) * GS_BLOCKS_PER_PAGE) - 1);
	const u32 dst_page_offset = ((dy / pgs.y) * BW) + (dx / pgs.x);
	const u32 dst_block_end = DBP + (((dst_page_offset + num_pages) * GS_BLOCKS_PER_PAGE) - 1);

	// Find our targets.
	RefTarget* stgt = nullptr;
	RefTarget* dtgt = nullptr;
	for (int type = 0; type < 2; type++)
	{
		for (RefTarget* tgt : m_dst[type])
		{
			// We _could_ do compatible bits here maybe?
			if (tgt->m_TEX0.PSM != PSM)
				continue;

			// Check that the end block is in range. If it's not, we can't do this, and have to fall back to local memory.
			const u32 tgt_end = tgt->UnwrappedEndBlock();
			if (tgt->m_TEX0.TBP0 <= SBP && src_block_end <= tgt_end)
				stgt = tgt;
			if (tgt->m_TEX0.TBP0 <= DBP && dst_block_end <= tgt_end)
				dtgt = tgt;

			if (stgt && dtgt)
				break;
		}

		if (stgt && dtgt)
			break;
	}
	if (!stgt || !dtgt)
		return false;

	// Double-check that we're not copying to a non-page-aligned target.
	if (((SBP - stgt->m_TEX0.TBP0) % GS_BLOCKS_PER_PAGE) != 0 || ((DBP - dtgt->m_TEX0.TBP0) % GS_BLOCKS_PER_PAGE) != 0)
		return false;

	// Need to offset based on the target's actual BP.
	const u32 real_src_offset = ((SBP - stgt->m_TEX0.TBP0) / GS_BLOCKS_PER_PAGE) + src_page_offset;
	const u32 real_dst_offset = ((DBP - dtgt->m_TEX0.TBP0) / GS_BLOCKS_PER_PAGE) + dst_page_offset;
	CopyPages(stgt, stgt->m_TEX0.TBW, real_src_offset, dtgt, dtgt->m_TEX0.TBW, real_dst_offset, num_pages);
	return true;
}
