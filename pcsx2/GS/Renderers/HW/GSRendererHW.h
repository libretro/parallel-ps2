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

	void VRDepthDrawn(u32 fbp, u32 zbp, u32 zpsm) { gs_hw_vr_depth_drawn(AsC(), fbp, zbp, zpsm); }
	void VRColorDrawn(u32 fbp) { gs_hw_vr_color_drawn(AsC(), fbp); }
	u32 VRColorAge(u32 fbp) const { return gs_hw_vr_color_age(AsC(), fbp); }

	// Require special argument
	bool OI_BlitFMV(GSTextureCache::Target* _rt, GSTextureCache::Source* t, const GSVector4i& r_draw)
	{
		return gs_hw_oi_blit_fmv(AsC(), _rt, t, r_draw.v);
	}
	bool TryGSMemClear(bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp, bool no_ds,
		bool preserve_z, bool invalidate_z, u32 ds_end_bp)
	{
		return gs_hw_try_gs_mem_clear(AsC(), no_rt, preserve_rt, invalidate_rt, rt_end_bp, no_ds, preserve_z, invalidate_z, ds_end_bp);
	}
	void ClearGSLocalMemory(const GSOffset& off, const GSVector4i& r, u32 vert_color)
	{
		gs_hw_clear_gs_local_memory(AsC(), &off, reinterpret_cast<const gs_recti*>(&r), vert_color);
	}
	bool DetectDoubleHalfClear(bool& no_rt, bool& no_ds) { return gs_hw_detect_double_half_clear(AsC(), &no_rt, &no_ds); }
	bool DetectStripedDoubleClear(bool& no_rt, bool& no_ds) { return gs_hw_detect_striped_double_clear(AsC(), &no_rt, &no_ds); }
	bool WriteDepthIntoColourMemory(bool no_rt, bool& no_ds) { return gs_hw_write_depth_into_colour_memory(AsC(), no_rt, &no_ds); }
	bool FillDepthWriteIntoTarget(GSTextureCache::Target* rt, const GSVector4i& r, u32 zval)
	{
		return gs_hw_fill_depth_write_into_target(AsC(), rt, reinterpret_cast<const gs_recti*>(&r), zval);
	}
	bool DetectRedundantBufferClear(bool& no_rt, bool& no_ds, u32 fm_mask) { return gs_hw_detect_redundant_buffer_clear(AsC(), &no_rt, &no_ds, fm_mask); }
	bool TryTargetClear(GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool preserve_rt_color, bool preserve_depth)
	{
		return gs_hw_try_target_clear(AsC(), rt, ds, preserve_rt_color, preserve_depth);
	}
	void SetNewFRAME(u32 bp, u32 bw, u32 psm) { gs_hw_set_new_frame(AsC(), bp, bw, psm); }
	void SetNewZBUF(u32 bp, u32 psm) { gs_hw_set_new_zbuf(AsC(), bp, psm); }

	void SwSpriteRender() { gs_renderer_hw_sw_sprite_render(AsC()); }
	bool CanUseSwSpriteRender() { return gs_renderer_hw_can_use_sw_sprite_render(AsC()); }
	int IsScalingDraw(GSTextureCache::Source* src, bool no_gaps) { return gs_hw_is_scaling_draw(AsC(), src, no_gaps); }
	ClearType IsConstantDirectWriteMemClear() { return (ClearType)gs_hw_constant_direct_write_mem_clear(AsC()); }
	u32 GetConstantDirectWriteMemClearColor() const { return gs_hw_constant_clear_color(AsC()); }
	u32 GetConstantDirectWriteMemClearDepth() const { return gs_hw_constant_clear_depth(AsC()); }
	bool IsReallyDithered() const { return gs_hw_is_really_dithered(AsC()); }
	bool AreAnyPixelsDiscarded() const { return gs_hw_are_any_pixels_discarded(AsC()); }
	bool IsDiscardingDstColor() { return gs_hw_is_discarding_dst_color(AsC()); }
	bool IsDiscardingDstRGB() { return gs_hw_is_discarding_dst_rgb(AsC()); }
	bool IsDiscardingDstAlpha() const { return gs_hw_is_discarding_dst_alpha(AsC()); }
	bool TextureCoversWithoutGapsNotEqual() { return gs_hw_texture_covers_without_gaps_not_equal(AsC()); }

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

	bool HasEEUpload(GSVector4i r) { return gs_hw_has_ee_upload(AsC(), r.v); }
	CLUTDrawTestResult PossibleCLUTDraw() { return static_cast<CLUTDrawTestResult>(gs_hw_possible_clut_draw(AsC())); }
	CLUTDrawTestResult PossibleCLUTDrawAggressive()
	{
		return static_cast<CLUTDrawTestResult>(gs_hw_possible_clut_draw_aggressive(AsC()));
	}
	bool CanUseSwPrimRender(bool no_rt, bool no_ds, bool draw_sprite_tex)
	{
		return gs_hw_can_use_sw_prim_render(AsC(), no_rt, no_ds, draw_sprite_tex);
	}


	void DrawPrims(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex, const TextureMinMaxResult& tmm)
	{
		gs_tex_minmax m;
		m.coverage.x = tmm.coverage.x;
		m.coverage.y = tmm.coverage.y;
		m.coverage.z = tmm.coverage.z;
		m.coverage.w = tmm.coverage.w;
		m.uses_boundary = tmm.uses_boundary;
		gs_hw_draw_prims(AsC(), rt, ds, tex, &m);
	}

	void ResetStates() { gs_hw_reset_states(AsC()); }
	void SetupIA(float target_scale, float sx, float sy) { gs_hw_setup_ia(AsC(), target_scale, sx, sy); }
	void EmulateTextureShuffleAndFbmask(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
	{
		gs_hw_emulate_texture_shuffle_and_fbmask(AsC(), rt, tex);
	}
	bool EmulateChannelShuffle(GSTextureCache::Target* src, bool test_only)
	{
		return gs_hw_emulate_channel_shuffle(AsC(), src, test_only);
	}
	void EmulateBlending(int rt_alpha_min, int rt_alpha_max, const bool DATE, bool& DATE_PRIMID, bool& DATE_BARRIER, GSTextureCache::Target* rt,
		bool can_scale_rt_alpha, bool& new_rt_alpha_scale)
	{
		gs_hw_emulate_blending(AsC(), rt_alpha_min, rt_alpha_max, DATE, &DATE_PRIMID, &DATE_BARRIER, rt, can_scale_rt_alpha,
			&new_rt_alpha_scale);
	}
	void CleanupDraw(bool invalidate_temp_src) { gs_hw_cleanup_draw(AsC(), invalidate_temp_src); }

	void EmulateTextureSampler(const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
			GSTextureCache::Source* tex, const TextureMinMaxResult& tmm, GSTexture*& src_copy)
	{
		gs_tex_minmax m;
		m.coverage.x = tmm.coverage.x;
		m.coverage.y = tmm.coverage.y;
		m.coverage.z = tmm.coverage.z;
		m.coverage.w = tmm.coverage.w;
		m.uses_boundary = tmm.uses_boundary;
		gs_hw_emulate_texture_sampler(AsC(), rt, ds, tex, &m, reinterpret_cast<GS_TC_TEX**>(&src_copy));
	}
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
	bool RenderRunsInPlace() { return gs_hw_render_runs_in_place(AsC()); }
	bool CopyWholeTargetForRuns() { return gs_hw_copy_whole_target_for_runs(AsC()); }
	void RefreshRunsCopy(u32 vmin, u32 vmax) { gs_hw_refresh_runs_copy(AsC(), vmin, vmax); }

	/* the depth and alpha tests (GSHWEmulate.c) */
	void EmulateZbuffer(const GSTextureCache::Target* ds) { gs_hw_emulate_zbuffer(AsC(), ds); }
	void EmulateATST(float& AREF, GSHWDrawConfig::PSSelector& ps, bool pass_2)
	{
		u32 atst = static_cast<u32>(ps.atst);
		gs_hw_emulate_atst(AsC(), &AREF, &atst, pass_2);
		ps.atst = static_cast<GSShader::PS_ATST>(atst);
	}

	void SetTCOffset() { gs_hw_set_tc_offset(AsC()); }

	/* the shuffle tests (GSHWShuffle.c) */
	bool IsSinglePageDraw() const { return gs_hw_is_single_page_draw(AsC()); }
	bool NextDrawColClip() const { return gs_hw_next_draw_col_clip(AsC()); }
	bool IsPossibleChannelShuffle() const { return gs_hw_is_possible_channel_shuffle(AsC()); }
	bool IsChannelShuffleIdentity(bool position) const { return gs_hw_is_channel_shuffle_identity(AsC(), position); }
	bool IsPageCopy() const { return gs_hw_is_page_copy(AsC()); }
	bool NextDrawMatchesShuffle() const { return gs_hw_next_draw_matches_shuffle(AsC()); }
	bool IsSplitTextureShuffle(GSTextureCache::Target* rt) { return gs_hw_is_split_texture_shuffle(AsC(), rt); }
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
	bool TryToResolveSinglePageFramebuffer(GIFRegFRAME& FRAME, bool only_next_draw)
	{
		return gs_hw_try_to_resolve_single_page_framebuffer(AsC(), &FRAME, only_next_draw);
	}

	bool IsSplitClearActive() const { return gs_hw_is_split_clear_active(AsC()); }
	bool IsStartingSplitClear() { return gs_hw_is_starting_split_clear(AsC()); }
	bool ContinueSplitClear() { return gs_hw_continue_split_clear(AsC()); }
	void FinishSplitClear() { gs_hw_finish_split_clear(AsC()); }

	bool IsRTWritten() { return gs_hw_is_rt_written(AsC()); }
	bool IsDepthAlwaysPassing() { return gs_hw_is_depth_always_passing(AsC()); }
	bool IsUsingCsInBlend() { return gs_hw_is_using_cs_in_blend(AsC()); }
	bool IsUsingAsInBlend() { return gs_hw_is_using_as_in_blend(AsC()); }

	/* the context registers a draw uses, copied to be changed freely */
	using HWCachedCtx = GSHWCachedCtx;

	/* the game's fixes: skip this draw (GSHwHack.c) */
	bool IsBadFrame() { return gs_renderer_hw_is_bad_frame(AsC()); }

	bool ChannelShuffleCovered() const { return gs_hw_channel_shuffle_covered(AsC()); }
	static GSVector4i JoinedRect(const GSVector4i& a, const GSVector4i& b)
	{
		GSVector4i r;
		gs_hw_joined_rect(a.v, b.v, r.v);
		return r;
	}
	bool DrawWithinPage(u32 psm) const { return gs_hw_draw_within_page(AsC(), psm); }
	bool MagnifiesTexture() const { return gs_hw_magnifies_texture(AsC()); }
	bool ShuffleKeepsLayout() const { return gs_hw_shuffle_keeps_layout(AsC()); }

	/* The copy of the render target the draw reads (GSRendererHWSampler.c),
	 * for RenderRuns (gs_hw_runs_copy) */
	typedef gs_hw_runs_copy RunsCopy;

public:
	GSRendererHW();
	~GSRendererHW();

	__fi static GSRendererHW* GetInstance() { return static_cast<GSRendererHW*>(g_gs_renderer); }
	__fi HWCachedCtx* GetCachedCtx() { return &m_cached_ctx; }
	void Destroy() { gs_hw_destroy(AsC()); }

	void UpdateRenderFixes() { gs_renderer_hw_update_render_fixes(AsC()); }
	/* the renderer as C sees it */
	gs_renderer_hw* AsC() { return reinterpret_cast<gs_renderer_hw*>(static_cast<gs_state*>(this)); }
	const gs_renderer_hw* AsC() const { return reinterpret_cast<const gs_renderer_hw*>(static_cast<const gs_state*>(this)); }

	bool CanUpscale() { return gs_hw_can_upscale(); }
	float GetUpscaleMultiplier() { return GSConfig.UpscaleMultiplier; }
	bool VerifyIndices() { return gs_hw_verify_indices(AsC()); }

	/* the shuffle redrawn as one quad (GSHWShuffle.c) */
	void ConvertSpriteTextureShuffle(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
	{
		gs_hw_convert_sprite_texture_shuffle(AsC(), rt, tex);
	}

	/* the texture shuffle the draw is, into m_texture_shuffle_info
	 * (GSHWShuffle.c) */
	static u32 Convert32BitTo16BitMask(u32 m) { return gs_hw_mask_32_to_16(m); }
	void DetectTextureShuffle() { gs_hw_detect_texture_shuffle(AsC()); }
	void DetectTextureShuffleSecondPass(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
	{
		gs_hw_detect_texture_shuffle_second_pass(AsC(), rt, tex);
	}
	bool IsSampleMapDraw(const GSTextureCache::Source* tex) { return gs_hw_is_sample_map_draw(AsC(), tex); }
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
	void MergeSprite(GSTextureCache::Source* tex) { gs_hw_merge_sprite(AsC(), tex); }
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
	void Draw();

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

	/// Returns true if the draws appear to be a manual deswizzle.
	void HandleManualDeswizzle() { gs_hw_handle_manual_deswizzle(AsC()); }

	/// Puts the scissor back after a draw moved onto another target's page.
	void RestoreScissor() { gs_hw_restore_scissor(AsC()); }
	/// Offsets the current draw, used for RT-in-RT. Offsets are relative to the *current* FBP, not the new FBP.
	void OffsetDraw(s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset)
	{
		gs_hw_offset_draw(AsC(), fbp_offset, zbp_offset, xoffset, yoffset);
	}

	/// Replaces vertices with the specified fullscreen quad.
	void ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector4i& unscaled_uv_rect,
		const GSVector2i& unscaled_size, const GSVector4i& scissor)
	{
		gs_hw_replace_vertices_with_sprite_uv(AsC(), reinterpret_cast<const gs_recti*>(&unscaled_rect),
			reinterpret_cast<const gs_recti*>(&unscaled_uv_rect), reinterpret_cast<const gs_point*>(&unscaled_size),
			reinterpret_cast<const gs_recti*>(&scissor));
	}
	void ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector2i& unscaled_size)
	{
		gs_hw_replace_vertices_with_sprite(AsC(), reinterpret_cast<const gs_recti*>(&unscaled_rect),
			reinterpret_cast<const gs_point*>(&unscaled_size));
	}

	/// Starts a HLE'ed hardware draw, which can be further customized by the caller.
	GSHWDrawConfig& BeginHLEHardwareDraw(
		GSTexture* rt, GSTexture* ds, float rt_scale, GSTexture* tex, float tex_scale, const GSVector4i& unscaled_rect)
	{
		return *static_cast<GSHWDrawConfig*>(gs_renderer_hw_begin_hle_draw(AsC(), rt, ds, rt_scale, tex, tex_scale, unscaled_rect.v));
	}

	/// Submits a previously set up HLE hardware draw, copying any textures as needed if there's hazards.
	void EndHLEHardwareDraw(bool force_copy_on_hazard = false) { gs_renderer_hw_end_hle_draw(AsC(), force_copy_on_hazard); }
};
