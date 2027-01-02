/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The GS: the register file, the GIF paths and their handlers, the
 * drawing kick that turns vertices into a render pass's primitives, the
 * transfers, and the scanout's registers, in front of the renderer
 * (pgs_renderer.h) and the page tracker (pgs_page_tracker.h).
 *
 * pgs_gs.c: life, flushes, transfers, local memory, the CLUT, vsync.
 * pgs_gs_draw.c: the drawing kick, its state, textures and feedback.
 * pgs_gs_gif.c: the register writes and the GIF paths.
 * MSVC C89. */

#ifndef PGS_GS_H_
#define PGS_GS_H_

#include <stddef.h>
#include <stdint.h>
#include "pgs_renderer.h"
#include "gs_registers.h"
#include "pgs_feedback.h"
#include "pgs_palette_memo.h"
#include "../Granite/util/flat_map.h"
#include "../../../../patch_manager/ridge_racer_v/render.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* --- the register file ------------------------------------------------------- */

typedef struct ContextState
{
	TEX0Reg tex0;
	TEX1Reg tex1;
	CLAMPReg clamp;
	XYOFFSETReg xyoffset;
	MIPTBPReg miptbl_1_3;
	MIPTBPReg miptbl_4_6;
	SCISSORReg scissor;
	ALPHAReg alpha;
	TESTReg test;
	FBAReg fba;
	FRAMEReg frame;
	ZBUFReg zbuf;
} ContextState;

typedef struct RegisterState
{
	ContextState ctx[2];
	PRIMReg prim;
	RGBAQReg rgbaq;
	STReg st;
	UVReg uv;
	FOGReg fog;
	PRMODECONTReg prmodecont;
	TEXCLUTReg texclut;
	TEXAReg texa;
	FOGCOLReg fogcol;
	DIMXReg dimx;
	DTHEReg dthe;
	COLCLAMPReg colclamp;
	PABEReg pabe;
	BITBLTBUFReg bitbltbuf;
	TRXPOSReg trxpos;
	TRXREGReg trxreg;
	TRXDIRReg trxdir;
	SCANMSKReg scanmsk;
	/* (XYZ and XYZF are consumed inline in the vertex kick) */
	float internal_q;
	uint32_t cached_cbp[2];
} RegisterState;

typedef struct GIFPath
{
	GIFTagBits tag;
	uint32_t reg;
	uint32_t loop;
} GIFPath;

/* The privileged registers as the EE maps them: one each 16 bytes */
#define PGS_PRIV_SLOT(type, name) \
	type name; \
	uint8_t name##_slot_[16 - sizeof(type)]

typedef struct PrivRegisterState
{
	union
	{
		struct
		{
			PGS_PRIV_SLOT(PMODEBits, pmode);
			PGS_PRIV_SLOT(SMODE1Bits, smode1);
			PGS_PRIV_SLOT(SMODE2Bits, smode2);
			PGS_PRIV_SLOT(DummyBits, srfsh);
			PGS_PRIV_SLOT(DummyBits, synch1);
			PGS_PRIV_SLOT(DummyBits, synch2);
			PGS_PRIV_SLOT(SYNCVBits, syncv);
			PGS_PRIV_SLOT(DISPFBBits, dispfb1);
			PGS_PRIV_SLOT(DISPLAYBits, display1);
			PGS_PRIV_SLOT(DISPFBBits, dispfb2);
			PGS_PRIV_SLOT(DISPLAYBits, display2);
			PGS_PRIV_SLOT(EXTBUFBits, extbuf);
			PGS_PRIV_SLOT(EXTDATABits, extdata);
			PGS_PRIV_SLOT(EXTWRITEBits, extwrite);
			PGS_PRIV_SLOT(BGCOLORBits, bgcolor);
		};
		uint64_t qwords_lo[0x200];
	};

	union
	{
		struct
		{
			PGS_PRIV_SLOT(CSRBits, csr);
			PGS_PRIV_SLOT(IMRBits, imr);
			uint64_t pad0_[4];
			PGS_PRIV_SLOT(BUSDIRBits, busdir);
			uint64_t pad1_[6];
			PGS_PRIV_SLOT(SIGLBLIDBits, siglblid);
		};
		uint64_t qwords_hi[0x200];
	};
} PrivRegisterState;

/* --- what the caller sets ------------------------------------------------------ */

typedef struct pgs_gs_options
{
	uint32_t super_sampling; /* 1, 2, 4, 8, 16 or 32 samples */
	uint32_t vram_size; /* 4 MiB, generally not touched */
	uint32_t field_display_width;
	uint32_t field_display_mode;
	int dynamic_super_sampling; /* the rate can change in flight */
	int ordered_super_sampling; /* the ordered grid: aids debugging */
	int super_sampled_textures;
	int temporal_upscaler; /* the frontend may have one (pgs_gs_set_upscaler) */
	int variants_on_demand; /* D3D12 (pgs_renderer_options) */
	/* Compute pipelines a device recorded before, built ahead of every
	 * other variant, and the graphics ones, whose render passes are made
	 * again during init; read during init only. */
	const granite_compute_pipeline_record *prebuild;
	unsigned num_prebuild;
	const granite_graphics_pipeline_record *prebuild_graphics;
	unsigned num_prebuild_graphics;
} pgs_gs_options;

/* Pragmatic hacks which may or may not be useful. Not accurate. */
typedef struct pgs_gs_hacks
{
	/* LOD0 read always. Can break games which leave LOD0 empty; can keep
	 * texture detail when up-scaling. */
	int disable_mipmaps;
	/* FIFO readbacks that need a sync read zeroes instead: wrong results,
	 * for low-power devices or to triage performance. */
	int unsynced_readbacks;
	/* A scaled blit to the scanout buffer at the end of a frame (512x448
	 * to 640x448, or to a dithered 16-bit buffer) replaced with the
	 * blit's source texture. Better image quality; not accurate. */
	int backbuffer_promotion;
	/* Render passes of extreme overlapping blending (fog) drawn without
	 * super-sampling. */
	int allow_blend_demote;
} pgs_gs_hacks;

/* --- the GS's own state ---------------------------------------------------------- */

enum
{
	PGS_DIRTY_FB_BIT = 1 << 0,
	PGS_DIRTY_TEX_BIT = 1 << 1,
	PGS_DIRTY_STATE_BIT = 1 << 2,
	PGS_DIRTY_PRIM_TEMPLATE_BIT = 1 << 3,
	PGS_DIRTY_FEEDBACK_BIT = 1 << 4,
	PGS_DIRTY_DEGENERATE_BIT = 1 << 5,
	PGS_DIRTY_SCISSOR_BIT = 1 << 6,
	PGS_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT = 1 << 7,
	PGS_DIRTY_ALL_BITS = 0xff
};

/* A frame buffer whose last blit's source stands in for it at scanout */
typedef struct pgs_promoted_backbuffer
{
	uint32_t fbp;
	granite_image_handle *img;
	/* The last copy out of use (a transfer into the frame buffer, or a
	 * pass about to make the next), made into again by the next that fits */
	granite_image_handle *kept;
} pgs_promoted_backbuffer;

#define PGS_GS_PROMOTED_BACKBUFFERS 4u

/* An instance of a render pass: one FRAME and ZBUF it draws to, so a
 * FRAME change that only moves the viewport keeps the pass going */
typedef struct pgs_gs_instance
{
	ivec4 bb;
	FRAMEReg frame;
	ZBUFReg zbuf;
	uint32_t color_write_mask;
	uint8_t z_sensitive;
	uint8_t z_write;
	uint8_t z_feedback;
	uint8_t has_channel_shuffle;
	uint32_t fb_page_width_log2;
	uint32_t fb_page_height_log2;
	uint32_t z_page_width_log2;
	uint32_t z_page_height_log2;
} pgs_gs_instance;

/* What a texture of the render pass reads: its TEX0 and the CLAMP it is
 * sampled with */
typedef struct pgs_gs_texture_source
{
	TEX0Bits tex0;
	CLAMPBits clamp;
} pgs_gs_texture_source;

/* (flat map entries: the key first) */
typedef struct pgs_gs_state_vector_index
{
	uint64_t key;
	uint32_t index;
	uint32_t pad;
} pgs_gs_state_vector_index;

typedef struct pgs_gs_texture_index
{
	uint64_t key;
	uint64_t valid_at_texflush;
	uint32_t index;
	uint8_t long_term;
	uint8_t valid;
	uint8_t pad[2];
} pgs_gs_texture_index;

/* (a pass's textures and state vectors: room past the flush limits for
 * the pieces one kick may append) */
#define PGS_GS_PASS_SLACK 64u

typedef struct pgs_gs_render_pass
{
	VertexPosition *positions;
	VertexAttribute *attributes;
	PrimitiveAttribute *prim;
	uint32_t primitive_count;

	StateVector *state_vectors;
	uint32_t num_state_vectors;
	granite_image_handle **held_images; /* a reference each */
	pgs_texture_info *tex_infos;
	pgs_gs_texture_source *tex_sources;
	uint32_t num_textures; /* of held_images, tex_infos and tex_sources */

	int tex_infos_has_super_samples;

	uint32_t clut_instance;
	uint32_t latest_clut_instance;

	granite_flat_map state_vector_map; /* pgs_gs_state_vector_index */
	granite_flat_map texture_map; /* pgs_gs_texture_index */

	uint32_t pending_palette_updates;
	/* The first of the two lines of the last palette forwarded from the
	 * lines that drew it, or UINT32_MAX. */
	uint32_t forwarded_palette_lines;

	/* the palettes uploaded, newest last (pgs_palette_memo.c) */
	pgs_palette_memo memoized_palettes;

	pgs_gs_instance instances[PGS_MAX_RENDER_PASS_INSTANCES];
	uint32_t num_instances;
	uint32_t current_instance;

	int last_triangle_is_parallelogram_candidate;
	int is_color_feedback;
	int is_depth_feedback;
	int is_awkward_color_feedback;
	int is_potential_feedback;
	int is_potential_channel_shuffle;
	int current_primitive_is_channel_shuffle;

	/* For potential feedback: the crude UV box against the frame buffer
	 * (pgs_feedback.h) */
	pgs_potential_feedback potential_feedback;

	pgs_render_pass_feedback feedback_mode;
	int has_aa1;
	int has_scanmsk;
	int has_hazardous_short_term_texture_caching;
	int has_optimized_short_term_texture_caching;
	int field_aware_rendering;

	pgs_prim_order last_triangle_parallelogram_order;

	uint32_t feedback_psm;
	uint32_t feedback_cpsm;

	uint32_t label_key; /* for debug */

	int32_t ofx;
	int32_t ofy;

	ivec2 scissor_lo;
	ivec2 scissor_hi;
	int scissor_hi_x_fb;
	int can_fb_wraparound;
} pgs_gs_render_pass;

/* A transfer in flight */
typedef struct pgs_gs_transfer
{
	/* the packets gathered until the transfer is whole (room for all of
	 * local memory's made at init) */
	uint64_t *payload;
	size_t payload_qwords;
	size_t payload_capacity;
	/* A transfer whose data came in one packet is flushed from the packet
	 * itself, not from a copy of it above. */
	const uint64_t *direct;
	size_t direct_qwords;
	/* Else in the renderer's upload ring, the copies' source, when it has
	 * room for the transfer: the payload above is not used. */
	uint64_t *ring;
	uint32_t ring_qwords;
	int host_to_local_active;
	uint32_t required_qwords;
	uint32_t last_flushed_qwords;
	pgs_copy_descriptor copy;
	/* (room for local memory's whole size, the most a readback reads:
	 * pgs_transfer_readback_bytes; allocated at init) */
	uint8_t *fifo_readback;
	uint32_t fifo_readback_128b_offset;
	uint32_t fifo_readback_128b_size;
	/* The bytes of a local-to-host transfer, read from local memory when
	 * the FIFO is first read: straight into the reader's buffer when it
	 * takes them all at once, into fifo_readback otherwise. */
	uint32_t fifo_readback_bytes;
	int fifo_readback_pending;
} pgs_gs_transfer;

typedef struct pgs_gs_tracker_texture
{
	pgs_page_rect page_rects[7];
	pgs_texture_rect rect;
	pgs_texture_level levels[7];
} pgs_gs_tracker_texture;

typedef struct pgs_gs_state_tracker
{
	struct
	{
		uint32_t state, tex, tex2;
	} prim_template;

	/* The per-primitive record with everything a state change decides
	 * already in place; a kick copies it and fills in the bits that
	 * belong to the primitive itself. Rebuilt with prim_template, so
	 * every register it reads must dirty PGS_DIRTY_PRIM_TEMPLATE_BIT:
	 * FRAME, ALPHA, TEST and FOGCOL for both contexts, and PRIM when it
	 * switches context. */
	PrimitiveAttribute prim_attr_base;
	uint32_t dirty_flags;
	int degenerate_draw;

	StateVector last_state_vector;
	uint32_t last_state_index;
	pgs_texture_descriptor last_texture_descriptor;
	uint32_t last_texture_index;
	uint64_t last_texture_index_valid_at_texflush;
	uint64_t texflush_counter;
	int texflush_counter_pending;

	pgs_gs_tracker_texture tex;

	uint32_t last_transfer_dbp;
	uint32_t last_cpu_compatible_cache_tbp0;
	uint32_t max_copy_cache_hazard_counter;
	uint32_t current_copy_cache_hazard_counter;

	uint32_t has_complex_scanmsk_timeout;
} pgs_gs_state_tracker;

/* A sliding window of at most three vertices. Strips move the window by
 * one on every kick, so the window is addressed through a rolling head
 * and the entries that stay live are never copied. One slot spare keeps
 * the wrap a mask rather than a compare. */
#define PGS_GS_VERTEX_QUEUE 4u
#define PGS_GS_VQ_SLOT(gs, i) (((gs)->vertex_queue.head + (i)) & (PGS_GS_VERTEX_QUEUE - 1u))

struct pgs_gs;
typedef void (*pgs_gs_reg_handler)(struct pgs_gs *gs, uint64_t payload);
typedef void (*pgs_gs_packed_handler)(struct pgs_gs *gs, const void *words);
typedef void (*pgs_gs_draw_handler)(struct pgs_gs *gs, int adc);
typedef void (*pgs_gs_loop_handler)(struct pgs_gs *gs, const void *words, uint32_t loops);

typedef struct pgs_gs
{
	/* (the page tracker, let go after the renderer: pgs_page_tracker.c) */
	pgs_page_tracker tracker;
	pgs_renderer renderer;

	uint32_t vram_size;
	uint32_t field_display_width;
	int field_full_overlay;
	uint32_t field_display_mode;
	rr5_render_cache *field_context_cache;
	ContextState *field_context_views; /* [2] */
	uint64_t field_colour_epoch[2];
	uint64_t field_mirror_epoch[2];
	uint64_t field_depth_epoch;
	uint64_t field_native_depth_epoch;
	int field_depth_spilled;

	pgs_gs_hacks hacks;

	uint32_t *sync_host_vram_blocks;
	size_t num_sync_host_vram_blocks;
	uint32_t *sync_vram_host_pages;
	size_t num_sync_vram_host_pages;

	pgs_gs_transfer transfer_state;

	RegisterState registers;
	PrivRegisterState priv_registers;

	pgs_gs_render_pass render_pass;

	pgs_gs_reg_handler ad_handlers[128];
	pgs_gs_reg_handler reglist_handlers[16];
	pgs_gs_packed_handler packed_handlers[16];
	pgs_gs_draw_handler draw_handler;
	/* What is drawn, for a frontend's temporal upscaler (pgs_upscaler.h),
	 * and the handler its own stands before; NULL: none */
	struct pgs_upscaler *upscaler;
	pgs_gs_draw_handler upscaler_draw_handler;
	int32_t field_jitter[2]; /* in the derived raster's coordinates */
	int upscaler_lod_bias; /* 1/16 levels (pgs_upscaler_lod) */
	/* one per GIF path */
	pgs_gs_loop_handler optimized_draw_handler[4];

	pgs_gs_state_tracker state_tracker;

	struct
	{
		VertexPosition pos[PGS_GS_VERTEX_QUEUE];
		VertexAttribute attr[PGS_GS_VERTEX_QUEUE];
		unsigned count;
		unsigned head;
	} vertex_queue;

	GIFPath paths[4];

	uint32_t sampling_rate_x_log2;
	uint32_t sampling_rate_y_log2;
	int super_sampled_textures;
	/* Super-sampled textures read per sample only where a sprite copies
	 * texel for pixel; the rest read single-sampled. On whenever super
	 * sampling is and the full per-sample textures are not. */
	int super_sampled_copies;

	pgs_promoted_backbuffer promoted_backbuffers[PGS_GS_PROMOTED_BACKBUFFERS];
	uint32_t num_promoted_backbuffers;
} pgs_gs;

/* --- the API ----------------------------------------------------------------------- */

/* @gs made (0: a thread or an eventcount could not be had) and let go */
int pgs_gs_create(pgs_gs *gs);
void pgs_gs_destroy(pgs_gs *gs);
int pgs_gs_init(pgs_gs *gs, granite_device *device, const pgs_gs_options *options);
void pgs_gs_reset_context_state(pgs_gs *gs);
/* Stops the threads that build pipelines ahead and joins them. */
void pgs_gs_stop_compilation_tasks(pgs_gs *gs);

/* While frames are drawn, before the rate is set: 1 once its pipelines are
 * built. 0: they are being built; draw on at the rate set, ask again.
 * @loading, before the first frame: waits for them. */
int pgs_gs_prepare_super_sampling_rate(pgs_gs *gs, uint32_t super_sampling, int ordered_grid, int loading);
void pgs_gs_set_super_sampling_rate(pgs_gs *gs, uint32_t super_sampling, int ordered_grid,
	int super_sampled_textures);
void pgs_gs_set_hacks(pgs_gs *gs, const pgs_gs_hacks *hacks);

/* GIF payload format, @size in bytes */
void pgs_gs_gif_transfer(pgs_gs *gs, uint32_t path, const void *data, size_t size);

/* Register state tickled by hand, with any work the write does */
void pgs_gs_write_register(pgs_gs *gs, RegisterAddr addr, uint64_t payload);

void *pgs_gs_map_vram_write(pgs_gs *gs, size_t offset, size_t size);
void pgs_gs_end_vram_write(pgs_gs *gs, size_t offset, size_t size);
const void *pgs_gs_map_vram_read(pgs_gs *gs, size_t offset, size_t size);

void pgs_gs_flush(pgs_gs *gs);
void pgs_gs_clobber_register_state(pgs_gs *gs);

/* The scanout of the privileged registers as they are: the image a
 * reference of the caller's */
pgs_scanout_result pgs_gs_vsync(pgs_gs *gs, const pgs_vsync_info *info);

void pgs_gs_read_transfer_fifo(pgs_gs *gs, void *data, uint32_t num_128b_words);

/* --- between the GS's units ------------------------------------------------------- */

void pgs_gs_setup_handlers(pgs_gs *gs);
void pgs_gs_update_draw_handler(pgs_gs *gs);
void pgs_gs_drawing_kick_upscaler(pgs_gs *gs, int adc);
/* What is drawn from here on is told to @upscaler and jittered as it
 * says (NULL: neither), its textures' LOD moved by @lod_bias (1/16
 * levels); the caller's, set between frames. */
void pgs_gs_set_upscaler(pgs_gs *gs, struct pgs_upscaler *upscaler, int lod_bias);
void pgs_gs_update_optimized_gif_handler(pgs_gs *gs, uint32_t path);
void pgs_gs_reset_vertex_queue(pgs_gs *gs);
void pgs_gs_init_transfer(pgs_gs *gs);
void pgs_gs_flush_pending_transfer(pgs_gs *gs, int keep_alive);
/* A host-to-local transfer in flight across a savestate: where it has got
 * to (what has come written to local memory first), and the transfer put
 * back in flight from a loaded state's position, registers and memory. */
void pgs_gs_transfer_state_position(pgs_gs *gs, uint32_t *x, uint32_t *y);
void pgs_gs_transfer_state_resume(pgs_gs *gs, uint32_t x, uint32_t y);
void pgs_gs_transfer_append(pgs_gs *gs, const uint64_t *payload, size_t count);
size_t pgs_gs_transfer_payload_qwords(const pgs_gs *gs);
void pgs_gs_handle_clut_upload(pgs_gs *gs, uint32_t ctx);
void pgs_gs_mark_texture_state_dirty(pgs_gs *gs);
void pgs_gs_restore_rr5_wrapped_depth(pgs_gs *gs);
void pgs_gs_prepare_rr5_native_depth(pgs_gs *gs, unsigned force);
void pgs_gs_invalidate_promoted_backbuffer(pgs_gs *gs, uint32_t fbp);
void pgs_gs_promote_render_pass_to_backbuffer(pgs_gs *gs, const pgs_render_pass *rp);
void pgs_gs_invalidate_texture_hash(pgs_gs *gs, granite_hash hash, int clut);
void pgs_gs_forget_short_term_textures(pgs_gs *gs);

/* The drawing kick (pgs_gs_draw.c) */
void pgs_gs_vertex_kick_xyz(pgs_gs *gs, uint32_t lo, uint32_t hi);
void pgs_gs_vertex_kick_xyzf(pgs_gs *gs, uint32_t lo, uint32_t hi, uint32_t packed_z, int packed_ftoi4);
void pgs_gs_drawing_kick(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_point(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_line_list(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_line_strip(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_triangle_list(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_triangle_strip(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_triangle_fan(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_sprite(pgs_gs *gs, int adc);
void pgs_gs_drawing_kick_invalid(pgs_gs *gs, int adc);
void pgs_gs_post_draw_kick_handler(pgs_gs *gs);

/* The context a draw renders with: the register file's, or its derived
 * view for the field display (patch_manager/ridge_racer_v) */
static INLINE ContextState *pgs_gs_rendering_context(pgs_gs *gs, uint32_t index)
{
	if (!gs->field_context_cache)
		return &gs->registers.ctx[index];
	return (ContextState *)rr5_render_cache_view(gs->field_context_cache, &gs->registers.ctx[index], index);
}

/* (a dirty flag read and cleared) */
static INLINE int pgs_gs_get_and_clear_dirty_flag(pgs_gs *gs, uint32_t flags)
{
	const int ret = (gs->state_tracker.dirty_flags & flags) != 0;
	if (ret)
		gs->state_tracker.dirty_flags &= ~flags;
	return ret;
}

static INLINE void pgs_gs_update_internal_register(pgs_gs *gs, uint64_t *reg, uint64_t value, uint32_t flags)
{
	if (*reg != value)
	{
		*reg = value;
		gs->state_tracker.dirty_flags |= flags;
	}
}

#ifdef __cplusplus
}
}
#endif

#endif
