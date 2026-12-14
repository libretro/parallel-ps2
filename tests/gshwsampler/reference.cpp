/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWSampler.c replaces (GSRendererHW's
 * EmulateTextureSampler and HandleTextureHazards, with IsRedundantClamp
 * and EffectiveClamp), cut as they were at e1e907950 and kept as they
 * were: the methods made free functions of the C state, the state's own
 * reached through GSState, the renderer's through the C view, its
 * wrappers over the C functions (driver.c's stand-ins). Generated; not
 * edited. */
#include <math.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSSampleMap.h"
#include "GS/Renderers/HW/GSTextureCache.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSTexture.h"

typedef GSState::TextureMinMaxResult TextureMinMaxResult;
static constexpr int PRIM_OVERLAP_NO = GSState::PRIM_OVERLAP_NO;

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	bool CanUseTexIsFB(const GSTextureCache::Target* rt, const GSTextureCache::Source* tex, const TextureMinMaxResult& tmm)
	{
		gs_tex_minmax m;
		m.coverage.x = tmm.coverage.x;
		m.coverage.y = tmm.coverage.y;
		m.coverage.z = tmm.coverage.z;
		m.coverage.w = tmm.coverage.w;
		m.uses_boundary = tmm.uses_boundary;
		return gs_hw_can_use_tex_is_fb(AsC(), rt, tex, &m);
	}
	bool MagnifiesTexture() const { return gs_hw_magnifies_texture(AsC()); }
	bool IsSampleMapDraw(const GSTextureCache::Source* tex) { return gs_hw_is_sample_map_draw(AsC(), tex); }
	GSVector4 RealignTargetTextureCoordinate(const GSTextureCache::Source* tex)
	{
		float o[4];
		gs_hw_realign_target_texture_coordinate(AsC(), tex, o);
		return GSVector4(o[0], o[1], o[2], o[3]);
	}
	void HandleManualDeswizzle() { gs_hw_handle_manual_deswizzle(AsC()); }
};

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
#define m_vt S.m_vt
#define m_index S.m_index
#define m_context S.m_context
#define m_mem S.m_mem
#define m_draw_env S.m_draw_env
#define m_channel_shuffle S.m_channel_shuffle
#define m_downscale_source S.m_downscale_source
#define m_af_skipped S.m_af_skipped
#define m_af_seg_count S.m_af_seg_count
#define m_pixel_feedback_ok S.m_pixel_feedback_ok
#define m_prim_overlap S.m_prim_overlap
#define PRIM S.PRIM
#define IsMipMapDraw() S.IsMipMapDraw()
#define CanUseTexIsFB H.CanUseTexIsFB
#define MagnifiesTexture() H.MagnifiesTexture()
#define IsSampleMapDraw H.IsSampleMapDraw
#define RealignTargetTextureCoordinate H.RealignTargetTextureCoordinate
#define HandleManualDeswizzle() H.HandleManualDeswizzle()
#define HandleTextureHazards(...) ref_HandleTextureHazards(r_, __VA_ARGS__)
#define m_conf (*reinterpret_cast<GSHWDrawConfig*>(&r_->hw.m_conf))
#define m_cached_ctx (r_->hw.m_cached_ctx)
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define m_runs_copy (r_->hw.m_runs_copy)
#define m_runs_direct (r_->hw.m_runs_direct)
#define m_runs_rt_size (r_->hw.m_runs_rt_size)
#define m_runs_rt_scale (r_->hw.m_runs_rt_scale)
#define m_sprite_edges_snapped (r_->hw.m_sprite_edges_snapped)
#define m_field_rows (r_->hw.m_field_rows)
#define m_lod (r_->hw.m_lod)
#define m_userhacks_tcoffset_x (r_->hw.m_userhacks_tcoffset_x)
#define m_userhacks_tcoffset_y (r_->hw.m_userhacks_tcoffset_y)
#define m_userhacks_tcoffset (r_->hw.m_userhacks_tcoffset)

static void ref_HandleTextureHazards(gs_renderer_hw* r_, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
	const GSTextureCache::Source* tex, const TextureMinMaxResult& tmm, GSTextureCache::SourceRegion& source_region,
	bool& target_region, GSVector2i& unscaled_size, float& scale, GSTexture*& src_copy);

static constexpr bool IsRedundantClamp(u8 clamp, u32 clamp_min, u32 clamp_max, u32 tsize)
{
	// Don't shader sample when the clamp/repeat is configured to the texture size.
	const u32 textent = (1u << tsize) - 1u;
	if (clamp == CLAMP_REGION_CLAMP)
		return (clamp_min == 0 && clamp_max >= textent);
	else if (clamp == CLAMP_REGION_REPEAT)
		return (clamp_max == 0 && clamp_min == textent);
	else
		return false;
}

static constexpr u8 EffectiveClamp(u8 clamp, bool has_region)
{
	// When we have extracted the region in the texture, we can use the hardware sampler for repeat/clamp.
	// (weird flip here because clamp/repeat is inverted for region vs non-region).
	return (clamp >= CLAMP_REGION_CLAMP && has_region) ? (clamp ^ 3) : clamp;
}

static void ref_EmulateTextureSampler(gs_renderer_hw* r_, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds, GSTextureCache::Source* tex,
	const TextureMinMaxResult& tmm, GSTexture*& src_copy)
{
	REF_SELF
	// don't overwrite the texture when using channel shuffle, but keep the palette
	if (!m_channel_shuffle)
		m_conf.tex = tex->m_texture;
	m_conf.pal = tex->m_palette;

	// Hazard handling (i.e. reading from the current RT/DS).
	GSTextureCache::SourceRegion source_region = tex->GetRegion();
	bool target_region = (tex->IsFromTarget() && source_region.HasEither());
	GSVector2i unscaled_size = target_region ? tex->GetRegionSize() : tex->GetUnscaledSize();
	float scale = tex->GetScale();
	HandleTextureHazards(rt, ds, tex, tmm, source_region, target_region, unscaled_size, scale, src_copy);

	// This is used for reading depth sources, so we should go off the source scale.
	// the Z vector contains line width which will be based on the target draw, where XY are used for source reading.
	const float scale_factor = scale;
	const float scale_rt = rt ? rt->GetScale() : ds->GetScale();

	/* w: where the draw's native pixel grid starts, in fragments. Aligned
	 * to native, the draw sits half a native pixel on (see SetupIA's
	 * offset), and a sample chosen by native pixel takes that grid; a
	 * snapped sprite is drawn on the fragment grid's own. */
	m_conf.cb_ps.ScaleFactor = GSVector4(scale_factor * (1.0f / 16.0f), 1.0f / scale_factor, scale_rt,
		(GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NATIVE && !m_sprite_edges_snapped) ? 0.5f * scale_rt : 0.0f);

	if ((m_conf.ps.tex_is_fb && rt->m_rt_alpha_scale) || (tex->m_target && tex->m_from_target && tex->m_target_direct && tex->m_from_target->m_rt_alpha_scale))
		m_conf.ps.rta_source_correction = 1;

	// Warning fetch the texture PSM format rather than the context format. The latter could have been corrected in the texture cache for depth.
	//const GSLocalMemory::psm_t &psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[tex->m_TEX0.PSM];
	const GSLocalMemory::psm_t& cpsm = psm.pal > 0 ? GSLocalMemory::m_psm[m_cached_ctx.TEX0.CPSM] : psm;

	// Redundant clamp tests are restricted to local memory/1x sources only, if we're from a target,
	// we keep the shader clamp. See #5851 on github, and the note in Draw().
	[[maybe_unused]] static constexpr const char* clamp_modes[] = {"REPEAT", "CLAMP", "REGION_CLAMP", "REGION_REPEAT"};
	const bool redundant_wms = IsRedundantClamp(m_cached_ctx.CLAMP.WMS, m_cached_ctx.CLAMP.MINU,
													 m_cached_ctx.CLAMP.MAXU, m_cached_ctx.TEX0.TW);
	const bool redundant_wmt = IsRedundantClamp(m_cached_ctx.CLAMP.WMT, m_cached_ctx.CLAMP.MINV,
													 m_cached_ctx.CLAMP.MAXV, m_cached_ctx.TEX0.TH);
	const u8 wms = EffectiveClamp(m_cached_ctx.CLAMP.WMS, !tex->m_target && (source_region.HasX() || redundant_wms));
	const u8 wmt = EffectiveClamp(m_cached_ctx.CLAMP.WMT, !tex->m_target && (source_region.HasY() || redundant_wmt));
	const bool complex_wms_wmt = !!((wms | wmt) & 2) || target_region;

	const bool need_mipmap = IsMipMapDraw();
	const bool shader_emulated_sampler = tex->m_palette || (tex->m_target && !m_conf.ps.shuffle && cpsm.fmt != 0) ||
										 complex_wms_wmt || psm.depth || target_region;
	const bool can_trilinear = !tex->m_palette && !tex->m_target && !m_conf.ps.shuffle;
	bool trilinear_manual = need_mipmap && GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED;

	/* A bilinear read of a scaled target keeps the native draw's filter: the
	 * taps a native texel apart, with the weights of the native pixel, each
	 * fragment reading its own samples of those texels. It runs in the
	 * shader's own sampling. A draw that magnifies the target is left to
	 * the scaled texture's own filter, which is what the scale is for: the
	 * native taps would step over the texels between, as a native draw
	 * does, and the scaled picture would look point sampled. The taps
	 * take the coordinate along a screen-space line, which a sprite's
	 * is; a triangle's runs in perspective, and a sun glare's quad read
	 * that way at 8x came out in stripes. An indexed read of a scaled
	 * target (its alpha byte, or the scaled index view of it) goes
	 * through its palette the same way: the taps pick the indices, a
	 * native texel apart, and magnified too, since an index is a native
	 * texel's and the filter runs on the colours looked up, so the scaled
	 * texture's own filter over the indices between has no meaning. A
	 * glare blurred by bouncing the frame's alpha through a palette, a
	 * 2x2 box each pass, was otherwise blurred over a quarter texel at
	 * 4x, and drawn back twice its size through the palette it came out
	 * a square with lines through it. A texture at native size read by a
	 * scaled draw is read the same way, each fragment taking the native
	 * texels with the native pixel's weights: a screen composed for the
	 * 2x2 average a read at texel edges makes, text and all, read by the
	 * texture's own filter at scale showed the single texels the average
	 * hides, dark lines through the letters, and a picture stretched a
	 * hair short of a texel a pixel read, at its last fragments, the
	 * texel past its edge the native draw weights by nothing. */
	const bool native_taps = scale_rt > 1.0f && m_vt.IsLinear() && (tex->m_target || scale == 1.0f) && cpsm.fmt == 0 &&
		!psm.depth && !need_mipmap && !m_conf.ps.shuffle && (!MagnifiesTexture() || tex->m_palette) && m_vt.m_primclass == GS_SPRITE_CLASS;
	const bool shader_sampler = shader_emulated_sampler || native_taps;

	bool bilinear = m_vt.IsLinear();
	int trilinear = 0;
	bool trilinear_auto = false; // Generate mipmaps if needed (basic).
	switch (GSConfig.TriFilter)
	{
		case GS_TRIFILTER_FORCED:
		{
			/* Force Texture LOD0 takes precedence over generated mipmaps. */
			if (GSConfig.PGSDisableMipmaps)
				break;
			// Force bilinear otherwise we can end up with min/mag nearest and mip linear.
			// We don't need to check for HWMipmapLevel::Off here, because forced trilinear implies forced mipmaps.
			bilinear = true;
			if (can_trilinear)
			{
				trilinear = static_cast<u8>(GS_MIN_FILTER::Linear_Mipmap_Linear);
				trilinear_auto = !tex->m_target && (!need_mipmap || GSConfig.HWMipmapMode == GS_MIPMAP_DISABLED);
			}
		}
		break;

		case GS_TRIFILTER_PS2:
		case GS_TRIFILTER_AUTOMATIC:
		{
			// Can only use PS2 trilinear when mipmapping is enabled.
			if (need_mipmap && GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED && can_trilinear)
			{
				trilinear = m_context->TEX1.MMIN;
				trilinear_auto = !tex->m_target && GSConfig.HWMipmapMode == GS_MIPMAP_DISABLED;
			}
		}
		break;

		case GS_TRIFILTER_OFF:
		default:
			break;
	}

	if (GSConfig.HWMipmapMode >= GS_MIPMAP_UNCLAMPED && !shader_emulated_sampler &&
		m_context->TEX1.MXL > 0 && m_context->TEX1.MMIN >= 2 && m_context->TEX1.MMIN <= 5 && !m_context->TEX1.LCM)
	{
		trilinear = static_cast<u8>(m_vt.IsLinear() ? GS_MIN_FILTER::Linear_Mipmap_Linear : GS_MIN_FILTER::Nearest_Mipmap_Linear);
		trilinear_manual = false;
	}

	// 1 and 0 are equivalent
	m_conf.ps.wms = (wms & 2 || target_region) ? wms : 0;
	m_conf.ps.wmt = (wmt & 2 || target_region) ? wmt : 0;


	// Depth + bilinear filtering isn't done yet. But if the game has just set a Z24 swizzle on a colour texture, we can
	// just pretend it's not a depth format, since in the texture cache, it's not.
	// Other games worth testing: Area 51, Burnout
	// if (psm.depth && m_vt.IsLinear() && tex->GetTexture()->IsDepthStencil())

	// Performance note:
	// 1/ Don't set 0 as it is the default value
	// 2/ Only keep aem when it is useful (avoid useless shader permutation)
	if (m_conf.ps.shuffle)
	{
		const GIFRegTEXA& TEXA = m_draw_env->TEXA;

		m_conf.ps.aem = TEXA.AEM;

		// Require a float conversion if the texure is a depth otherwise uses Integral scaling
		if (psm.depth)
			m_conf.ps.depth_fmt = (tex->m_texture->GetType() != GSTexture::Type::DepthStencil) ? 3 : tex->m_32_bits_fmt ? 1 : 2;

		// Shuffle is a 16 bits format, so aem is always required
		if (m_cached_ctx.TEX0.TCC)
		{
			GSVector4 ta(TEXA & GSVector4i::x000000ff());
			ta /= 255.0f;
			m_conf.cb_ps.TA_MaxDepth_Af.x = ta.x;
			m_conf.cb_ps.TA_MaxDepth_Af.y = ta.y;
		}

		// The purpose of texture shuffle is to move color channel. Extra interpolation is likely a bad idea.
		bilinear &= m_vt.IsLinear();

		const GSVector4 half_pixel = RealignTargetTextureCoordinate(tex);
		m_conf.cb_vs.texture_offset = GSVector2(half_pixel.x, half_pixel.y);
	}
	else if (tex->m_target)
	{
		const GIFRegTEXA& TEXA = m_draw_env->TEXA;

		// Use an old target. AEM and index aren't resolved it must be done
		// on the GPU

		// Select the 32/24/16 bits color (AEM)
		m_conf.ps.aem_fmt = cpsm.fmt;
		m_conf.ps.aem = TEXA.AEM;

		// Don't upload AEM if format is 32 bits
		if (cpsm.fmt)
		{
			GSVector4 ta(TEXA & GSVector4i::x000000ff());
			ta /= 255.0f;
			m_conf.cb_ps.TA_MaxDepth_Af.x = ta.x;
			m_conf.cb_ps.TA_MaxDepth_Af.y = ta.y;
		}

		// Select the index format
		if (tex->m_palette)
		{
			// FIXME Potentially improve fmt field in GSLocalMemory
			if (m_cached_ctx.TEX0.PSM == PSMT4HL)
				m_conf.ps.pal_fmt = 1;
			else if (m_cached_ctx.TEX0.PSM == PSMT4HH)
				m_conf.ps.pal_fmt = 2;
			else
				m_conf.ps.pal_fmt = 3;

			// Alpha channel of the RT is reinterpreted as an index. Star
			// Ocean 3 uses it to emulate a stencil buffer.  It is a very
			// bad idea to force bilinear filtering on it.
			bilinear &= m_vt.IsLinear();
		}

		// Depth format
		if (tex->m_texture->IsDepthStencil())
		{
			// Require a float conversion if the texure is a depth format
			m_conf.ps.depth_fmt = (psm.bpp == 16) ? 2 : 1;

			// Don't force interpolation on depth format
			bilinear &= m_vt.IsLinear();
		}

		const GSVector4 half_pixel = RealignTargetTextureCoordinate(tex);
		m_conf.cb_vs.texture_offset = GSVector2(half_pixel.x, half_pixel.y);

		if (m_vt.m_primclass == GS_SPRITE_CLASS && m_index.tail >= 4 && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp >= 16 &&
			((tex->m_from_target_TEX0.PSM & 0x30) == 0x30 || GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pal > 0))
			HandleManualDeswizzle();
	}
	else if (tex->m_palette)
	{
		// Use a standard 8 bits texture. AEM is already done on the CLUT
		// Therefore you only need to set the index
		// m_conf.ps.aem     = 0; // removed as an optimization

		// Note 4 bits indexes are converted to 8 bits
		m_conf.ps.pal_fmt = 3;
	}
	else
	{
		// Standard texture. Both index and AEM expansion were already done by the CPU.
		// m_conf.ps.tex_fmt = 0; // removed as an optimization
		// m_conf.ps.aem     = 0; // removed as an optimization
	}

	if (m_cached_ctx.TEX0.TFX == TFX_MODULATE && m_vt.m_eq.rgba == 0xFFFF && m_vt.m_min.c.eq(GSVector4i(128)))
	{
		// Micro optimization that reduces GPU load (removes 5 instructions on the FS program)
		m_conf.ps.tfx = TFX_DECAL;
	}
	else
	{
		m_conf.ps.tfx = m_cached_ctx.TEX0.TFX;
	}

	m_conf.ps.tcc = m_cached_ctx.TEX0.TCC;

	m_conf.ps.ltf = bilinear && shader_sampler;
	m_conf.ps.native_taps = native_taps && bilinear;
	/* A read of the target being drawn is fetched at the fragment's own
	 * position, not through the map's texture. Moving divided ST with
	 * derivatives is exact only for affine coordinates; perspective car
	 * atlases in RR5 otherwise read unrelated material texels. */
	m_conf.ps.sample_map = ((tex->m_scaled_indexed && tex->m_palette && !target_region) || IsSampleMapDraw(tex)) &&
		!bilinear && !need_mipmap && !m_conf.ps.tex_is_fb &&
		gs_sample_map_affine(m_vt.m_primclass == GS_SPRITE_CLASS, PRIM->FST, m_vt.m_eq.q);
	/* The map's native pixels half a line tall: 4096 on the grid's offset
	 * (see tfx's NativeOffset). */
	if (m_conf.ps.sample_map && m_field_rows)
		m_conf.cb_ps.ScaleFactor.w += 4096.0f;
	/* (an index texture: every one with GPU palette conversion, and those
	 * the hash cache indexed because they came with a second palette) */
	const bool indexed = GSConfig.GPUPaletteConversion
		|| (tex->m_palette && tex->m_texture && tex->m_texture->GetFormat() == GSTexture::Format::UNorm8);
	m_conf.ps.point_sampler = g_gs_device->Features().broken_point_sampler && indexed && !target_region && (!bilinear || shader_emulated_sampler);

	const int tw = static_cast<int>(1 << m_cached_ctx.TEX0.TW);
	const int th = static_cast<int>(1 << m_cached_ctx.TEX0.TH);
	const int miptw = 1 << tex->m_TEX0.TW;
	const int mipth = 1 << tex->m_TEX0.TH;

	const GSVector4 WH(static_cast<float>(tw), static_cast<float>(th), miptw * scale, mipth * scale);

	// Reduction factor when source is a target and smaller/larger than TW/TH.
	m_conf.cb_ps.STScale = GSVector2(static_cast<float>(miptw) / static_cast<float>(unscaled_size.x),
		static_cast<float>(mipth) / static_cast<float>(unscaled_size.y));

	if (target_region)
	{
		// Use texelFetch() and clamp. The upper bound is exclusive, so the last
		// sample is one before it, at the texture's scale.
		m_conf.cb_ps.STRange = GSVector4(tex->GetRegionRect()) * GSVector4(scale) - GSVector4::cxpr(0.0f, 0.0f, 1.0f, 1.0f);
		m_conf.ps.region_rect = true;
	}
	else if (!tex->m_target)
	{
		// Targets aren't currently offset, so STScale takes care of it.
		if (source_region.HasX())
		{
			m_conf.cb_ps.STRange.x = static_cast<float>(source_region.GetMinX()) / static_cast<float>(miptw);
			m_conf.cb_ps.STRange.z = static_cast<float>(miptw) / static_cast<float>(source_region.GetWidth());
			m_conf.ps.adjs = 1;
		}
		if (source_region.HasY())
		{
			m_conf.cb_ps.STRange.y = static_cast<float>(source_region.GetMinY()) / static_cast<float>(mipth);
			m_conf.cb_ps.STRange.w = static_cast<float>(mipth) / static_cast<float>(source_region.GetHeight());
			m_conf.ps.adjt = 1;
		}
	}

	m_conf.ps.fst = PRIM->FST && !(m_sprite_edges_snapped && PRIM->TME);

	m_conf.cb_ps.WH = WH;
	m_conf.cb_ps.HalfTexel = GSVector4(-0.5f, 0.5f).xxyy() / WH.zwzw();
	if (complex_wms_wmt)
	{
		// The region clamp is inclusive: a coordinate past either end lands on
		// the centre of the end texel's outermost sample, which is what the GS
		// reads there with either filter; a scaled texture has its end texel's
		// samples all the way to the texel's edge. The native half-pixel
		// offset leaves a scaled target's first samples undrawn, so under it
		// the low end lands on the texel's last sample instead.
		const GSVector4i clamp(m_cached_ctx.CLAMP.MINU, m_cached_ctx.CLAMP.MINV, m_cached_ctx.CLAMP.MAXU, m_cached_ctx.CLAMP.MAXV);
		const GSVector4 region_repeat = GSVector4::cast(clamp);
		const float last_sample = 1.0f - 0.5f / tex->GetScale();
		const float first_sample = (GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NATIVE) ? last_sample : 1.0f - last_sample;
		const GSVector4 region_clamp = (GSVector4(clamp) + GSVector4(first_sample, first_sample, last_sample, last_sample)) / WH.xyxy();
		if (wms >= CLAMP_REGION_CLAMP)
		{
			m_conf.cb_ps.MinMax.x = (wms == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.x : region_repeat.x;
			m_conf.cb_ps.MinMax.z = (wms == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.z : region_repeat.z;
		}
		if (wmt >= CLAMP_REGION_CLAMP)
		{
			m_conf.cb_ps.MinMax.y = (wmt == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.y : region_repeat.y;
			m_conf.cb_ps.MinMax.w = (wmt == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.w : region_repeat.w;
		}
	}

	if (trilinear_manual)
	{
		m_conf.cb_ps.LODParams.x = static_cast<float>(m_context->TEX1.K) / 16.0f;
		m_conf.cb_ps.LODParams.y = static_cast<float>(1 << m_context->TEX1.L);
		m_conf.cb_ps.LODParams.z = (GSConfig.HWMipmapMode >= GS_MIPMAP_UNCLAMPED) ?
									   log2f(rt ? rt->GetScale() : ds->GetScale()) :
									   static_cast<float>((GSConfig.HWMipmapMode == GS_MIPMAP_ALL_LEVELS) ? 0.0f : m_lod.x);
		m_conf.cb_ps.LODParams.w = static_cast<float>(m_lod.y);
		m_conf.ps.manual_lod = 1;
	}
	else if (trilinear_auto)
	{
		tex->m_texture->GenerateMipmapsIfNeeded();
		m_conf.ps.automatic_lod = 1;
	}

	// TC Offset Hack
	m_conf.ps.tcoffsethack = m_userhacks_tcoffset;
	const GSVector4 tc_oh_ts = GSVector4(1 / 16.0f, 1 / 16.0f, m_userhacks_tcoffset_x, m_userhacks_tcoffset_y) / WH.xyxy();
	m_conf.cb_ps.TCOffsetHack = GSVector2(tc_oh_ts.z, tc_oh_ts.w);
	m_conf.cb_vs.texture_scale = GSVector2(tc_oh_ts.x, tc_oh_ts.y);

	// Only enable clamping in CLAMP mode. REGION_CLAMP will be done manually in the shader
	m_conf.sampler.tau = (wms == CLAMP_REPEAT && !target_region);
	m_conf.sampler.tav = (wmt == CLAMP_REPEAT && !target_region);
	if (shader_sampler)
	{
		m_conf.sampler.biln = 0;
		m_conf.sampler.aniso = 0;

		// Remove linear from trilinear, since we're doing the bilinear in the shader, and we only want this for mip selection.
		m_conf.sampler.triln = (trilinear >= static_cast<u8>(GS_MIN_FILTER::Linear_Mipmap_Nearest)) ? (trilinear - static_cast<u8>(GS_MIN_FILTER::Nearest_Mipmap_Nearest)) : 0;
	}
	else
	{
		m_conf.sampler.biln = bilinear;
		// Aniso filtering doesn't work with textureLod so use texture (automatic_lod) instead.
		// Enable aniso only for triangles. Sprites are flat so aniso is likely useless (it would save perf for others primitives).
		const bool anisotropic = m_vt.m_primclass == GS_TRIANGLE_CLASS && !trilinear_manual;
		m_conf.sampler.aniso = anisotropic;
		m_conf.sampler.triln = trilinear;
		if (anisotropic && !trilinear_manual)
			m_conf.ps.automatic_lod = 1;
	}

	// clamp to base level if we're not providing or generating mipmaps
	// manual trilinear causes the chain to be uploaded, auto causes it to be generated
	m_conf.sampler.lodclamp = !(trilinear_manual || trilinear_auto);
}

static void ref_HandleTextureHazards(gs_renderer_hw* r_, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
	const GSTextureCache::Source* tex, const TextureMinMaxResult& tmm, GSTextureCache::SourceRegion& source_region,
	bool& target_region, GSVector2i& unscaled_size, float& scale, GSTexture*& src_copy)
{
	REF_SELF
	// Detect framebuffer read that will need special handling
	const GSTextureCache::Target* src_target = nullptr;
	m_runs_copy.dst = nullptr;
	m_runs_direct = false;
	if (rt && m_conf.tex == m_conf.rt)
	{
		// Can we read the framebuffer directly? (i.e. sample location matches up).
		// A batch auto flush let overlaps through for is one whose primitives
		// each read only their own pixels: it has to be read in place.
		if ((m_af_skipped && m_pixel_feedback_ok) || CanUseTexIsFB(rt, tex, tmm))
		{
			m_conf.tex = nullptr;
			m_conf.ps.tex_is_fb = true;
			if (m_prim_overlap == PRIM_OVERLAP_NO || !g_gs_device->Features().texture_barrier)
				m_conf.require_one_barrier = true;
			else
				m_conf.require_full_barrier = true;

			unscaled_size = rt->GetUnscaledSize();
			scale = rt->GetScale();
			return;
		}

		/* A batch drawn as runs, on a device that samples its target
		 * anywhere behind a texture barrier: read in place, so nothing is
		 * copied. Every texel read, a texel out for filtering, has to be
		 * inside the texture and the target both, where a sampler bound to
		 * the target reads what one bound to a copy of the texture's size
		 * would. RenderRunsInPlace groups the runs. */
		if (m_af_seg_count && g_gs_device->Features().texture_feedback && !target_region &&
			!m_texture_shuffle_info && !m_channel_shuffle && !m_downscale_source)
		{
			const GSVector2i rt_size = rt->GetUnscaledSize();
			const int lim_x = pcsx2_min_i(1 << m_cached_ctx.TEX0.TW, rt_size.x);
			const int lim_y = pcsx2_min_i(1 << m_cached_ctx.TEX0.TH, rt_size.y);
			const GSVector4i c = tmm.coverage;
			const int m = m_vt.IsLinear() ? 1 : 0;
			if (c.x >= m && c.y >= m && c.z + m <= lim_x && c.w + m <= lim_y)
			{
				m_runs_direct = true;
				m_runs_rt_size = rt_size;
				m_runs_rt_scale = rt->GetScale();
				unscaled_size = rt_size;
				scale = m_runs_rt_scale;
				return;
			}
		}

		src_target = rt;
	}
	// Be careful of single page channel shuffles where depth is the source but it's not going to the same place, we can't read this directly.
	else if (ds && m_conf.tex == m_conf.ds && (!m_channel_shuffle || !rt || (int)(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) - rt->m_base_block) == (int)(gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) - ds->m_base_block)))
	{
		// GL, Vulkan (in General layout), not DirectX!
		const bool can_read_current_depth_buffer = g_gs_device->Features().test_and_sample_depth;

		// If this is our current Z buffer, we might not be able to read it directly if it's being written to.
		// Rather than leaving the backend to do it, we'll check it here.
		if (can_read_current_depth_buffer && (m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTST == ZTST_NEVER))
		{
			// Safe to read!
			unscaled_size = ds->GetUnscaledSize();
			scale = ds->GetScale();
			return;
		}

		// Can't safely read the depth buffer, so we need to take a copy of it.
		src_target = ds;
	}
	else if (!m_downscale_source)
	{
		// No match.
		return;
	}
	else
		src_target = tex->m_from_target;

	// We need to copy. Try to cut down the source range as much as possible so we don't copy texels we're not reading.
	const GSVector2i& src_unscaled_size = src_target->GetUnscaledSize();
	const GSVector4i src_bounds = src_target->GetUnscaledRect();
	GSVector4i copy_range;
	GSVector2i copy_size;
	GSVector2i copy_dst_offset;

	// Shuffles take the whole target. This should've already been halved.
	// We can't partially copy depth targets in DirectX, and GL/Vulkan should use the direct read above.
	// Restricting it also breaks Tom and Jerry...
	if (m_downscale_source || m_channel_shuffle || tex->m_texture->GetType() == GSTexture::Type::DepthStencil)
	{
		copy_range = src_bounds;
		copy_size = src_unscaled_size;
		GSVector4i::storel(&copy_dst_offset, copy_range);
	}
	else
	{
		// If we're using TW/TH-based sizing, take the size from TEX0, not the target.
		const GSVector2i tex_size = GSVector2i(1 << m_cached_ctx.TEX0.TW, 1 << m_cached_ctx.TEX0.TH);
		copy_size.x = pcsx2_min_i(tex_size.x, src_unscaled_size.x);
		copy_size.y = pcsx2_min_i(tex_size.y, src_unscaled_size.y);

		// Use the texture min/max to get the copy range if not reinterpreted.
		if (m_texture_shuffle_info)
			copy_range = GSVector4i::loadh(copy_size);
		else
			copy_range = tmm.coverage;

		// Texture size above might be invalid (Timesplitters 2), extend if needed.
		if (m_cached_ctx.CLAMP.WMS >= CLAMP_REGION_CLAMP && copy_range.z > copy_size.x)
			copy_size.x = src_unscaled_size.x;
		if (m_cached_ctx.CLAMP.WMT >= CLAMP_REGION_CLAMP && copy_range.w > copy_size.y)
			copy_size.y = src_unscaled_size.y;

		// Apply target region offset.
		// TODO: Shrink the output texture to only the copy size.
		// Currently there's precision issues when using point sampling with normalized coordinates.
		// Once we move those over to texelFetch(), we should be able to shrink the size of the copy textures.
		if (target_region)
		{
			// Create a new texture using only the carved out region. Might save a bit of GPU time if we're lucky.
			const GSVector4i src_offset = GSVector4i(source_region.GetMinX(), source_region.GetMinY()).xyxy();
			copy_range += src_offset;
			copy_range = copy_range.rintersect(source_region.GetRect(src_unscaled_size.x, src_unscaled_size.y));

			// Remove target region flag, we don't need to offset the coordinates anymore.
			source_region = {};
			target_region = false;

			// Make sure it's not out of the source's bounds.
			copy_range = copy_range.rintersect(src_bounds);

			// Unapply the region offset for the destination coordinates.
			const GSVector4i dst_range = copy_range - src_offset;
			GSVector4i::storel(&copy_dst_offset, dst_range);

			// We shouldn't need a larger texture because of the TS2 check above, but just in case.
			GSVector4i::storel(&copy_size, GSVector4i(copy_size).max_i32(dst_range.zwzw()));
		}
		else
		{
			// TODO: We also could use source region here to offset the coordinates.
			copy_range = copy_range.rintersect(src_bounds);
			GSVector4i::storel(&copy_dst_offset, copy_range);
		}
	}

	if (copy_range.rempty())
	{
		// Reading outside of the RT range.
		unscaled_size = GSVector2i(1, 1);
		scale = 1.0f;
		m_conf.tex = nullptr;
		m_conf.ps.tfx = 4;
		return;
	}

	unscaled_size = copy_size;
	scale = m_downscale_source ? 1.0f : src_target->GetScale();

	const GSVector2i scaled_copy_size = GSVector2i(static_cast<int>(ceilf(static_cast<float>(copy_size.x) * scale)),
		static_cast<int>(ceilf(static_cast<float>(copy_size.y) * scale)));

	/* Both copies below are draws (StretchRect), so the copy is a target:
	 * a plain texture cannot be drawn into on D3D. */
	g_gs_device->Recycle(src_copy);
	src_copy = src_target->m_texture->IsDepthStencil() ?
				   g_gs_device->CreateDepthStencil(
						   scaled_copy_size.x, scaled_copy_size.y, src_target->m_texture->GetFormat(), false) :
				   g_gs_device->CreateRenderTarget(
						   scaled_copy_size.x, scaled_copy_size.y, src_target->m_texture->GetFormat(), true);
	if (!src_copy)
	{
		m_conf.tex = nullptr;
		m_conf.ps.tfx = 4;
		return;
	}

	if (m_downscale_source)
	{
		// Can't use box filtering on depth (yet), or fractional scales.
#if 0
		if (src_target->m_texture->IsDepthStencil() || floorf(src_target->GetScale()) != src_target->GetScale())
#endif
		{
			const GSVector4 dst_rect = GSVector4(GSVector4i::loadh(src_unscaled_size));
			g_gs_device->StretchRect(src_target->m_texture,
			GSVector4::cxpr(0.0f, 0.0f, 1.0f, 1.0f), src_copy,
			dst_rect, src_target->m_texture->IsDepthStencil()
			? ShaderConvert::DEPTH_COPY : ShaderConvert::COPY, false);
		}
#if 0
		else
		{
			// When using native HPO, the top-left column/row of pixels are often not drawn. Clamp these away to avoid sampling black,
			// causing bleeding into the edges of the downsampled texture.
			const u32 downsample_factor = static_cast<u32>(src_target->GetScale());
			const GSVector2i clamp_min  = (GSConfig.UserHacks_HalfPixelOffset != GS_HPO_NATIVE) ? GSVector2i(0, 0) : GSVector2i(downsample_factor, downsample_factor);
			GSVector4i copy_rect = tmm.coverage;
			if (target_region)
				copy_rect += GSVector4i(source_region.GetMinX(), source_region.GetMinY()).xyxy();
			const GSVector4 dRect = GSVector4((copy_rect + GSVector4i(-1, 1).xxyy()).rintersect(src_target->GetUnscaledRect()));
			g_gs_device->FilteredDownsampleTexture(src_target->m_texture, src_copy, downsample_factor, clamp_min, dRect);
		}
#endif
	}
	else
	{
		const GSVector4i offset = copy_range - GSVector4i(copy_dst_offset).xyxy();

		// Adjust for bilinear, must be done after calculating offset.
		copy_range.x -= 1;
		copy_range.y -= 1;
		copy_range.z += 1;
		copy_range.w += 1;
		copy_range = copy_range.rintersect(src_bounds);

		const GSVector4 src_rect = GSVector4(copy_range) / GSVector4(src_unscaled_size).xyxy();
		const GSVector4 dst_rect = (GSVector4(copy_range) - GSVector4(offset).xyxy()) * scale;
		g_gs_device->StretchRect(src_target->m_texture, src_rect, src_copy, dst_rect,
			src_target->m_texture->IsDepthStencil() ? ShaderConvert::DEPTH_COPY : ShaderConvert::COPY, false);
		if (src_target == rt && !src_target->m_texture->IsDepthStencil())
		{
			m_runs_copy.src = src_target->m_texture;
			m_runs_copy.dst = src_copy;
			m_runs_copy.range = copy_range;
			m_runs_copy.offset = offset;
			m_runs_copy.src_size = src_unscaled_size;
			m_runs_copy.scale = scale;
		}
	}
	m_conf.tex = src_copy;
}

extern "C" void ref_emulate_texture_sampler(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_target* ds, gs_tc_source* tex,
	const gs_tex_minmax* tmm, GS_TC_TEX** src_copy)
{
	TextureMinMaxResult m;
	m.coverage = GSVector4i(tmm->coverage.x, tmm->coverage.y, tmm->coverage.z, tmm->coverage.w);
	m.uses_boundary = tmm->uses_boundary;
	ref_EmulateTextureSampler(r, static_cast<const GSTextureCache::Target*>(rt), static_cast<const GSTextureCache::Target*>(ds),
		static_cast<GSTextureCache::Source*>(tex), m, *src_copy);
}
