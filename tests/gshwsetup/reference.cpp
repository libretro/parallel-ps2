/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWSetup.c replaces (GSRendererHW's
 * VerifyIndices, SetupIA, CanUseTexIsFB, CleanupDraw, ResetStates,
 * RestoreScissor and OffsetDraw), cut as they were at cadb449bb and kept
 * as they were: the methods made free functions of the C state, the
 * state's own reached through GSState, the renderer's through the C
 * view, the texture cache a class of its wrapper over the C one
 * (driver.c's stand-ins). Generated; not edited. */
#include <math.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "common/Align.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "../../patch_manager/ridge_racer_v/gsdx_view.h"

/* the texture cache's types and wrapper, as GSTextureCache.h had them */
struct RefTC : gs_tc
{
	typedef gs_tc_target Target;
	typedef gs_tc_source Source;
	void InvalidateTemporarySource() { gs_tc_drop_temporary(this); }
};
#define GSTextureCache RefTC
#define g_texture_cache (static_cast<RefTC*>(g_tc))

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); (void)S;
typedef GSState::TextureMinMaxResult TextureMinMaxResult;
#define PRIM_OVERLAP_NO GSState::PRIM_OVERLAP_NO
#define PRIM S.PRIM
#define m_vt S.m_vt
#define m_vertex S.m_vertex
#define m_index S.m_index
#define m_context S.m_context
#define m_mem S.m_mem
#define m_isPackedUV_HackFlag S.m_isPackedUV_HackFlag
#define m_process_texture S.m_process_texture
#define m_channel_shuffle S.m_channel_shuffle
#define m_prim_overlap S.m_prim_overlap
#define m_conf (r_->hw.m_conf)
#define m_cached_ctx (r_->hw.m_cached_ctx)
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define m_scissor_moved (r_->hw.m_scissor_moved)
#define AsC() r_

static void ref_RestoreScissor(gs_renderer_hw* r_)
{
	REF_SELF
	if (!m_scissor_moved)
		return;

	m_scissor_moved->UpdateScissor();
	m_scissor_moved = nullptr;
}

#define RestoreScissor() ref_RestoreScissor(r_)

extern "C" void ref_offset_draw(gs_renderer_hw* r_, s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset)
{
	REF_SELF
	m_cached_ctx.FRAME.FBP += fbp_offset;
	gs_zbuf_set_page_for_memory(&m_cached_ctx.ZBUF, gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) + (u32)zbp_offset, m_mem.m_vm_bytes);

	/* The offset may be negative (a page placed before the draw's own). */
	const s32 fp_xoffset = xoffset * 16;
	const s32 fp_yoffset = yoffset * 16;
	for (u32 i = 0; i < m_vertex.next; i++)
	{
		m_vertex.buff[i].XYZ.X += fp_xoffset;
		m_vertex.buff[i].XYZ.Y += fp_yoffset;
	}
}

extern "C" bool ref_verify_indices(gs_renderer_hw* r_)
{
	REF_SELF
	switch (m_vt.m_primclass)
	{
		case GS_SPRITE_CLASS:
			if (m_index.tail % 2 != 0)
				return false;
			/* fallthrough */
		case GS_POINT_CLASS:
			// Expect indices to be flat increasing
			for (u32 i = 0; i < m_index.tail; i++)
			{
				if (m_index.buff[i] != i)
					return false;
			}
			break;
		case GS_LINE_CLASS:
			if (m_index.tail % 2 != 0)
				return false;
			// Expect each line to be a pair next to each other
			// VS expand relies on this!
			if (g_gs_device->Features().provoking_vertex_last)
			{
				for (u32 i = 0; i < m_index.tail; i += 2)
				{
					if (m_index.buff[i] + 1 != m_index.buff[i + 1])
						return false;
				}
			}
			else
			{
				for (u32 i = 0; i < m_index.tail; i += 2)
				{
					if (m_index.buff[i] != m_index.buff[i + 1] + 1)
						return false;
				}
			}
			break;
		case GS_TRIANGLE_CLASS:
			if (m_index.tail % 3 != 0)
				return false;
			break;
		case GS_INVALID_CLASS:
			break;
	}
	return true;
}

extern "C" void ref_setup_ia(gs_renderer_hw* r_, float target_scale, float sx, float sy)
{
	REF_SELF
	if (GSConfig.UserHacks_ForceEvenSpritePosition && !m_isPackedUV_HackFlag && m_process_texture && PRIM->FST)
	{
		for (u32 i = 0; i < m_vertex.next; i++)
			m_vertex.buff[i].UV &= 0x3FEF3FEF;
	}

	const bool unscale_pt_ln = !GSConfig.UserHacks_DisableSafeFeatures && (target_scale != 1.0f);
	const GSDevice::FeatureSupport features = g_gs_device->Features();

	switch (m_vt.m_primclass)
	{
		case GS_POINT_CLASS:
			{
				/* A point covers the pixel its vertex is in, whatever the
				 * vertex's fraction: at the pixel's origin, from which a quad
				 * of the scale's size is expanded, or at its centre for a
				 * sized point, which spans half the size either way. */
				const int ofx = static_cast<int>(m_context->XYOFFSET.OFX);
				const int ofy = static_cast<int>(m_context->XYOFFSET.OFY);
				float footprint[2] = {1.0f, 1.0f};
				const bool field_point = features.vs_expand && !PRIM->TME &&
					rr5_gsdx_display_footprint(m_cached_ctx.FRAME.U64, GSConfig.RR5DisplayWidth, footprint);
				if (!field_point)
				{
					const int centre = (unscale_pt_ln && !features.point_expand && features.vs_expand) ? 0 : 8;
					for (u32 i = 0; i < m_vertex.next; i++)
					{
						GSVertex* const v = &m_vertex.buff[i];
						v->XYZ.X = static_cast<u16>((((static_cast<int>(v->XYZ.X) - ofx) & ~15) + ofx + centre) & 0xFFFF);
						v->XYZ.Y = static_cast<u16>((((static_cast<int>(v->XYZ.Y) - ofy) & ~15) + ofy + centre) & 0xFFFF);
					}
				}
				m_conf.topology = GSHWDrawConfig::Topology::Point;
				m_conf.indices_per_prim = 1;
				if (field_point || unscale_pt_ln)
				{
					if (!field_point && features.point_expand)
					{
						m_conf.vs.point_size = true;
						m_conf.cb_vs.point_size = GSVector2(target_scale);
					}
					else if (features.vs_expand)
					{
						m_conf.vs.expand = GSHWDrawConfig::VSExpand::Point;
						m_conf.cb_vs.point_size = GSVector2(16.0f * sx * footprint[0], 16.0f * sy * footprint[1]);
						m_conf.topology = GSHWDrawConfig::Topology::Triangle;
						m_conf.verts = m_vertex.buff;
						m_conf.nverts = m_vertex.next;
						m_conf.nindices = m_index.tail * 6;
						m_conf.indices_per_prim = 6;
						return;
					}
				}
				else
				{
					// Vulkan/GL still need to set point size.
					m_conf.cb_vs.point_size = target_scale;

					// M1 requires point size output on *all* points.
					m_conf.vs.point_size = true;
				}
			}
			break;

		case GS_LINE_CLASS:
			{
				float footprint[2];
				if (features.vs_expand && rr5_gsdx_display_footprint(m_cached_ctx.FRAME.U64, GSConfig.RR5DisplayWidth, footprint))
				{
					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.vs.expand = GSHWDrawConfig::VSExpand::Line;
					m_conf.cb_vs.point_size = GSVector2(16.0f * sx * footprint[0], 16.0f * sy * footprint[1]);
					m_conf.indices_per_prim = 6;
					gs_hw_expand_line_indices(AsC());
					break;
				}
				m_conf.topology = GSHWDrawConfig::Topology::Line;
				m_conf.indices_per_prim = 2;
				if (unscale_pt_ln)
				{
					if (features.line_expand)
					{
						m_conf.line_expand = true;
					}
					else if (features.vs_expand)
					{
						m_conf.vs.expand = GSHWDrawConfig::VSExpand::Line;
						m_conf.cb_vs.point_size = GSVector2(16.0f * sx, 16.0f * sy);
						m_conf.topology = GSHWDrawConfig::Topology::Triangle;
						m_conf.indices_per_prim = 6;
						gs_hw_expand_line_indices(AsC());
					}
				}
			}
			break;

		case GS_SPRITE_CLASS:
			{
				// Need to pre-divide ST by Q if Q is very large, to avoid precision issues on some GPUs.
				// May as well just expand the whole thing out with the CPU path in such a case.
				if (features.vs_expand && !m_vt.m_accurate_stq)
				{
					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.vs.expand = GSHWDrawConfig::VSExpand::Sprite;
					m_conf.verts = m_vertex.buff;
					m_conf.nverts = m_vertex.next;
					m_conf.nindices = m_index.tail * 3;
					m_conf.indices_per_prim = 6;
					return;
				}
				else
				{
					gs_hw_lines_to_sprites(AsC());

					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.indices_per_prim = 6;
				}
			}
			break;

		case GS_TRIANGLE_CLASS:
			{
				m_conf.topology = GSHWDrawConfig::Topology::Triangle;
				m_conf.indices_per_prim = 3;

				// See note above in GS_SPRITE_CLASS.
				if (m_vt.m_accurate_stq && m_vt.m_eq.stq)
				{
					GSVertex* const v = m_vertex.buff;
					const GSVector4 v_q = GSVector4(v[0].RGBAQ.Q);
					for (u32 i = 0; i < m_vertex.next; i++)
					{
						GSVector4 v_st = GSVector4::load<true>(&v[i].ST);
						v_st = (v_st / v_q).insert32<2, 2>(v_st);
						GSVector4::store<true>(&v[i].ST, v_st);
					}
				}
			}
			break;

		default:
			break;
	}

	m_conf.verts = m_vertex.buff;
	m_conf.nverts = m_vertex.next;
	m_conf.indices = m_index.buff;
	m_conf.nindices = m_index.tail;
}

static bool ref_CanUseTexIsFB(gs_renderer_hw* r_, const GSTextureCache::Target* rt, const GSTextureCache::Source* tex,
	const TextureMinMaxResult& tmm)
{
	REF_SELF
	// Minimum blending or no barriers -> we can't use tex-is-fb.
	if (GSConfig.AccurateBlendingUnit == GS_BLEND_MINIMUM || !g_gs_device->Features().texture_barrier)
		return false;

	// If we're a shuffle, tex-is-fb is always fine.
	if (m_texture_shuffle_info || m_channel_shuffle)
	{
		// We can't do tex is FB if the source and destination aren't pointing to the same bit of texture.
		if (m_texture_shuffle_info && (floor(abs(m_vt.m_min.t.y) + tex->m_region.GetMinY()) != floor(abs(m_vt.m_min.p.y))))
			return false;

		return true;
	}

	static constexpr auto check_clamp = [](u32 clamp, u32 min, u32 max, s32 tmin, s32 tmax) {
		if (clamp == CLAMP_REGION_CLAMP)
		{
			if (tmin < static_cast<s32>(min) || tmax > static_cast<s32>(max + 1))
				return false;
		}
		else if (clamp == CLAMP_REGION_REPEAT)
		{
			const u32 req_tbits = (tmax > 1) ? static_cast<u32>(pcsx2_next_pow2_u32(tmax - 1) - 1) : 0x1;
			if ((min & req_tbits) != req_tbits)
				return false;
		}

		return true;
	};
	if (!check_clamp(
			m_cached_ctx.CLAMP.WMS, m_cached_ctx.CLAMP.MINU, m_cached_ctx.CLAMP.MAXU, tmm.coverage.x, tmm.coverage.z) ||
		!check_clamp(
			m_cached_ctx.CLAMP.WMT, m_cached_ctx.CLAMP.MINV, m_cached_ctx.CLAMP.MAXV, tmm.coverage.y, tmm.coverage.w))
	{
		return false;
	}

	// Texture is actually the frame buffer. Stencil emulation to compute shadow (Jak series/tri-ace game)
	// Will hit the "m_ps_sel.tex_is_fb = 1" path in the draw
	const bool is_quads = (m_vt.m_primclass == GS_SPRITE_CLASS || m_prim_overlap == PRIM_OVERLAP_NO);
	if (is_quads)
	{
		// No bilinear for tex-is-fb.
		if (m_vt.IsLinear())
			return false;

		// Can't do tex-is-fb if paletted and we're not a shuffle (C32 -> P8).
		// This one shouldn't happen anymore, because all conversion should be done already.
		const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[tex->m_TEX0.PSM];
		const GSLocalMemory::psm_t& rt_psm = GSLocalMemory::m_psm[rt->m_TEX0.PSM];
		if (tex_psm.pal > 0 && tex_psm.bpp < rt_psm.bpp)
			return true;

		// Make sure that we're not sampling away from the area we're rendering.
		// We need to take the absolute here, because Beyond Good and Evil undithers itself using a -1,-1 offset.
		const GSVector4 diff(m_vt.m_min.p.upld(m_vt.m_max.p) - m_vt.m_min.t.upld(m_vt.m_max.t));
		if ((diff.abs() < GSVector4(1.0f)).alltrue())
			return true;

		return false;
	}

	if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
	{
		// This pattern is used by several games to emulate a stencil (shadow)
		// Ratchet & Clank, Jak do alpha integer multiplication (tfx) which is mostly equivalent to +1/-1
		// Tri-Ace (Star Ocean 3/RadiataStories/VP2) uses a palette to handle the +1/-1
		// Update: This isn't really needed anymore, if you use autoflush, however there's a reasonable speed impact (about 30%) in not using this.
		// Added the diff check to make sure it's reading the same data seems to be fine for Jak, VP2, Star Ocean, without breaking X2: Wolverine, which broke without that check.
		const GSVector4 diff(m_vt.m_min.p.upld(m_vt.m_max.p) - m_vt.m_min.t.upld(m_vt.m_max.t));
		if (m_cached_ctx.FRAME.FBMSK == 0x00FFFFFF && (diff.abs() < GSVector4(1.0f)).alltrue())
			return true;

		return false;
	}

	return false;
}

extern "C" void ref_cleanup_draw(gs_renderer_hw* r_, bool invalidate_temp_src)
{
	REF_SELF
	RestoreScissor();
	// Remove any RT source.
	if (invalidate_temp_src)
		g_texture_cache->InvalidateTemporarySource();

	// Restore Scissor.
	m_context->UpdateScissor();

	// Restore offsets.
	if ((m_context->FRAME.U32[0] ^ m_cached_ctx.FRAME.U32[0]) & 0x3f3f01ff)
		m_context->offset.fb = m_mem.GetOffset(gs_frame_block_for_memory(&m_context->FRAME, m_mem.m_vm_bytes), m_context->FRAME.FBW, m_context->FRAME.PSM);
	if ((m_context->ZBUF.U32[0] ^ m_cached_ctx.ZBUF.U32[0]) & 0x3f0001ff)
		m_context->offset.zb = m_mem.GetOffset(gs_zbuf_block_for_memory(&m_context->ZBUF, m_mem.m_vm_bytes), m_context->FRAME.FBW, m_context->ZBUF.PSM);
}

extern "C" void ref_reset_states(gs_renderer_hw* r_)
{
	REF_SELF
	// We don't want to zero out the constant buffers, since fields used by the current draw could result in redundant uploads.
	// This memset should be pretty efficient - the struct is 16 byte aligned, as is the cb_vs offset.
	memset(&m_conf, 0, reinterpret_cast<const char*>(&m_conf.cb_vs) - reinterpret_cast<const char*>(&m_conf));
}

extern "C" bool ref_can_use_tex_is_fb(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex, const gs_tex_minmax* tmm)
{
	TextureMinMaxResult t;
	t.coverage = GSVector4i(tmm->coverage.x, tmm->coverage.y, tmm->coverage.z, tmm->coverage.w);
	t.uses_boundary = tmm->uses_boundary;
	return ref_CanUseTexIsFB(r, rt, tex, t);
}
