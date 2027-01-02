/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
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

/* The hardware renderer's state as C sees it: what GSRendererHW holds
 * besides GSState's (gs_hw_state), and the two as one (gs_renderer_hw).
 * C++ has gs_hw_state as GSRendererHW's second base. */

#ifndef GS_RENDERER_HW_STATE_H
#define GS_RENDERER_HW_STATE_H

#include "common/CpuFeatures.h"
#include "../../GSState.h"
#include "../Common/GSHWDrawConfig.h"
#include "../SW/GSRaster.h"
#include "../SW/GSTextureCacheSW.h"
#include "GSTCSurface.h"


#ifdef __cplusplus
extern "C" {
#endif

/* --- what the hardware renderer holds ------------------------------------ */

/* Which depth buffer a frame buffer was last drawn with, for the VR
 * eyes (GSVR.h) */
#define GS_HW_VR_DEPTH_PAIRS 4
typedef struct gs_hw_vr_pair
{
	u32 fbp;
	u32 zbp;
	u32 zpsm;
	u32 age;   /* m_vr_age at its last draw */
	u32 frame; /* m_vr_frame at its last draw */
	bool valid;
} gs_hw_vr_pair;

/* When a frame buffer drawn to recently was last drawn to */
#define GS_HW_VR_FRAME_BUFFERS 8
typedef struct gs_hw_vr_frame_buffer
{
	u32 fbp;
	u32 age;
} gs_hw_vr_frame_buffer;

/* A texture shuffle as detected (C++: GSHWTextureShuffleInfo) */
typedef struct gs_hw_shuffle_info
{
	int type;
	u32 channels;
	bool real_16_bit_source;
} gs_hw_shuffle_info;

/* The context registers a draw uses, copied to be changed freely
 * (C++: GSHWCachedCtx) */
typedef struct gs_hw_cached_ctx
{
	GIFRegTEX0 TEX0;
	GIFRegCLAMP CLAMP;
	GIFRegTEST TEST;
	GIFRegFRAME FRAME;
	GIFRegZBUF ZBUF;
} gs_hw_cached_ctx;

/* Whether the draw reads depth */
static INLINE bool gs_hw_ctx_depth_read(const gs_hw_cached_ctx* c)
{
	return c->TEST.ZTE && c->TEST.ZTST >= 2;
}

/* Whether it writes depth: not when every pixel fails the alpha test
 * and the fail keeps Z, nor without ZTE, which blocks the write on the
 * hardware */
static INLINE bool gs_hw_ctx_depth_write(const gs_hw_cached_ctx* c)
{
	if (c->TEST.ATE && c->TEST.ATST == ATST_NEVER && c->TEST.AFAIL != AFAIL_ZB_ONLY)
		return false;

	return c->ZBUF.ZMSK == 0 && c->TEST.ZTE != 0;
}

/* The copy of the render target a batch of runs reads (RenderRuns) */
typedef struct gs_hw_runs_copy
{
	GS_TC_TEX* src;
	GS_TC_TEX* dst; /* NULL: nothing copied */
	PCSX2_LANG_TYPE(GSVector4i, gs_vec4i) range;
	PCSX2_LANG_TYPE(GSVector4i, gs_vec4i) offset;
	PCSX2_LANG_TYPE(GSVector2i, gs_point) src_size;
	float scale;
} gs_hw_runs_copy;

#ifdef __cplusplus
}
#include "../Common/GSDevice.h"

/* How a texture shuffle draws (GSRendererHW's TextureShuffleType) */
enum class GSHWTextureShuffleType
{
	None,
	Copy,
	Offset,
	RegionRepeat8,
	RegionRepeat16,
	Reverse,
	Swizzle,
	SwizzleTex32,
	TwoPixel,
	GappedSwizzle,
	HackShuffle,
};

/* Which channels a texture shuffle reads and writes */
enum GSHWTextureShuffleChannels : u32
{
	TextureShuffleChannels_None = 0x0,
	TextureShuffleChannels_RedToBlue = 0x1,
	TextureShuffleChannels_BlueToRed = 0x2,
	TextureShuffleChannels_GreenToAlpha = 0x4,
	TextureShuffleChannels_AlphaToGreen = 0x8,
	TextureShuffleChannels_RedCopy = 0x10,
	TextureShuffleChannels_GreenCopy = 0x20,
	TextureShuffleChannels_BlueCopy = 0x40,
	TextureShuffleChannels_AlphaCopy = 0x80,
	TextureShuffleChannels_BlueToAlpha = 0x100,

	TextureShuffleChannels_ReadRed = TextureShuffleChannels_RedToBlue | TextureShuffleChannels_RedCopy,
	TextureShuffleChannels_ReadGreen = TextureShuffleChannels_GreenToAlpha | TextureShuffleChannels_GreenCopy,
	TextureShuffleChannels_ReadBlue = TextureShuffleChannels_BlueToRed | TextureShuffleChannels_BlueCopy |
	                                  TextureShuffleChannels_BlueToAlpha,
	TextureShuffleChannels_ReadAlpha = TextureShuffleChannels_AlphaToGreen | TextureShuffleChannels_AlphaCopy,

	TextureShuffleChannels_WriteRed = TextureShuffleChannels_BlueToRed | TextureShuffleChannels_RedCopy,
	TextureShuffleChannels_WriteGreen = TextureShuffleChannels_AlphaToGreen | TextureShuffleChannels_GreenCopy,
	TextureShuffleChannels_WriteBlue = TextureShuffleChannels_RedToBlue | TextureShuffleChannels_BlueCopy,
	TextureShuffleChannels_WriteAlpha = TextureShuffleChannels_GreenToAlpha | TextureShuffleChannels_AlphaCopy |
	                                    TextureShuffleChannels_BlueToAlpha,

	TextureShuffleChannels_ReadRedGreen = TextureShuffleChannels_ReadRed | TextureShuffleChannels_ReadGreen,
	TextureShuffleChannels_ReadBlueAlpha = TextureShuffleChannels_ReadBlue | TextureShuffleChannels_ReadAlpha,

	TextureShuffleChannels_WriteRedGreen = TextureShuffleChannels_WriteRed | TextureShuffleChannels_WriteGreen,
	TextureShuffleChannels_WriteBlueAlpha = TextureShuffleChannels_WriteBlue | TextureShuffleChannels_WriteAlpha,

	TextureShuffleChannels_ShuffleAcross = TextureShuffleChannels_RedToBlue | TextureShuffleChannels_GreenToAlpha |
	                                       TextureShuffleChannels_BlueToRed | TextureShuffleChannels_AlphaToGreen |
	                                       TextureShuffleChannels_BlueToAlpha,

	/* A C16->C16 shuffle cannot move B to A, the same group: done as C32
	 * with the target vertices offset onto B A, masked as needed */
	TextureShuffleChannels_SameGroup = TextureShuffleChannels_BlueToAlpha,
};

/* A texture shuffle as detected */
struct GSHWTextureShuffleInfo
{
	GSHWTextureShuffleType type;
	GSHWTextureShuffleChannels channels;
	bool real_16_bit_source;

	operator bool() const { return type != GSHWTextureShuffleType::None; }
	void Disable() { type = GSHWTextureShuffleType::None; }
	bool SameGroupShuffle() const { return (channels & TextureShuffleChannels_SameGroup) != 0; }
};

/* The context registers a draw uses, copied to be changed freely */
struct GSHWCachedCtx : gs_hw_cached_ctx
{
	__ri bool DepthRead() const { return gs_hw_ctx_depth_read(this); }
	__ri bool DepthWrite() const { return gs_hw_ctx_depth_write(this); }
};
extern "C" {
#endif

struct gs_renderer_hw;

/* A texture shuffle's ps.process_rg / process_ba */
enum
{
	GS_HW_SHUFFLE_READ = 1,
	GS_HW_SHUFFLE_WRITE,
	GS_HW_SHUFFLE_READWRITE
};
struct gs_rasterizer_list;

/* A game's fixes (GSHwHack.c). Before the draw: false to skip it, and
 * the count of draws to skip after it in *skip. With its targets and
 * texture: false to skip it, drawn some other way. A move (a transfer
 * between local memory areas): true when done, its source and
 * destination read from the state's registers. */
typedef bool (*gs_hw_skip_fn)(struct gs_renderer_hw* r, int* skip);
typedef bool (*gs_hw_before_draw_fn)(struct gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, gs_tc_source* t);
typedef bool (*gs_hw_move_fn)(struct gs_renderer_hw* r);
/* The draw in hand on the CPU, by the tier the CPU takes
 * (GSRendererHWMultiISA.c): false when it draws nothing */
typedef bool (*gs_hw_sw_prim_render_fn)(struct gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer);

typedef struct gs_hw_state
{
	/* PS1 mode: the texture its 24-bit picture is read into, and a block
	 * row's room for the read (GSRendererHWOutput.c) */
	struct gs_texture* m_gpu24_tex;
	u8* m_gpu24_row;
	size_t m_gpu24_row_size;

	/* VR: the texture, scale and target base GetOutput returned for each
	 * circuit (compared, never dereferenced), the depth buffer pairs, the
	 * snapshot of one as it was at its age, the frame buffers' ages, and
	 * a count of the draws and one of the vsyncs while VR is on */
	GS_TC_TEX* m_vr_output_tex[2];
	float m_vr_output_scale[2];
	u32 m_vr_output_bp[2];
	gs_hw_vr_pair m_vr_pairs[GS_HW_VR_DEPTH_PAIRS];
	gs_hw_vr_pair m_vr_snapshot;
	gs_hw_vr_frame_buffer m_vr_frame_buffers[GS_HW_VR_FRAME_BUFFERS];
	float m_vr_snapshot_scale;
	u32 m_vr_age;
	u32 m_vr_frame;

	/* the tier's software primitive renderer */
	gs_hw_sw_prim_render_fn SwPrimRender;

	/* the game's fixes, and the draws they skip */
	gs_hw_skip_fn m_gsc;
	gs_hw_before_draw_fn m_oi;
	gs_hw_move_fn m_mv;
	int m_skip;
	int m_skip_offset;

	u32 m_split_texture_shuffle_pages;
	u32 m_split_texture_shuffle_pages_high;
	u32 m_split_texture_shuffle_start_FBP;
	u32 m_split_texture_shuffle_start_TBP;
	PCSX2_LANG_TYPE(GSHWTextureShuffleInfo, gs_hw_shuffle_info) m_texture_shuffle_info;
	u32 m_split_texture_shuffle_fbw;

	u32 m_last_channel_shuffle_fbmsk;
	u32 m_last_channel_shuffle_fbp;
	u32 m_last_channel_shuffle_end_block;
	/* drawn as the game's own sprites: the draws after it are not repeats */
	bool m_channel_shuffle_partial;
	/* a buffer copied page by page: the draws after it continue it */
	bool m_channel_shuffle_page_copy;
	/* what its draws have written so far, in the target's pixels */
	PCSX2_LANG_TYPE(GSVector4i, gs_vec4i) m_channel_shuffle_written;
	/* the target's page layout, to place a draw on a later page */
	u32 m_last_channel_shuffle_tbw;
	PCSX2_LANG_TYPE(GSVector2i, gs_point) m_last_channel_shuffle_pgs;
	/* the context whose scissor followed a draw onto another target's page */
	PCSX2_LANG_TYPE(GSDrawingContext*, gs_drawing_context*) m_scissor_moved;
	/* the sprites' edges sit on native pixels */
	bool m_sprite_edges_snapped;
	/* The draw's sprites take their rows two to a line: a field shown
	 * whole (see the sample map's NativeOffset). */
	bool m_field_rows;

	GIFRegFRAME m_split_clear_start;
	GIFRegZBUF m_split_clear_start_Z;
	u32 m_split_clear_pages; /* 0: inactive */
	u32 m_split_clear_color;

	bool m_userhacks_tcoffset;
	float m_userhacks_tcoffset_x;
	float m_userhacks_tcoffset_y;

	PCSX2_LANG_TYPE(GSVector2i, gs_point) m_lod; /* min and max level of detail */

	PCSX2_LANG_TYPE(GSHWDrawConfig, gs_hw_draw_config) m_conf;
	gs_hw_runs_copy m_runs_copy;
	PCSX2_LANG_TYPE(GSHWDrawConfig, gs_hw_draw_config) m_runs_conf;
	u16* m_runs_index;
	u32 m_runs_index_cap;
	u32 m_runs_prims;
	u32 m_runs_n_gs;
	/* a batch read in place: its runs' groups, and the target's unscaled
	 * size and scale should the grouping not hold */
	u32* m_runs_groups;
	PCSX2_LANG_TYPE(GSVector2i, gs_point) m_runs_rt_size;
	float m_runs_rt_scale;
	u32 m_runs_groups_cap;
	/* the antialiased edges' vertices and indices (GSRendererHWEdges.c) */
	union gs_vertex* m_edge_vertices;
	u16* m_edge_indices;
	bool m_runs_direct;
	PCSX2_LANG_TYPE(GSHWCachedCtx, gs_hw_cached_ctx) m_cached_ctx;

	/* the CPU draws' vertices, room for the largest draw, a texture for
	 * each mip level and the rasterizer (made and destroyed by the tier
	 * that draws with it), all made with the renderer */
	GSVertexSW* m_sw_vertex_buffer;
	u32 m_sw_vertex_capacity;
	gs_sw_texture* m_sw_texture[7 + 1];
	struct gs_rasterizer_list* m_sw_rasterizer;
	bool m_low_bank_sprites_ready;
	void (*m_sw_rasterizer_destroy)(struct gs_rasterizer_list* rl);
	/* (the software textures' room taken: let go with the rest) */
	bool m_sw_room;
	/* A load that gets no targets back starts the next display from GS
	 * memory, which holds the picture: otherwise it shows only once the
	 * game draws or uploads it again, and a still screen never does. */
	bool m_display_after_load;
	/* Ridge Racer V's last native depth draw (~0: none) */
	u64 m_rr5_native_depth_draw;
} gs_hw_state;

/* What GSRendererHW is: the state, then the hardware renderer's own */
typedef struct gs_renderer_hw
{
	struct gs_state gs;
	gs_hw_state hw;
} gs_renderer_hw;

/* --- the game's fixes (GSHwHack.c) -------------------------------------- */

/* The fix of that name, its index in its table, or -1 */
s16 GSLookupGetSkipCountFunctionId(const char* name, size_t length);
s16 GSLookupBeforeDrawFunctionId(const char* name, size_t length);
s16 GSLookupMoveHandlerFunctionId(const char* name, size_t length);
/* The fixes GSConfig picks, for the scale it has */
void gs_renderer_hw_update_render_fixes(gs_renderer_hw* r);
/* Whether the draw in hand is skipped: by the game's fix, or by the
 * skipdraw range of a draw reading depth or its own frame */
bool gs_renderer_hw_is_bad_frame(gs_renderer_hw* r);

/* --- the draw as one sprite (GSRendererHWVertex.c) ------------------------ */

/* The draw as one sprite over rect (unscaled pixels), texture coordinates
 * uv_rect (texels; over size with STQ), the last vertex's colour, depth
 * and fog and the scissor given; the trace, the draw's rect, its list and
 * overlap follow */
void gs_hw_replace_vertices_with_sprite_uv(gs_renderer_hw* r, const gs_recti* rect, const gs_recti* uv_rect,
	const gs_point* size, const gs_recti* scissor);
/* (the same, the texture coordinates and scissor the rect) */
void gs_hw_replace_vertices_with_sprite(gs_renderer_hw* r, const gs_recti* rect, const gs_point* size);

/* --- clear detection (GSRendererHWClear.c) -------------------------------- */

/* The frame / Z buffer moved to block bp, of width bw (the frame's for Z)
 * and format psm; the context's offsets follow */
void gs_hw_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm);
void gs_hw_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm);
/* Colour and Z written as one clear in strips, the Z half a page on: one
 * sprite over both, Z dropped */
bool gs_hw_detect_striped_double_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds);
/* Colour and Z at two halves of one buffer cleared as one draw: the clear
 * doubled over the whole, one of the two kept, the targets at the half
 * point invalidated */
bool gs_hw_detect_double_half_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds);
/* FRAME and ZBUF at one page writing the same bits: the one kept that
 * writes more of them (or has a target there) */
bool gs_hw_detect_redundant_buffer_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds, u32 fm_mask);
/* rc of off (the frame's or depth buffer's) set to vert_color in local
 * memory: whole pages as a fill, the rest pixel by pixel; a 32-bit frame
 * with its alpha masked keeps the alpha */
void gs_hw_clear_gs_local_memory(gs_renderer_hw* r, const gs_offset* off, const gs_recti* rc, u32 vert_color);
/* The draw, one clear of the whole buffer, done in local memory: the
 * frame unless no_rt or preserve_rt, the depth unless no_ds or preserve_z;
 * what was cleared invalidated in the cache where asked. Whether both
 * that the draw writes were (no GPU draw left to do) */
bool gs_hw_try_gs_mem_clear(gs_renderer_hw* r, bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp,
	bool no_ds, bool preserve_z, bool invalidate_z, u32 ds_end_bp);
/* The draw a clear of its whole target(s) on the GPU: rt and ds, unless
 * preserved, set to the draw's colour and depth where it covers their
 * valid rects. Whether the draw is left with nothing to do */
bool gs_hw_try_target_clear(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_target* ds, bool preserve_rt_color,
	bool preserve_depth);
/* A full-cover sprite of one depth, always passing, whose memory a colour
 * target reads next: the depth written to local memory and into that
 * target, Z dropped from the draw. Whether it was */
bool gs_hw_write_depth_into_colour_memory(gs_renderer_hw* r, bool no_rt, bool* no_ds);
/* rc's pages, as zval, filled into rt on the GPU: whether they could be
 * (a page-laid 8-bit-a-channel target, widened if need be) */
bool gs_hw_fill_depth_write_into_target(gs_renderer_hw* r, gs_tc_target* rt, const gs_recti* rc, u32 zval);

/* --- a batch drawn as runs (GSRendererHWRuns.c) -------------------------- */

/* Whether an auto-flushed batch goes to the device at once: textured
 * sprites or triangles reading their own 32/24-bit frame whole, no depth
 * read, no game hook or CPU draw; the batch's primitives noted */
bool gs_hw_can_draw_runs(gs_renderer_hw* r);
/* The batch as a run per segment from a copy of its target (or in place) */
void gs_hw_render_runs(gs_renderer_hw* r);
/* The batch read in place, in groups behind texture barriers: false,
 * nothing drawn, where a primitive reads what it writes or the draw takes
 * a second pass */
bool gs_hw_render_runs_in_place(gs_renderer_hw* r);
/* The copy refreshed over the texels the vertices [vmin, vmax] read */
void gs_hw_refresh_runs_copy(gs_renderer_hw* r, u32 vmin, u32 vmax);
/* A copy of the whole target, read in its place */
bool gs_hw_copy_whole_target_for_runs(gs_renderer_hw* r);

/* --- how the draw reads its texture (GSRendererHWSampler.c) -------------- */

/* What the start of a draw found, for the rest of it */
typedef struct gs_hw_draw_start
{
	u32 draw_fm;      /* the frame's write mask, the alpha test's no-op taken */
	u32 draw_zm;      /* the depth's: all ones when not written */
	u32 draw_fm_mask; /* the bits of the frame's format */
	bool draw_no_rt;  /* no colour written */
	bool draw_no_ds;  /* no depth written or tested */
	bool draw_all_depth_tests_pass;
	bool draw_sprite_tex; /* textured sprites */
	/* (from gs_hw_draw_prepare) */
	int draw_mem_clear;           /* the draw's ClearType */
	bool draw_not_writing_to_all; /* gaps, discards or a depth test that fails */
	bool draw_preserve_depth;
	bool draw_tex_is_rt;          /* (a first guess) */
	bool draw_preserve_rt_rgb;
	bool draw_preserve_rt_alpha;
	bool draw_preserve_rt_color;
	bool draw_force_preload;
	u32 draw_frame_end_bp;
	/* (from gs_hw_draw_texture) */
	GIFRegTEX0 draw_TEX0;     /* the texture at the mip level drawn */
	gs_tc_source* draw_src;   /* its source, NULL for none */
	gs_tex_minmax draw_tmm;   /* the texels read */
	bool draw_mipmap_active;
	/* (from gs_hw_draw_targets) */
	gs_point draw_t_size;          /* the targets' size, unscaled */
	GIFRegTEX0 draw_FRAME_TEX0;    /* the colour target's, 0 with none */
	GIFRegTEX0 draw_ZBUF_TEX0;     /* the depth target's, 0 with none */
	u32 draw_physical_zbuf_bp;
	gs_tc_target* draw_rt;
	gs_tc_target* draw_ds;
	/* (from gs_hw_draw_resize) */
	bool draw_can_update_size;  /* the targets' valid rects may grow */
	gs_tc_target* draw_old_rt;  /* copied into the grown colour target, */
	gs_tc_target* draw_old_ds;  /* depth target: invalidated after the draw */
	gs_point draw_resolution;   /* the display's */
} gs_hw_draw_start;
/* The start of a draw (GSRendererHWDrawBegin.c): the registers cached,
 * RR5's native depth view, the alpha test simplified, the draws dropped
 * early or done on the CPU, and the draw's rect. false: the draw is done. */
bool gs_hw_draw_begin(gs_renderer_hw* r, gs_hw_draw_start* d);
/* A draw prepared before its texture (GSRendererHWDrawPrepare.c): the
 * clears found and the ones done in local memory, what of the targets is
 * kept, a palette drawn on the CPU, a channel shuffle found, a split clear
 * carried on, the draw moved onto the target owning its page, a split
 * texture shuffle laid out. false: the draw is done. */
bool gs_hw_draw_prepare(gs_renderer_hw* r, gs_hw_draw_start* d);
/* A draw's texture (GSRendererHWDrawTexture.c): the mip level, the texels
 * read, whether a shuffle, which of the texture is read (none: no texture),
 * the source, and the alpha test tried again on its alpha. false: the draw
 * is done. */
bool gs_hw_draw_texture(gs_renderer_hw* r, gs_hw_draw_start* d);
/* A draw's targets (GSRendererHWDrawTargets.c): a scaled sprite's edges
 * snapped, the targets' size, the scale drawn at, and the colour and depth
 * targets looked up or made, a clear with no target done in local memory.
 * false: the draw is done. */
bool gs_hw_draw_targets(gs_renderer_hw* r, gs_hw_draw_start* d);
/* A draw's source fitted to its targets (GSRendererHWDrawSource.c): texture
 * shuffles detected (a split one left for later), a channel shuffle's
 * source made its target, a repeat the source cannot do moved, the mip
 * levels uploaded, the targets' 32-bit flags. false: the draw is done. */
bool gs_hw_draw_source(gs_renderer_hw* r, gs_hw_draw_start* d);
/* A draw's targets brought up to it (GSRendererHWDrawResize.c): a striped
 * full-screen blit made one sprite, the targets' TEX0 updated, the
 * channels written, the targets resized to the draw and an old one next
 * to a grown one copied in */
void gs_hw_draw_resize(gs_renderer_hw* r, gs_hw_draw_start* d);
/* A draw finished (GSRendererHWDrawFinish.c): a clear done on the
 * targets, their dirty areas brought up, the game's hooks, the sprite
 * fixes for upscaling, the draw sent, what it wrote invalidated */
void gs_hw_draw_finish(gs_renderer_hw* r, gs_hw_draw_start* d);
/* A draw, its parts in turn (GSRendererHWDraw.c) */
void gs_hw_draw(gs_renderer_hw* r);

/* --- the antialiased edges of a draw (GSRendererHWEdges.c) --------------- */

/* What a draw found out that its edges go by: whether they can be drawn
 * after it, and the scale of its target */
typedef struct gs_hw_edges_found
{
	bool edges_drawable;
	float edges_scale;
} gs_hw_edges_found;
/* The draw alone; @found may be NULL */
void gs_hw_draw_one(gs_renderer_hw* r, gs_hw_edges_found* found);
/* The draw and its edges; false, and nothing drawn, for one without them */
bool gs_hw_draw_with_edges(gs_renderer_hw* r);
/* The room their vertices take, all of it; false: there will be no edges */
bool gs_hw_edges_create(gs_renderer_hw* r);
void gs_hw_edges_destroy(gs_renderer_hw* r);

/* --- the renderer's texture cache (GSTCHost.c) --------------------------- */

/* The cache made with r as its host, and made g_tc: NULL if there is no
 * memory for it */
struct gs_tc* gs_tc_create(gs_renderer_hw* r);
/* tc emptied and freed (NULL: nothing) */
void gs_tc_destroy(struct gs_tc* tc);
/* A draw put together and sent, with its targets and texture
 * (GSRendererHWDrawPrims.c) */
void gs_hw_draw_prims(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_target* ds, gs_tc_source* tex, const gs_tex_minmax* tmm);
/* The sampler, the shader's texture options and constants of a draw of tex */
void gs_hw_emulate_texture_sampler(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_target* ds, gs_tc_source* tex,
	const gs_tex_minmax* tmm, GS_TC_TEX** src_copy);

/* --- the renderer's life between draws (GSRendererHWLife.c) -------------- */

/* The texture coordinate offsets the user's setting asks for */
void gs_hw_set_tc_offset(gs_renderer_hw* r);
/* The texture cache emptied, in part, or read back to local memory */
void gs_hw_destroy(gs_renderer_hw* r);
void gs_hw_purge_texture_cache(gs_renderer_hw* r, bool sources, bool targets, bool hash_cache);
void gs_hw_readback_texture_cache(gs_renderer_hw* r);
/* The texture of a palette drawn on the GPU, and where in it to read */
GS_TC_TEX* gs_hw_lookup_palette_source(gs_renderer_hw* r, u32 CBP, u32 CPSM, u32 CBW, gs_point* offset, float* scale,
	float* sample, const gs_point* size);
/* A reset or a state load; the settings changed */
void gs_hw_reset(gs_renderer_hw* r, bool hardware_reset);
void gs_hw_update_settings(gs_renderer_hw* r, const EmuGSOptions* old_config);

/* --- what kind of draw this is (GSRendererHWDrawTests.c) ------------------ */

/* The sprite may be drawn on the CPU */
bool gs_hw_can_use_sw_prim_render(gs_renderer_hw* r, bool no_rt, bool no_ds, bool draw_sprite_tex);
/* An FMV drawn past the RT blitted down its texture instead (false: the
 * draw is skipped) */
bool gs_hw_oi_blit_fmv(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_source* tex, const int r_draw[4]);
/* Sprites whose texture coordinates pave without gaps */
bool gs_hw_texture_covers_without_gaps_not_equal(const gs_renderer_hw* r);
/* A blit that scales a target: 1 down, 2 up, -1 one already downscaled
 * at its size, 0 neither */
int gs_hw_is_scaling_draw(gs_renderer_hw* r, const gs_tc_source* src, bool no_gaps);

/* --- draws that make a CLUT (GSRendererHWClut.c) -------------------------- */

/* GSRendererHW::CLUTDrawTestResult */
#define GS_HW_CLUT_DRAW_NONE 0
#define GS_HW_CLUT_DRAW_CPU 1
#define GS_HW_CLUT_DRAW_GPU 2

/* An EE write to the texture since the last draw covers rc */
bool gs_hw_has_ee_upload(gs_renderer_hw* r, const int rc[4]);
/* Whether the draw makes a CLUT, and where it is drawn (GS_HW_CLUT_DRAW_*) */
int gs_hw_possible_clut_draw(gs_renderer_hw* r);
int gs_hw_possible_clut_draw_aggressive(gs_renderer_hw* r);

/* --- the draw's set up and clean up (GSRendererHWSetup.c) ---------------- */

/* The indices as the primitive class wants them */
bool gs_hw_verify_indices(const gs_renderer_hw* r);
/* The primitives made the topology the device draws, at target_scale
 * (sx, sy: the pixel's size in the target) */
void gs_hw_setup_ia(gs_renderer_hw* r, float target_scale, float sx, float sy);
/* The texture may be read from rt, being drawn (tex-is-fb) */
bool gs_hw_can_use_tex_is_fb(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex, const gs_tex_minmax* tmm);
/* The draw's state put back: the scissor, the offsets, the RT source */
void gs_hw_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src);
void gs_hw_reset_states(gs_renderer_hw* r);
void gs_hw_restore_scissor(gs_renderer_hw* r);
/* The draw moved by pages and pixels (RT-in-RT), from the current FBP */
void gs_hw_offset_draw(gs_renderer_hw* r, s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset);

/* --- transfers (GSRendererHWTransfer.c) ---------------------------------- */

/* An EE write into rc of BITBLTBUF's destination: the targets there */
void gs_hw_invalidate_video_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* BITBLTBUF, const int rc[4]);
/* A read of rc of BITBLTBUF's source (clut: a CLUT load): local memory
 * brought up to date from the targets first */
void gs_hw_invalidate_local_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* BITBLTBUF, const int rc[4], bool clut);
/* A local to local move, between targets where it can be */
void gs_hw_move(gs_renderer_hw* r);

/* --- draws that go page by page (GSRendererHWSplitClear.c) --------------- */

/* A one page wide FRAME given the width it really has: from the next
 * draw, else (not only_next_draw) a target there or the display; false
 * where none is found */
bool gs_hw_try_to_resolve_single_page_framebuffer(gs_renderer_hw* r, GIFRegFRAME* FRAME, bool only_next_draw);
/* A clear split over many draws: under way, begun by this draw, carried
 * on by it (true: skip it), the next draw going on from rc, and done */
bool gs_hw_is_split_clear_active(const gs_renderer_hw* r);
bool gs_hw_is_starting_split_clear(gs_renderer_hw* r);
bool gs_hw_continue_split_clear(gs_renderer_hw* r);
bool gs_hw_check_next_draw_for_split_clear(const gs_renderer_hw* r, const int rc[4], u32* pages_covered_by_this_draw);
void gs_hw_finish_split_clear(gs_renderer_hw* r);
/* A deswizzle done by hand, a page quadrant a sprite, made one sprite */
void gs_hw_handle_manual_deswizzle(gs_renderer_hw* r);

/* --- the draw's geometry (GSRendererHWGeometry.c) ------------------------- */

/* Drawn above native size at all */
bool gs_hw_can_upscale(void);
/* A point-sampled sprite above native size, drawn through the sample map */
bool gs_hw_is_sample_map_draw(gs_renderer_hw* r, const gs_tc_source* tex);
/* The half-pixel offset the user's setting adds to tex's coordinates */
void gs_hw_realign_target_texture_coordinate(gs_renderer_hw* r, const gs_tc_source* tex, float half_offset[4]);
/* What the draw covers, a pixel out each way, at rtscale, in rtsize */
void gs_hw_compute_bounding_box(gs_renderer_hw* r, const int rtsize[2], float rtscale, int box[4]);
/* Paving sprites of one size made one sprite (UserHacks_MergePPSprite) */
void gs_hw_merge_sprite(gs_renderer_hw* r, const gs_tc_source* tex);
/* The size of the draw's frame that it covers, and of the target it
 * makes (tex: its texture, or NULL) */
void gs_hw_get_valid_size(gs_renderer_hw* r, const gs_tc_source* tex, int size[2]);
void gs_hw_get_target_size(gs_renderer_hw* r, const gs_tc_source* tex, bool can_expand, int size[2]);

/* --- the vsync and what is shown (GSRendererHWOutput.c) ------------------ */

/* A vsync: recent draw transfers kept, the cache aged, the frame's skips
 * forgotten, then the state's own */
void gs_hw_vsync(gs_renderer_hw* r, u32 field, bool registers_written, bool idle_frame);
/* The picture of read circuit i (-1: the second's, merged), its scale
 * and how far down it starts; NULL where none */
GS_TC_TEX* gs_hw_get_output(gs_renderer_hw* r, int i, float* scale, int* y_offset);
/* PS1 mode's 24-bit picture: its texture and room given back */
void gs_hw_gpu24_release(gs_renderer_hw* r);
/* The picture the feedback write reads */
GS_TC_TEX* gs_hw_get_feedback_output(gs_renderer_hw* r, float* scale);

/* --- the VR eyes' depth (GSRendererHWVR.c) -------------------------------- */

/* Frame buffer fbp drawn to now; when it last was (0: not recently) */
void gs_hw_vr_color_drawn(gs_renderer_hw* r, u32 fbp);
u32 gs_hw_vr_color_age(const gs_renderer_hw* r, u32 fbp);
/* fbp drawn with depth buffer zbp (format zpsm); a depth buffer about to
 * be begun again is snapshotted first */
void gs_hw_vr_depth_drawn(gs_renderer_hw* r, u32 fbp, u32 zbp, u32 zpsm);
/* The depth of the frame the picture color shows: a live depth buffer,
 * or the snapshot (encoded as bytes); its Z as a fraction. One call a
 * vsync */
bool gs_hw_get_vr_depth(gs_renderer_hw* r, gs_texture* color, gs_texture** depth, bool* encoded, float* z_scale);

/* --- blending (GSRendererHWBlend.c) --------------------------------------- */

/* How the draw is blended, into m_conf: the GS equation as the GPU's blend
 * unit, the shader, a mix or two passes do it, and the colour clip's mode.
 * DATE_PRIMID may become DATE_BARRIER; new_rt_alpha_scale whether the
 * target's alpha starts or keeps being scaled */
void gs_hw_emulate_blending(gs_renderer_hw* r, int rt_alpha_min, int rt_alpha_max, bool DATE, bool* DATE_PRIMID,
	bool* DATE_BARRIER, gs_tc_target* rt, bool can_scale_rt_alpha, bool* new_rt_alpha_scale);

/* --- what the draw in hand is (GSRendererHWQuery.c) --------------------- */

/* The draw's source alpha range, worked out into the trace if it was not
 * yet (GSState::GetAlphaMinMax) */
const struct gs_vt_alpha* gs_hw_alpha_min_max(gs_renderer_hw* r);

/* Whether the draw writes its frame: a channel not masked, and the alpha
 * test, blend or alpha range letting something through */
bool gs_hw_is_rt_written(gs_renderer_hw* r);
/* Whether depth needs no reading: the test always passes or fails */
bool gs_hw_is_depth_always_passing(const gs_renderer_hw* r);
/* Whether the blend reads Cs / As to a result that is not zero */
bool gs_hw_is_using_cs_in_blend(gs_renderer_hw* r);
bool gs_hw_is_using_as_in_blend(gs_renderer_hw* r);
/* Whether the frame written and the texture share channels */
bool gs_hw_channels_shared_tex0_frame(gs_renderer_hw* r);
/* Whether a texture at tbp is the frame (or the depth buffer, unless
 * frame_only) the draw writes */
bool gs_hw_is_tbp_frame_or_z(gs_renderer_hw* r, u32 tbp, bool frame_only);
/* Whether some pixels go unwritten: rows skipped, alpha tested, or
 * destination alpha read */
bool gs_hw_are_any_pixels_discarded(const gs_renderer_hw* r);
/* Whether what the frame held is lost: all of it, its RGB, its alpha */
bool gs_hw_is_discarding_dst_color(gs_renderer_hw* r);
bool gs_hw_is_discarding_dst_rgb(gs_renderer_hw* r);
bool gs_hw_is_discarding_dst_alpha(const gs_renderer_hw* r);
/* A constant direct write: no clear, a clear, or a clear that still has to
 * draw (blended or masked); its colour and depth */
enum
{
	GS_HW_NOT_CLEAR = 0,
	GS_HW_NORMAL_CLEAR,
	GS_HW_CLEAR_WITH_DRAW
};
int gs_hw_constant_direct_write_mem_clear(gs_renderer_hw* r);
u32 gs_hw_constant_clear_color(const gs_renderer_hw* r);
u32 gs_hw_constant_clear_depth(const gs_renderer_hw* r);
/* Whether the draw is dithered to any effect */
bool gs_hw_is_really_dithered(const gs_renderer_hw* r);

/* --- the per-vertex passes over a draw (GSRendererHWVertex.c) ----------- */

/* Lines or sprites as quads: two triangles a sprite, six indices */
void gs_hw_lines_to_sprites(gs_renderer_hw* r);
/* Line indices as the quads the GPU draws lines with */
void gs_hw_expand_line_indices(gs_renderer_hw* r);
/* Sprite texture coordinates moved inside the texels the GS samples, for
 * a linear or a nearest filter */
void gs_hw_round_sprite_offset_linear(gs_renderer_hw* r);
void gs_hw_round_sprite_offset_nearest(gs_renderer_hw* r);
/* Sprite edges moved onto the native pixel boundaries the GS covers from;
 * the draw's extent (m_r, the trace's min and max) follows */
void gs_hw_snap_sprite_edges(gs_renderer_hw* r, bool centre_linear, bool target_copy);

/* --- the renderer's own, for the cache and the CPU draws ---------------- */

float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r);
/* The size a target the draw makes has (GetTargetSize, no source) */
gs_point gs_renderer_hw_target_size(gs_renderer_hw* r);
/* A draw of the whole of unscaled_rect of tex (NULL: none) into rt and
 * ds, set up for the caller to change and submit */
gs_hw_draw_config* gs_renderer_hw_begin_hle_draw(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, float rt_scale,
	GS_TC_TEX* tex, float tex_scale, const int unscaled_rect[4]);
void gs_renderer_hw_end_hle_draw(gs_renderer_hw* r, bool force_copy_on_hazard);
/* --- the draws on the CPU (GSRendererHWCPU.c) --------------------------- */

/* What the CPU draws need, made with the renderer so none of it is made
 * during play: the tier the CPU takes, the vertices of the largest draw,
 * the textures and the rasterizer. A draw goes without what could not be
 * made. */
void gs_renderer_hw_cpu_init(gs_renderer_hw* r);
/* The draw in hand on the CPU, invalidating what it drew in the texture
 * cache, and queueing it as a transfer for the targets made after it:
 * false when it draws nothing */
bool gs_renderer_hw_sw_prim_render(gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer);
bool gs_renderer_hw_is_low_bank_sprite_data(const gs_renderer_hw* r);
/* Each tier's */
MULTI_ISA_PROTOS(bool, gs_renderer_hw_sw_prim_render, (gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer));
/* Each tier's rasterizer for them, made on the CPU's tier */
MULTI_ISA_PROTOS(void, gs_renderer_hw_sw_rasterizer_make, (gs_renderer_hw* r));
/* What the CPU draws hold: its vertices, textures and rasterizer */
void gs_renderer_hw_sw_release(gs_renderer_hw* r);
/* Whether the draw is a small sprite (or a strip of two triangles as
 * one), 32-bit, without depth, that SwSpriteRender draws */
bool gs_renderer_hw_can_use_sw_sprite_render(gs_renderer_hw* r);
/* That sprite into local memory, as a move from its texture would */
void gs_renderer_hw_sw_sprite_render(gs_renderer_hw* r);

/* The texture cache's target at TEX0 of that type (GS_TC_*), made when
 * missing at size and scale */
gs_tc_target* gs_tc_lookup_target(const GIFRegTEX0* TEX0, gs_point size, float scale, int type);
/* The same with LookupTarget's other arguments */
gs_tc_target* gs_tc_lookup_target_ex(const GIFRegTEX0* TEX0, gs_point size, float scale, int type, bool used,
	u32 fbmask, bool is_frame, bool preload, bool preserve_rgb, bool preserve_alpha, const int draw_rc[4]);
gs_tc_target* gs_tc_create_target(const GIFRegTEX0* TEX0, gs_point size, gs_point valid_size, float scale, int type,
	bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rc[4]);
/* The palette texture of that CLUT; NULL when none can be made */
GS_TC_TEX* gs_tc_lookup_palette_object(const u32* clut, u16 pal, bool need_gs_texture);
/* The targets of that type at bp dropped */
void gs_tc_invalidate_video_mem_type(int type, u32 bp);
void gs_tc_invalidate_temporary_source(void);
/* A target's alpha scaled up to the range it can hold */
void gs_tc_target_scale_rt_alpha(gs_tc_target* t);
/* A target's texture resized, the old one recycled */
bool gs_tc_target_resize_texture(gs_tc_target* t, int new_unscaled_width, int new_unscaled_height);
/* A target's dirty rects loaded from local memory */
void gs_tc_target_update(gs_tc_target* t, bool cannot_scale);
/* The parked targets' pixels in bp up to end_bp back in local memory */
void gs_tc_flush_parked(u32 bp, u32 end_bp);
/* What r of off was written over in local memory, dropped from the
 * cache: sources and the targets' copies */
void gs_tc_invalidate_video_mem(const gs_offset* off, const int r[4]);
/* What r of off is about to be read from local memory, written back
 * there from the targets first */
void gs_tc_invalidate_local_mem(const gs_offset* off, const int r[4]);

#ifdef __cplusplus
}
#endif

#endif
