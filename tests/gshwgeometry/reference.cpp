/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWGeometry.c replaces (GSRendererHW's
 * CanUpscale, GetUpscaleMultiplier, GetTextureScaleFactor,
 * IsSampleMapDraw, RealignTargetTextureCoordinate, ComputeBoundingBox,
 * MergeSprite, GetValidSize and GetTargetSize, and GSTextureCache's
 * GetTargetSize and Has32BitTarget), cut as they were at b71cb995b and
 * kept as they were: the methods made free functions of the C state, the
 * state's own reached through GSState, the renderer's through the C
 * view, the texture cache and the source classes of their wrappers over
 * the C ones (driver.c's stand-ins). Generated; not edited. */
#include "common/Pcsx2Defs.h"
#include "common/Align.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCTargets.h"

/* the source, as GSTextureCache.h's Source has it */
struct RefSource : gs_tc_source
{
	float GetScale() const { return m_scale; }
	const GSTCSourceRegion& GetRegion() const { return m_region; }
	int GetUnscaledWidth() const { return m_unscaled_size.x; }
	int GetUnscaledHeight() const { return m_unscaled_size.y; }
};
#define RT(p) reinterpret_cast<const gs_tc_target*>(p)

/* the texture cache's wrappers, as GSTextureCache.h had them */
struct RefTC : gs_tc
{
	GSVector2i GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand = true)
	{
		int size[2];
		if (host.mem->m_vm_bytes == 2u * VM_SIZE)
			gs_tc_target_size_at(&heights, bp, fbw, psm, min_width, min_height, can_expand, size);
		else
			gs_tc_target_size(&heights, bp, fbw, psm, min_width, min_height, can_expand, size);
		return GSVector2i(size[0], size[1]);
	}
	bool Has32BitTarget(u32 bp)
	{
		gs_fast_list* const lists[2] = {&dst[0], &dst[1]};
		return gs_tc_has_32bit_target(lists, bp);
	}
};
#define g_texture_cache (static_cast<RefTC*>(g_tc))

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r->gs); (void)S;
#define PRIM S.PRIM
#define m_vt S.m_vt
#define m_vertex S.m_vertex
#define m_index S.m_index
#define m_context S.m_context
#define m_env S.m_env
#define m_backed_up_ctx S.m_backed_up_ctx
#define m_r S.m_r
#define m_mem S.m_mem
#define m_channel_shuffle S.m_channel_shuffle
#define m_downscale_source S.m_downscale_source
#define IsOpaque() S.IsOpaque()
#define m_cached_ctx (r->hw.m_cached_ctx)
#define m_texture_shuffle_info (r->hw.m_texture_shuffle_info)
#define NextDrawMatchesShuffle() gs_hw_next_draw_matches_shuffle(r)
#define ShuffleKeepsLayout() gs_hw_shuffle_keeps_layout(r)

static bool CanUpscale()
{
	return GSConfig.UpscaleMultiplier != 1.0f;
}

static float GetUpscaleMultiplier()
{
	return GSConfig.UpscaleMultiplier;
}

static float GetTextureScaleFactor()
{
	return GetUpscaleMultiplier();
}

// A point-sampled sprite drawn above native size picks each texel as the
// native draw would (the sample map in the pixel shader): the native
// pixel picks the texel, the fragment's place in it picks the sample
// inside a scaled texel. The GS samples at the pixel's corner, so the
// half-texel offsets games add and the texel ranges they draw come out
// as on the console, with nothing to round or realign.
static bool ref_IsSampleMapDraw(gs_renderer_hw* r, const RefSource* tex)
{
	REF_SELF
	if (!tex || !PRIM->FST || m_vt.m_primclass != GS_SPRITE_CLASS || m_vt.IsLinear())
		return false;

	/* A shuffle moves bits between the halves of each pixel, and fetches
	 * the pixel by its own rule; the map picks texels for a picture. */
	if (m_texture_shuffle_info || m_channel_shuffle)
		return false;

	const float rt_scale = GetTextureScaleFactor();
	if (rt_scale <= 1.0f || floorf(rt_scale) != rt_scale)
		return false;

	const float tex_scale = tex->GetScale();
	if (floorf(tex_scale) != tex_scale || tex_scale > rt_scale)
		return false;

	// A cropped upload is addressed through its region, which the map does not follow.
	if (!tex->m_target && tex->GetRegion().HasEither())
		return false;

	return true;
}

#define IsSampleMapDraw(t) ref_IsSampleMapDraw(r, t)

static GSVector4 ref_RealignTargetTextureCoordinate(gs_renderer_hw* r, const RefSource* tex)
{
	REF_SELF
	if (	   GSConfig.UserHacks_HalfPixelOffset <= 1 
		|| GSConfig.UserHacks_HalfPixelOffset >= 4
		|| GetUpscaleMultiplier() == 1.0f
		|| m_downscale_source
		|| tex->GetScale() == 1.0f
		|| IsSampleMapDraw(tex))
		return GSVector4(0.0f);

	const GSVertex* v = &m_vertex.buff[0];
	const float scale = tex->GetScale();
	const bool linear = m_vt.IsRealLinear();
	const int t_position = v[0].U;
	GSVector4 half_offset(0.0f);

	// FIXME Let's start with something wrong same mess on X and Y
	// FIXME Maybe it will be enough to check linear

	if (PRIM->FST)
	{
		if (GSConfig.UserHacks_HalfPixelOffset == GS_HPO_SPECIAL_AGGRESSIVE)
		{
			if (!linear && t_position == 8)
			{
				half_offset.x = 8;
				half_offset.y = 8;
			}
			else if (linear && t_position == 16)
			{
				half_offset.x = 16;
				half_offset.y = 16;
			}
			else if (m_vt.m_min.p.x == -0.5f)
			{
				half_offset.x = 8;
				half_offset.y = 8;
			}
		}
		else
		{
			if (!linear && t_position == 8)
			{
				half_offset.x = 8 - 8 / scale;
				half_offset.y = 8 - 8 / scale;
			}
			else if (linear && t_position == 16)
			{
				half_offset.x = 16 - 16 / scale;
				half_offset.y = 16 - 16 / scale;
			}
			else if (m_vt.m_min.p.x == -0.5f)
			{
				half_offset.x = 8;
				half_offset.y = 8;
			}
		}
	}
	else if (m_vt.m_eq.q)
	{
		const float tw = static_cast<float>(1 << m_cached_ctx.TEX0.TW);
		const float th = static_cast<float>(1 << m_cached_ctx.TEX0.TH);
		const float q = v[0].RGBAQ.Q;

		// Tales of Abyss
		half_offset.x = 0.5f * q / tw;
		half_offset.y = 0.5f * q / th;
	}

	return half_offset;
}

static GSVector4i ref_ComputeBoundingBox(gs_renderer_hw* r, const GSVector2i& rtsize, float rtscale)
{
	REF_SELF
	const GSVector4 offset = GSVector4(-1.0f, 1.0f); // Round value
	const GSVector4 box = m_vt.m_min.p.upld(m_vt.m_max.p) + offset.xxyy();
	return GSVector4i(box * GSVector4(rtscale)).rintersect(GSVector4i(0, 0, rtsize.x, rtsize.y));
}

static void ref_MergeSprite(gs_renderer_hw* r, const RefSource* tex)
{
	REF_SELF
	// Upscaling hack to avoid various line/grid issues
	if (GSConfig.UserHacks_MergePPSprite && CanUpscale() && tex && tex->m_target && (m_vt.m_primclass == GS_SPRITE_CLASS))
	{
		if (PRIM->FST && GSLocalMemory::m_psm[tex->m_TEX0.PSM].fmt < 2 && ((m_vt.m_eq.value & 0xCFFFF) == 0xCFFFF))
		{
			// Ideally the hack ought to be enabled in a true paving mode only. I don't know how to do it accurately
			// neither in a fast way. So instead let's just take the hypothesis that all sprites must have the same
			// size.
			// Tested on Tekken 5.
			const GSVertex* v = &m_vertex.buff[0];
			bool is_paving = true;
			// SSE optimization: shuffle m[1] to have (4*32 bits) X, Y, U, V
			const int first_dpX = v[1].XYZ.X - v[0].XYZ.X;
			const int first_dpU = v[1].U - v[0].U;
			for (u32 i = 0; i < m_vertex.next; i += 2)
			{
				const int dpX = v[i + 1].XYZ.X - v[i].XYZ.X;
				const int dpU = v[i + 1].U - v[i].U;
				if (dpX != first_dpX || dpU != first_dpU)
				{
					is_paving = false;
					break;
				}
			}

			if (is_paving)
			{
				// Replace all sprite with a single fullscreen sprite.
				GSVertex* s = &m_vertex.buff[0];

				s[0].XYZ.X = static_cast<u16>((16.0f * m_vt.m_min.p.x) + m_context->XYOFFSET.OFX);
				s[1].XYZ.X = static_cast<u16>((16.0f * m_vt.m_max.p.x) + m_context->XYOFFSET.OFX);
				s[0].XYZ.Y = static_cast<u16>((16.0f * m_vt.m_min.p.y) + m_context->XYOFFSET.OFY);
				s[1].XYZ.Y = static_cast<u16>((16.0f * m_vt.m_max.p.y) + m_context->XYOFFSET.OFY);

				s[0].U = static_cast<u16>(16.0f * m_vt.m_min.t.x);
				s[0].V = static_cast<u16>(16.0f * m_vt.m_min.t.y);
				s[1].U = static_cast<u16>(16.0f * m_vt.m_max.t.x);
				s[1].V = static_cast<u16>(16.0f * m_vt.m_max.t.y);

				m_vertex.head = m_vertex.tail = m_vertex.next = 2;
				m_index.tail = 2;
			}
		}
	}
}

static GSVector2i ref_GetValidSize(gs_renderer_hw* r, const RefSource* tex)
{
	REF_SELF
	// Don't blindly expand out to the scissor size if we're not drawing to it.
	// e.g. Burnout 3, God of War II, etc.
	int height = pcsx2_min_i(m_context->scissor.in.w, m_r.w);

	// We can check if the next draw is doing the same from the next page, and assume it's a per line clear.
	// Battlefield 2 does this.
	int pages = ((m_mem.GetEndBlockAddressForMemory(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r) + 1) - gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)) >> 5;
	if (m_cached_ctx.FRAME.FBW > 1 && m_r.height() <= 64 && (pages % m_cached_ctx.FRAME.FBW) == 0 && m_env.CTXT[m_backed_up_ctx].FRAME.FBP == (m_cached_ctx.FRAME.FBP + pages) && NextDrawMatchesShuffle())
		height = pcsx2_max_i(m_context->scissor.in.w, height);

	// If the draw is less than a page high, FBW=0 is the same as FBW=1.
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	int width = pcsx2_min_i(pcsx2_max_i(m_cached_ctx.FRAME.FBW, 1) * 64, m_context->scissor.in.z);

	// If it's a channel shuffle, it'll likely be just a single page, so assume full screen.
	// A shuffle of one page goes to that page of the target it is in and
	// asks nothing of the size; a wider one is laid out as its source target.
	if (m_channel_shuffle && !ShuffleKeepsLayout())
	{
		const int page_x = frame_psm.pgs.x - 1;
		const int page_y = frame_psm.pgs.y - 1;

		// Round up the page as channel shuffles are generally done in pages at a time
		// Keep in mind the source might be an 8bit texture
		int src_width = tex->m_from_target ? RT(tex->m_from_target)->m_unscaled_size.x : tex->GetUnscaledWidth();
		int src_height = tex->m_from_target ? RT(tex->m_from_target)->m_unscaled_size.y : tex->GetUnscaledHeight();

		if (!tex->m_from_target && GSLocalMemory::m_psm[tex->m_TEX0.PSM].bpp == 8)
		{
			src_width >>= 1;
			src_height >>= 1;
		}

		width = (pcsx2_max_i(src_width, width) + page_x) & ~page_x;
		height = (pcsx2_max_i(src_height, height) + page_y) & ~page_y;
	}

	// Align to page size. Since FRAME/Z has to always start on a page boundary, in theory no two should overlap.
	width = pcsx2_align_up_pow2_u32(width, frame_psm.pgs.x);
	height = pcsx2_align_up_pow2_u32(height, frame_psm.pgs.y);

	// Early detection of texture shuffles. These double the input height because they're interpreting 64x32 C32 pages as 64x64 C16.
	// Why? Well, we don't want to be doubling the heights of targets, but also we don't want to align C32 targets to 64 instead of 32.
	// Yumeria's text breaks, and GOW goes to 512x448 instead of 512x416 if we don't.
	const bool possible_texture_shuffle =
		(tex && m_vt.m_primclass == GS_SPRITE_CLASS && frame_psm.bpp == 16 &&
			GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16 &&
			(tex->m_32_bits_fmt ||
				(m_cached_ctx.TEX0.TBP0 != gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) && IsOpaque() && !(m_context->TEX1.MMIN & 1) &&
					m_cached_ctx.FRAME.FBMSK && g_texture_cache->Has32BitTarget(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)))));
	if (possible_texture_shuffle)
	{
		const u32 tex_width_pgs = (tex->m_target ? tex->m_from_target_TEX0.TBW : tex->m_TEX0.TBW);
		const u32 half_draw_width_pgs = ((width + (frame_psm.pgs.x - 1)) / frame_psm.pgs.x) >> 1;

		// Games such as Midnight Club 3 draw headlights with a texture shuffle, but instead of doubling the height, they doubled the width.
		if (tex_width_pgs == half_draw_width_pgs)
			width /= 2;
		else
			height /= 2;
	}

	// Make sure sizes are within max limit of 2048,
	// this shouldn't happen but if it does it needs to be addressed,
	// clamp the size so at least it doesn't cause a crash.
	constexpr int valid_max_size = 2047;
	if ((width > valid_max_size) || (height > valid_max_size))
	{
		width  = pcsx2_min_i(width, valid_max_size);
		height = pcsx2_min_i(height, valid_max_size);
	}

	return  GSVector2i(width, height);
}

#define GetValidSize(t) ref_GetValidSize(r, t)

static GSVector2i ref_GetTargetSize(gs_renderer_hw* r, const RefSource* tex, const bool can_expand)
{
	REF_SELF
	const GSVector2i valid_size = GetValidSize(tex);

	return g_texture_cache->GetTargetSize(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, valid_size.x, valid_size.y, can_expand);
}




extern "C" bool ref_can_upscale(void) { return CanUpscale(); }
extern "C" float ref_texture_scale_factor(void) { return GetTextureScaleFactor(); }
extern "C" bool ref_is_sample_map_draw(gs_renderer_hw* r, const gs_tc_source* tex)
{
	return ref_IsSampleMapDraw(r, static_cast<const RefSource*>(tex));
}
extern "C" void ref_realign(gs_renderer_hw* r, const gs_tc_source* tex, float o[4])
{
	const GSVector4 v = ref_RealignTargetTextureCoordinate(r, static_cast<const RefSource*>(tex));
	o[0] = v.x;
	o[1] = v.y;
	o[2] = v.z;
	o[3] = v.w;
}
extern "C" void ref_bounding_box(gs_renderer_hw* r, const int rtsize[2], float rtscale, int box[4])
{
	const GSVector4i v = ref_ComputeBoundingBox(r, GSVector2i(rtsize[0], rtsize[1]), rtscale);
	box[0] = v.x;
	box[1] = v.y;
	box[2] = v.z;
	box[3] = v.w;
}
extern "C" void ref_merge_sprite(gs_renderer_hw* r, const gs_tc_source* tex)
{
	ref_MergeSprite(r, static_cast<const RefSource*>(tex));
}
extern "C" void ref_valid_size(gs_renderer_hw* r, const gs_tc_source* tex, int size[2])
{
	const GSVector2i v = ref_GetValidSize(r, static_cast<const RefSource*>(tex));
	size[0] = v.x;
	size[1] = v.y;
}
extern "C" void ref_target_size(gs_renderer_hw* r, const gs_tc_source* tex, bool can_expand, int size[2])
{
	const GSVector2i v = ref_GetTargetSize(r, static_cast<const RefSource*>(tex), can_expand);
	size[0] = v.x;
	size[1] = v.y;
}
