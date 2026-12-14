/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include "GSTextureCache.h"
#include "../Common/GSRenderer.h"
#include "../SW/GSTextureCacheSW.h"
#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSHWEmulate.h"
#include "../../GSState.h"
#include "../../MultiISA.h"

class GSRendererHW;

enum ClearType
{
	NotClear = 0,
	NormalClear,
	ClearWithDraw
};

/* Its own data is C's (gs_hw_state, GSRendererHWState.h). */
class GSRendererHW : public GSRenderer, public gs_hw_state
{
public:
	static constexpr int MAX_FRAMEBUFFER_HEIGHT = 1280;
	/* the most indices a draw has: the state's index buffer */
	static constexpr u32 RUNS_MAX_INDICES = GS_STATE_VERTEX_CAPACITY * 6;

private:

	/* --- VR (GSVR.h) -----------------------------------------------------
	 * Which depth buffer each frame buffer was last drawn with, so that the
	 * eyes of a displayed frame find its depth. A game draws its frames
	 * one after the other with the same depth buffer, and often starts
	 * the next before the vsync that shows the last; the first draw that
	 * writes a depth buffer for another frame buffer than before keeps
	 * what it holds as a snapshot (GSDevice::VRSnapshotDepth), which the
	 * frame buffer it was for has as its depth until the next one. */
	typedef gs_hw_vr_pair VRDepthPair;
	typedef gs_hw_vr_frame_buffer VRFrameBuffer;
#define VR_DEPTH_PAIRS GS_HW_VR_DEPTH_PAIRS
#define VR_FRAME_BUFFERS GS_HW_VR_FRAME_BUFFERS

	u32 VRColorAge(u32 fbp) const { return gs_hw_vr_color_age(AsC(), fbp); }

	void SwSpriteRender() { gs_renderer_hw_sw_sprite_render(AsC()); }
	u32 GetConstantDirectWriteMemClearColor() const { return gs_hw_constant_clear_color(AsC()); }
	u32 GetConstantDirectWriteMemClearDepth() const { return gs_hw_constant_clear_depth(AsC()); }

	enum class CLUTDrawTestResult
	{
		NotCLUTDraw   = GS_HW_CLUT_DRAW_NONE,
		CLUTDrawOnCPU = GS_HW_CLUT_DRAW_CPU,
		CLUTDrawOnGPU = GS_HW_CLUT_DRAW_GPU,
	};

	enum ShuffleProcessing
	{
		SHUFFLE_READ = 1,
		SHUFFLE_WRITE,
		SHUFFLE_READWRITE,
	};

	void ResetStates() { gs_hw_reset_states(AsC()); }
	void SetupIA(float target_scale, float sx, float sy) { gs_hw_setup_ia(AsC(), target_scale, sx, sy); }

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

	/* An auto-flushed batch drawn at once (GSState's segments): which
	 * batches can be, and the draw of one as a run per segment, the copy
	 * of the target it reads refreshed for each run's texels in turn. */
	void RenderRuns() { gs_hw_render_runs(AsC()); }

	void SetTCOffset() { gs_hw_set_tc_offset(AsC()); }

	GSVector4i GetSplitTextureShuffleDrawRect() const
	{
		GSVector4i r;
		gs_hw_split_texture_shuffle_draw_rect(AsC(), r.v);
		return r;
	}
	u32 GetEffectiveTextureShuffleFbmsk() const { return gs_hw_texture_shuffle_fbmsk(AsC()); }

	using TextureShuffleType = GSHWTextureShuffleType;
	using TextureShuffleChannels = GSHWTextureShuffleChannels;
	using TextureShuffleInfo = GSHWTextureShuffleInfo;

	static GSVector4i GetDrawRectForPages(u32 bw, u32 psm, u32 num_pages)
	{
		GSVector4i r;
		gs_hw_draw_rect_for_pages(bw, psm, num_pages, r.v);
		return r;
	}

	/* the context registers a draw uses, copied to be changed freely */
	using HWCachedCtx = GSHWCachedCtx;

	static GSVector4i JoinedRect(const GSVector4i& a, const GSVector4i& b)
	{
		GSVector4i r;
		gs_hw_joined_rect(a.v, b.v, r.v);
		return r;
	}

	/* The copy of the render target the draw reads (GSRendererHWSampler.c),
	 * for RenderRuns (gs_hw_runs_copy) */
	typedef gs_hw_runs_copy RunsCopy;

public:
	GSRendererHW();
	~GSRendererHW();

	__fi HWCachedCtx* GetCachedCtx() { return &m_cached_ctx; }
	void Destroy() { gs_hw_destroy(AsC()); }

	void UpdateRenderFixes() { gs_renderer_hw_update_render_fixes(AsC()); }
	/* the renderer as C sees it */
	gs_renderer_hw* AsC() { return reinterpret_cast<gs_renderer_hw*>(static_cast<gs_state*>(this)); }
	const gs_renderer_hw* AsC() const { return reinterpret_cast<const gs_renderer_hw*>(static_cast<const gs_state*>(this)); }

	bool CanUpscale() { return gs_hw_can_upscale(); }
	float GetUpscaleMultiplier() { return GSConfig.UpscaleMultiplier; }

	/* a shuffle's masks and coordinates (GSHWShuffle.c) */
	static u32 Convert32BitTo16BitMask(u32 m) { return gs_hw_mask_32_to_16(m); }
	GSVector4 RealignTargetTextureCoordinate(const GSTextureCache::Source* tex)
	{
		float o[4];
		gs_hw_realign_target_texture_coordinate(AsC(), tex, o);
		return GSVector4(o[0], o[1], o[2], o[3]);
	}
	GSVector4i ComputeBoundingBox(const GSVector2i& rtsize, float rtscale)
	{
		const int sz[2] = {rtsize.x, rtsize.y};
		int box[4];
		gs_hw_compute_bounding_box(AsC(), sz, rtscale, box);
		return GSVector4i(box[0], box[1], box[2], box[3]);
	}
	float GetTextureScaleFactor() { return gs_renderer_hw_texture_scale_factor(AsC()); }
	GSVector2i GetValidSize(const GSTextureCache::Source* tex = nullptr)
	{
		int sz[2];
		gs_hw_get_valid_size(AsC(), tex, sz);
		return GSVector2i(sz[0], sz[1]);
	}
	GSVector2i GetTargetSize(const GSTextureCache::Source* tex = nullptr, const bool can_expand = true)
	{
		int sz[2];
		gs_hw_get_target_size(AsC(), tex, can_expand, sz);
		return GSVector2i(sz[0], sz[1]);
	}

	void Reset(bool hardware_reset) { gs_hw_reset(AsC(), hardware_reset); }
	void UpdateSettings(const EmuGSOptions& old_config) { gs_hw_update_settings(AsC(), &old_config); }

	bool GetVRDepth(GSTexture* color, GSTexture** depth, bool* encoded, float* z_scale)
	{
		return gs_hw_get_vr_depth(AsC(), color, reinterpret_cast<gs_texture**>(depth), encoded, z_scale);
	}
	void InvalidateVideoMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r)
	{
		gs_hw_invalidate_video_mem(AsC(), &BITBLTBUF, r.v);
	}
	void InvalidateLocalMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r, bool clut = false)
	{
		gs_hw_invalidate_local_mem(AsC(), &BITBLTBUF, r.v, clut);
	}
	void Move() { gs_hw_move(AsC()); }

	void PurgeTextureCache(bool sources, bool targets, bool hash_cache)
	{
		gs_hw_purge_texture_cache(AsC(), sources, targets, hash_cache);
	}
	void ReadbackTextureCache() { gs_hw_readback_texture_cache(AsC()); }
	GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size)
	{
		return static_cast<GSTexture*>(gs_hw_lookup_palette_source(AsC(), CBP, CPSM, CBW, reinterpret_cast<gs_point*>(&offset), scale,
			sample, reinterpret_cast<const gs_point*>(&size)));
	}
	bool CanDrawRuns() { return gs_hw_can_draw_runs(AsC()); }

	/// Called by the texture cache to know for certain whether there is a channel shuffle.
	bool TestChannelShuffle(GSTextureCache::Target* src) { return gs_hw_test_channel_shuffle(AsC(), src); }

	/// Returns true if the Frame and TEX0 are sharing channels
	bool ChannelsSharedTEX0FRAME() { return gs_hw_channels_shared_tex0_frame(AsC()); }

	/// Returns true if the specified texture address matches the frame or Z buffer.
	bool IsTBPFrameOrZ(u32 tbp, bool frame_only = false) { return gs_hw_is_tbp_frame_or_z(AsC(), tbp, frame_only); }

	/// Offsets the current draw, used for RT-in-RT. Offsets are relative to the *current* FBP, not the new FBP.
	void OffsetDraw(s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset)
	{
		gs_hw_offset_draw(AsC(), fbp_offset, zbp_offset, xoffset, yoffset);
	}

	/// Replaces vertices with the specified fullscreen quad.

	/// Starts a HLE'ed hardware draw, which can be further customized by the caller.
	GSHWDrawConfig& BeginHLEHardwareDraw(
		GSTexture* rt, GSTexture* ds, float rt_scale, GSTexture* tex, float tex_scale, const GSVector4i& unscaled_rect)
	{
		return *static_cast<GSHWDrawConfig*>(gs_renderer_hw_begin_hle_draw(AsC(), rt, ds, rt_scale, tex, tex_scale, unscaled_rect.v));
	}

	/// Submits a previously set up HLE hardware draw, copying any textures as needed if there's hazards.
	void EndHLEHardwareDraw(bool force_copy_on_hazard = false) { gs_renderer_hw_end_hle_draw(AsC(), force_copy_on_hazard); }
};
