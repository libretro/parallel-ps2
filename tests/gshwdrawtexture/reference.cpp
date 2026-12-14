/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawTexture.c and GSTCSourceFind.c replace (the
 * third part of GSRendererHW::Draw, the texture, and GSTextureCache's
 * LookupSource and LookupDepthSource with SourceArgs), cut as they were at
 * 803e6d775 and kept as they were: made free functions of the C state,
 * the third part taking the earlier parts' locals and handing its own on,
 * the state's own reached through GSState, the renderer's through the C
 * view, its wrappers over the C functions (driver.c's stand-ins), as
 * GSRendererHW.h and GSTextureCache.h had them. Generated; not edited. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTextureCache.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSTexture.h"
#include "patch_manager/ridge_racer_v/render.h"

typedef GSState::TextureMinMaxResult TextureMinMaxResult;
typedef GSTextureCache::Source Source;

static GSTextureCache::Source* ref_LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha);

static void SourceArgs(gs_tc_source_args* a, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
	const GSVector4i& r, const GSVector2i* lod, bool possible_shuffle, bool linear, u32 frame_fbp, bool req_color, bool req_alpha)
{
	a->TEX0 = TEX0;
	a->physical_base_plus_one = 0;
	if (GSConfig.RR5DisplayWidth)
	{
		const u32 bp = rr5_render_texture_base(TEX0.U64, GSConfig.RR5DisplayWidth);
		if (bp != TEX0.TBP0)
		{
			a->TEX0.TBP0 = bp & 0x3fffu;
			a->physical_base_plus_one = bp + 1u;
		}
	}
	a->TEXA = TEXA;
	a->CLAMP = CLAMP;
	memcpy(a->r, r.v, sizeof(a->r));
	a->linear = linear;
	a->lod = lod ? lod->v : nullptr;
	a->possible_shuffle = possible_shuffle;
	a->frame_fbp = frame_fbp;
	a->req_color = req_color;
	a->req_alpha = req_alpha;
}

static GSTextureCache::Source* ref_LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha, bool palette = false)
{
	gs_tc_source_args a;
	bool as_colour;
	SourceArgs(&a, TEX0, TEXA, CLAMP, r, nullptr, possible_shuffle, linear, frame_fbp, req_color, req_alpha);
	Source* const src = static_cast<Source*>(gs_tc_lookup_depth_source(gs_tc_sources_env_of(g_tc), &a, is_depth, palette, &as_colour));
	if (!as_colour)
		return src;
	/* (it could load junk from local memory, but better than no draw) */
	return ref_LookupSource(false, TEX0, TEXA, CLAMP, r, nullptr, possible_shuffle, linear, frame_fbp, req_color, req_alpha);
}

static GSTextureCache::Source* ref_LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha)
{
	gs_tc_source_args a;
	SourceArgs(&a, TEX0, TEXA, CLAMP, r, lod, possible_shuffle, linear, frame_fbp, req_color, req_alpha);
	return static_cast<Source*>(gs_tc_lookup_source(gs_tc_sources_env_of(g_tc), &a, is_color));
}

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	bool IsUsingCsInBlend() { return gs_hw_is_using_cs_in_blend(AsC()); }
	bool IsUsingAsInBlend() { return gs_hw_is_using_as_in_blend(AsC()); }
	bool IsDiscardingDstAlpha() const { return gs_hw_is_discarding_dst_alpha(AsC()); }
	bool IsPossibleChannelShuffle() const { return gs_hw_is_possible_channel_shuffle(AsC()); }
	bool IsRTWritten() { return gs_hw_is_rt_written(AsC()); }
	void CleanupDraw(bool invalidate_temp_src) { gs_hw_cleanup_draw(AsC(), invalidate_temp_src); }
	float GetTextureScaleFactor() { return gs_renderer_hw_texture_scale_factor(AsC()); }
};

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
#define m_vt S.m_vt
#define m_vertex S.m_vertex
#define m_context S.m_context
#define m_draw_env S.m_draw_env
#define m_mem S.m_mem
#define m_channel_shuffle S.m_channel_shuffle
#define m_process_texture S.m_process_texture
#define IsMipMapActive() S.IsMipMapActive()
#define GetTex0Layer S.GetTex0Layer
#define GetTextureMinMax S.GetTextureMinMax
#define CalcAlphaMinMax S.CalcAlphaMinMax
#define IsUsingCsInBlend() H.IsUsingCsInBlend()
#define IsUsingAsInBlend() H.IsUsingAsInBlend()
#define IsDiscardingDstAlpha() H.IsDiscardingDstAlpha()
#define IsPossibleChannelShuffle() H.IsPossibleChannelShuffle()
#define IsRTWritten() H.IsRTWritten()
#define CleanupDraw H.CleanupDraw
#define GetTextureScaleFactor() H.GetTextureScaleFactor()
#define m_cached_ctx (*static_cast<GSHWCachedCtx*>(&r_->hw.m_cached_ctx))
#define g_texture_cache (static_cast<GSTextureCache*>(g_tc))

static bool ref_DrawTexture(gs_renderer_hw* r_, gs_hw_draw_start* d)
{
	REF_SELF
	const GSDrawingContext* context = m_context;
	const GSDrawingEnvironment& env = *m_draw_env;
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	u32 fm = d->draw_fm;
	u32 zm = d->draw_zm;
	const u32 fm_mask = d->draw_fm_mask;
	bool no_rt = d->draw_no_rt;
	bool no_ds = d->draw_no_ds;
	const bool all_depth_tests_pass = d->draw_all_depth_tests_pass;

	GIFRegTEX0 TEX0 = {};
	GSTextureCache::Source* src = nullptr;
	TextureMinMaxResult tmm;
	bool mipmap_active = false;

	// Disable texture mapping if the blend is black and using alpha from vertex.
	if (m_process_texture)
	{
		GIFRegCLAMP MIP_CLAMP = m_cached_ctx.CLAMP;
		GSVector2i hash_lod_range(0, 0);
		r_->hw.m_lod = GSVector2i(0, 0);

		// Code from the SW renderer
		mipmap_active = IsMipMapActive();
		if (mipmap_active)
		{
			const int interpolation = (context->TEX1.MMIN & 1) + 1; // 1: round, 2: tri

			int k = (m_context->TEX1.K + 8) >> 4;
			int lcm = m_context->TEX1.LCM;
			const int mxl = pcsx2_min_i(static_cast<int>(m_context->TEX1.MXL), 6);

			if (static_cast<int>(m_vt.m_lod.x) >= mxl)
			{
				k = mxl; // set lod to max level
				lcm = 1; // constant lod
			}

			if (S.PRIM->FST)
				lcm = 1;

			if (lcm == 1)
			{
				r_->hw.m_lod.x = pcsx2_max_i(k, 0);
				r_->hw.m_lod.y = r_->hw.m_lod.x;
			}
			else
			{
				// Not constant but who care !
				if (interpolation == 2)
				{
					// Mipmap Linear. Both layers are sampled, only take the big one
					r_->hw.m_lod.x = pcsx2_max_i(static_cast<int>(floor(m_vt.m_lod.x)), 0);
				}
				else
				{
					// On GS lod is a fixed float number 7:4 (4 bit for the frac part)
					// Same as above with a bigger margin on rounding
					// The goal is to avoid 1 undrawn pixels around the edge which trigger the load of the big
					// layer.
					if (ceil(m_vt.m_lod.x) < m_vt.m_lod.y)
						r_->hw.m_lod.x = pcsx2_max_i(static_cast<int>(round(m_vt.m_lod.x + 0.0625 + 0.01)), 0);
					else
						r_->hw.m_lod.x = pcsx2_max_i(static_cast<int>(round(m_vt.m_lod.x + 0.0625)), 0);
				}

				r_->hw.m_lod.y = pcsx2_max_i(static_cast<int>(ceil(m_vt.m_lod.y)), 0);
			}

			r_->hw.m_lod.x = pcsx2_min_i(r_->hw.m_lod.x, mxl);
			r_->hw.m_lod.y = pcsx2_min_i(r_->hw.m_lod.y, mxl);

			if (GSConfig.HWMipmapMode < GS_MIPMAP_ALL_LEVELS)
			{
				TEX0 = (r_->hw.m_lod.x == 0) ? m_cached_ctx.TEX0 : GetTex0Layer(r_->hw.m_lod.x);

				// upload the full chain (with offset) for the hash cache,
				// in case some other texture uses more levels
				// for basic mipmapping, we can get away with just doing
				// the base image, since all the mips get generated anyway.
				hash_lod_range = GSVector2i(r_->hw.m_lod.x, mxl);

				MIP_CLAMP.MINU >>= r_->hw.m_lod.x;
				MIP_CLAMP.MINV >>= r_->hw.m_lod.x;
				MIP_CLAMP.MAXU >>= r_->hw.m_lod.x;
				MIP_CLAMP.MAXV >>= r_->hw.m_lod.x;

				for (int i = 0; i < r_->hw.m_lod.x; i++)
				{
					m_vt.m_min.t *= 0.5f;
					m_vt.m_max.t *= 0.5f;
				}
			}
			else
			{
				hash_lod_range = GSVector2i(0, mxl);
				TEX0 = m_cached_ctx.TEX0;
			}
		}
		else if (GSConfig.HWMipmapMode >= GS_MIPMAP_ALL_LEVELS && m_context->TEX1.MXL > 0 && !m_context->TEX1.LCM)
		{
			mipmap_active = true;
			hash_lod_range = GSVector2i(0, pcsx2_min_i(static_cast<int>(m_context->TEX1.MXL), 6));
			TEX0 = m_cached_ctx.TEX0;
		}
		else
			TEX0 = m_cached_ctx.TEX0;

		tmm = GetTextureMinMax(TEX0, MIP_CLAMP, m_vt.IsLinear(), false);

		// Snowblind games set TW/TH to 1024, and use UVs for smaller textures inside that.
		// Such textures usually contain junk in local memory, so try to make them smaller based on UVs.
		// We can only do this for UVs, because ST repeat won't be correct.

		if (GSConfig.UserHacks_EstimateTextureRegion && // enabled
			(S.PRIM->FST || (MIP_CLAMP.WMS == CLAMP_CLAMP && MIP_CLAMP.WMT == CLAMP_CLAMP)) && // UV or ST with clamp
			TEX0.TW >= 9 && TEX0.TH >= 9 && // 512x512
			MIP_CLAMP.WMS < CLAMP_REGION_CLAMP && MIP_CLAMP.WMT < CLAMP_REGION_CLAMP && // not using custom region
			((m_vt.m_max.t >= GSVector4(512.0f)).mask() & 0x3) == 0) // If the UVs actually are large, don't optimize.
		{
			// Clamp to the UVs of the texture. We could align this to something, but it ends up working better to just duplicate
			// for different sizes in the hash cache, rather than hashing more and duplicating based on local memory.
			const GSVector4i maxt(m_vt.m_max.t + GSVector4(m_vt.IsLinear() ? 0.5f : 0.0f));
			MIP_CLAMP.WMS = CLAMP_REGION_CLAMP;
			MIP_CLAMP.WMT = CLAMP_REGION_CLAMP;
			MIP_CLAMP.MINU = 0;
			MIP_CLAMP.MAXU = maxt.x >> r_->hw.m_lod.x;
			MIP_CLAMP.MINV = 0;
			MIP_CLAMP.MAXV = maxt.y >> r_->hw.m_lod.x;
		}

		GIFRegTEX0 FRAME_TEX0;
		bool shuffle_target = false;
		if (!no_rt && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16)
		{
			if (gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) != m_cached_ctx.TEX0.TBP0)
			{
				// FBW is going to be wrong for channel shuffling into a new target, so take it from the source.
				FRAME_TEX0.U64 = 0;
				FRAME_TEX0.TBP0 = gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes);
				FRAME_TEX0.TBW = (m_channel_shuffle && src->m_target) ? src->m_from_target_TEX0.TBW : m_cached_ctx.FRAME.FBW;
				FRAME_TEX0.PSM = m_cached_ctx.FRAME.PSM;

				GSTextureCache::Target* tgt = g_texture_cache->LookupTarget(FRAME_TEX0, GSVector2i(m_vt.m_max.p.x, m_vt.m_max.p.y), GetTextureScaleFactor(), GSTextureCache::RenderTarget, false, fm);

				if (tgt)
					shuffle_target = tgt->m_32_bits_fmt;

				tgt = nullptr;
			}
			if (!shuffle_target && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16)
			{
				const GSVertex* v = &m_vertex.buff[0];

				const int first_x = ((v[0].XYZ.X - m_context->XYOFFSET.OFX) + 8) >> 4;
				// Q comes from the second vertex on purpose: on a sprite only
				// that one is valid, which is the same rule GSState follows
				// when it walks the vertices for the texture bounds. Without
				// a usable one there is no texel coordinate to compare the
				// screen coordinate against, so this is not a shuffle -- and
				// the conversion would be undefined rather than merely wrong.
				const bool q_ok = S.PRIM->FST || q_is_usable(v[1].RGBAQ.Q);
				const int first_u = S.PRIM->FST ? ((v[0].U + 8) >> 4) : f32_to_s32_sat(((1 << m_cached_ctx.TEX0.TW) * (v[0].ST.S / v[1].RGBAQ.Q)) + 0.5f);
				const int second_u = S.PRIM->FST ? ((v[1].U + 8) >> 4) : f32_to_s32_sat(((1 << m_cached_ctx.TEX0.TW) * (v[1].ST.S / v[1].RGBAQ.Q)) + 0.5f);
				const bool shuffle_coords = q_ok && ((first_x ^ first_u) & 8);
				const int draw_width = abs(v[1].XYZ.X - v[0].XYZ.X) >> 4;
				const int read_width = abs(second_u - first_u);

				shuffle_target = shuffle_coords && draw_width == 8 && draw_width == read_width;
			}
		}
		const bool possible_shuffle = !no_rt && (((shuffle_target && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16) || (gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) == m_cached_ctx.TEX0.TBP0 && ((m_cached_ctx.TEX0.PSM & 0x6) || m_cached_ctx.FRAME.PSM != m_cached_ctx.TEX0.PSM))) || IsPossibleChannelShuffle());
		const bool need_aem_color = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp <= 24 && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pal == 0 && ((S.PRIM->ABE && m_context->ALPHA.C == 0) || IsDiscardingDstAlpha()) && m_draw_env->TEXA.AEM;
		const u32 color_mask = (m_vt.m_max.c > GSVector4i::zero()).mask();
		const bool texture_function_color = m_cached_ctx.TEX0.TFX == TFX_DECAL || (color_mask & 0xFFF) || (m_cached_ctx.TEX0.TFX > TFX_DECAL && (color_mask & 0xF000));
		const bool texture_function_alpha = m_cached_ctx.TEX0.TFX != TFX_MODULATE || (color_mask & 0xF000);
		const bool req_color = (texture_function_color && (!S.PRIM->ABE || (S.PRIM->ABE && IsUsingCsInBlend())) && (possible_shuffle || (m_cached_ctx.FRAME.FBMSK & (fm_mask & 0x00FFFFFF)) != (fm_mask & 0x00FFFFFF))) || need_aem_color;
		const bool alpha_used = (GSUtil::GetChannelMask(m_context->TEX0.PSM) == 0x8 || (m_context->TEX0.TCC && texture_function_alpha)) && ((S.PRIM->ABE && IsUsingAsInBlend()) || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST > ATST_ALWAYS) || (possible_shuffle || (m_cached_ctx.FRAME.FBMSK & (fm_mask & 0xFF000000)) != (fm_mask & 0xFF000000)));
		const bool req_alpha = (GSUtil::GetChannelMask(m_context->TEX0.PSM) & 0x8) && alpha_used;

		// TODO: Be able to send an alpha of 1.0 (blended with vertex alpha maybe?) so we can avoid sending the texture, since we don't always need it.
		// Example games: Evolution Snowboarding, Final Fantasy Dirge of Cerberus, Red Dead Revolver, Stuntman, Tony Hawk's Underground 2, Ultimate Spider-Man.
		if (!req_color && !alpha_used)
			m_process_texture = false;
		else
		{
			src = tex_psm.depth ? ref_LookupDepthSource(true, TEX0, env.TEXA, MIP_CLAMP, tmm.coverage, possible_shuffle, m_vt.IsLinear(), gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), req_color, req_alpha) :
								  ref_LookupSource(true, TEX0, env.TEXA, MIP_CLAMP, tmm.coverage, (GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED || GSConfig.TriFilter == GS_TRIFILTER_FORCED) ? &hash_lod_range : nullptr,
									  possible_shuffle, m_vt.IsLinear(), gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), req_color, req_alpha);

			if (!src)
			{
				CleanupDraw(true);
				return false;
			}


			// We don't know the alpha range of direct sources when we first tried to optimize the alpha test.
			// Moving the texture lookup before the ATST optimization complicates things a lot, so instead,
			// recompute it, and everything derived from it again if it changes.
			// No channel shuffle as the alpha of a target used a source is meaningless to us,
			// since it's not really an indexed texture.
			if (!IsPossibleChannelShuffle() && src->m_valid_alpha_minmax)
			{
				CalcAlphaMinMax(src->m_alpha_minmax.min, src->m_alpha_minmax.max);

				u32 new_fm = m_context->FRAME.FBMSK;
				u32 new_zm = (m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTE == 0 ||
							 (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ZTST_NEVER && m_cached_ctx.TEST.AFAIL != AFAIL_ZB_ONLY)) ?
							 0xffffffffu :
							 0;
				if (m_cached_ctx.TEST.ATE && S.TryAlphaTest(new_fm, new_zm))
				{
					m_cached_ctx.TEST.ATE = false;
					m_cached_ctx.FRAME.FBMSK = new_fm;
					m_cached_ctx.ZBUF.ZMSK = (new_zm != 0);
					fm = new_fm;
					zm = new_zm;
					no_rt = no_rt || (!IsRTWritten() && !m_cached_ctx.TEST.DATE);
					no_ds = no_ds || (zm != 0 && all_depth_tests_pass) ||
									// Depth will be written through the RT
									(!no_rt && m_cached_ctx.FRAME.FBP == gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) && !S.PRIM->TME && zm == 0 && (fm & fm_mask) == 0 && m_cached_ctx.TEST.ZTE) ||
									// No color or Z being written.
									(no_rt && zm != 0);
					if (no_rt && no_ds)
					{
						CleanupDraw(true);
						return false;
					}
				}
			}
		}
	}

	d->draw_fm = fm;
	d->draw_zm = zm;
	d->draw_no_rt = no_rt;
	d->draw_no_ds = no_ds;
	d->draw_TEX0 = TEX0;
	d->draw_src = src;
	if (m_process_texture)
	{
		d->draw_tmm.coverage.x = tmm.coverage.x;
		d->draw_tmm.coverage.y = tmm.coverage.y;
		d->draw_tmm.coverage.z = tmm.coverage.z;
		d->draw_tmm.coverage.w = tmm.coverage.w;
		d->draw_tmm.uses_boundary = tmm.uses_boundary;
	}
	d->draw_mipmap_active = mipmap_active;
	return true;
}

extern "C" bool ref_draw_texture(gs_renderer_hw* r, gs_hw_draw_start* d) { return ref_DrawTexture(r, d); }
