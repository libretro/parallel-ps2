/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* A render pass as the renderer records it (was GSRenderer's RenderPass,
 * gs_renderer.hpp): its instances, each drawing into one frame and depth
 * buffer, the primitives, state vectors and textures it draws with, and
 * why it was flushed. The FRAME and ZBUF registers are kept as their 64
 * bits, read through the decoders below. MSVC C89. */

#ifndef PGS_RENDER_PASS_H_
#define PGS_RENDER_PASS_H_

#include <stdint.h>
#include <retro_inline.h>
#include "../Granite/vulkan/vulkan_headers.h"
#include "shaders/data_structures.h"
#include "pgs_page_tracker.h"
#include "../../GSDepthAddress.h"

struct granite_image_handle;

#define PGS_MAX_RENDER_PASS_INSTANCES 8

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* FRAME: FBP 0-8, FBW 16-21, PSM 24-29, FBMSK 32-63.
 * ZBUF: ZBP 0-8, PSM 24-27 (the depth formats' top bits, PSM_MSB, not
 * stored), ZMSK 32. */
#define PGS_ZBUF_PSM_MSB (3u << 4)

static INLINE uint32_t pgs_frame_fbw(uint64_t frame)
{
	return (uint32_t)(frame >> 16) & 63u;
}

static INLINE uint32_t pgs_frame_psm(uint64_t frame)
{
	return (uint32_t)(frame >> 24) & 63u;
}

/* (the page of VRAM of @vram_bytes the buffer starts at) */
static INLINE uint32_t pgs_frame_page(uint64_t frame, uint32_t vram_bytes)
{
	return gs_frame_page_decode((uint32_t)frame, vram_bytes);
}

static INLINE uint32_t pgs_zbuf_psm(uint64_t zbuf)
{
	return (uint32_t)(zbuf >> 24) & 15u;
}

static INLINE uint32_t pgs_zbuf_page(uint64_t zbuf, uint32_t vram_bytes)
{
	return gs_depth_page_decode((uint32_t)zbuf, vram_bytes);
}

typedef struct pgs_fb_descriptor
{
	uint64_t frame; /* FRAME */
	uint64_t zbuf;  /* ZBUF */
} pgs_fb_descriptor;

typedef struct pgs_render_pass_instance
{
	pgs_fb_descriptor fb;
	uint32_t base_x, base_y;
	uint32_t coarse_tiles_width;
	uint32_t coarse_tiles_height;
	uint32_t opaque_fbmask;
	/* 0, 1 or 2 */
	uint32_t sampling_rate_x_log2;
	uint32_t sampling_rate_y_log2;
	uint8_t z_sensitive;
	uint8_t z_write;
	uint8_t channel_shuffle;
} pgs_render_pass_instance;

/* A texture a pass samples: its image and what the shaders read of it. */
typedef struct pgs_texture_info
{
	const struct granite_image_handle *texture_image;
	TexInfo info;
} pgs_texture_info;

/* A pass reading what it draws to (for capture tools) */
typedef enum pgs_render_pass_feedback
{
	PGS_RENDER_PASS_FEEDBACK_NONE = 0,
	PGS_RENDER_PASS_FEEDBACK_COLOR = 1,
	PGS_RENDER_PASS_FEEDBACK_DEPTH = 2
} pgs_render_pass_feedback;

typedef struct pgs_render_pass
{
	pgs_render_pass_instance instances[PGS_MAX_RENDER_PASS_INSTANCES];
	uint32_t num_instances;

	uint32_t coarse_tile_size_log2;
	uint32_t num_primitives;

	const StateVector *states;
	uint32_t num_states;

	const pgs_texture_info *textures;
	uint32_t num_textures;

	uint32_t label_key;

	uint8_t has_aa1;
	uint8_t has_scanmsk;
	uint8_t allow_blend_demote;

	pgs_render_pass_feedback feedback_mode;
	uint32_t feedback_texture_psm;
	uint32_t feedback_texture_cpsm;
	pgs_flush_reason flush_reason;
} pgs_render_pass;

#ifdef __cplusplus
}
}
#endif

#endif
