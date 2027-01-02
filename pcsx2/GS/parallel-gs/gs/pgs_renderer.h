/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The renderer (pgs_renderer.c, pgs_renderer_build.c,
 * pgs_renderer_scanout.c): what the GS
 * interface hands its uploads, copies, render passes and readbacks to,
 * and what turns the CRTC's registers into the picture. It records into
 * the device's command buffers, submits them with a timeline the
 * interface waits on, and builds pipelines ahead on threads of its own.
 * MSVC C89. */

#ifndef PGS_RENDERER_H_
#define PGS_RENDERER_H_

#include <stddef.h>
#include <stdint.h>
#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include "../Granite/vulkan/device.h"
#include "../Granite/vulkan/granite_limits.h"
#include "shaders/data_structures.h"
#include "shaders/slangmosh.h"
#include "pgs_util.h"
#include "pgs_page_tracker.h"
#include "pgs_scanout_images.h"
#include "pgs_upload_ring.h"
#include "pgs_scratch_pool.h"
#include "pgs_render_pass.h"
#include "pgs_dispatch.h"
#include "pgs_bind.h"
#include "pgs_scratch.h"
#include "pgs_upload_queue.h"
#include "pgs_image_slab.h"
#include "pgs_copy.h"
#include "pgs_palette_memo.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* --- limits ---------------------------------------------------------------- */

#define PGS_MAX_PRIMITIVES_PER_FLUSH (64u * 1024u)
#define PGS_MAX_STATE_VECTORS ((uint32_t)(GRANITE_MAX_UBO_SIZE / sizeof(StateVector)))
#define PGS_MAX_TEXTURES ((uint32_t)(GRANITE_MAX_UBO_SIZE / sizeof(TexInfo) < GRANITE_NUM_BINDINGS_BINDLESS_VARYING ? \
	GRANITE_MAX_UBO_SIZE / sizeof(TexInfo) : GRANITE_NUM_BINDINGS_BINDLESS_VARYING))
#define PGS_CLUT_INSTANCES 1024u
#define PGS_PAGE_SIZE (8u * 1024u)
/* (no larger unless the texture index has more bits) */
#define PGS_CLUT_SIZE 1024u
/* 64x is possible in theory, on AMD only (a wave of 64), and far too slow */
#define PGS_MAX_SAMPLING_RATE_LOG2 2u

/* --- what the interface hands the renderer ---------------------------------- */

/* The privileged registers the scanout reads, as their 64 bits. */
typedef struct pgs_priv_regs
{
	uint64_t pmode, smode1, smode2, syncv;
	uint64_t dispfb1, display1, dispfb2, display2;
	uint64_t extbuf, extdata, extwrite, bgcolor;
} pgs_priv_regs;

/* A field of a register (a run of @bits from bit @shift) */
#define PGS_REG_FIELD(reg, shift, bits) ((uint32_t)(((reg) >> (shift)) & ((1ull << (bits)) - 1u)))

/* What the frontend asks of a vsync (pgs_gs_vsync's). */
/* What a temporal upscaler is told of a picture, an image of its size
 * each: how far each pixel's surface moved since the picture before, in
 * pixels, its depth (1 near), and where it is translucent */
enum
{
	PGS_UPSCALER_MOTION = 0,
	PGS_UPSCALER_DEPTH,
	PGS_UPSCALER_MASK,
	PGS_UPSCALER_IMAGES
};

typedef struct pgs_vsync_info
{
	uint32_t phase;
	VkImageLayout dst_layout;
	VkPipelineStageFlags2 dst_stage;
	VkAccessFlags2 dst_access;
	int force_progressive;
	int overscan;
	int anti_blur;
	int crtc_offsets;
	int fields_shown_whole;
	int adapt_to_internal_horizontal_resolution;
	int raw_circuit_scanout;
	pgs_image_spares *recycle;
	uint32_t high_resolution_scanout;
	int high_res_scanout_filtered;
	int high_res_scanout_full_field;
	int skip_deinterlace;
	uint32_t deinterlace;
	/* The frontend's temporal upscaler takes the picture: what was drawn
	 * (pgs_upscaler.h), NULL otherwise, and spare images for each of what
	 * it is told */
	struct pgs_upscaler *upscaler;
	pgs_image_spares *upscaler_recycle[PGS_UPSCALER_IMAGES];
} pgs_vsync_info;

/* A vsync's picture: @image a reference of the caller's (NULL for none),
 * its size in the single-sampled domain, the mode's (for the aspect
 * ratio), the scanout upsample used (log2), whether it was interlaced
 * (and which field), progressive over composite ("240p"), and the pixel
 * clock. */
typedef struct pgs_scanout_result
{
	granite_image_handle *image;
	uint32_t internal_width;
	uint32_t internal_height;
	uint32_t mode_width;
	uint32_t mode_height;
	uint32_t high_resolution_scanout;
	int interlaced;
	int double_strike;
	uint32_t interlace_phase;
	float sampling_rate_mhz;
	/* For a temporal upscaler, references of the caller's: NULL where
	 * what the picture shows is not known, and the mask where nothing is
	 * translucent. The jitter the picture was drawn with is in pixels. */
	granite_image_handle *upscaler_images[PGS_UPSCALER_IMAGES];
	float upscaler_jitter_x, upscaler_jitter_y;
	int upscaler_reset;
} pgs_scanout_result;

/* A texture to cache: its registers as their bits, the palette bank, the
 * samples, and its rect (implied by the registers). */
typedef struct pgs_texture_descriptor
{
	uint64_t tex0, tex1, miptbp1_3, miptbp4_6, texa, clamp;
	uint32_t palette_bank;
	uint32_t samples;
	uint32_t latest_palette_bank; /* (debug: the CLUT memoization) */
	granite_hash hash;            /* (debug) */
	pgs_texture_rect rect;
} pgs_texture_descriptor;

/* pgs_gs_options' (pgs_gs.h): the sample grid (1 to 32 samples), VRAM,
 * the field display, and the pipelines recorded before. */
typedef struct pgs_renderer_options
{
	uint32_t super_sampling;
	uint32_t vram_size;
	uint32_t field_display_width;
	int dynamic_super_sampling;
	int temporal_upscaler; /* the frontend may have one: its motion pass made ready */
	/* the variants that are not plain are built as a draw asks for them, not
	 * all of them ahead (D3D12, which makes each from a template) */
	int variants_on_demand;
	const granite_compute_pipeline_record *prebuild;
	unsigned num_prebuild;
	const granite_graphics_pipeline_record *prebuild_graphics;
	unsigned num_prebuild_graphics;
} pgs_renderer_options;

/* --- the renderer's state ---------------------------------------------------- */

#define PGS_MAX_SUBMIT_FENCES 64u
#define PGS_EXHAUSTED_POOLS 16u
#define PGS_SPARE_POOLS 3u
#define PGS_VARIANT_JOBS 32u
#define PGS_VARIANT_REFUSED_WORDS 2048u
#define PGS_VARIANT_REFUSED_WORD(hash) ((uint32_t)((hash) >> 5) % PGS_VARIANT_REFUSED_WORDS)
#define PGS_VARIANT_REFUSED_BIT(hash) (1u << ((uint32_t)(hash) & 31u))
#define PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH 1023u
#define PGS_RECYCLED_IMAGE_BUCKET_ROOM (PGS_IMAGE_SLAB_SLOTS / PGS_IMAGE_SLAB_BUCKETS)

typedef struct pgs_flush_stats
{
	VkDeviceSize allocated_scratch_memory;
	VkDeviceSize allocated_image_memory;
	uint32_t num_primitives;
	uint32_t num_render_passes;
	uint32_t num_palette_updates;
	uint32_t num_copies;
	uint32_t num_copy_threads;
} pgs_flush_stats;

/* A range of a buffer, its reference held */
typedef struct pgs_scratch_ref
{
	granite_buffer_handle *buffer;
	VkDeviceSize offset;
	VkDeviceSize size;
} pgs_scratch_ref;

/* A copy queued: its descriptor, where its payload is (a reference held
 * on the buffer), and the payload byte that starts at (pgs_host_copy.h). */
typedef struct pgs_pending_copy
{
	pgs_copy_descriptor copy;
	uint8_t *host;
	granite_buffer_handle *buffer;
	VkDeviceSize offset;
	VkDeviceSize padded_size;
	size_t host_base;
} pgs_pending_copy;

typedef struct pgs_recycled_image
{
	uint32_t width, height, levels, layers;
	granite_image_handle *image; /* a reference held */
} pgs_recycled_image;

typedef struct pgs_variant_built
{
	granite_program *program;
	granite_hash hash;
	granite_pipeline pipeline;
} pgs_variant_built;

struct pgs_renderer;

/* A thread building pipelines ahead, and the flag it releases last. */
typedef struct pgs_compilation_task
{
	struct pgs_renderer *renderer;
	sthread_t *thread;
	retro_atomic_int_t done;
	unsigned builder;
	size_t num_small;
	granite_pipeline_compile *dealt;
	size_t num_dealt;
	int joined;
} pgs_compilation_task;

/* A pipeline every frame at a sampling rate draws with. */
typedef struct pgs_rate_pipeline
{
	uint32_t rate;
	const granite_program *program;
	granite_hash hash;
} pgs_rate_pipeline;

typedef struct pgs_exhausted_pool
{
	granite_bindless_pool *pool;
	uint64_t timeline;
} pgs_exhausted_pool;

typedef struct pgs_renderer
{
	pgs_page_tracker *tracker;
	granite_device *device;
	granite_cmdbuf *direct_cmd, *async_transfer_cmd, *triangle_setup_cmd, *clear_cmd, *heuristic_cmd, *binning_cmd;
	uint32_t vram_size;
	uint32_t field_display_width;
	uint32_t next_clut_instance;
	uint32_t base_clut_instance;

	/* The timeline: a timeline semaphore, or without them a fence a value
	 * (PGS_MAX_SUBMIT_FENCES of them, reused once the value that many on
	 * is waited for), waited on by a thread of its own. The last value
	 * submitted (UINT64_MAX: stop) and the last seen signalled, each
	 * published with a release and an eventcount notify. */
	granite_semaphore timeline;
	VkFence submit_fences[PGS_MAX_SUBMIT_FENCES];
	sthread_t *timeline_thread;
	retro_atomic_64_t last_submitted_timeline;
	retro_atomic_64_t timeline_value;
	retro_eventcount_t submitted_event;
	retro_eventcount_t signalled_event;

	int last_clut_update_is_read;
	int field_aware_super_sampling;
	int super_sampled_copies_only;

	/* queued until flushed */
	pgs_palette_upload *palette_uploads;
	size_t num_palette_uploads, palette_uploads_capacity;
	uint64_t *qword_clears;
	size_t num_qword_clears, qword_clears_capacity;
	/* (without buffer device address: fills, each buffer's reference held) */
	pgs_qword_fill *qword_fills;
	size_t num_qword_fills, qword_fills_capacity;

	/* the device's features, and the programs they choose */
	int use_bda, has_8bit, has_indexing, has_16bit;
	granite_program *vram_copy_program;
	granite_program *ubershader_program;
	granite_image_handle *blank_texture; /* (without indexing: the unused bindings) */
	granite_program *upload_programs[2];
	granite_program *binning_program, *triangle_setup_program, *single_sample_program, *clut_write_program;
	granite_program *rr5_mirror_program;
	granite_buffer_handle *rr5_depth_spill;

	/* The upload ring: a host-cached buffer and its rooms (pgs_upload_ring.c) */
	granite_buffer_handle *upload_ring_buffer;
	uint8_t *upload_ring_host;
	pgs_upload_ring upload_ring;
	/* scratch buffers filled and set aside (pgs_scratch_pool.c) */
	pgs_scratch_pool retired_scratch;
	pgs_scratch_pool retired_attribute_scratch;
	VkDeviceSize attribute_scratch_size;

	/* (pgs_upload_queue.c) */
	pgs_upload_queue texture_uploads;
	pgs_texture_analysis *texture_analysis; /* PGS_MAX_TEXTURES of room */
	size_t num_texture_analysis;
	/* sampler feedback; without buffer device addresses, the ranges of the
	 * two buffers this pass's analyses are in (a reference each) */
	granite_program *sampler_feedback_program;
	pgs_buffer_range analysis_dispatches, analysis_lists;

	struct
	{
		granite_buffer_handle *clut, *gpu, *cpu, *vram_copy_atomics, *vram_copy_payloads;
		/* (@indirect: what is dispatched from, pgs_bind.h) */
		pgs_scratch_arena device_scratch, indirect_scratch, rebar_scratch;
		VkDeviceSize ssbo_alignment;
		granite_buffer_handle *fixed_rcp_lut;
		struct granite_buffer_view fixed_rcp_lut_view;
		granite_buffer_handle *float_rcp_lut;
		struct granite_buffer_view float_rcp_lut_view;
		granite_image_handle *phase_lut;
		/* the attribute buffers: zero-copy on UMA, one copy on a dGPU */
		pgs_attribute_scratch pos_scratch, attr_scratch, prim_scratch;
		VertexPosition *pos;
		VertexAttribute *attr;
		PrimitiveAttribute *prim;
	} buffers;

	pgs_scratch_ref indirect_single_sample_heuristic;
	pgs_scratch_ref work_list_single_sample;
	pgs_scratch_ref work_list_super_sample;

	/* The bindless pools: the one in use, those used up (oldest first,
	 * each back once the GPU is past its value), and spares made at init. */
	granite_bindless_pool *bindless_allocator;
	pgs_exhausted_pool exhausted_pools[PGS_EXHAUSTED_POOLS];
	unsigned exhausted_first, exhausted_count;
	granite_bindless_pool *spare_pools[PGS_SPARE_POOLS];
	unsigned num_spare_pools;
	granite_semaphore descriptor_timeline;
	uint64_t next_descriptor_timeline_signal;

	/* the CRTC circuit images, kept from one vsync to the next */
	granite_image_handle *scanout_circuits[2];

	int bound_texture_has_array;
	uint32_t bindless_base; /* where this pass's textures start in the set */

	pgs_pending_copy *pending_copies; /* PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH + 1 */
	size_t num_pending_copies;

	pgs_flush_stats stats;

	/* the last fields the deinterlacer reads (pgs_scanout_images.c) */
	pgs_field_ring vsync_fields;

	pgs_shaders shaders;
	granite_program *blit_quad, *sample_quad[2], *weave_quad;
	/* a circuit in PSGPU24, PS1 mode's movie format (sample_circuit_gpu24.frag) */
	granite_program *sample_quad_gpu24;
	granite_program *upscaler_programs[2]; /* (none: no temporal upscaler, or not on this device) */

	/* building ahead: the rate built for (x | y << 4), the threads, the
	 * small passes taken one at a time by whichever gets there first */
	uint32_t prebuilt_sampling_rate;
	retro_atomic_int_t compilation_tasks_active;
	int handoff_open;
	pgs_compilation_task *compilation_tasks;
	size_t num_compilation_tasks;
	retro_atomic_size_t small_built;
	retro_eventcount_t small_built_event;
	granite_pipeline_compile *small_compile_tasks;
	size_t num_small_compile_tasks;
	retro_atomic_size_t small_compile_next;
	/* what a rate is ready with (pgs_renderer_prepare_sampling_rate) */
	pgs_rate_pipeline *rate_pipelines;
	size_t num_rate_pipelines, rate_pipelines_capacity;

	/* The variant builder: a shading dispatch (or a copy) whose variant
	 * is not built draws with the dynamic one while a thread builds it;
	 * room for PGS_VARIANT_JOBS asked, made at init. */
	granite_program *ubershader_dynamic;
	retro_spsc_t variant_jobs;    /* frame -> builder: granite_pipeline_compile */
	retro_spsc_t variant_results; /* builder -> frame: pgs_variant_built */
	retro_eventcount_t variant_wake;
	retro_atomic_int_t variant_stop;
	sthread_t *variant_thread;
	int variant_running;
	granite_hash variant_pending[PGS_VARIANT_JOBS];
	unsigned variant_in_flight;
	/* Variants that did not build (on D3D12 ones with neither a module in
	 * the shader bank nor a template), a bit each by hash: not asked for again, and drawn with the
	 * dynamic ubershader. One that shares a bit with another draws the same
	 * picture that way. */
	uint32_t variant_refused[PGS_VARIANT_REFUSED_WORDS];
	int test_dynamic; /* LRPS2_TEST_PGS_DYNAMIC */
	int variants_on_demand; /* pgs_renderer_options */
	uint64_t dynamic_dispatches, dynamic_copies, variants_asked;

	/* images taken back, then kept by shape for reuse (pgs_image_slab.h) */
	granite_image_handle **recycled_image_handles; /* PGS_MAX_TEXTURES of room made */
	size_t num_recycled_image_handles, recycled_image_capacity;
	pgs_recycled_image *recycled_image_pool; /* PGS_IMAGE_SLAB_SLOTS */
	struct pgs_image_slab_index *image_slab_index;
	VkDeviceSize total_image_slab_size, max_image_slab_size;
	VkDeviceSize max_allocated_image_memory_per_flush, image_slab_high_water_mark;

	uint32_t *vram_copy_write_pages, *sync_vram_shadow_pages;
	size_t num_page_words;
} pgs_renderer;

/* Granite's images to pgs_scanout_images.c: each pointer one reference */
extern const pgs_image_ops granite_image_ops;

/* --- the interface's calls --------------------------------------------------- */

/* Made with its waiter thread; 0 if it could not be. */
int pgs_renderer_create(pgs_renderer *r, pgs_page_tracker *tracker);
void pgs_renderer_destroy(pgs_renderer *r);
int pgs_renderer_init(pgs_renderer *r, granite_device *device, const pgs_renderer_options *options);
/* The threads that build pipelines ahead stopped and joined. */
void pgs_renderer_stop_compilation_tasks(pgs_renderer *r);

void pgs_renderer_reserve_primitive_buffers(pgs_renderer *r, uint32_t num_primitives);
VertexPosition *pgs_renderer_vertex_positions(const pgs_renderer *r);
VertexAttribute *pgs_renderer_vertex_attributes(const pgs_renderer *r);
PrimitiveAttribute *pgs_renderer_primitive_attributes(const pgs_renderer *r);

/* The blocks set in @block_masks copied from the host's VRAM (the masks
 * cleared as they are walked). */
void pgs_renderer_flush_host_vram_copy(pgs_renderer *r, uint32_t *block_masks, size_t num_words);

uint32_t pgs_renderer_update_palette_cache(pgs_renderer *r, const pgs_palette_upload *desc);
void pgs_renderer_mark_clut_read(pgs_renderer *r, uint32_t clut_instance);
void pgs_renderer_rewind_clut_instance(pgs_renderer *r, uint32_t index);

/* A texture to cache, its upload queued (a reference of the caller's). */
granite_image_handle *pgs_renderer_create_cached_texture(pgs_renderer *r, const pgs_texture_descriptor *desc);
/* After create_cached_texture: the upload made from the host's VRAM. */
void pgs_renderer_promote_cached_texture_upload_cpu(pgs_renderer *r, const pgs_page_rect *rect);
void pgs_renderer_commit_cached_texture(pgs_renderer *r, uint32_t tex_info_index, int sampler_feedback);
/* A copy of @rect of @img (a reference of the caller's), made into
 * @previous (the last frame's, a reference given) when it is the same kind
 * of image. */
granite_image_handle *pgs_renderer_copy_cached_texture(pgs_renderer *r, const granite_image_handle *img,
	const VkRect2D *rect, granite_image_handle *previous);
/* @image (a reference given) kept for reuse once the pass is flushed. */
void pgs_renderer_recycle_image(pgs_renderer *r, granite_image_handle *image);
void pgs_renderer_flush_cache_upload(pgs_renderer *r);

/* A host-to-local transfer's room in the upload ring, or NULL; one at a
 * time, ended with upload_ring_end. */
uint8_t *pgs_renderer_upload_ring_begin(pgs_renderer *r, size_t bytes);
void pgs_renderer_upload_ring_end(pgs_renderer *r);
void pgs_renderer_copy_vram(pgs_renderer *r, const pgs_copy_descriptor *desc, const pgs_page_rect *damage_rect);
void pgs_renderer_flush_transfer(pgs_renderer *r);
void pgs_renderer_mark_shadow_page_sync(pgs_renderer *r, uint32_t page_index);

void pgs_renderer_flush_rendering(pgs_renderer *r, const pgs_render_pass *rp);
/* The pages set in @page_masks read back to the host's VRAM. */
void pgs_renderer_flush_readback(pgs_renderer *r, uint32_t *page_masks, size_t num_words);

/* Submitted, and with @value (not 0) the timeline signalled to it. */
void pgs_renderer_flush_submit(pgs_renderer *r, uint64_t value);
void pgs_renderer_wait_timeline(pgs_renderer *r, uint64_t value);
uint64_t pgs_renderer_query_timeline(pgs_renderer *r);

void *pgs_renderer_begin_host_vram_access(pgs_renderer *r);
void pgs_renderer_end_host_write_vram_access(pgs_renderer *r);

pgs_scanout_result pgs_renderer_vsync(pgs_renderer *r, const pgs_priv_regs *priv, const pgs_vsync_info *info,
	uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2, const granite_image_handle *promoted1,
	const granite_image_handle *promoted2);

/* The motion pass for a frontend's temporal upscaler
 * (pgs_renderer_upscaler.c): its programs made (0: not on this device),
 * its pipelines to build ahead (PGS_UPSCALER_IMAGES of them), and the
 * images' formats. */
int pgs_renderer_upscaler_init(pgs_renderer *r, granite_device *device);
void pgs_renderer_upscaler_pipelines(pgs_renderer *r, granite_pipeline_compile *compiles);
VkFormat pgs_renderer_upscaler_format(unsigned image);
/* What was drawn in the @count circuits of @maps, nearest first, into
 * @result's images, recorded into @cmd. */
struct pgs_upscaler_map;
void pgs_renderer_upscaler_pass(pgs_renderer *r, granite_cmdbuf *cmd, const struct pgs_upscaler_map *maps,
	unsigned count, const pgs_vsync_info *info, pgs_scanout_result *result);
/* Room for @size bytes of triangles in the frame's vertex scratch, and
 * how many were written: their offset in it. (The primitive buffers are
 * to be reserved again after.) */
void *pgs_renderer_upscaler_begin(pgs_renderer *r, VkDeviceSize size);
VkDeviceSize pgs_renderer_upscaler_end(pgs_renderer *r, VkDeviceSize size);

void pgs_renderer_invalidate_super_sampling_state(pgs_renderer *r, uint32_t sampling_rate_x_log2,
	uint32_t sampling_rate_y_log2, int copies_only);
/* The pipelines draws at this sampling rate and the native one look up
 * built ahead, the recorded ones of @options first, and with an upscaler
 * those of the rates it may ask for. Waits for the ones every frame
 * draws with: at init only. */
void pgs_renderer_kick_compilation_tasks(pgs_renderer *r, const pgs_renderer_options *options,
	uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2);
/* While frames are drawn: 1 once frames can be drawn at this rate with
 * nothing built or waited for on this thread. 0: not yet, with its
 * pipelines being built; draw on at the rate set and ask again. */
int pgs_renderer_prepare_sampling_rate(pgs_renderer *r, uint32_t sampling_rate_x_log2,
	uint32_t sampling_rate_y_log2);
/* The same before the first frame: waited for. */
void pgs_renderer_wait_sampling_rate(pgs_renderer *r, uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2);
/* The largest sample count (1 to 32) the device can take. */
uint32_t pgs_renderer_max_super_sampling(const pgs_renderer *r);
uint32_t pgs_renderer_max_textures(const pgs_renderer *r);
void pgs_renderer_set_field_aware_super_sampling(pgs_renderer *r, int enable);
void pgs_renderer_materialize_rr5_native_view(pgs_renderer *r, uint32_t source_page, uint32_t destination_page,
	uint32_t width, uint32_t depth_mode);
void pgs_renderer_copy_rr5_wrapped_depth(pgs_renderer *r, unsigned preserve);

/* --- between the renderer's units -------------------------------------------- */

void pgs_renderer_ensure_cmd(pgs_renderer *r, granite_cmdbuf **cmd, unsigned queue);
pgs_dispatch_ctx pgs_renderer_dispatch_ctx(const pgs_renderer *r, granite_cmdbuf *cmd);
int pgs_renderer_can_super_sample(const pgs_renderer *r);
void pgs_renderer_drain_compilation_tasks(pgs_renderer *r);
void pgs_renderer_drain_compilation_tasks_nonblock(pgs_renderer *r);
void pgs_renderer_start_variant_builder(pgs_renderer *r);
void pgs_renderer_stop_variant_builder(pgs_renderer *r);
void pgs_renderer_set_binning_subgroup_config(const pgs_renderer *r, granite_cmdbuf *cmd, uint32_t hier_factor);
int pgs_renderer_variant_missing(void *self, granite_cmdbuf *cmd, int record);
void pgs_renderer_flush_slab_cache(pgs_renderer *r);
/* @image's slot: the kept one when its size is @info's, else one of
 * @recycle's, else a new one. Returns the slot's image (no reference of
 * its own). */
granite_image_handle *pgs_renderer_acquire_scanout_image(pgs_renderer *r, granite_image_handle **slot,
	const struct granite_image_info *info, pgs_image_spares *recycle);
/* (the reference let go, the pointer with it) */
void pgs_release_image(granite_image_handle **image);
void pgs_release_buffer(granite_buffer_handle **buffer);

#ifdef __cplusplus
}
}
#endif

#endif
