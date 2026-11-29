/* SPDX-License-Identifier: LGPL-3.0+ */
/* The hardware renderer's CPU draws as they were before GSRendererHWCPU.c
 * and GSRendererHWMultiISA.c (reference.cpp: the old
 * GSRendererHWMultiISA.cpp and the old GSRendererHW.cpp's SwSpriteRender
 * and CanUseSwSpriteRender, kept as they were), and the old C++ they
 * called, standing in here on the same C entry points the C calls, which
 * the test records (driver.cpp). GSRendererHW here is gs_renderer_hw's
 * layout, as the real one is. */
#pragma once

#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/SW/GSRasterizer.h"
#include "GS/Renderers/SW/GSTextureCacheSW.h"
#include "GS/MultiISA.h"
#include "GS/GSPsm.h"

class GSTextureCache
{
public:
	void FlushParked(u32 bp, u32 end_bp) { gs_tc_flush_parked(bp, end_bp); }
	void InvalidateVideoMem(const GSOffset& off, const GSVector4i& r, bool target = true, const void* keep = nullptr,
		u32 fbmsk = 0);
	void InvalidateLocalMem(const GSOffset& off, const GSVector4i& r, bool full_flush = false);
};

class GSRendererHW : public gs_state, public gs_hw_state
{
public:
	typedef gs_upload_queue GSUploadQueue;
	static constexpr float SSR_UV_TOLERANCE = 1.0f;

	struct TextureMinMaxResult
	{
		GSVector4i coverage;
		u8 uses_boundary;
	};

	gs_renderer_hw* AsC() { return reinterpret_cast<gs_renderer_hw*>(static_cast<gs_state*>(this)); }
	gs_draw_query DrawQuery() const { return gs_state_draw_query(this); }

	/* (made with the renderer now: the old one grew it to count) */
	GSVertexSW* SWVertexBuffer(u32 count) { (void)count; return m_sw_vertex_buffer; }
	bool IsMipMapDraw() { const gs_draw_query q = DrawQuery(); return gs_draw_is_mipmap_draw(&q); }
	bool IsMipMapActive() { return m_mipmap && IsMipMapDraw(); }
	bool TryAlphaTest(u32& fm, u32& zm) { const gs_draw_query q = DrawQuery(); return gs_draw_try_alpha_test(&q, &fm, &zm); }
	bool IsOpaque() { const gs_draw_query q = DrawQuery(); return gs_draw_is_opaque(&q); }
	void CalculatePrimitiveCoversWithoutGaps()
	{
		const gs_draw_query q = DrawQuery();
		m_primitive_covers_without_gaps = gs_draw_covers_without_gaps(&q);
	}
	TextureMinMaxResult GetTextureMinMax(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, bool clamp_to_tsize)
	{
		const gs_draw_query q = DrawQuery();
		const gs_tex_minmax r = gs_draw_texture_min_max(&q, TEX0, CLAMP, linear, clamp_to_tsize);
		TextureMinMaxResult res;
		res.coverage = GSVector4i(r.coverage.x, r.coverage.y, r.coverage.z, r.coverage.w);
		res.uses_boundary = r.uses_boundary;
		return res;
	}
	GIFRegTEX0 GetTex0Layer(u32 lod) { const gs_draw_query q = DrawQuery(); return gs_draw_tex0_layer(&q, lod); }
	void RefetchPixelOffsets() { gs_state_refetch_pixel_offsets(this); }
	void PushDrawTransfer(const GSUploadQueue& uq) { gs_state_push_draw_transfer(this, &uq); }

	void SwSpriteRender();
	bool CanUseSwSpriteRender();
};

/* The old SwPrimRender, of the tier this builds as */
bool ref_sw_prim_render(GSRendererHW& hw, bool invalidate_tc, bool add_ee_transfer);

MULTI_ISA_DEF(class GSRendererHWFunctions;)

#ifdef REFERENCE_BODY
/* What the old code's names were, for its text as it was */
struct RefLocalMemory
{
	static constexpr const gs_psm_attr* m_psm = gs_psm;
	static u32 GetUnwrappedEndBlockAddress(u32 bp, u32 bw, u32 psm, GSVector4i rect)
	{
		return gs_psm_end_block_unwrapped(bp, bw, psm, rect.z, rect.w);
	}
};
extern GSTextureCache g_ref_texture_cache;
#define GSLocalMemory RefLocalMemory
#define g_texture_cache (&g_ref_texture_cache)
#endif
