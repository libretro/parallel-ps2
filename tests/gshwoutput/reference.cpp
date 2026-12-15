/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWOutput.c replaces (GSRendererHW::VSync,
 * GetOutput, GetFeedbackOutput, and GSTextureCache's LookupTarget,
 * CreateTarget, LookupDisplayTarget, SyncSubTargetsForDisplay), cut as
 * they were at d93351253 and kept as they were: the methods made free
 * functions of the C state, the state's own reached through GSState, the
 * renderer's fields through the C view, the texture cache a class of its
 * wrappers over the C one (driver.c's stand-ins). Generated; not edited. */
#include "common/Pcsx2Defs.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCCreate.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCLookup.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "../../patch_manager/ridge_racer_v/render.h"

/* The texture cache's wrappers, as GSTextureCache.h had them */
struct RefTC : gs_tc
{
	typedef gs_tc_target Target;
	typedef gs_tc_source Source;
	enum { RenderTarget = GS_TC_RENDER_TARGET };
	struct Wrap
	{
		Target* t;
		void Update(bool cannot_scale = false) { gs_tc_target_update(t, cannot_scale); }
	};
	static Wrap W(Target* t) { Wrap w; w.t = t; return w; }
	void IncAge() { gs_tc_inc_age(this); }
	u64 GetHashCacheMemoryUsage() const { return hash.memory_usage; }
	void RemoveAll(bool sources, bool targets, bool hash_cache) { gs_tc_remove_all(this, sources, targets, hash_cache); }
	Target* LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_rgb = true, bool preserve_alpha = true,
		const GSVector4i draw_rc = GSVector4i::zero(), bool is_shuffle = false, bool possible_clear = false, bool preserve_scale = false,
		const Target* keep = nullptr, const Target* in_use = nullptr, u32 physical_bp = 0xffffffffu)
	{
		gs_tc_lookup_args a;
		a.TEX0 = TEX0;
		a.base_block = physical_bp == 0xffffffffu ? (u32)TEX0.TBP0 : physical_bp;
		a.vm_bytes = host.mem->m_vm_bytes;
		a.size[0] = size.x;
		a.size[1] = size.y;
		a.scale = scale;
		a.type = type;
		a.used = used;
		a.fbmask = fbmask;
		a.is_frame = is_frame;
		a.preload = preload;
		a.preserve_rgb = preserve_rgb;
		a.preserve_alpha = preserve_alpha;
		a.draw_rect[0] = draw_rc.x;
		a.draw_rect[1] = draw_rc.y;
		a.draw_rect[2] = draw_rc.z;
		a.draw_rect[3] = draw_rc.w;
		a.is_shuffle = is_shuffle;
		a.possible_clear = possible_clear;
		a.preserve_scale = preserve_scale;
		a.keep = keep;
		a.in_use = in_use;
		return static_cast<Target*>(gs_tc_find_target(gs_tc_lookup_env_of(this), &a));
	}
	Target* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size,float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_target = true,
		const GSVector4i draw_rc = GSVector4i::zero(), Source* src = nullptr, u32 physical_bp = 0xffffffffu)
	{
		const int sz[2] = {size.x, size.y}, vs[2] = {valid_size.x, valid_size.y};
		if (host.mem->m_vm_bytes == 2u * VM_SIZE)
			return static_cast<Target*>(gs_tc_new_target_at(gs_tc_create_env_of(this), TEX0, sz, vs, scale, type, used, fbmask, is_frame, preload,
				preserve_target, draw_rc.v, src, physical_bp == 0xffffffffu ? (u32)TEX0.TBP0 : physical_bp, host.mem->m_vm_bytes));
		return static_cast<Target*>(gs_tc_new_target(gs_tc_create_env_of(this), TEX0, sz, vs, scale, type, used, fbmask, is_frame, preload,
			preserve_target, draw_rc.v, src));
	}
	Target* LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback)
	{
		const int sz[2] = {size.x, size.y};
		if (GSConfig.RR5DisplayWidth)
		{
			u32 bp = rr5_render_texture_base(TEX0.U64, GSConfig.RR5DisplayWidth);
			Target* rt;
			TEX0.TBP0 = bp & 0x3fffu;
			rt = LookupTarget(TEX0, size, scale, RenderTarget, true, 0, true, true, true, true,
				GSVector4i::zero(), false, false, false, nullptr, nullptr, bp);
			if (!rt && is_feedback)
				rt = CreateTarget(TEX0, size, size, scale, RenderTarget, true, 0, true, true, true, GSVector4i::zero(), nullptr, bp);
			return rt;
		}
		return static_cast<Target*>(gs_tc_lookup_display_target(gs_tc_create_env_of(this), TEX0, sz, scale, is_feedback, GSConfig.PreloadFrameWithGSData));
	}
	void SyncSubTargetsForDisplay(Target* rt) { gs_tc_sync_sub_targets(&dst[RenderTarget], rt, UpdateTargetCtx, this); }
	static void UpdateTargetCtx(void* ctx, gs_tc_target* t)
	{
		(void)ctx;
		W(static_cast<Target*>(t)).Update();
	}

};
#define g_texture_cache (static_cast<RefTC*>(g_tc))

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r->gs); (void)S;
typedef GSState::GSUploadQueue GSUploadQueue;
#define s_n gs_state_n
#define s_last_transfer_draw_n gs_state_last_transfer_draw_n
#define DrawTransfers() S.DrawTransfers()
#define DrawTransferCount() S.DrawTransferCount()
#define ClearDrawTransfers() S.ClearDrawTransfers()
#define m_draw_transfers S.m_draw_transfers
#define VSyncBase(f, w, i) S.VSyncBase(f, w, i)
#define m_skip (r->hw.m_skip)
#define m_skip_offset (r->hw.m_skip_offset)
#define m_display_after_load (r->hw.m_display_after_load)
#define m_vr_output_tex (r->hw.m_vr_output_tex)
#define m_vr_output_bp (r->hw.m_vr_output_bp)
#define m_vr_output_scale (r->hw.m_vr_output_scale)
#define m_regs S.m_regs
#define GetTextureScaleFactor() gs_renderer_hw_texture_scale_factor(r)

extern "C" void ref_vsync(gs_renderer_hw* r, u32 field, bool registers_written, bool idle_frame)
{
	REF_SELF

	if (!idle_frame)
	{
		// If it did draws very recently, we should keep the recent stuff in case it hasn't been preloaded/used yet.
		// Rocky Legend does this with the main menu FMV's.
		if (s_last_transfer_draw_n > (s_n - 5))
		{
			/* (from the last: the first that is older than fifty draws
			 * goes, and everything before it) */
			const GSUploadQueue* const transfers = DrawTransfers();
			for (u32 i = DrawTransferCount(); i-- > 0;)
			{
				if ((s_n - transfers[i].draw) > 50)
				{
					gs_array_erase_front(&m_draw_transfers, i + 1);
					break;
				}
			}
		}
		else if (DrawTransferCount() > 2) // Two potential frames being uploaded (PCSX2/pcsx2 183fdbb).
			ClearDrawTransfers();

		g_texture_cache->IncAge();
	}

	if (g_texture_cache->GetHashCacheMemoryUsage() > 1024 * 1024 * 1024)
	{
		g_texture_cache->RemoveAll(true, false, true);
		g_gs_device->PurgePool();
		GSConfig.TexturePreloading = GS_PRELOAD_PARTIAL;
	}

	m_skip = 0;
	m_skip_offset = 0;

	VSyncBase(field, registers_written, idle_frame);
	m_display_after_load = false;
}

static GSTexture* ref_get_output_(gs_renderer_hw* r, int i, float& scale, int& y_offset)
{
	REF_SELF
	int index = i >= 0 ? i : 1;

	GSPCRTCRegs::PCRTCDisplay& curFramebuffer = S.PCRTCDisplays.PCRTCDisplays[index];
	const GSVector2i framebufferSize(S.PCRTCDisplays.GetFramebufferSize(i));

	// Try to avoid broken/incomplete setups which are probably ignored on console, but can cause us problems.
	if (GS_V4I(&curFramebuffer.framebufferRect).rempty() || curFramebuffer.FBW == 0 || framebufferSize.x < 0 || framebufferSize.y < 0)
		return nullptr;

	S.PCRTCDisplays.RemoveFramebufferOffset(i);

	GSTexture* t = nullptr;

	GIFRegTEX0 TEX0 = {};
	TEX0.TBP0 = (curFramebuffer.FBP << 5);
	TEX0.TBW = curFramebuffer.FBW;
	TEX0.PSM = curFramebuffer.PSM;

	m_vr_output_tex[index] = NULL;

	if (RefTC::Target* rt = g_texture_cache->LookupDisplayTarget(TEX0, framebufferSize, GetTextureScaleFactor(), m_display_after_load))
	{
		RefTC::W(rt).Update();
		g_texture_cache->SyncSubTargetsForDisplay(rt);
		t = reinterpret_cast<GSTexture*>(rt->m_texture);
		scale = rt->m_scale;

		m_vr_output_tex[index] = reinterpret_cast<GS_TC_TEX*>(t);
		m_vr_output_bp[index] = rt->m_base_block;
		m_vr_output_scale[index] = rt->m_scale;

		const int delta = (GSConfig.RR5DisplayWidth ? rr5_render_texture_base(TEX0.U64, GSConfig.RR5DisplayWidth) : (u32)TEX0.TBP0) - rt->m_base_block;
		if (delta > 0 && curFramebuffer.FBW != 0)
		{
			const int pages = delta >> 5u;
			int y_pages = pages / curFramebuffer.FBW;
			y_offset = y_pages * GSLocalMemory::m_psm[curFramebuffer.PSM].pgs.y;
		}
	}

	return t;
}

static GSTexture* ref_get_feedback_output_(gs_renderer_hw* r, float& scale)
{
	REF_SELF
	const int index = m_regs->EXTBUF.FBIN & 1;
	const GSVector2i fb_size(S.PCRTCDisplays.GetFramebufferSize(index));

	GIFRegTEX0 TEX0 = {};
	TEX0.TBP0 = m_regs->EXTBUF.EXBP;
	TEX0.TBW = m_regs->EXTBUF.EXBW;
	TEX0.PSM = S.PCRTCDisplays.PCRTCDisplays[index].PSM;

	RefTC::Target* rt = g_texture_cache->LookupDisplayTarget(TEX0, fb_size, GetTextureScaleFactor(), true);
	if (!rt)
		return nullptr;

	RefTC::W(rt).Update();
	GSTexture* t = reinterpret_cast<GSTexture*>(rt->m_texture);
	scale = rt->m_scale;

	return t;
}


extern "C" GS_TC_TEX* ref_get_output(gs_renderer_hw* r, int i, float* scale, int* y_offset)
{
	return reinterpret_cast<GS_TC_TEX*>(ref_get_output_(r, i, *scale, *y_offset));
}
extern "C" GS_TC_TEX* ref_get_feedback_output(gs_renderer_hw* r, float* scale)
{
	return reinterpret_cast<GS_TC_TEX*>(ref_get_feedback_output_(r, *scale));
}
