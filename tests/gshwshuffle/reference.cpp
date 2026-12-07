/* SPDX-License-Identifier: LGPL-3.0+ */
/* The shuffle tests as GSRendererHW.cpp had them before GSHWShuffle.c,
 * kept as they were, on the stand-in renderer (reference.h). */
#define REFERENCE_BODY
#include "reference.h"

bool GSRendererHW::IsSinglePageDraw() const
{
	const GSVector2i& frame_pgs = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;

	if (m_r.width() <= frame_pgs.x && m_r.height() <= frame_pgs.y)
		return true;

	return false;
}

bool GSRendererHW::NextDrawColClip() const
{
	const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
	const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];

	// If it wasn't a context change we can't guarantee the next draw is going to be set up
	if (m_state_flush_reason != GSFlushReason::CONTEXTCHANGE || m_env.COLCLAMP.CLAMP != 0 || m_env.PRIM.ABE == 0 ||
		(m_context->FRAME.U64 ^ next_ctx.FRAME.U64) != 0 || (m_env.PRIM.TME && next_ctx.TEX0.TBP0 == m_context->FRAME.Block()))
	{
		return false;
	}

	return true;
}

bool GSRendererHW::IsPossibleChannelShuffle() const
{
	if (!PRIM->TME || m_cached_ctx.TEX0.PSM != PSMT8 || // 8-bit texture draw
		m_vt.m_primclass != GS_SPRITE_CLASS) // draw_sprite_tex
		return false;

	const int mask = (((m_vt.m_max.p - m_vt.m_min.p) <= GSVector4(64.0f)).mask() & 0x3);
	if (mask == 0x3) // single_page
	{
		const GSVertex* v = &m_vertex.buff[0];

		const int draw_width = abs(v[1].XYZ.X - v[0].XYZ.X) >> 4;
		const int draw_height = abs(v[1].XYZ.Y - v[0].XYZ.Y) >> 4;

		const bool mask_clamp = (m_cached_ctx.CLAMP.WMS | m_cached_ctx.CLAMP.WMT) & 0x2;
		const bool draw_match = (draw_height == 2) || (draw_width == 8);

		if (draw_match || mask_clamp)
			return true;
		return false;
	}
	else if (mask != 0x1) // Not a single page in width.
		return false;

	// WRC 4 does channel shuffles in vertical strips. So check for page alignment.
	// Texture TBW should also be twice the framebuffer FBW, because the page is twice as wide.
	if (m_cached_ctx.TEX0.TBW == (m_cached_ctx.FRAME.FBW * 2) &&
		GSLocalMemory::IsPageAligned(m_cached_ctx.FRAME.PSM, GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p))))
	{
		const GSVertex* v = &m_vertex.buff[0];

		const int draw_width = abs(v[1].XYZ.X - v[0].XYZ.X) >> 4;
		const int draw_height = abs(v[1].XYZ.Y - v[0].XYZ.Y) >> 4;

		const bool mask_clamp = (m_cached_ctx.CLAMP.WMS | m_cached_ctx.CLAMP.WMT) & 0x2;
		const bool draw_match = (draw_height == 2) || (draw_width == 8);

		if (draw_match || mask_clamp)
			return true;
	}

	return false;
}

bool GSRendererHW::IsPageCopy() const
{
	if (!PRIM->TME)
		return false;

	const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
	const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];

	if (next_ctx.TEX0.TBP0 != (m_cached_ctx.TEX0.TBP0 + 0x20))
		return false;

	if (next_ctx.FRAME.FBP != (m_cached_ctx.FRAME.FBP + 0x1))
		return false;

	return NextDrawMatchesShuffle();
}

bool GSRendererHW::NextDrawMatchesShuffle() const
{
	// Make sure nothing unexpected has changed.
	// Twinsanity seems to screw with ZBUF here despite it being irrelevant.
	const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
	const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
	if (((m_context->TEX0.U64 ^ next_ctx.TEX0.U64) & (~0x3FFF)) != 0 ||
		m_context->TEX1.U64 != next_ctx.TEX1.U64 ||
		m_context->CLAMP.U64 != next_ctx.CLAMP.U64 ||
		m_context->TEST.U64 != next_ctx.TEST.U64 ||
		((m_context->FRAME.U64 ^ next_ctx.FRAME.U64) & (~0x1FF)) != 0 ||
		m_context->ZBUF.ZMSK != next_ctx.ZBUF.ZMSK)
	{
		return false;
	}

	return true;
}

bool GSRendererHW::IsSplitTextureShuffle(GSTextureCache::Target* rt)
{
	// For this to work, we're peeking into the next draw, therefore we need dirty registers.
	if (m_dirty_gs_regs == 0)
		return false;

	if (!NextDrawMatchesShuffle())
		return false;

	// Different channel being shuffled, so needs to be handled separately (misdetection in 50 Cent)
	if (m_vertex.buff[m_index.buff[0]].U != m_v.U)
		return false;

	// Check that both the position and texture coordinates are page aligned, so we can work in pages instead of coordinates.
	// For texture shuffles, the U will be offset by 8.

	const GSVector4i pos_rc = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p + GSVector4::cxpr(0.5f)));
	const GSVector4i tex_rc = GSVector4i(m_vt.m_min.t.upld(m_vt.m_max.t));

	// Width/height should match.
	if (abs(pos_rc.width() - tex_rc.width()) > 8 || pos_rc.height() != tex_rc.height())
		return false;

	// X might be offset by up to -8/+8, but either the position or UV should be aligned.
	GSVector4i aligned_rc = pos_rc.min_i32(tex_rc).blend32<12>(pos_rc.max_i32(tex_rc));

	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	const GSDrawingContext& next_ctx = m_env.CTXT[m_backed_up_ctx];
	// Y should be page aligned. X should be too, but if it's doing a copy with a shuffle (which is kinda silly), both the
	// position and coordinates may be offset by +8. See Psi-Ops - The Mindgate Conspiracy.
	if ((aligned_rc.x & 7) != 0 || aligned_rc.x > 8 || (aligned_rc.z & 7) != 0 ||
		aligned_rc.y != 0 || (aligned_rc.w & (frame_psm.pgs.y - 1)) != 0)
	{
		return false;
	}

	// Matrix Path of Neo draws 512x512 instead of 512x448, then scissors to 512x448.
	aligned_rc = aligned_rc.rintersect(m_context->scissor.in);

	// The guard above constrains x and z to multiples of 8 but never requires
	// z > x, and the scissor can only narrow the rect further, so the width
	// reaches zero for a degenerate draw and goes negative for an empty
	// intersection. It is divided by twice below, where zero raises SIGFPE on
	// x86 and yields nothing on aarch64, and a negative width converts to a
	// huge unsigned and makes the heuristic match on garbage. A rect with no
	// width is not a shuffle of anything.
	if (aligned_rc.width() <= 0)
		return false;

	// We should have the same number of pages in both the position and UV.
	const u32 pages_high = static_cast<u32>(aligned_rc.height()) / frame_psm.pgs.y;
	const u32 num_pages = m_context->FRAME.FBW * pages_high;
	// Jurassic - The Hunted will do a split shuffle with a height of 512 (256) when it's supposed to be 448, so it redoes one row of the shuffle.
	const u32 rt_half = (((rt->m_valid.height() / GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs.y) / 2) * rt->m_TEX0.TBW) + (rt->m_TEX0.TBP0 >> 5);
	// If this is a split texture shuffle, the next draw's FRAME/TEX0 should line up.
	// Re-add the offset we subtracted in Draw() to get the original FBP/TBP0.. this won't handle wrapping. Oh well.
	// "Potential" ones are for Jak3 which does a split shuffle on a 128x128 texture with a width of 256, writing to the lower half then offsetting 2 pages.
	const u32 expected_next_FBP = (m_cached_ctx.FRAME.FBP + m_split_texture_shuffle_pages) + num_pages;
	const u32 potential_expected_next_FBP = m_cached_ctx.FRAME.FBP + ((m_context->FRAME.FBW * 64) / aligned_rc.width());
	const u32 expected_next_TBP0 = (m_cached_ctx.TEX0.TBP0 + (m_split_texture_shuffle_pages + num_pages) * GS_BLOCKS_PER_PAGE);
	const u32 potential_expected_next_TBP0 = m_cached_ctx.TEX0.TBP0 + (GS_BLOCKS_PER_PAGE * ((m_context->TEX0.TBW * 64) / aligned_rc.width()));

	if (next_ctx.TEX0.TBP0 != expected_next_TBP0 && next_ctx.TEX0.TBP0 != potential_expected_next_TBP0 && next_ctx.TEX0.TBP0 != (rt_half << 5))
		return false;

	// Some games don't offset the FBP.
	if (next_ctx.FRAME.FBP != expected_next_FBP && next_ctx.FRAME.FBP != m_cached_ctx.FRAME.FBP && next_ctx.FRAME.FBP != potential_expected_next_FBP && next_ctx.FRAME.FBP != rt_half)
		return false;

	if (m_split_texture_shuffle_pages == 0)
	{
		m_split_texture_shuffle_start_FBP = m_cached_ctx.FRAME.FBP;
		m_split_texture_shuffle_start_TBP = m_cached_ctx.TEX0.TBP0;

		// If the game has changed the texture width to 1 we need to retanslate it to whatever the rt has so the final rect is correct.
		if (m_cached_ctx.FRAME.FBW == 1)
			m_split_texture_shuffle_fbw = rt->m_TEX0.TBW;
		else
			m_split_texture_shuffle_fbw = m_cached_ctx.FRAME.FBW;

		// Both sources are raw register fields and zero is legal in both.
		// This is the page width the shuffle is tracked in and it is used as
		// a divisor here and again when the shuffle is drawn, so there is no
		// shuffle to track if it is zero.
		if (m_split_texture_shuffle_fbw == 0)
			return false;
	}

	u32 vertical_pages = pages_high;
	u32 total_pages = num_pages;

	// If the current draw is further than the half way point and the next draw is the half way point, then we can assume it's just overdrawing.
	if (next_ctx.FRAME.FBP == rt_half && num_pages > (rt_half - (rt->m_TEX0.TBP0 >> 5)))
	{
		vertical_pages = (rt->m_valid.height() / GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs.y) / 2;
		total_pages = vertical_pages * rt->m_TEX0.TBW;
	}

	if ((m_split_texture_shuffle_pages % m_split_texture_shuffle_fbw) == 0)
		m_split_texture_shuffle_pages_high += vertical_pages;

	m_split_texture_shuffle_pages += total_pages;
	return true;
}

GSVector4i GSRendererHW::GetSplitTextureShuffleDrawRect() const
{
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	GSVector4i r = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p + GSVector4::cxpr(0.5f))).rintersect(m_context->scissor.in);

	// Some games (e.g. Crash Twinsanity) adjust both FBP and TBP0, so the rectangle will be half the size
	// of the actual shuffle. Others leave the FBP alone, but only adjust TBP0, and offset the draw rectangle
	// to the second half of the fb. In which case, the rectangle bounds will be correct.
	if (m_context->FRAME.FBP != m_split_texture_shuffle_start_FBP)
	{
		const int pages_high = (r.height() + frame_psm.pgs.y - 1) / frame_psm.pgs.y;
		r.w = (m_split_texture_shuffle_pages_high + pages_high) * frame_psm.pgs.y;
	}

	// But we still need to page align, because of the +/- 8 offset.
	return r.insert64<0>(0).ralign<Align_Outside>(frame_psm.pgs);
}

u32 GSRendererHW::Convert32BitTo16BitMask(u32 m)
{
	return ((m >> 3) & 0x1F) | ((m >> 6) & 0x3E0) | ((m >> 9) & 0x7C00) | ((m >> 16) & 0x8000);
}

template<u32 primclass, bool fst>
GSRendererHW::TextureShuffleInfo GSRendererHW::DetectTextureShuffleImpl()
{
	static_assert(primclass == GS_SPRITE_CLASS || primclass == GS_TRIANGLE_CLASS);

	const GIFRegFRAME& frame = m_context->FRAME;
	const GIFRegTEX0& tex0 = m_context->TEX0;
	const GIFRegCLAMP& clamp = m_context->CLAMP;
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[frame.PSM];
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[tex0.PSM];

	const GSVertex* RESTRICT verts = m_vertex.buff;
	const u16* RESTRICT index = m_index.buff;
	constexpr u32 verts_per_quad = primclass == GS_SPRITE_CLASS ? 2 : 6;
	const u32 num_quads = m_index.tail / verts_per_quad;

	// Early exit if not texture mapping, not enough vertices to form a quad,
	// or the RT is not a 16 bit format.
	if (!PRIM->TME ||
		(primclass == GS_SPRITE_CLASS && m_index.tail < 2) ||
		(primclass == GS_TRIANGLE_CLASS && m_index.tail < 6) ||
		(m_index.tail % verts_per_quad != 0) ||
		(frame_psm.bpp != 16))
	{
		return { TextureShuffleType::None, TextureShuffleChannels_None };
	}

	const auto GetQuadXYUV = [&](u32 i, GSVector4i& xyout, GSVector4i& uvout) {
		// Only quads the draw has: past them the index buffer holds
		// whatever an earlier draw left there.
		if (i >= num_quads)
			return false;

		const GSVertex* v0;
		const GSVertex* v1;
		if (!GetQuadCorners(verts, index + verts_per_quad * i, &v0, &v1))
			return false;

		GSVector4 xy, uv;
		GetQuadBBoxWindow(*v0, *v1, xy, uv);

		GetQuadRasterizedPoints(xy, uv);

		const GSVector4i exclusive(0, 0, 1, 1);
		xyout = GSVector4i(xy) + exclusive;

		// Swap order UV coords so that they are top-left and bottom-right before applying
		// exclusive bias, and then swap back.
		const int uvswap = (uv.xyxy() > uv.zwzw()).mask();
		uvout = GSVector4i(uv.floor());
		uvout = uvout.xyxy().runion(uvout.zwzw()) + exclusive;
		if (uvswap & 1)
			uvout = uvout.zyxw();
		if (uvswap & 2)
			uvout = uvout.xwzy();
		
		return true;
	};

	const auto Is8PixelReversal = [](const GSVector4i& xy, const GSVector4i& uv) {
		const int x_pixels = xy.width();
		return x_pixels == 8 && (xy.xxzz() == uv.zzxx()).alltrue();
	};


	int first_quad = 0;

	GSVector4i xy;
	GSVector4i uv;
	if (!GetQuadXYUV(first_quad, xy, uv))
		return { TextureShuffleType::None, TextureShuffleChannels_None };

	// In some cases the first quad doesn't do any other than reversing the
	// pixels in a single columns, so ignore such a quad.
	if (Is8PixelReversal(xy, uv))
	{
		if (!GetQuadXYUV(++first_quad, xy, uv))
			return { TextureShuffleType::None, TextureShuffleChannels_None };
	}


	const int x_pixels = xy.width();
	const int y_pixels = xy.height();
	const int u_pixels = abs(uv.width());
	const int v_pixels = abs(uv.height());

	const int x_u_offset = abs(xy.x - uv.x) % 16;

	// Handle the two pixel Powerdrome shuffle as a one-off, since
	// it doesn't fit nicely into the other detection.
	const bool two_pixel = x_pixels == 2 && y_pixels == 2 && u_pixels == 1 && v_pixels == 1 &&
	                       tex_psm.bpp == 16 && frame_psm.bpp == 16 && num_quads == 1;

	if (x_pixels != u_pixels && !two_pixel)
	{
		return { TextureShuffleType::None, TextureShuffleChannels_None };
	}

	if ((x_pixels % 8) != 0 && !two_pixel)
	{
		return { TextureShuffleType::None, TextureShuffleChannels_None };
	}

	const auto CheckSwizzleShuffle = [&]() {
		// All the quads must be 8 x 8 pixels.
		if (!(x_pixels == 8 && y_pixels == 8 && u_pixels == 8 && v_pixels == 8))
			return false;

		// Position and texture coords must be moving in opposite axes to swizzle.
		GSVector4i xy_1, uv_1;
		if (!GetQuadXYUV(first_quad + 1, xy_1, uv_1))
			return false;

		const GSVector4i dxy = (xy_1.xyxy() - xy.xyxy()).abs32();
		const GSVector4i duv = (uv_1.xyxy() - uv.xyxy()).abs32();

		return (dxy == duv.yxyx()).alltrue();
	};

	const auto CheckQuadOffsetXU = [&](
		u32 offset, const GSVector4i& xy0, const GSVector4i& uv0,
		const GSVector4i& xy1, const GSVector4i& uv1) {
			// Check whether the two quads are offset by the given number of pixels. 
			return
				((abs(xy1.x - xy0.z) == offset) && (abs(uv1.x - uv0.z) == offset)) ||
				((abs(xy0.x - xy1.z) == offset) && (abs(uv0.x - uv1.z) == offset));
	};

	// Checks that the next quad is offset by the specified pixels.
	const auto CheckNextQuadOffsetXU = [&](u32 offset) {
		GSVector4i xy_1, uv_1;
		if (!GetQuadXYUV(first_quad + 1, xy_1, uv_1))
			return false;

		// Check both left-to-right and right-to-left ordering.
		return CheckQuadOffsetXU(offset, xy, uv, xy_1, uv_1);
	};

	// Checks that the next quad is offset by the specified pixels.
	const auto CheckGappedSwizzleShuffle = [&]() {
		if (!CheckSwizzleShuffle())
			return false;

		GSVector4i xy_1, uv_1, xy_2, uv_2;
		if (!GetQuadXYUV(first_quad + 1, xy_1, uv_1))
			return false;
		if (!GetQuadXYUV(first_quad + 2, xy_2, uv_2))
			return false;

		// The third quad should be offset 16 pixels vertically from the second.
		return xy_2.y - xy_1.w == 16;
	};

	// Bitmask with lower bits all ones.
	const auto HasLowerOnes = [](int x) { return x != 0 && (x & (x + 1)) == 0; };

	const auto RegionRepeatClears8 = [&]() {
		return !(clamp.MINU & 8) && HasLowerOnes(clamp.MINU | 8);
	};

	const auto RegionRepeatSets8 = [&]() {
		return clamp.MAXU == 8;
	};

	const auto CheckRegionRepeat8 = [&]() {
		// Region repeat mode for selecting specific columns by manipulating bit 3.
		return (clamp.WMS == CLAMP_REGION_REPEAT) && (RegionRepeatClears8() || RegionRepeatSets8());
	};

	const auto CheckRegionRepeat16 = [&]() {
		// Region repeat mode for selecting specific columns by manipulating bit 4.
		return (clamp.WMS == CLAMP_REGION_REPEAT) && clamp.MINU == 0xF && ((clamp.MAXU & 0xF) == 0);
	};

	// Heuristics to determine the type of texture shuffle.
	TextureShuffleType shuffle_type = TextureShuffleType::None;
	if (tex_psm.bpp == 32)
	{
		// 32 bit source format.

		// C32 -> C16 shuffle: usually copying B to A since that cannot be done with a C16 -> C16 shuffle.
		if (CheckSwizzleShuffle() && frame.FBMSK == 0xFFFF)
		{
			shuffle_type = TextureShuffleType::SwizzleTex32;
		}
	}
	else
	{
		// 16 bit source format.

		if (two_pixel)
		{
			// TwoPixel shuffle: copying 1 source pixel into 4 pixels. Only known to be done by Powerdrome.
			shuffle_type = TextureShuffleType::TwoPixel;
		}
		else if ((x_u_offset == 0) && (num_quads == 1 || CheckNextQuadOffsetXU(0) || CheckNextQuadOffsetXU(8)) &&
			HasLowerOnes(frame.FBMSK) && tex0.TBP0 != frame.Block() && IsOpaque() && !m_vt.IsRealLinear())
		{
			// Copy shuffle: simply copying the same channel instead of swapping.
			// Usually copying A so should have lower bits masked.
			shuffle_type = TextureShuffleType::Copy;
		}
		else if (x_u_offset == 8 && (num_quads == 1 || CheckNextQuadOffsetXU(0) || CheckNextQuadOffsetXU(8)) &&
			clamp.WMS != CLAMP_REGION_REPEAT)
		{
			// Offset shuffle: X and U offset, usually to copy G <-> A and/or R <-> B.
			shuffle_type = TextureShuffleType::Offset;
		}
		else if (CheckRegionRepeat8())
		{
			// Region repeat 8 shuffle: region repeat is used to select the channel to copy by setting/clearing bit 3.
			shuffle_type = TextureShuffleType::RegionRepeat8;
		}
		else if (CheckRegionRepeat16() && x_pixels == 16 && clamp.MAXU == xy.x && num_quads == 1)
		{
			// RegionRepeat16 shuffle: region repeat is used to select the channel to copy by setting/clearing bit 4.
			shuffle_type = TextureShuffleType::RegionRepeat16;
		}
		else if ((x_u_offset == 0) && (x_pixels == 16) && (u_pixels == 16) &&
			(xy.x < xy.z) != (uv.x < uv.z))
		{
			// Reverse shuffle: order of X and U is reversed so it effectively swaps R <-> B
			// and/or G <-> A depending on the mask.
			shuffle_type = TextureShuffleType::Reverse;
		}
		else if (CheckGappedSwizzleShuffle())
		{
			// Gapped swizzle: swizzle but with missing rows in between.
			// Currently handled with a CRC hack for NFS Undercover.
			shuffle_type = TextureShuffleType::GappedSwizzle;
		}
		else if (CheckSwizzleShuffle())
		{
			// Swizzles shuffle: swizzles between different formats.
			shuffle_type = TextureShuffleType::Swizzle;
		}
	}

	if (shuffle_type == TextureShuffleType::None)
	{
		return { shuffle_type, TextureShuffleChannels_None };
	}

	const u32 fbmsk16loc = Convert32BitTo16BitMask(m_cached_ctx.FRAME.FBMSK);
	const u32 fbmsk16 = fbmsk16loc | (fbmsk16loc << 16);
	const u32 rb_mask = (((fbmsk16 >> 0) & 0xFF) == 0xFF) ? 0 : 0xFFFFFF;
	const u32 ga_mask = (((fbmsk16 >> 8) & 0xFF) == 0xFF) ? 0 : 0xFFFFFF;

	u32 r_mask = rb_mask;
	u32 g_mask = ga_mask;
	u32 b_mask = rb_mask;
	u32 a_mask = ga_mask;

	// For 8 pixel wide strips, we will be writing to only R, G or B, A.
	if (x_pixels <= 8)
	{
		const int x_offset = abs(xy.x) % 16;
		if (x_offset == 0)
		{
			b_mask = 0;
			a_mask = 0;
		}
		else if (x_offset == 8)
		{
			r_mask = 0;
			g_mask = 0;
		}
		else
		{
		}
	}

	// Indicates that the group with R, G is being swapped with the group B, A.
	const bool swap_columns = x_u_offset != 0 || shuffle_type == TextureShuffleType::Reverse;

	// Determine bitmask of the channels being shuffled.
	u32 shuffle_channels = 0;
	
	switch (shuffle_type)
	{
		case TextureShuffleType::TwoPixel:
		case TextureShuffleType::Copy:
		case TextureShuffleType::Offset:
		case TextureShuffleType::Reverse:
		case TextureShuffleType::GappedSwizzle:
		case TextureShuffleType::Swizzle:
		case TextureShuffleType::RegionRepeat16:
		{
			if (swap_columns)
			{
				shuffle_channels |= TextureShuffleChannels_RedToBlue & b_mask;
				shuffle_channels |= TextureShuffleChannels_BlueToRed & r_mask;
				shuffle_channels |= TextureShuffleChannels_GreenToAlpha & a_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaToGreen & g_mask;
			}
			else
			{
				shuffle_channels |= TextureShuffleChannels_RedCopy & r_mask;
				shuffle_channels |= TextureShuffleChannels_BlueCopy & b_mask;
				shuffle_channels |= TextureShuffleChannels_GreenCopy & g_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaCopy & a_mask;
			}
		}
		break;

		case TextureShuffleType::RegionRepeat8:
		{
			if (RegionRepeatClears8())
			{
				// Only reading from R, G.
				shuffle_channels |= TextureShuffleChannels_RedCopy & r_mask;
				shuffle_channels |= TextureShuffleChannels_RedToBlue & b_mask;
				shuffle_channels |= TextureShuffleChannels_GreenCopy & g_mask;
				shuffle_channels |= TextureShuffleChannels_GreenToAlpha & a_mask;
			}
			else if (RegionRepeatSets8())
			{
				// Only reading from B, A.
				shuffle_channels |= TextureShuffleChannels_BlueCopy & r_mask;
				shuffle_channels |= TextureShuffleChannels_BlueToRed & b_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaCopy & g_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaToGreen & a_mask;
			}
		}
		break;

		case TextureShuffleType::SwizzleTex32:
		{
			shuffle_channels = TextureShuffleChannels_BlueToAlpha;
		}
		break;

		default:
			break;
	}

	// Remove redundant channel copies in recursive draws.
	if (frame.Block() == tex0.TBP0)
	{
		if (shuffle_channels & TextureShuffleChannels_RedCopy)
		{
			shuffle_channels &= ~TextureShuffleChannels_RedCopy;
		}
		if (shuffle_channels & TextureShuffleChannels_GreenCopy)
		{
			shuffle_channels &= ~TextureShuffleChannels_GreenCopy;
		}
		if (shuffle_channels & TextureShuffleChannels_BlueCopy)
		{
			shuffle_channels &= ~TextureShuffleChannels_BlueCopy;
		}
		if (shuffle_channels & TextureShuffleChannels_AlphaCopy)
		{
			shuffle_channels &= ~TextureShuffleChannels_AlphaCopy;
		}
	}

	// Sometimes the game doesn't care about certain channels and draws
	// wide quads that clobber them, so disable such writes for non-recursive draws.
	const bool disable_clobber_write = frame.Block() != tex0.TBP0;

	// Determine if quads are wide enough and X, U are offset so that clobbering happens.
	const bool quad_mixes_16_pixel_groups =
		x_u_offset == 8 && x_pixels >= 16 && shuffle_type != TextureShuffleType::RegionRepeat16;

	if (disable_clobber_write && quad_mixes_16_pixel_groups)
	{
		const auto RoundPage = [](int x) { return (x + 32) & ~63; };

		const int x_page_offset = xy.x - RoundPage(xy.x);
		const int u_page_offset = uv.x - RoundPage(uv.x);

		bool r_clobber = false;
		bool g_clobber = false;
		bool b_clobber = false;
		bool a_clobber = false;

		if ((x_page_offset == 0 && u_page_offset == 8) ||
			(x_page_offset == -8 && u_page_offset == 0))
		{
			b_clobber = (shuffle_channels & TextureShuffleChannels_WriteBlue) != 0;
			a_clobber = (shuffle_channels & TextureShuffleChannels_WriteAlpha) != 0;
		}
		else if ((x_page_offset == 8 && u_page_offset == 0) ||
			(x_page_offset == 0 && u_page_offset == -8))
		{
			r_clobber = (shuffle_channels & TextureShuffleChannels_WriteRed) != 0;
			g_clobber = (shuffle_channels & TextureShuffleChannels_WriteGreen) != 0;
		}


		if (r_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteRed;
		if (g_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteGreen;
		if (b_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteBlue;
		if (a_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteAlpha;
	}

	// Log which channels are read/written.

	return { shuffle_type, static_cast<TextureShuffleChannels>(shuffle_channels) };
}

void GSRendererHW::DetectTextureShuffle()
{
	if (m_vt.m_primclass == GS_SPRITE_CLASS)
	{
		if (PRIM->FST)
			m_texture_shuffle_info = DetectTextureShuffleImpl<GS_SPRITE_CLASS, true>();
		else
			m_texture_shuffle_info = DetectTextureShuffleImpl<GS_SPRITE_CLASS, false>();
	}
	else if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
	{
		if (PRIM->FST)
			m_texture_shuffle_info = DetectTextureShuffleImpl<GS_TRIANGLE_CLASS, true>();
		else
			m_texture_shuffle_info = DetectTextureShuffleImpl<GS_TRIANGLE_CLASS, false>();
	}
	else
	{
		m_texture_shuffle_info = TextureShuffleInfo();
	}
}

void GSRendererHW::DetectTextureShuffleSecondPass(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
{
	const auto HasLowerOnes = [&](u32 x) { return x != 0 && (x & (x + 1)) == 0; };

	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];

	if (frame_psm.bpp != 16)
	{
		m_texture_shuffle_info.Disable();
		return;
	}

	if (m_texture_shuffle_info)
	{
		if (tex->m_32_bits_fmt)
		{
		}
		else
		{
			// Detects when the source texture is really a 16 bit texture instead of 32 bit being reinterpreted as 16 bit.
			// Make sure it's opaque and not bilinear to reduce false positives.

			if (m_cached_ctx.TEX0.TBP0 != m_cached_ctx.FRAME.Block() &&
				rt->m_32_bits_fmt == true && IsOpaque() && !m_vt.IsRealLinear() &&
				HasLowerOnes(m_cached_ctx.FRAME.FBMSK))
			{
				m_texture_shuffle_info.real_16_bit_source = true;
			}
			else
			{
				m_texture_shuffle_info.Disable();
			}
		}
	}
	else
	{
		// Last ditch check for reinterpreting a 32 bit source and RT as 16 bits.
		// These "shuffles" appear to not do anything useful for games, but using the texture shuffle
		// path helps to maintain correct sizes in the texture cache. Occurs in NFS Most Wanted.

		if (PRIM->TME &&
			(m_vt.m_primclass == GS_SPRITE_CLASS || m_vt.m_primclass == GS_TRIANGLE_CLASS && TrianglesAreQuads(true)) &&
			(tex_psm.bpp == 16) && (frame_psm.bpp == 16) && rt->m_32_bits_fmt && tex->m_32_bits_fmt)
		{
			m_texture_shuffle_info.type = TextureShuffleType::HackShuffle;
		}
		else
		{
			m_texture_shuffle_info.Disable();
		}
	}
}

u32 GSRendererHW::GetEffectiveTextureShuffleFbmsk() const
{
	const u32 m = m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;
	const u32 fbmask = ((m >> 3) & 0x1F) | ((m >> 6) & 0x3E0) | ((m >> 9) & 0x7C00) | ((m >> 16) & 0x8000);
	const u32 rb_mask = fbmask & 0xFF;
	const u32 ga_mask = (fbmask >> 8) & 0xFF;
	const u32 eff_mask =
		((rb_mask == 0xFF && ga_mask == 0xFF) ? 0x00FFFFFFu : 0) | ((ga_mask == 0xFF) ? 0xFF000000u : 0);
	return eff_mask;
}

GSVector4i GSRendererHW::GetDrawRectForPages(u32 bw, u32 psm, u32 num_pages)
{
	const GSVector2i& pgs = GSLocalMemory::m_psm[psm].pgs;
	const GSVector2i size = GSVector2i(static_cast<int>(bw) * pgs.x, static_cast<int>(num_pages / pcsx2_max_i(1U, bw)) * pgs.y);
	return GSVector4i::loadh(size);
}

bool GSRendererHW::IsChannelShuffleIdentity(bool position) const
{
	if (!PRIM->FST)
		return true;

	const bool u_masked = m_cached_ctx.CLAMP.WMS == CLAMP_REGION_REPEAT && (m_cached_ctx.CLAMP.MINU & 8) == 0;
	const bool v_masked = m_cached_ctx.CLAMP.WMT == CLAMP_REGION_REPEAT && (m_cached_ctx.CLAMP.MINV & 2) == 0;

	for (u32 i = 0; i + 1 < m_index.tail; i += 2)
	{
		const GSVertex& a = m_vertex.buff[m_index.buff[i]];
		const GSVertex& b = m_vertex.buff[m_index.buff[i + 1]];
		const int w = abs(static_cast<int>(b.XYZ.X) - static_cast<int>(a.XYZ.X)) >> 4;
		const int h = abs(static_cast<int>(b.XYZ.Y) - static_cast<int>(a.XYZ.Y)) >> 4;
		const int uw = abs(static_cast<int>(b.U) - static_cast<int>(a.U)) >> 4;
		const int vh = abs(static_cast<int>(b.V) - static_cast<int>(a.V)) >> 4;

		if (w == 0 || h == 0 || uw != w || vh != h)
			return false;

		// The texels a 1:1 sprite lands on: the sprite's first coordinate
		// is what its first pixel reads, and each pixel after steps one.
		const int umin = pcsx2_min_i(a.U, b.U);
		const int vmin = pcsx2_min_i(a.V, b.V);
		const int u_first = umin >> 4;
		const int u_last = (umin + ((w - 1) << 4)) >> 4;
		const int v_first = vmin >> 4;
		const int v_last = (vmin + ((h - 1) << 4)) >> 4;

		if (!u_masked && (u_first >> 3) != (u_last >> 3))
			return false;
		if (!v_masked && (v_first >> 1) != (v_last >> 1))
			return false;

		if (!position)
			continue;

		// The pixel the first texel aliases (the PSMT8 view of a PSMCT32
		// page: ps_convert_rgba_8i in reverse), against where it is drawn.
		int u = u_first, v = v_first;
		if (m_cached_ctx.CLAMP.WMS == CLAMP_REGION_REPEAT)
			u = (u & m_cached_ctx.CLAMP.MINU) | m_cached_ctx.CLAMP.MAXU;
		if (m_cached_ctx.CLAMP.WMT == CLAMP_REGION_REPEAT)
			v = (v & m_cached_ctx.CLAMP.MINV) | m_cached_ctx.CLAMP.MAXV;
		const int flip = (((v >> 1) ^ (v >> 2)) & 1) << 2;
		const int sx = ((u & 7) ^ flip) | ((u >> 4) << 3);
		const int sy = ((v >> 2) << 1) | (v & 1);
		const int x0 = (pcsx2_min_i(a.XYZ.X, b.XYZ.X) - m_context->XYOFFSET.OFX) >> 4;
		const int y0 = (pcsx2_min_i(a.XYZ.Y, b.XYZ.Y) - m_context->XYOFFSET.OFY) >> 4;
		if (sx != x0 || sy != y0)
			return false;
	}

	return true;
}

GSVector4i GSRendererHW::JoinedRect(const GSVector4i& a, const GSVector4i& b)
{
	if (a.rempty())
		return b;
	if (b.rintersect(a).eq(b))
		return a;
	if (a.rintersect(b).eq(a))
		return b;
	if (a.x == b.x && a.z == b.z && b.y <= a.w && a.y <= b.w)
		return a.runion(b);
	if (a.y == b.y && a.w == b.w && b.x <= a.z && a.x <= b.z)
		return a.runion(b);
	return b;
}

bool GSRendererHW::MagnifiesTexture() const
{
	const GSVector4 px = m_vt.m_max.p - m_vt.m_min.p;
	const GSVector4 tx = (m_vt.m_max.t - m_vt.m_min.t).abs();
	return tx.x * 1.5f < px.x || tx.y * 1.5f < px.y;
}

bool GSRendererHW::DrawWithinPage(u32 psm) const
{
	const GSVector2i& pgs = GSLocalMemory::m_psm[psm].pgs;
	return m_r.x >= 0 && m_r.y >= 0 && m_r.x / pgs.x == (m_r.z - 1) / pgs.x && m_r.y / pgs.y == (m_r.w - 1) / pgs.y;
}

bool GSRendererHW::ShuffleKeepsLayout() const
{
	return DrawWithinPage(m_cached_ctx.FRAME.PSM) && !IsPageCopy();
}

bool GSRendererHW::ChannelShuffleCovered() const
{
	GSVector4i r;
	int page, tbw;
	r = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p) + GSVector4::cxpr(0.5f));
	r = r.blend8(r + GSVector4i::cxpr(0, 0, 1, 1), (r.xyxy() == r.zwzw()));
	r = r.rintersect(m_context->scissor.in);
	if (r.rempty())
		return true;
	page = (int)((m_context->FRAME.Block() - m_last_channel_shuffle_fbp) >> 5);
	tbw = (int)m_last_channel_shuffle_tbw;
	if (tbw < 1)
		tbw = 1;
	r += GSVector4i((page % tbw) * m_last_channel_shuffle_pgs.x, (page / tbw) * m_last_channel_shuffle_pgs.y).xyxy();
	return r.rintersect(m_channel_shuffle_written).eq(r);
}
