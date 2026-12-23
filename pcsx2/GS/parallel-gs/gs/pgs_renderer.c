/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The renderer: see pgs_renderer.h. Its pipelines built ahead are in
 * pgs_renderer_build.c, its scanout in pgs_renderer_scanout.c. MSVC C89. */

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/intrinsics.h>
#include "pgs_renderer.h"
#include "pgs_phase_lut.h"
#include "pgs_host_copy.h"
#include "pgs_backbuffer.h"
#include "pgs_clut.h"
#include "../Granite/vulkan/cmdbuf_handles.h"
#include "../Granite/util/logging.h"
#include "../Granite/util/thread_id.h"
#include "../../../../patch_manager/ridge_racer_v/mirror/generated.h"
#include "../../../../patch_manager/ridge_racer_v/render.h"

#ifdef ENABLE_PCSX2_PROFILER
#include "pcsx2/Profiler.h"
#else
#define PROFILE_ZONE_BEGIN(z) 0
#define PROFILE_ZONE_END(z, prev) do { (void)(prev); } while (0)
#endif

#include "shaders/ubershader_dynamic.inc"
#include "shaders/sampler_feedback_nobda.inc"

/* A normal render pass flushes at once past this; 3D games draw 4k to 40k
 * primitives a frame. */
#define PGS_MIN_PRIMITIVES_FOR_FLUSH 4096u
/* back to back small passes: only insane feedback loops get here first */
#define PGS_MIN_RENDER_PASSES_FOR_FLUSH 1024u
/* the scratch allocators spammed this hard yield */
#define PGS_MAX_ALLOCATED_SCRATCH_MEMORY ((VkDeviceSize)100 * 1000 * 1000)
#define PGS_MAX_PENDING_PALETTE_UPLOADS 4096u
#define PGS_MAX_PENDING_COPIES (16u * 1024u)
#define PGS_MAX_PENDING_COPY_THREADS (4u * 1024u * 1024u) /* 22 bits */
#define PGS_RECYCLED_IMAGE_MAX_DIM 4096u

/* Pink-ish: good in RenderDoc's default light theme. */
static const float pgs_label_color[4] = { 1.0f, 0.8f, 0.8f, 1.0f };

static void pgs_insert_label(granite_cmdbuf *cmd, const char *fmt, ...)
{
	char label[256];
	va_list ap;
	if (!cmd->debug_markers)
		return;
	va_start(ap, fmt);
	vsnprintf(label, sizeof(label), fmt, ap);
	va_end(ap);
	granite_cmdbuf_insert_label(cmd, label, pgs_label_color);
}

static void pgs_begin_region(granite_cmdbuf *cmd, const char *fmt, ...)
{
	char label[256];
	va_list ap;
	if (!cmd->debug_markers)
		return;
	va_start(ap, fmt);
	vsnprintf(label, sizeof(label), fmt, ap);
	va_end(ap);
	granite_cmdbuf_begin_region(cmd, label, NULL);
}

void pgs_release_image(granite_image_handle **image)
{
	if (*image)
		granite_image_release(*image);
	*image = NULL;
}

void pgs_release_buffer(granite_buffer_handle **buffer)
{
	if (*buffer)
		granite_buffer_release(*buffer);
	*buffer = NULL;
}

/* (room for @need of @size bytes each, kept; 0 when it cannot be had) */
static int pgs_grow(void **items, size_t *capacity, size_t need, size_t size)
{
	size_t n;
	void *grown;
	if (need <= *capacity)
		return 1;
	n = *capacity ? *capacity : 16;
	while (n < need)
		n *= 2;
	grown = realloc(*items, n * size);
	if (!grown)
		return 0;
	*items = grown;
	*capacity = n;
	return 1;
}

static void pgs_scratch_ref_clear(pgs_scratch_ref *s)
{
	pgs_release_buffer(&s->buffer);
	s->offset = 0;
	s->size = 0;
}

/* pgs_copy_pipeline_key's bits of the source format, its lowest */
#define PGS_COPY_KEY_SPSM 0xffu

/* (the C helpers in pgs_util.c, from the renderer's structs) */
static uint32_t pgs_copy_key(const pgs_copy_descriptor *desc)
{
	const uint32_t key =
		pgs_copy_pipeline_key(desc->bitbltbuf.bits, desc->trxpos.bits, desc->trxreg.bits, desc->trxdir.bits);
	/* (a host transfer's pipeline does not know SPSM, whatever was left in
	 * BITBLTBUF: pgs_dispatch_copy_vram) */
	return desc->trxdir.desc.XDIR == HOST_TO_LOCAL ? key & ~PGS_COPY_KEY_SPSM : key;
}

static int pgs_copy_fused_nibble(const pgs_copy_descriptor *desc)
{
	return pgs_copy_is_fused_nibble(desc->bitbltbuf.bits, desc->trxpos.bits, desc->trxreg.bits,
	                                desc->trxdir.bits) != 0;
}

static VkDeviceSize pgs_max_size(VkDeviceSize a, VkDeviceSize b)
{
	return a > b ? a : b;
}

/* --- the LUTs and VRAM ------------------------------------------------------- */

static void pgs_renderer_init_phase_lut(pgs_renderer *r, uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2)
{
	/* The two levels, built in C (pgs_phase_lut.c) straight into the
	 * upload's buffer: no copy of them on the stack. */
	struct granite_image_info info;
	granite_image_upload upload;
	uint8_t *mapped;
	memset(&upload, 0, sizeof(upload));
	granite_image_info_sampled(&info, PGS_PHASE_LUT_GRID, PGS_PHASE_LUT_GRID, VK_FORMAT_R32G32_UINT);
	info.levels = 2;

	pgs_release_image(&r->buffers.phase_lut);
	if (!sampling_rate_x_log2 && !sampling_rate_y_log2)
	{
		/* (something bound, to be spec compliant) */
		info.width = 1;
		info.height = 1;
		info.levels = 1;
		mapped = granite_device_begin_image_upload(r->device, &info, &upload);
		if (mapped)
			memset(mapped, 0, sizeof(uint32_t) * 2);
	}
	else
	{
		mapped = granite_device_begin_image_upload(r->device, &info, &upload);
		if (mapped)
			pgs_phase_lut_build(sampling_rate_x_log2, sampling_rate_y_log2,
			                    (uint32_t (*)[PGS_PHASE_LUT_GRID][2])(mapped + upload.blits[0].bufferOffset),
			                    (uint32_t (*)[PGS_PHASE_LUT_GRID / 2][2])(mapped + upload.blits[1].bufferOffset));
	}
	r->buffers.phase_lut = granite_device_create_image(r->device, &info, &upload);
	pgs_release_buffer(&upload.buffer);
}

static VkDeviceSize pgs_vram_buffer_size(uint32_t vram_size, uint32_t super_sampling)
{
	/* One copy of VRAM single-rate, one reference copy and one a sample,
	 * doubled for the shadow copy feedback hazards read from. */
	VkDeviceSize size = vram_size;
	if (super_sampling != 1)
		size *= 1 + 1 + super_sampling;
	return size * 2;
}

static granite_buffer_handle *pgs_renderer_create_vram_buffer(pgs_renderer *r, VkDeviceSize size, int *host_visible)
{
	struct granite_buffer_info info;
	granite_buffer_handle *buffer;
	memset(&info, 0, sizeof(info));
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
	             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	info.size = size;
	/* One big pool; on an iGPU no memory needs copying around. */
	info.domain = GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE;
	info.misc = GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT;
	buffer = granite_device_create_buffer(r->device, &info, NULL);
	*host_visible = 0;
	if (!buffer)
		return NULL;
	granite_device_name_buffer(r->device, buffer, "vram-gpu");
	*host_visible = granite_device_map_buffer(r->device, buffer, 0) != NULL;
	return buffer;
}

uint32_t pgs_renderer_max_super_sampling(const pgs_renderer *r)
{
	uint32_t max_ssaa = 4;
	if (granite_device_supports_subgroup_size_log2(r->device, 1, 3, 6, VK_SHADER_STAGE_COMPUTE_BIT))
		max_ssaa = 8;
	if (granite_device_supports_subgroup_size_log2(r->device, 1, 4, 6, VK_SHADER_STAGE_COMPUTE_BIT))
		max_ssaa = 16;
	if (granite_device_supports_subgroup_size_log2(r->device, 1, 5, 6, VK_SHADER_STAGE_COMPUTE_BIT))
		max_ssaa = 32;
	/* The shaders have local memory with its samples' copies bound whole:
	 * no more samples than make it as large as a binding may be. */
	while (max_ssaa > 1 &&
	       pgs_vram_buffer_size(r->vram_size, max_ssaa) > r->device->gpu_props.limits.maxStorageBufferRange)
		max_ssaa >>= 1;
	return max_ssaa;
}

uint32_t pgs_renderer_max_textures(const pgs_renderer *r)
{
	return r->has_indexing ? PGS_MAX_TEXTURES : (uint32_t)PGS_FIXED_TEXTURES;
}

void pgs_renderer_set_field_aware_super_sampling(pgs_renderer *r, int enable)
{
	r->field_aware_super_sampling = enable;
}

int pgs_renderer_can_super_sample(const pgs_renderer *r)
{
	return r->buffers.gpu->state.info.size > (VkDeviceSize)r->vram_size * 2;
}

void pgs_renderer_invalidate_super_sampling_state(pgs_renderer *r, uint32_t sampling_rate_x_log2,
	uint32_t sampling_rate_y_log2, int copies_only)
{
	uint32_t needed;
	VkDeviceSize clear_size;
	granite_cmdbuf *cmd;

	r->super_sampled_copies_only = copies_only;
	if (!r->device || !r->buffers.gpu)
		return;

	/* A grid with more samples than the buffer holds copies for: the
	 * buffer replaced with one that does, the live VRAM carried across.
	 * The sample copies and the shadow are cleared below either way. */
	needed = 1u << (sampling_rate_x_log2 + sampling_rate_y_log2);
	if (pgs_vram_buffer_size(r->vram_size, needed) > r->buffers.gpu->state.info.size)
	{
		int host_visible = 0;
		granite_buffer_handle *grown;
		pgs_renderer_flush_submit(r, 0);
		granite_device_wait_idle(r->device);

		grown = pgs_renderer_create_vram_buffer(r, pgs_vram_buffer_size(r->vram_size, needed), &host_visible);
		if (grown)
		{
			cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
			granite_cmdbuf_copy_buffer(cmd, grown, 0, r->buffers.gpu, 0, r->vram_size);
			granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			                       VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
			granite_device_submit(r->device, &cmd, 0, NULL);
			granite_device_wait_idle(r->device);

			if (r->buffers.cpu == r->buffers.gpu)
			{
				granite_buffer_release(r->buffers.cpu);
				granite_buffer_retain(grown);
				r->buffers.cpu = grown;
			}
			granite_buffer_release(r->buffers.gpu);
			r->buffers.gpu = grown;
		}
	}

	clear_size = r->buffers.gpu->state.info.size - r->vram_size;
	if (!clear_size)
		return;

	pgs_renderer_flush_submit(r, 0);

	/* the reference values and every super sample cleared to 0 */
	cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
	granite_cmdbuf_begin_region(cmd, "invalidate-super-sampling", NULL);
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	granite_cmdbuf_fill_buffer(cmd, r->buffers.gpu, 0, r->vram_size, clear_size);
	/* (a fill is a clear; validation layers have it down as a copy) */
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
	                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	granite_cmdbuf_end_region(cmd);
	granite_device_submit(r->device, &cmd, 0, NULL);

	pgs_renderer_init_phase_lut(r, sampling_rate_x_log2, sampling_rate_y_log2);

	/* (nothing waited for: the barriers order it, and what it replaced
	 * goes with the frames that used it) */
	pgs_renderer_flush_slab_cache(r);
}

static int pgs_test_size(const char *name, VkDeviceSize *size)
{
	const char *test = getenv(name);
	if (test && atoi(test) > 0)
	{
		*size = (VkDeviceSize)atoi(test);
		return 1;
	}
	return 0;
}

static int pgs_renderer_init_vram(pgs_renderer *r, const pgs_renderer_options *options)
{
	struct granite_buffer_info info;
	uint32_t reserved, num_pages;
	int host_visible = 0;

	/* The sample copies are held for the grid in use, and for the grids up
	 * to 16 samples when the rate can change in flight, so a change among
	 * them costs no reallocation. The 32-sample grid is reserved only when
	 * configured from the start; chosen later, the buffer grows then. */
	reserved = options->super_sampling;
	if (options->dynamic_super_sampling)
	{
		reserved = pgs_renderer_max_super_sampling(r);
		if (reserved > 16 && options->super_sampling <= 16)
			reserved = 16;
	}
	if (reserved > pgs_renderer_max_super_sampling(r))
		reserved = pgs_renderer_max_super_sampling(r);

	r->buffers.gpu = pgs_renderer_create_vram_buffer(r, pgs_vram_buffer_size(r->vram_size, reserved), &host_visible);
	if (!r->buffers.gpu)
		return 0;

	memset(&info, 0, sizeof(info));
	if (!host_visible)
	{
		info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
		             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		info.domain = GRANITE_BUFFER_DOMAIN_CACHED_HOST;
		info.misc = GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT;
		info.size = r->vram_size;
		r->buffers.cpu = granite_device_create_buffer(r->device, &info, NULL);
		if (!r->buffers.cpu)
			return 0;
		granite_device_name_buffer(r->device, r->buffers.cpu, "vram-cpu");
		pgs_log(1, "Discrete GPU detected. Opting in for PCI-e copies to keep CPU/GPU in sync.\n");
	}
	else
	{
		pgs_log(1, "UMA-style device detected. Avoiding redundant readback copies.\n");
		granite_buffer_retain(r->buffers.gpu);
		r->buffers.cpu = r->buffers.gpu;
	}

	memset(&info, 0, sizeof(info));
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
	             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	info.domain = GRANITE_BUFFER_DOMAIN_DEVICE;
	info.size = PGS_CLUT_INSTANCES * PGS_CLUT_SIZE;
	r->buffers.clut = granite_device_create_buffer(r->device, &info, NULL);
	if (!r->buffers.clut)
		return 0;
	granite_device_name_buffer(r->device, r->buffers.clut, "clut");

	info.misc = 0;
	/* one atomic counter; an atomic u32 a dword of VRAM; a bit a dword */
	info.size = PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET + r->vram_size + r->vram_size / 32;
	r->buffers.vram_copy_atomics = granite_device_create_buffer(r->device, &info, NULL);
	if (!r->buffers.vram_copy_atomics)
		return 0;
	granite_device_name_buffer(r->device, r->buffers.vram_copy_atomics, "vram-copy-atomics");
	info.size = PGS_MAX_PENDING_COPY_THREADS * sizeof(LinkedVRAMCopyWrite);
	r->buffers.vram_copy_payloads = granite_device_create_buffer(r->device, &info, NULL);
	if (!r->buffers.vram_copy_payloads)
		return 0;
	granite_device_name_buffer(r->device, r->buffers.vram_copy_payloads, "vram-copy-payloads");

	/* the attribute scratches' buffers: 32 MiB (LRPS2_TEST_PGS_ATTRIBUTE_SCRATCH:
	 * bytes, for a test to go through them quickly) */
	if (!pgs_test_size("LRPS2_TEST_PGS_ATTRIBUTE_SCRATCH", &r->attribute_scratch_size))
		r->attribute_scratch_size = (VkDeviceSize)32 * 1024 * 1024;

	/* twice the largest transfer (LRPS2_TEST_PGS_UPLOAD_RING: bytes) */
	{
		struct granite_buffer_info ring;
		memset(&ring, 0, sizeof(ring));
		ring.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		ring.domain = GRANITE_BUFFER_DOMAIN_CACHED_HOST;
		if (!pgs_test_size("LRPS2_TEST_PGS_UPLOAD_RING", &ring.size))
			ring.size = 2 * (VkDeviceSize)r->vram_size;
		r->upload_ring_buffer = granite_device_create_buffer(r->device, &ring, NULL);
		r->upload_ring_host = r->upload_ring_buffer ?
			(uint8_t *)granite_device_map_buffer(r->device, r->upload_ring_buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT) :
			NULL;
		pgs_upload_ring_init(&r->upload_ring, r->upload_ring_host ? ring.size : 0);
		if (r->upload_ring_buffer)
			granite_device_name_buffer(r->device, r->upload_ring_buffer, "upload-ring");
	}

	num_pages = r->vram_size / PGS_PAGE_SIZE;
	r->num_page_words = (num_pages + 31) / 32;
	free(r->sync_vram_shadow_pages);
	free(r->vram_copy_write_pages);
	r->sync_vram_shadow_pages = (uint32_t *)calloc(r->num_page_words, sizeof(uint32_t));
	r->vram_copy_write_pages = (uint32_t *)calloc(r->num_page_words, sizeof(uint32_t));
	return r->sync_vram_shadow_pages && r->vram_copy_write_pages;
}

static void pgs_renderer_init_luts(pgs_renderer *r)
{
	static const uint8_t rcp_tab[256] =
	{
		0xff, 0xfd, 0xfb, 0xf9, 0xf7, 0xf5, 0xf3, 0xf1,
		0xf0, 0xee, 0xec, 0xea, 0xe8, 0xe6, 0xe5, 0xe3,
		0xe1, 0xdf, 0xdd, 0xdc, 0xda, 0xd8, 0xd7, 0xd5,
		0xd3, 0xd2, 0xd0, 0xce, 0xcd, 0xcb, 0xc9, 0xc8,
		0xc6, 0xc5, 0xc3, 0xc2, 0xc0, 0xbf, 0xbd, 0xbc,
		0xba, 0xb9, 0xb7, 0xb6, 0xb4, 0xb3, 0xb1, 0xb0,
		0xae, 0xad, 0xac, 0xaa, 0xa9, 0xa7, 0xa6, 0xa5,
		0xa4, 0xa2, 0xa1, 0x9f, 0x9e, 0x9d, 0x9c, 0x9a,
		0x99, 0x98, 0x96, 0x95, 0x94, 0x93, 0x91, 0x90,
		0x8f, 0x8e, 0x8c, 0x8b, 0x8a, 0x89, 0x88, 0x87,
		0x86, 0x84, 0x83, 0x82, 0x81, 0x80, 0x7f, 0x7e,
		0x7c, 0x7b, 0x7a, 0x79, 0x78, 0x77, 0x76, 0x74,
		0x74, 0x73, 0x71, 0x71, 0x70, 0x6f, 0x6e, 0x6d,
		0x6b, 0x6b, 0x6a, 0x68, 0x67, 0x67, 0x66, 0x65,
		0x64, 0x63, 0x62, 0x61, 0x60, 0x5f, 0x5e, 0x5d,
		0x5c, 0x5b, 0x5b, 0x59, 0x58, 0x58, 0x56, 0x56,
		0x55, 0x54, 0x53, 0x52, 0x51, 0x51, 0x50, 0x4f,
		0x4e, 0x4e, 0x4c, 0x4b, 0x4b, 0x4a, 0x48, 0x48,
		0x48, 0x46, 0x46, 0x45, 0x44, 0x43, 0x43, 0x42,
		0x41, 0x40, 0x3f, 0x3f, 0x3e, 0x3d, 0x3c, 0x3b,
		0x3b, 0x3a, 0x39, 0x38, 0x38, 0x37, 0x36, 0x36,
		0x35, 0x34, 0x34, 0x33, 0x32, 0x31, 0x30, 0x30,
		0x2f, 0x2e, 0x2e, 0x2d, 0x2d, 0x2c, 0x2b, 0x2a,
		0x2a, 0x29, 0x28, 0x27, 0x27, 0x26, 0x26, 0x25,
		0x24, 0x23, 0x23, 0x22, 0x21, 0x21, 0x21, 0x20,
		0x1f, 0x1f, 0x1e, 0x1d, 0x1d, 0x1c, 0x1c, 0x1b,
		0x1a, 0x19, 0x19, 0x19, 0x18, 0x17, 0x17, 0x16,
		0x16, 0x15, 0x14, 0x13, 0x13, 0x12, 0x12, 0x11,
		0x11, 0x10, 0x0f, 0x0f, 0x0e, 0x0e, 0x0e, 0x0d,
		0x0c, 0x0c, 0x0b, 0x0b, 0x0a, 0x0a, 0x09, 0x08,
		0x08, 0x07, 0x07, 0x07, 0x06, 0x05, 0x05, 0x04,
		0x04, 0x03, 0x03, 0x02, 0x02, 0x01, 0x01, 0x01
	};
	struct granite_buffer_info buf_info;
	granite_buffer_upload upload;
	uint8_t *mapped;
	int i;

	memset(&buf_info, 0, sizeof(buf_info));
	buf_info.size = sizeof(rcp_tab);
	buf_info.domain = GRANITE_BUFFER_DOMAIN_DEVICE;
	buf_info.usage = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
	r->buffers.fixed_rcp_lut = granite_device_create_buffer(r->device, &buf_info, rcp_tab);
	if (r->buffers.fixed_rcp_lut)
		granite_device_create_buffer_view(r->device, r->buffers.fixed_rcp_lut, VK_FORMAT_R8_UINT, 0, VK_WHOLE_SIZE,
		                                  &r->buffers.fixed_rcp_lut_view);

	/* The float table written in place (the buffer's memory or its staging
	 * buffer), no copy of it first. */
	memset(&upload, 0, sizeof(upload));
	buf_info.size = 256 * sizeof(float);
	mapped = granite_device_begin_buffer_upload(r->device, &buf_info, &upload);
	if (mapped)
	{
		float *lut = (float *)mapped;
		for (i = 0; i < 256; i++)
			lut[i] = 1.0f / (1.0f + ((float)i + 0.5f) / 256.0f);
	}
	r->buffers.float_rcp_lut = granite_device_finish_buffer_upload(r->device, &upload);
	if (r->buffers.float_rcp_lut)
		granite_device_create_buffer_view(r->device, r->buffers.float_rcp_lut, VK_FORMAT_R32_SFLOAT, 0,
		                                  VK_WHOLE_SIZE, &r->buffers.float_rcp_lut_view);
}

/* --- life ---------------------------------------------------------------- */

static void pgs_renderer_timeline_waiter(void *self)
{
	pgs_renderer *r = (pgs_renderer *)self;
	uint64_t last_waited = 0;
	sthread_setname("PGS-Waiter");
	for (;;)
	{
		uint64_t submitted = (uint64_t)retro_atomic_load_acquire_64(&r->last_submitted_timeline);
		if (last_waited >= submitted)
		{
			int key = retro_eventcount_prepare_wait(&r->submitted_event);
			submitted = (uint64_t)retro_atomic_load_acquire_64(&r->last_submitted_timeline);
			if (last_waited < submitted)
				retro_eventcount_cancel_wait(&r->submitted_event);
			else
			{
				retro_eventcount_commit_wait(&r->submitted_event, key);
				continue;
			}
		}

		if (submitted == UINT64_MAX)
			break;

		last_waited++;
		if (r->timeline.semaphore)
			granite_device_wait_timeline(r->device, &r->timeline, last_waited);
		else
		{
			VkFence fence = r->submit_fences[last_waited % PGS_MAX_SUBMIT_FENCES];
			r->device->table->vkWaitForFences(r->device->device, 1, &fence, VK_TRUE, UINT64_MAX);
		}

		retro_atomic_store_release_64(&r->timeline_value, (int64_t)last_waited);
		retro_eventcount_notify(&r->signalled_event);
	}
}

int pgs_renderer_create(pgs_renderer *r, pgs_page_tracker *tracker)
{
	int ok = 1;
	memset(r, 0, sizeof(*r));
	r->tracker = tracker;
	r->use_bda = r->has_8bit = r->has_indexing = r->has_16bit = 1;
	r->prebuilt_sampling_rate = UINT32_MAX;
	r->next_descriptor_timeline_signal = 1;
	retro_atomic_int_init(&r->compilation_tasks_active, 0);
	retro_atomic_int_init(&r->variant_stop, 0);
	retro_atomic_64_init(&r->timeline_value, 0);
	retro_atomic_64_init(&r->last_submitted_timeline, 0);
	if (!retro_eventcount_init(&r->submitted_event) || !retro_eventcount_init(&r->signalled_event) ||
	    !retro_eventcount_init(&r->small_built_event))
	{
		pgs_log(3, "Failed to create the timeline waiter's eventcounts.\n");
		ok = 0;
	}
	retro_atomic_size_init(&r->small_built, 0);
	retro_atomic_size_init(&r->small_compile_next, 0);
	r->timeline_thread = sthread_create(pgs_renderer_timeline_waiter, r);
	if (!r->timeline_thread)
	{
		pgs_log(3, "Failed to start the timeline waiter thread.\n");
		ok = 0;
	}
	return ok;
}

/* The bindless pools held, back to the device (their VkDescriptorPools
 * destroyed once the GPU is done). */
static void pgs_renderer_release_bindless_pools(pgs_renderer *r)
{
	if (!r->device)
		return;
	granite_device_release_bindless_pool(r->device, r->bindless_allocator);
	r->bindless_allocator = NULL;
	while (r->exhausted_count)
	{
		granite_device_release_bindless_pool(r->device, r->exhausted_pools[r->exhausted_first].pool);
		r->exhausted_pools[r->exhausted_first].pool = NULL;
		r->exhausted_first = (r->exhausted_first + 1) % PGS_EXHAUSTED_POOLS;
		r->exhausted_count--;
	}
	while (r->num_spare_pools)
	{
		granite_device_release_bindless_pool(r->device, r->spare_pools[--r->num_spare_pools]);
		r->spare_pools[r->num_spare_pools] = NULL;
	}
}

static void pgs_renderer_release_scratch_arenas(pgs_renderer *r)
{
	pgs_scratch_arena_release(&r->buffers.device_scratch);
	pgs_scratch_arena_release(&r->buffers.indirect_scratch);
	pgs_scratch_arena_release(&r->buffers.rebar_scratch);
	pgs_attribute_scratch_release(&r->buffers.pos_scratch);
	pgs_attribute_scratch_release(&r->buffers.attr_scratch);
	pgs_attribute_scratch_release(&r->buffers.prim_scratch);
}

static void pgs_renderer_release_lut_views(pgs_renderer *r)
{
	if (!r->device)
		return;
	granite_device_destroy_buffer_view(r->device, &r->buffers.fixed_rcp_lut_view);
	granite_device_destroy_buffer_view(r->device, &r->buffers.float_rcp_lut_view);
}

/* every buffer and image the renderer holds let go */
static void pgs_renderer_release_buffers(pgs_renderer *r)
{
	pgs_release_buffer(&r->buffers.clut);
	pgs_release_buffer(&r->buffers.gpu);
	pgs_release_buffer(&r->buffers.cpu);
	pgs_release_buffer(&r->buffers.vram_copy_atomics);
	pgs_release_buffer(&r->buffers.vram_copy_payloads);
	pgs_release_buffer(&r->buffers.fixed_rcp_lut);
	pgs_release_buffer(&r->buffers.float_rcp_lut);
	pgs_release_image(&r->buffers.phase_lut);
	pgs_release_buffer(&r->upload_ring_buffer);
	r->upload_ring_host = NULL;
	pgs_release_buffer(&r->rr5_depth_spill);
	pgs_release_image(&r->blank_texture);
	pgs_scratch_ref_clear(&r->indirect_single_sample_heuristic);
	pgs_scratch_ref_clear(&r->work_list_single_sample);
	pgs_scratch_ref_clear(&r->work_list_super_sample);
	r->buffers.pos = NULL;
	r->buffers.attr = NULL;
	r->buffers.prim = NULL;
	r->buffers.ssbo_alignment = 0;
}

static void pgs_renderer_drop_pending_copies(pgs_renderer *r)
{
	size_t i;
	for (i = 0; i < r->num_pending_copies; i++)
		pgs_release_buffer(&r->pending_copies[i].buffer);
	r->num_pending_copies = 0;
}

static void pgs_renderer_drop_recycled(pgs_renderer *r)
{
	size_t i;
	for (i = 0; i < r->num_recycled_image_handles; i++)
		pgs_release_image(&r->recycled_image_handles[i]);
	r->num_recycled_image_handles = 0;
}

void pgs_renderer_destroy(pgs_renderer *r)
{
	size_t i;
	unsigned c;

	/* every command buffer handed back, so the device does not wait on them */
	pgs_renderer_flush_submit(r, 0);
	pgs_renderer_drain_compilation_tasks(r);
	pgs_renderer_stop_variant_builder(r);
#ifdef ENABLE_PCSX2_PROFILER
	pgs_log(1, "Pipeline handovers: %llu results returned to their owning programs.\n",
	        (unsigned long long)pcsx2_profile_pipeline_handover_count());
#endif
	if (r->upload_ring.gathered || r->upload_ring.without_room)
		pgs_log(1, "Uploads: %llu gathered in the upload ring, %llu without room there.\n",
		        (unsigned long long)r->upload_ring.gathered, (unsigned long long)r->upload_ring.without_room);
	if (r->dynamic_dispatches || r->dynamic_copies || r->variants_asked)
		pgs_log(1, "Shading: %llu dispatches drawn with the dynamic ubershader, %llu copies with the dynamic source format, %llu variants asked of the builder.\n",
		        (unsigned long long)r->dynamic_dispatches, (unsigned long long)r->dynamic_copies,
		        (unsigned long long)r->variants_asked);

	retro_atomic_store_release_64(&r->last_submitted_timeline, (int64_t)UINT64_MAX);
	retro_eventcount_notify(&r->submitted_event);
	if (r->timeline_thread)
		sthread_join(r->timeline_thread);
	r->timeline_thread = NULL;
	/* (every value waited for by the thread before it stopped) */
	if (r->device)
	{
		granite_device_release_semaphore(r->device, &r->timeline);
		granite_device_release_semaphore(r->device, &r->descriptor_timeline);
		for (i = 0; i < PGS_MAX_SUBMIT_FENCES; i++)
			if (r->submit_fences[i] != VK_NULL_HANDLE)
				r->device->table->vkDestroyFence(r->device->device, r->submit_fences[i], NULL);
	}
	retro_eventcount_free(&r->submitted_event);
	retro_eventcount_free(&r->signalled_event);
	retro_eventcount_free(&r->small_built_event);
	pgs_field_ring_release(&r->vsync_fields, &granite_image_ops);
	pgs_scratch_pool_clear(&r->retired_scratch, pgs_scratch_buffer_release);
	pgs_scratch_pool_clear(&r->retired_attribute_scratch, pgs_scratch_buffer_release);
	/* (qword fills never flushed: their references) */
	for (i = 0; i < r->num_qword_fills; i++)
		granite_buffer_release((granite_buffer_handle *)r->qword_fills[i].buffer);
	r->num_qword_fills = 0;
	if (r->analysis_dispatches.buffer)
		granite_buffer_release((granite_buffer_handle *)r->analysis_dispatches.buffer);
	if (r->analysis_lists.buffer)
		granite_buffer_release((granite_buffer_handle *)r->analysis_lists.buffer);
	pgs_upload_queue_free(&r->texture_uploads);
	pgs_renderer_release_scratch_arenas(r);
	pgs_renderer_release_lut_views(r);
	pgs_renderer_release_bindless_pools(r);

	/* (what the C++ members let go of themselves) */
	for (c = 0; c < 2; c++)
		pgs_release_image(&r->scanout_circuits[c]);
	pgs_renderer_drop_pending_copies(r);
	pgs_renderer_drop_recycled(r);
	pgs_renderer_flush_slab_cache(r);
	pgs_renderer_release_buffers(r);
	free(r->palette_uploads);
	free(r->qword_clears);
	free(r->qword_fills);
	free(r->texture_analysis);
	free(r->pending_copies);
	free(r->recycled_image_handles);
	free(r->recycled_image_pool);
	free(r->image_slab_index);
	free(r->sync_vram_shadow_pages);
	free(r->vram_copy_write_pages);
	free(r->compilation_tasks);
	free(r->small_compile_tasks);
	free(r->rate_pipelines);
	memset(r, 0, sizeof(*r));
}

static granite_bindless_pool *pgs_renderer_get_bindless_pool(pgs_renderer *r);

/* Hands the bank's modules to the device, leaving out those declaring a
 * capability the device has not got (pgs_shaders_load): their _nobda,
 * _no8, _noindex or _no16 variants are used. */
int pgs_renderer_init(pgs_renderer *r, granite_device *device, const pgs_renderer_options *options)
{
	const granite_device_features *ext = &device->ext;
	const VkSubgroupFeatureFlags required_subgroup_flags = VK_SUBGROUP_FEATURE_ARITHMETIC_BIT |
	                                                       VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
	                                                       VK_SUBGROUP_FEATURE_VOTE_BIT |
	                                                       VK_SUBGROUP_FEATURE_BALLOT_BIT |
	                                                       VK_SUBGROUP_FEATURE_BASIC_BIT;
	pgs_bank_device bank_device;
	granite_heap_budget budgets[VK_MAX_MEMORY_HEAPS];
	uint32_t i;

	pgs_renderer_drain_compilation_tasks(r);
	pgs_renderer_stop_variant_builder(r);
#ifdef ENABLE_PCSX2_PROFILER
	pcsx2_profile_pipeline_handover_reset();
#endif

	/* The _no16 variants go without 8-bit storage too. */
	r->has_16bit = ext->vk11_features.storageBuffer16BitAccess && ext->enabled_features.shaderInt16;
	/* vram_copy's source reads through BDA are scalar laid out and 8-bit. */
	r->has_8bit = r->has_16bit && ext->vk12_features.storageBuffer8BitAccess != VK_FALSE;
	r->use_bda = ext->vk12_features.bufferDeviceAddress && ext->vk12_features.scalarBlockLayout && r->has_8bit;
	r->has_indexing = ext->vk12_features.descriptorIndexing != VK_FALSE;
	bank_device.device = device;
	bank_device.bda = r->use_bda;
	bank_device.storage8 = r->has_8bit;
	bank_device.indexing = r->has_indexing;
	bank_device.storage16 = r->has_16bit;
	pgs_shaders_load(&r->shaders, &bank_device);
	r->vram_copy_program = !r->has_16bit ? r->shaders.vram_copy_nobda_no16 :
	                       !r->has_8bit ? r->shaders.vram_copy_nobda_no8 :
	                       r->use_bda ? r->shaders.vram_copy : r->shaders.vram_copy_nobda;
	if (!r->has_16bit)
		r->ubershader_program = r->has_indexing ? r->shaders.ubershader_no16[0][0] :
		                        r->shaders.ubershader_no16_noindex[0][0];
	else if (r->has_indexing)
		r->ubershader_program = r->has_8bit ? r->shaders.ubershader[0][0] : r->shaders.ubershader_no8[0][0];
	else
		r->ubershader_program = r->has_8bit ? r->shaders.ubershader_noindex[0][0] :
		                        r->shaders.ubershader_no8_noindex[0][0];
	r->upload_programs[0] = !r->has_16bit ? r->shaders.upload_no16[0] :
	                        r->has_8bit ? r->shaders.upload[0] : r->shaders.upload_no8[0];
	r->upload_programs[1] = !r->has_16bit ? r->shaders.upload_no16[1] :
	                        r->has_8bit ? r->shaders.upload[1] : r->shaders.upload_no8[1];
	r->binning_program = r->has_16bit ? r->shaders.binning : r->shaders.binning_no16;
	r->triangle_setup_program = r->has_16bit ? r->shaders.triangle_setup : r->shaders.triangle_setup_no16;
	r->single_sample_program = r->has_16bit ? r->shaders.single_sample_heuristic :
	                           r->shaders.single_sample_heuristic_no16;
	r->clut_write_program = r->has_16bit ? r->shaders.clut_write : r->shaders.clut_write_no16;
	r->sampler_feedback_program = r->shaders.sampler_feedback;
	if (!r->use_bda)
	{
		/* (what sampler_feedback.comp binds with PGS_NO_BDA) */
		granite_resource_layout layout;
		memset(&layout, 0, sizeof(layout));
		layout.sets[0].uniform_buffer_mask = (1u << BINDING_STATE_VECTORS) | (1u << BINDING_TEXTURE_INFO);
		layout.sets[0].storage_buffer_mask = (1u << BINDING_PRIMITIVE_SETUP) | (1u << BINDING_TRANSFORMED_ATTRIBUTES) |
			(1u << BINDING_PRIMITIVE_ATTRIBUTES) | (1u << BINDING_ANALYSIS_DISPATCHES) | (1u << BINDING_ANALYSIS_LISTS);
		for (i = 0; i < GRANITE_NUM_BINDINGS; i++)
			layout.sets[0].meta[i] = (layout.sets[0].uniform_buffer_mask | layout.sets[0].storage_buffer_mask) >> i & 1u;
		layout.sets[1].uniform_buffer_mask = 1u;
		layout.sets[1].meta[0] = 1;
		layout.push_constant_size = 3 * sizeof(uint32_t);
		r->sampler_feedback_program = r->has_16bit ?
			granite_device_request_compute_program(device, pgs_sampler_feedback_nobda, sizeof(pgs_sampler_feedback_nobda),
			                                       &layout) :
			granite_device_request_compute_program(device, pgs_sampler_feedback_nobda_no16,
			                                       sizeof(pgs_sampler_feedback_nobda_no16), &layout);
	}
	/* the ubershader's resources, with room for the variant pushed after
	 * the descriptor */
	{
		granite_resource_layout dynamic_layout = r->ubershader_program->shaders[GRANITE_SHADER_STAGE_COMPUTE]->layout;
		const uint32_t *code = r->has_8bit ? pgs_ubershader_dynamic : pgs_ubershader_dynamic_no8;
		size_t size = r->has_8bit ? sizeof(pgs_ubershader_dynamic) : sizeof(pgs_ubershader_dynamic_no8);
		dynamic_layout.push_constant_size = sizeof(ShadingDescriptor) + sizeof(ShadingVariant);
		dynamic_layout.spec_constant_mask = PGS_DYNAMIC_SPEC_MASK;
		if (!r->has_indexing)
		{
			code = r->has_8bit ? pgs_ubershader_dynamic_noindex : pgs_ubershader_dynamic_no8_noindex;
			size = r->has_8bit ? sizeof(pgs_ubershader_dynamic_noindex) : sizeof(pgs_ubershader_dynamic_no8_noindex);
		}
		if (!r->has_16bit)
		{
			code = r->has_indexing ? pgs_ubershader_dynamic_no16 : pgs_ubershader_dynamic_no16_noindex;
			size = r->has_indexing ? sizeof(pgs_ubershader_dynamic_no16) : sizeof(pgs_ubershader_dynamic_no16_noindex);
		}
		r->ubershader_dynamic = granite_device_request_compute_program(device, code, size, &dynamic_layout);
	}
	r->blit_quad = granite_device_request_program(device, r->shaders.quad, r->shaders.blit_circuit);
	r->sample_quad[0] = granite_device_request_program(device, r->shaders.quad,
		r->has_16bit ? r->shaders.sample_circuit[0] : r->shaders.sample_circuit_no16[0]);
	r->sample_quad[1] = granite_device_request_program(device, r->shaders.quad, r->shaders.sample_circuit[1]);
	r->weave_quad = granite_device_request_program(device, r->shaders.quad, r->shaders.weave);
	if (options->temporal_upscaler && !pgs_renderer_upscaler_init(r, device))
		r->upscaler_programs[0] = r->upscaler_programs[1] = NULL;

	pgs_renderer_flush_submit(r, 0);

	/* Wave ops are critical. */
	if ((ext->vk11_props.subgroupSupportedOperations & required_subgroup_flags) != required_subgroup_flags ||
	    !granite_device_supports_subgroup_size_log2(device, 1, 2, 6, VK_SHADER_STAGE_COMPUTE_BIT) ||
	    device->gpu_props.limits.maxComputeSharedMemorySize < 32 * 1024)
	{
		pgs_log(3, "Minimum requirements for parallel-gs are not met.\n");
		pgs_log(3, "  - Arithmetic / Shuffle / Vote / Ballot / Basic subgroup operations\n");
		pgs_log(3, "  - Subgroups of 4 to 64 invocations (any size in range with subgroup size control)\n");
		pgs_log(3, "  - 32 KiB shared memory\n");
		return 0;
	}

	pgs_renderer_release_lut_views(r);
	pgs_renderer_release_scratch_arenas(r);
	pgs_renderer_release_buffers(r);
	memset(&r->buffers, 0, sizeof(r->buffers));
	pgs_scratch_pool_clear(&r->retired_scratch, pgs_scratch_buffer_release);
	pgs_scratch_pool_clear(&r->retired_attribute_scratch, pgs_scratch_buffer_release);
	pgs_scratch_pool_init(&r->retired_scratch, 4);
	pgs_scratch_pool_init(&r->retired_attribute_scratch, 6);
	r->device = device;
	r->vram_size = options->vram_size;
	r->variants_on_demand = options->variants_on_demand;
	r->field_display_width = options->field_display_width;
	if (r->field_display_width)
	{
		granite_resource_layout mirror_layout;
		memset(&mirror_layout, 0, sizeof(mirror_layout));
		mirror_layout.sets[0].storage_buffer_mask = 1;
		mirror_layout.sets[0].meta[0] = 1;
		mirror_layout.push_constant_size = 20;
		r->rr5_mirror_program = granite_device_request_compute_program(device, rr5_mirror_spirv,
		                                                               sizeof(rr5_mirror_spirv), &mirror_layout);
		if (!r->rr5_mirror_program)
			return 0;
		if (r->field_display_width == 720)
		{
			struct granite_buffer_info spill;
			memset(&spill, 0, sizeof(spill));
			spill.size = 28u * PGS_PAGE_SIZE;
			spill.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
			spill.domain = GRANITE_BUFFER_DOMAIN_DEVICE;
			r->rr5_depth_spill = granite_device_create_buffer(device, &spill, NULL);
			if (!r->rr5_depth_spill)
				return 0;
		}
	}
	r->next_clut_instance = 0;
	r->base_clut_instance = 0;

	r->buffers.ssbo_alignment = pgs_max_size(16, device->gpu_props.limits.minStorageBufferOffsetAlignment);

	if (!pgs_renderer_init_vram(r, options))
		return 0;
	if (!r->has_indexing)
	{
		struct granite_image_info blank_info;
		granite_image_upload upload;
		uint8_t *texel;
		memset(&upload, 0, sizeof(upload));
		granite_image_info_sampled(&blank_info, 1, 1, VK_FORMAT_R8G8B8A8_UNORM);
		texel = granite_device_begin_image_upload(device, &blank_info, &upload);
		if (texel)
			memset(texel, 0, sizeof(uint32_t));
		r->blank_texture = granite_device_create_image(device, &blank_info, &upload);
		pgs_release_buffer(&upload.buffer);
	}
	r->prebuilt_sampling_rate = UINT32_MAX;
	/* Without timeline semaphores both are left empty: values are fences. */
	if (ext->vk12_features.timelineSemaphore)
	{
		if (!r->timeline.semaphore)
			r->timeline = granite_device_request_semaphore(device, VK_SEMAPHORE_TYPE_TIMELINE, VK_NULL_HANDLE, 0);
		if (!r->descriptor_timeline.semaphore)
			r->descriptor_timeline = granite_device_request_semaphore(device, VK_SEMAPHORE_TYPE_TIMELINE,
			                                                          VK_NULL_HANDLE, 0);
	}
	else
	{
		VkFenceCreateInfo info;
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		for (i = 0; i < PGS_MAX_SUBMIT_FENCES; i++)
			if (r->submit_fences[i] == VK_NULL_HANDLE &&
			    device->table->vkCreateFence(device->device, &info, NULL, &r->submit_fences[i]) != VK_SUCCESS)
				return 0;
	}
	pgs_renderer_init_luts(r);

	/* A third of the budget slab-allocates image handles. */
	memset(budgets, 0, sizeof(budgets));
	granite_device_memory_budget(device, budgets);
	for (i = 0; i < device->mem_props.memoryHeapCount; i++)
	{
		if ((device->mem_props.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0)
		{
			r->max_image_slab_size = pgs_max_size(r->max_image_slab_size, budgets[i].budget_size / 3);
			r->max_allocated_image_memory_per_flush =
				pgs_max_size(r->max_allocated_image_memory_per_flush, budgets[i].budget_size / 20);
		}
	}

	pgs_log(1, "Using image slab size of %llu MiB.\n", (unsigned long long)(r->max_image_slab_size / (1024 * 1024)));
	pgs_log(1, "Using max allocated image memory per flush of %llu MiB.\n",
	        (unsigned long long)(r->max_allocated_image_memory_per_flush / (1024 * 1024)));

	/* What a flush fills, sized now for as much as one holds rather than as
	 * play first gets there (AGENTS.md, "No allocation mid-game"): a
	 * texture's upload, analysis and barriers, the copies queued (flushed at
	 * PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH), the images taken back, and the
	 * first bindless pool. */
	pgs_upload_queue_free(&r->texture_uploads);
	if (!pgs_upload_queue_init(&r->texture_uploads, PGS_MAX_TEXTURES))
		return 0;
	if (!r->texture_analysis)
		r->texture_analysis = (pgs_texture_analysis *)calloc(PGS_MAX_TEXTURES, sizeof(pgs_texture_analysis));
	r->num_texture_analysis = 0;
	if (!pgs_grow((void **)&r->qword_clears, &r->qword_clears_capacity, 4 * PGS_MAX_TEXTURES, sizeof(uint64_t)) ||
	    !pgs_grow((void **)&r->qword_fills, &r->qword_fills_capacity, 4 * PGS_MAX_TEXTURES, sizeof(pgs_qword_fill)) ||
	    !pgs_grow((void **)&r->palette_uploads, &r->palette_uploads_capacity, PGS_CLUT_INSTANCES,
	              sizeof(pgs_palette_upload)))
		return 0;
	if (!r->pending_copies)
		r->pending_copies = (pgs_pending_copy *)calloc(PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH + 1,
		                                               sizeof(pgs_pending_copy));
	if (!pgs_grow((void **)&r->recycled_image_handles, &r->recycled_image_capacity, PGS_MAX_TEXTURES,
	              sizeof(granite_image_handle *)))
		return 0;
	if (!r->recycled_image_pool)
		r->recycled_image_pool = (pgs_recycled_image *)calloc(PGS_IMAGE_SLAB_SLOTS, sizeof(pgs_recycled_image));
	pgs_renderer_flush_slab_cache(r);
	if (!r->image_slab_index)
		r->image_slab_index = (struct pgs_image_slab_index *)malloc(sizeof(struct pgs_image_slab_index));
	if (!r->texture_analysis || !r->pending_copies || !r->recycled_image_handles || !r->recycled_image_pool ||
	    !r->image_slab_index)
		return 0;
	pgs_image_slab_reset(r->image_slab_index);
	/* (the images and views those slots and a pass's textures hold) */
	if (!granite_device_reserve_image_handles(device, PGS_IMAGE_SLAB_SLOTS + PGS_MAX_TEXTURES))
		return 0;
	if (r->has_indexing && !r->bindless_allocator)
		r->bindless_allocator = pgs_renderer_get_bindless_pool(r);
	if (r->has_indexing)
		while (r->num_spare_pools < PGS_SPARE_POOLS)
		{
			r->spare_pools[r->num_spare_pools] =
				granite_device_create_bindless_pool(device, 1, GRANITE_NUM_BINDINGS_BINDLESS_VARYING);
			if (!r->spare_pools[r->num_spare_pools])
				break;
			r->num_spare_pools++;
		}

	pgs_renderer_start_variant_builder(r);
	r->test_dynamic = r->variant_running && getenv("LRPS2_TEST_PGS_DYNAMIC") != NULL;
	return 1;
}

/* --- flushes, scratch and the timeline --------------------------------------- */

static void pgs_renderer_check_flush_stats(pgs_renderer *r)
{
	/* Flushed as soon as a reasonable amount of work is in flight, and
	 * memory kept under control: it is garbage collected then. */
	if (r->stats.num_primitives >= PGS_MIN_PRIMITIVES_FOR_FLUSH ||
	    r->stats.num_render_passes >= PGS_MIN_RENDER_PASSES_FOR_FLUSH ||
	    r->stats.allocated_image_memory >= r->max_allocated_image_memory_per_flush ||
	    r->stats.allocated_scratch_memory >= PGS_MAX_ALLOCATED_SCRATCH_MEMORY ||
	    r->stats.num_copies >= PGS_MAX_PENDING_COPIES ||
	    r->stats.num_palette_updates >= PGS_MAX_PENDING_PALETTE_UPLOADS)
		pgs_page_tracker_mark_memory_pressure(r->tracker);

	/* The copy limits hold under pressure too: the flush pressure asks for
	 * waits for a TEX0 write, and copies keep coming until then. */
	if (r->num_pending_copies >= PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH ||
	    r->stats.num_copy_threads >= PGS_MAX_PENDING_COPY_THREADS)
		pgs_renderer_flush_transfer(r);
}

static struct granite_buffer_handle *pgs_scratch_create(void *self, const struct granite_buffer_info *info)
{
	return granite_device_create_buffer(((pgs_renderer *)self)->device, info, NULL);
}

static void *pgs_scratch_map(void *self, struct granite_buffer_handle *buffer, uint32_t access)
{
	return granite_device_map_buffer(((pgs_renderer *)self)->device, buffer, access);
}

static void pgs_scratch_unmap(void *self, struct granite_buffer_handle *buffer, uint32_t access, VkDeviceSize offset,
	VkDeviceSize size)
{
	granite_device_unmap_buffer_range(((pgs_renderer *)self)->device, buffer, access, offset, size);
}

static void pgs_renderer_begin_async_transfer(pgs_renderer *r)
{
	const int first_command = !r->async_transfer_cmd;
	pgs_renderer_ensure_cmd(r, &r->async_transfer_cmd, GRANITE_QUEUE_TRANSFER);
	if (first_command)
		granite_cmdbuf_begin_region(r->async_transfer_cmd, "AsyncTransfer", NULL);
}

static void *pgs_scratch_transfer_update(void *self, struct granite_buffer_handle *buffer, VkDeviceSize offset,
	VkDeviceSize size)
{
	pgs_renderer *r = (pgs_renderer *)self;
	pgs_renderer_begin_async_transfer(r);
	return granite_cmdbuf_update_buffer(r->async_transfer_cmd, buffer, offset, size);
}

static void pgs_scratch_transfer_copy(void *self, struct granite_buffer_handle *dst, struct granite_buffer_handle *src,
	VkDeviceSize offset, VkDeviceSize size)
{
	pgs_renderer *r = (pgs_renderer *)self;
	pgs_renderer_begin_async_transfer(r);
	granite_cmdbuf_begin_region(r->async_transfer_cmd, "AttributeFlush", NULL);
	granite_cmdbuf_copy_buffer(r->async_transfer_cmd, dst, offset, src, offset, size);
	granite_cmdbuf_end_region(r->async_transfer_cmd);
}

/* What pgs_scratch.c needs of the device and the frame's transfer. */
static pgs_scratch_host pgs_renderer_scratch_host(pgs_renderer *r)
{
	pgs_scratch_host host;
	host.create = pgs_scratch_create;
	host.map = pgs_scratch_map;
	host.unmap = pgs_scratch_unmap;
	host.transfer_update = pgs_scratch_transfer_update;
	host.transfer_copy = pgs_scratch_transfer_copy;
	host.user = r;
	host.retired = &r->retired_scratch;
	host.retired_attribute = &r->retired_attribute_scratch;
	host.done = (uint64_t)retro_atomic_load_acquire_64(&r->timeline_value);
	host.alignment = r->buffers.ssbo_alignment;
	host.attribute_size = r->attribute_scratch_size;
	return host;
}

static void pgs_renderer_flush_attribute_scratch(pgs_renderer *r, pgs_attribute_scratch *scratch)
{
	const pgs_scratch_host host = pgs_renderer_scratch_host(r);
	pgs_attribute_scratch_flush(&host, scratch);
}

static void pgs_renderer_reserve_attribute_scratch(pgs_renderer *r, VkDeviceSize size, pgs_attribute_scratch *scratch)
{
	const pgs_scratch_host host = pgs_renderer_scratch_host(r);
	pgs_attribute_scratch_reserve(&host, scratch, size);
}

static void pgs_renderer_commit_attribute_scratch(pgs_renderer *r, VkDeviceSize size, pgs_attribute_scratch *scratch)
{
	r->stats.allocated_scratch_memory += size;
	scratch->host.offset += size;
}

static VkDeviceSize pgs_renderer_allocate_device_scratch(pgs_renderer *r, VkDeviceSize size, pgs_scratch_arena *scratch,
	const void *data)
{
	const pgs_scratch_host host = pgs_renderer_scratch_host(r);
	r->stats.allocated_scratch_memory += size;
	return pgs_scratch_alloc(&host, scratch, size, data);
}

void pgs_renderer_wait_timeline(pgs_renderer *r, uint64_t value)
{
	/* Blocking on the GPU, not working: split out so the transfer zone
	 * reports CPU cost rather than stall. */
	int zone = PROFILE_ZONE_BEGIN(ZONE_GS_SYNC);
	while ((uint64_t)retro_atomic_load_acquire_64(&r->timeline_value) < value)
	{
		int key = retro_eventcount_prepare_wait(&r->signalled_event);
		if ((uint64_t)retro_atomic_load_acquire_64(&r->timeline_value) >= value)
		{
			retro_eventcount_cancel_wait(&r->signalled_event);
			break;
		}
		retro_eventcount_commit_wait(&r->signalled_event, key);
	}
	PROFILE_ZONE_END(ZONE_GS_SYNC, zone);
}

static uint64_t pgs_renderer_semaphore_value(const pgs_renderer *r, const granite_semaphore *sem)
{
	uint64_t value = 0;
	if (r->device->table->vkGetSemaphoreCounterValue(r->device->device, sem->semaphore, &value) != VK_SUCCESS)
		return 0;
	return value;
}

uint64_t pgs_renderer_query_timeline(pgs_renderer *r)
{
	/* (vkGetSemaphoreCounterValue goes to the kernel: spammed it costs) */
	return (uint64_t)retro_atomic_load_acquire_64(&r->timeline_value);
}

static void pgs_renderer_push_qword_clear(pgs_renderer *r, granite_buffer_handle *buffer, VkDeviceSize offset)
{
	if (r->use_bda)
	{
		if (pgs_grow((void **)&r->qword_clears, &r->qword_clears_capacity, r->num_qword_clears + 1, sizeof(uint64_t)))
			r->qword_clears[r->num_qword_clears++] = buffer->state.bda + offset;
	}
	else if (pgs_grow((void **)&r->qword_fills, &r->qword_fills_capacity, r->num_qword_fills + 1,
	                  sizeof(pgs_qword_fill)))
	{
		/* (its reference the queue's until flushed) */
		granite_buffer_retain(buffer);
		r->qword_fills[r->num_qword_fills].buffer = buffer;
		r->qword_fills[r->num_qword_fills].offset = offset;
		r->num_qword_fills++;
	}
}

static void pgs_renderer_push_qword_va(pgs_renderer *r, uint64_t va)
{
	if (pgs_grow((void **)&r->qword_clears, &r->qword_clears_capacity, r->num_qword_clears + 1, sizeof(uint64_t)))
		r->qword_clears[r->num_qword_clears++] = va;
}

static void pgs_renderer_ensure_clear_cmd(pgs_renderer *r)
{
	/* (async compute for binning and the like was tried: not much use) */
	const int first_clear_cmd = !r->clear_cmd;
	pgs_renderer_ensure_cmd(r, &r->clear_cmd, GRANITE_QUEUE_GRAPHICS);
	if (first_clear_cmd)
		granite_cmdbuf_begin_region(r->clear_cmd, "clear-memory", NULL);
}

static void pgs_renderer_flush_qword_clears(pgs_renderer *r)
{
	pgs_dispatch_ctx ctx;
	uint32_t count;
	VkDeviceSize offset;
	size_t i;

	pgs_renderer_ensure_clear_cmd(r);

	if (!r->use_bda)
	{
		ctx = pgs_renderer_dispatch_ctx(r, r->clear_cmd);
		pgs_dispatch_qword_fills(&ctx, r->qword_fills, r->num_qword_fills);
		for (i = 0; i < r->num_qword_fills; i++)
			granite_buffer_release((granite_buffer_handle *)r->qword_fills[i].buffer);
		r->num_qword_fills = 0;
		return;
	}

	count = (uint32_t)r->num_qword_clears;
	offset = pgs_renderer_allocate_device_scratch(r, count * sizeof(uint64_t), &r->buffers.rebar_scratch,
	                                              r->qword_clears);
	ctx = pgs_renderer_dispatch_ctx(r, r->clear_cmd);
	pgs_dispatch_qword_clears(&ctx, r->shaders.qword_clear, r->buffers.rebar_scratch.buffer, offset, count,
	                          r->device->gpu_props.limits.maxComputeWorkGroupCount[0]);
	r->num_qword_clears = 0;
}

void pgs_renderer_flush_submit(pgs_renderer *r, uint64_t value)
{
	if (!r->device)
		return;

	memset(&r->stats, 0, sizeof(r->stats));

	pgs_renderer_flush_attribute_scratch(r, &r->buffers.pos_scratch);
	pgs_renderer_flush_attribute_scratch(r, &r->buffers.attr_scratch);
	pgs_renderer_flush_attribute_scratch(r, &r->buffers.prim_scratch);

	/* copies may hold scratch the direct command buffer must not outlive */
	if (r->direct_cmd)
		pgs_renderer_flush_transfer(r);

	/* (before the async transfer: it may take one) */
	if (r->num_qword_clears || r->num_qword_fills)
		pgs_renderer_flush_qword_clears(r);

	if (r->async_transfer_cmd)
	{
		granite_semaphore sem;
		memset(&sem, 0, sizeof(sem));
		granite_cmdbuf_end_region(r->async_transfer_cmd);
		granite_device_submit(r->device, &r->async_transfer_cmd, 1, &sem);
		granite_device_add_wait_semaphore(r->device, GRANITE_QUEUE_GRAPHICS, sem,
		                                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
		                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		                                  1);
	}

	if (r->clear_cmd)
	{
		/* (without buffer device address the clears were fills) */
		granite_cmdbuf_barrier(r->clear_cmd, r->use_bda ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT :
		                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
		                       r->use_bda ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT :
		                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
		                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
		                       VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
		granite_cmdbuf_end_region(r->clear_cmd);
		granite_device_submit(r->device, &r->clear_cmd, 0, NULL);
	}

	if (r->triangle_setup_cmd)
	{
		granite_cmdbuf_barrier(r->triangle_setup_cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
		                       VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
		granite_device_submit(r->device, &r->triangle_setup_cmd, 0, NULL);
	}

	if (r->heuristic_cmd)
	{
		granite_cmdbuf_barrier(r->heuristic_cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
		granite_device_submit(r->device, &r->heuristic_cmd, 0, NULL);
	}

	if (r->binning_cmd)
	{
		granite_cmdbuf_barrier(r->binning_cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
		granite_device_submit(r->device, &r->binning_cmd, 0, NULL);
	}

	if (r->direct_cmd)
		granite_device_submit(r->device, &r->direct_cmd, 0, NULL);

	if (value && !r->timeline.semaphore)
	{
		/* the slot's last fence is the value PGS_MAX_SUBMIT_FENCES back */
		uint32_t slot = (uint32_t)(value % PGS_MAX_SUBMIT_FENCES);
		if (value > PGS_MAX_SUBMIT_FENCES)
		{
			pgs_renderer_wait_timeline(r, value - PGS_MAX_SUBMIT_FENCES);
			r->device->table->vkResetFences(r->device->device, 1, &r->submit_fences[slot]);
		}
		granite_device_submit_empty_signal(r->device, GRANITE_QUEUE_GRAPHICS, r->submit_fences[slot]);
	}

	if (value)
	{
		if (r->timeline.semaphore)
		{
			granite_semaphore binary = granite_device_timeline_as_binary(&r->timeline, value);
			granite_device_submit_empty(r->device, GRANITE_QUEUE_GRAPHICS, &binary);
		}
		retro_atomic_store_release_64(&r->last_submitted_timeline, (int64_t)value);
		retro_eventcount_notify(&r->submitted_event);
		/* Every scratch set aside so far is done with when this value
		 * signals: the command buffers using it went in above. So is every
		 * upload ring room closed since, and the open one so far. */
		pgs_scratch_pool_release(&r->retired_scratch, value);
		pgs_scratch_pool_release(&r->retired_attribute_scratch, value);
		pgs_upload_ring_release(&r->upload_ring, value);
		/* Only a pool used up since the last signal waits on this value;
		 * otherwise the signal, an empty submission of its own, says
		 * nothing anyone reads. The value stays until it does. */
		if (r->descriptor_timeline.semaphore && r->exhausted_count &&
		    r->exhausted_pools[(r->exhausted_first + r->exhausted_count - 1) % PGS_EXHAUSTED_POOLS].timeline ==
		    r->next_descriptor_timeline_signal)
		{
			granite_semaphore binary =
				granite_device_timeline_as_binary(&r->descriptor_timeline, r->next_descriptor_timeline_signal++);
			granite_device_submit_empty(r->device, GRANITE_QUEUE_GRAPHICS, &binary);
		}
	}

	/* a delayed sync point between CPU and GPU: garbage collected here */
	pgs_renderer_drain_compilation_tasks_nonblock(r);
	granite_device_next_frame_context(r->device);
}

/* --- textures ------------------------------------------------------------------ */

void pgs_renderer_recycle_image(pgs_renderer *r, granite_image_handle *image)
{
	/* (until the pass is flushed: an invalidate does not mean the texture
	 * is safe from reuse) */
	if (granite_image_width(image, 0) <= PGS_RECYCLED_IMAGE_MAX_DIM &&
	    granite_image_height(image, 0) <= PGS_RECYCLED_IMAGE_MAX_DIM &&
	    pgs_grow((void **)&r->recycled_image_handles, &r->recycled_image_capacity,
	             r->num_recycled_image_handles + 1, sizeof(granite_image_handle *)))
		r->recycled_image_handles[r->num_recycled_image_handles++] = image;
	else
		granite_image_release(image);
}

granite_image_handle *pgs_renderer_copy_cached_texture(pgs_renderer *r, const granite_image_handle *img,
	const VkRect2D *rect, granite_image_handle *previous)
{
	granite_cmdbuf *cmd;
	struct granite_image_info info;
	granite_image_handle *copy_img;
	int reused = 0;

	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	cmd = r->direct_cmd;

	info = img->state.info;
	info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	info.width = rect->extent.width;
	info.height = rect->extent.height;
	info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	info.misc |= GRANITE_IMAGE_MISC_FORCE_ARRAY_BIT;

	/* The last frame's copy taken again when it is the same kind of image;
	 * what it held is not read (UNDEFINED below), but the scanout sampling
	 * it then is waited for. */
	if (previous)
	{
		const struct granite_image_info *p = &previous->state.info;
		reused = p->width == info.width && p->height == info.height && p->depth == info.depth &&
		         p->levels == info.levels && p->format == info.format && p->type == info.type &&
		         p->layers == info.layers && p->usage == info.usage && p->samples == info.samples &&
		         p->flags == info.flags && p->misc == info.misc;
	}
	if (reused)
		copy_img = previous;
	else
	{
		if (previous)
			granite_image_release(previous);
		copy_img = granite_device_create_image(r->device, &info, NULL);
	}
	if (!copy_img)
		return NULL;
	granite_device_name_image(r->device, copy_img, "Sharp Backbuffer");

	granite_cmdbuf_begin_region(cmd, "Sharp Backbuffer Copy", NULL);
	granite_cmdbuf_image_barrier_handle(cmd, img, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
	                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
	                                    VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_READ_BIT);
	granite_cmdbuf_image_barrier_handle(cmd, copy_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	                                    reused ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
	                                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : 0,
	                                    0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	{
		VkOffset3D dst_offset, src_offset;
		VkExtent3D extent;
		VkImageSubresourceLayers layers;
		memset(&dst_offset, 0, sizeof(dst_offset));
		src_offset.x = rect->offset.x;
		src_offset.y = rect->offset.y;
		src_offset.z = 0;
		extent.width = rect->extent.width;
		extent.height = rect->extent.height;
		extent.depth = 1;
		layers.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		layers.mipLevel = 0;
		layers.baseArrayLayer = 0;
		layers.layerCount = info.layers;
		granite_cmdbuf_copy_image(cmd, copy_img, img, &dst_offset, &src_offset, &extent, &layers, &layers);
	}
	granite_cmdbuf_image_barrier_handle(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	                                    VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
	                                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
	granite_cmdbuf_image_barrier_handle(cmd, copy_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	                                    VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
	                                    VK_ACCESS_TRANSFER_WRITE_BIT,
	                                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
	                                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
	granite_cmdbuf_end_region(cmd);
	return copy_img;
}

/* The size an image counts for in the slab: its base level. */
static VkDeviceSize pgs_recycled_image_size(uint32_t width, uint32_t height, uint32_t layers)
{
	return (VkDeviceSize)width * height * layers * sizeof(uint32_t);
}

static granite_image_handle *pgs_renderer_pull_image_from_slab(pgs_renderer *r, uint32_t width, uint32_t height,
	uint32_t levels, uint32_t samples)
{
	const uint32_t layers = samples > 1 ? samples + 1 : 1;
	pgs_recycled_image *entry;
	granite_image_handle *image;
	unsigned id;
	if (width == 0 || height == 0 || width > PGS_RECYCLED_IMAGE_MAX_DIM || height > PGS_RECYCLED_IMAGE_MAX_DIM)
		return NULL;
	assert(levels == 1 || samples == 1);
	assert(levels > 0);
	id = pgs_image_slab_take(r->image_slab_index, width, height, levels, layers);
	if (id == PGS_IMAGE_SLAB_NONE)
		return NULL;
	entry = &r->recycled_image_pool[id];
	assert(entry->image);
	assert(r->total_image_slab_size >= pgs_recycled_image_size(width, height, layers));
	r->total_image_slab_size -= pgs_recycled_image_size(width, height, layers);
	image = entry->image;
	entry->image = NULL;
	return image;
}

void pgs_renderer_flush_slab_cache(pgs_renderer *r)
{
	unsigned i;
	if (r->recycled_image_pool)
		for (i = 0; i < PGS_IMAGE_SLAB_SLOTS; i++)
			pgs_release_image(&r->recycled_image_pool[i].image);
	if (r->image_slab_index)
		pgs_image_slab_reset(r->image_slab_index);
	r->total_image_slab_size = 0;
}

static void pgs_renderer_move_images_to_slab(pgs_renderer *r)
{
	size_t i;
	for (i = 0; i < r->num_recycled_image_handles; i++)
	{
		granite_image_handle *handle = r->recycled_image_handles[i];
		pgs_recycled_image entry, *slot;
		int evicted;
		unsigned id;
		entry.width = granite_image_width(handle, 0);
		entry.height = granite_image_height(handle, 0);
		entry.levels = handle->state.info.levels;
		entry.layers = handle->state.info.layers;
		id = pgs_image_slab_give(r->image_slab_index, entry.width, entry.height, entry.levels, entry.layers,
		                         &evicted);
		slot = &r->recycled_image_pool[id];
		if (evicted)
		{
			assert(slot->image);
			r->total_image_slab_size -= pgs_recycled_image_size(slot->width, slot->height, slot->layers);
			pgs_release_image(&slot->image);
		}
		else
			assert(!slot->image);
		r->total_image_slab_size += pgs_recycled_image_size(entry.width, entry.height, entry.layers);
		entry.image = handle;
		*slot = entry;
		r->recycled_image_handles[i] = NULL;
	}
	r->num_recycled_image_handles = 0;

	if (r->total_image_slab_size > r->image_slab_high_water_mark)
		r->image_slab_high_water_mark = r->total_image_slab_size;

	/* An exhausted pool: everything flushed and started over (should not
	 * happen in normal use). */
	if (r->total_image_slab_size > r->max_image_slab_size)
		pgs_renderer_flush_slab_cache(r);
}

granite_image_handle *pgs_renderer_create_cached_texture(pgs_renderer *r, const pgs_texture_descriptor *desc)
{
	granite_image_handle *img;
	pgs_texture_upload_source *upload;

	if (!r->device)
		return NULL;

	assert(desc->rect.width && desc->rect.height);

	img = pgs_renderer_pull_image_from_slab(r, desc->rect.width, desc->rect.height, desc->rect.levels, desc->samples);
	if (!img)
	{
		struct granite_image_info info;
		granite_image_info_sampled(&info, desc->rect.width, desc->rect.height, VK_FORMAT_R8G8B8A8_UNORM);
		info.levels = desc->rect.levels;
		info.layers = desc->samples;
		if (desc->samples > 1)
			info.layers++;
		info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
		info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		info.misc |= GRANITE_IMAGE_MISC_PER_LEVEL_VIEWS_BIT;
		/* (mips ignored: a crude heuristic) */
		r->stats.allocated_image_memory += (VkDeviceSize)info.width * info.height * info.layers * sizeof(uint32_t);
		img = granite_device_create_image(r->device, &info, NULL);
		if (!img)
			return NULL;
	}

	if (r->device->debug_marker_sensitive)
	{
		/* (in a capture tool) */
		char name_str[128];
		snprintf(name_str, sizeof(name_str), "%s%s - [%u x %u] + (%u, %u) - 0x%x - bank %u @ %u - %s",
		         pgs_psm_name(PGS_REG_FIELD(desc->tex0, 20, 6)), desc->samples > 1 ? " (SSAA)" : "",
		         desc->rect.width, desc->rect.height, desc->rect.x, desc->rect.y,
		         (uint32_t)rr5_render_texture_base(desc->tex0, r->field_display_width) * PGS_BLOCK_ALIGNMENT_BYTES,
		         desc->palette_bank, PGS_REG_FIELD(desc->tex0, 56, 5), pgs_psm_name(PGS_REG_FIELD(desc->tex0, 55, 1)));
		granite_device_name_image(r->device, img, name_str);
	}

	/* (its layout transitions queued with it; the queue holds a reference) */
	upload = pgs_upload_queue_push(&r->texture_uploads, img);
	if (!upload)
	{
		granite_image_release(img);
		return NULL;
	}
	upload->tex0 = desc->tex0;
	upload->texa = desc->texa;
	upload->clamp = desc->clamp;
	upload->miptbp1_3 = desc->miptbp1_3;
	upload->miptbp4_6 = desc->miptbp4_6;
	upload->rect_x = desc->rect.x;
	upload->rect_y = desc->rect.y;
	upload->rect_width = desc->rect.width;
	upload->rect_height = desc->rect.height;
	upload->base0 = (uint32_t)rr5_render_texture_base(desc->tex0, r->field_display_width);
	upload->palette_bank = desc->palette_bank;
	upload->latest_palette_bank = desc->latest_palette_bank;
	upload->samples = desc->samples;
	upload->hash = desc->hash;
	return img;
}

/* The pass's analyses are in no buffer any more */
static void pgs_renderer_release_analysis_buffers(pgs_renderer *r)
{
	if (r->analysis_dispatches.buffer)
		granite_buffer_release((granite_buffer_handle *)r->analysis_dispatches.buffer);
	if (r->analysis_lists.buffer)
		granite_buffer_release((granite_buffer_handle *)r->analysis_lists.buffer);
	memset(&r->analysis_dispatches, 0, sizeof(r->analysis_dispatches));
	memset(&r->analysis_lists, 0, sizeof(r->analysis_lists));
}

/* @size bytes more of @range, at @offset of @buffer; 0 when it is in another
 * buffer. (A pass's are cut one after the other.) */
static int pgs_renderer_extend_range(pgs_buffer_range *range, granite_buffer_handle *buffer, VkDeviceSize offset,
	VkDeviceSize size)
{
	if (!range->buffer)
	{
		granite_buffer_retain(buffer);
		range->buffer = buffer;
		range->offset = offset;
	}
	else if (range->buffer != buffer)
		return 0;
	range->size = offset + size - range->offset;
	return 1;
}

/* Without buffer device addresses: the dispatch in one buffer (the
 * indirect arguments' own, as D3D12 takes them from none that is written
 * meanwhile), the blocks taken and their list in another, the same two for
 * all of a pass's textures. 0 where a scratch arena went on to its next
 * buffer in the middle of a pass: the texture is uploaded whole. */
static int pgs_renderer_allocate_upload_offsets(pgs_renderer *r, pgs_texture_analysis *analysis,
	pgs_texture_upload_source *upload, uint32_t num_blocks, uint32_t qword_blocks)
{
	const VkDeviceSize list_size = sizeof(uvec4) + num_blocks * sizeof(uvec2);
	const VkDeviceSize dispatch = pgs_renderer_allocate_device_scratch(r, sizeof(uvec4), &r->buffers.indirect_scratch,
	                                                                   NULL);
	VkDeviceSize bits, alignment = r->buffers.ssbo_alignment ? r->buffers.ssbo_alignment : 1, list;
	uint32_t i;
	/* (the list starts where a storage buffer may, as the upload binds it) */
	const VkDeviceSize bits_size = (qword_blocks * sizeof(uvec4) + alignment - 1) / alignment * alignment;
	bits = pgs_renderer_allocate_device_scratch(r, bits_size + list_size, &r->buffers.device_scratch, NULL);
	list = bits + bits_size;

	if (!pgs_renderer_extend_range(&r->analysis_dispatches, r->buffers.indirect_scratch.buffer, dispatch,
	                               sizeof(uvec4)) ||
	    !pgs_renderer_extend_range(&r->analysis_lists, r->buffers.device_scratch.buffer, bits, bits_size + list_size))
		return 0;

	analysis->indirect_dispatch_va = dispatch - r->analysis_dispatches.offset;
	analysis->indirect_bitmask_va = bits - r->analysis_lists.offset;
	analysis->indirect_workgroups_va = list - r->analysis_lists.offset;
	pgs_renderer_push_qword_clear(r, r->buffers.indirect_scratch.buffer, dispatch);
	for (i = 0; i < qword_blocks; i++)
		pgs_renderer_push_qword_clear(r, r->buffers.device_scratch.buffer, bits + sizeof(uvec4) * i);
	pgs_renderer_push_qword_clear(r, r->buffers.device_scratch.buffer, list);
	pgs_upload_set_indirection(upload, r->buffers.device_scratch.buffer, list, list_size,
	                           r->buffers.indirect_scratch.buffer, dispatch);
	return 1;
}

static void pgs_renderer_allocate_upload_indirection(pgs_renderer *r, pgs_texture_analysis *analysis,
	pgs_texture_upload_source *upload)
{
	const uint32_t horiz_blocks = (upload->rect_width + 7) / 8;
	const uint32_t vert_blocks = (upload->rect_height + 7) / 8;
	const uint32_t num_blocks = horiz_blocks * vert_blocks;
	const uint32_t qword_blocks = (num_blocks + 127) / 128;
	VkDeviceSize indirect_workgroups_offset, bit_block_offset, workgroups_offset;
	granite_buffer_handle *indirect;
	uint32_t i;

	memset(analysis, 0, sizeof(*analysis));
	analysis->flags = PGS_TEXTURE_ANALYSIS_ENABLED_BIT;
	analysis->block_stride_layers = horiz_blocks;
	analysis->block_stride_layers |= upload->image->state.info.layers << 16u;
	analysis->base_xy = (upload->rect_x & 0xffffu) | ((upload->rect_y & 0xffffu) << 16u);
	analysis->size_minus_1.x = upload->rect_width - 1u;
	analysis->size_minus_1.y = upload->rect_height - 1u;

	if (!r->use_bda)
	{
		if (!pgs_renderer_allocate_upload_offsets(r, analysis, upload, num_blocks, qword_blocks))
			analysis->flags = 0;
		return;
	}

	indirect_workgroups_offset = pgs_renderer_allocate_device_scratch(r, sizeof(uvec4), &r->buffers.device_scratch,
	                                                                  NULL);
	analysis->indirect_dispatch_va = r->buffers.device_scratch.buffer->state.bda + indirect_workgroups_offset;
	indirect = r->buffers.device_scratch.buffer;
	pgs_renderer_push_qword_va(r, analysis->indirect_dispatch_va);

	bit_block_offset = pgs_renderer_allocate_device_scratch(r, qword_blocks * sizeof(uvec4),
	                                                        &r->buffers.device_scratch, NULL);
	analysis->indirect_bitmask_va = r->buffers.device_scratch.buffer->state.bda + bit_block_offset;
	for (i = 0; i < qword_blocks; i++)
		pgs_renderer_push_qword_va(r, analysis->indirect_bitmask_va + sizeof(uvec4) * i);

	workgroups_offset = pgs_renderer_allocate_device_scratch(r, sizeof(uvec4) + num_blocks * sizeof(uvec2),
	                                                         &r->buffers.device_scratch, NULL);
	analysis->indirect_workgroups_va = r->buffers.device_scratch.buffer->state.bda + workgroups_offset;
	pgs_upload_set_indirection(upload, r->buffers.device_scratch.buffer, workgroups_offset,
	                           sizeof(uvec4) + num_blocks * sizeof(uvec2), indirect, indirect_workgroups_offset);
	pgs_renderer_push_qword_va(r, analysis->indirect_workgroups_va);
}

void pgs_renderer_commit_cached_texture(pgs_renderer *r, uint32_t tex_info_index, int sampler_feedback)
{
	/* (no stray flush between create_cached_texture and this) */
	assert(r->texture_uploads.count);

	if (sampler_feedback && r->sampler_feedback_program && tex_info_index < PGS_MAX_TEXTURES)
	{
		if (r->num_texture_analysis < tex_info_index + 1)
		{
			memset(r->texture_analysis + r->num_texture_analysis, 0,
			       (tex_info_index + 1 - r->num_texture_analysis) * sizeof(pgs_texture_analysis));
			r->num_texture_analysis = tex_info_index + 1;
		}
		pgs_renderer_allocate_upload_indirection(r, &r->texture_analysis[tex_info_index],
		                                         pgs_upload_queue_back(&r->texture_uploads));
	}

	/* (flushes put off: the upload may still change with the tracker) */
	pgs_renderer_check_flush_stats(r);
}

void pgs_renderer_promote_cached_texture_upload_cpu(pgs_renderer *r, const pgs_page_rect *rect)
{
	pgs_texture_upload_source *upload;
	const uint8_t *vram;
	uint32_t scratch_size;
	VkDeviceSize offset;

	assert(r->texture_uploads.count);
	upload = pgs_upload_queue_back(&r->texture_uploads);

	assert(rect->page_width == 1 && rect->page_height == 1);
	vram = (const uint8_t *)pgs_renderer_begin_host_vram_access(r);
	vram += (rect->base_page * PGS_PAGE_SIZE) & (r->vram_size - 1);

	/* only what is needed copied */
	scratch_size = 32 - compat_clz_u32(rect->block_mask);
	scratch_size *= PGS_BLOCK_ALIGNMENT_BYTES;

	offset = pgs_renderer_allocate_device_scratch(r, scratch_size, &r->buffers.rebar_scratch, vram);
	pgs_upload_set_scratch(upload, r->buffers.rebar_scratch.buffer, offset, scratch_size);
}

void *pgs_renderer_begin_host_vram_access(pgs_renderer *r)
{
	if (!r->device)
		return NULL;
	return granite_device_map_buffer(r->device, r->buffers.cpu,
	                                 GRANITE_MEMORY_ACCESS_READ_BIT | GRANITE_MEMORY_ACCESS_WRITE_BIT);
}

void pgs_renderer_end_host_write_vram_access(pgs_renderer *r)
{
	if (!r->device)
		return;
	granite_device_unmap_buffer(r->device, r->buffers.cpu, GRANITE_MEMORY_ACCESS_WRITE_BIT);
}

void pgs_renderer_flush_host_vram_copy(pgs_renderer *r, uint32_t *block_masks, size_t num_words)
{
	const size_t first = pgs_mask_first_set_word(block_masks, num_words);
	VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_COPY_BIT;
	int invalidate_super_sampling;
	pgs_dispatch_ctx ctx;
	granite_cmdbuf *cmd;

	if (first == num_words)
		return;
	if (r->buffers.gpu == r->buffers.cpu)
	{
		memset(block_masks + first, 0, (num_words - first) * sizeof(uint32_t));
		return;
	}

	pgs_renderer_begin_async_transfer(r);
	cmd = r->async_transfer_cmd;
	granite_cmdbuf_begin_region(cmd, "flush-host-vram-copy", NULL);

	invalidate_super_sampling = pgs_renderer_can_super_sample(r);
	if (invalidate_super_sampling)
		stages |= VK_PIPELINE_STAGE_2_CLEAR_BIT;

	ctx = pgs_renderer_dispatch_ctx(r, cmd);
	pgs_dispatch_copy_blocks(&ctx, r->buffers.gpu, r->buffers.cpu, block_masks, first, num_words,
	                         invalidate_super_sampling, PGS_BLOCK_ALIGNMENT_BYTES);
	r->stats.num_copies++;

	granite_cmdbuf_barrier(cmd, stages, VK_ACCESS_2_TRANSFER_WRITE_BIT, stages,
	                       VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
	granite_cmdbuf_end_region(cmd);
	pgs_renderer_check_flush_stats(r);
}

void pgs_renderer_flush_readback(pgs_renderer *r, uint32_t *page_masks, size_t num_words)
{
	const size_t first = pgs_mask_first_set_word(page_masks, num_words);
	pgs_dispatch_ctx ctx;
	granite_cmdbuf *cmd;

	if (first == num_words)
		return;
	if (r->buffers.gpu == r->buffers.cpu)
	{
		memset(page_masks + first, 0, (num_words - first) * sizeof(uint32_t));
		return;
	}

	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	cmd = r->direct_cmd;
	granite_cmdbuf_begin_region(cmd, "flush-readback", NULL);

	ctx = pgs_renderer_dispatch_ctx(r, cmd);
	pgs_dispatch_copy_blocks(&ctx, r->buffers.cpu, r->buffers.gpu, page_masks, first, num_words, 0, PGS_PAGE_SIZE);
	r->stats.num_copies++;

	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
	                       VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
	granite_cmdbuf_end_region(cmd);
	pgs_renderer_check_flush_stats(r);
}

void pgs_renderer_ensure_cmd(pgs_renderer *r, granite_cmdbuf **cmd, unsigned queue)
{
	if (!*cmd)
		*cmd = granite_device_request_command_buffer(r->device, queue);
}

static granite_bindless_pool *pgs_renderer_get_bindless_pool(pgs_renderer *r)
{
	/* Without timeline semaphores a pool's value is the main timeline's. */
	const uint64_t progress = r->descriptor_timeline.semaphore ?
		pgs_renderer_semaphore_value(r, &r->descriptor_timeline) : pgs_renderer_query_timeline(r);

	if (r->exhausted_count && progress >= r->exhausted_pools[r->exhausted_first].timeline)
	{
		granite_bindless_pool *ret = r->exhausted_pools[r->exhausted_first].pool;
		r->exhausted_pools[r->exhausted_first].pool = NULL;
		r->exhausted_pools[r->exhausted_first].timeline = 0;
		r->exhausted_first = (r->exhausted_first + 1) % PGS_EXHAUSTED_POOLS;
		r->exhausted_count--;
		if (ret)
			granite_bindless_pool_reset(ret);
		return ret;
	}
	else if (r->num_spare_pools)
	{
		granite_bindless_pool *ret = r->spare_pools[--r->num_spare_pools];
		r->spare_pools[r->num_spare_pools] = NULL;
		return ret;
	}
	/* one set a pool, the render passes' texture ranges within it */
	return granite_device_create_bindless_pool(r->device, 1, GRANITE_NUM_BINDINGS_BINDLESS_VARYING);
}

/* --- what the passes in C read of the renderer ---------------------------- */

static VkDeviceSize pgs_bind_scratch_alloc(void *self, VkDeviceSize size, const granite_buffer_handle **buffer)
{
	pgs_renderer *r = (pgs_renderer *)self;
	const VkDeviceSize offset = pgs_renderer_allocate_device_scratch(r, size, &r->buffers.device_scratch, NULL);
	*buffer = r->buffers.device_scratch.buffer;
	return offset;
}

static VkDeviceSize pgs_bind_indirect_alloc(void *self, VkDeviceSize size, const granite_buffer_handle **buffer)
{
	pgs_renderer *r = (pgs_renderer *)self;
	const VkDeviceSize offset =
		pgs_renderer_allocate_device_scratch(r, size, &r->buffers.indirect_scratch, NULL);
	*buffer = r->buffers.indirect_scratch.buffer;
	return offset;
}

static void pgs_bind_qword_clear(void *self, const granite_buffer_handle *buffer, VkDeviceSize offset)
{
	pgs_renderer *r = (pgs_renderer *)self;
	/* (indirect_alloc's) */
	VK_ASSERT(buffer == r->buffers.indirect_scratch.buffer);
	(void)buffer;
	pgs_renderer_push_qword_clear(r, r->buffers.indirect_scratch.buffer, offset);
}

static granite_bindless_pool *pgs_bind_bindless_pool(void *self, int fresh)
{
	pgs_renderer *r = (pgs_renderer *)self;
	if (fresh)
	{
		/* Without timeline semaphores: the next value submitted, which
		 * follows every use of the pool. One pushed out for room goes,
		 * destroyed when the GPU is done. */
		pgs_exhausted_pool used;
		granite_bindless_pool *out = NULL;
		used.pool = r->bindless_allocator;
		used.timeline = r->descriptor_timeline.semaphore ? r->next_descriptor_timeline_signal :
		                (uint64_t)retro_atomic_load_relaxed_64(&r->last_submitted_timeline) + 1;
		if (r->exhausted_count == PGS_EXHAUSTED_POOLS)
		{
			out = r->exhausted_pools[r->exhausted_first].pool;
			r->exhausted_pools[r->exhausted_first].pool = NULL;
			r->exhausted_first = (r->exhausted_first + 1) % PGS_EXHAUSTED_POOLS;
			r->exhausted_count--;
		}
		r->exhausted_pools[(r->exhausted_first + r->exhausted_count) % PGS_EXHAUSTED_POOLS] = used;
		r->exhausted_count++;
		granite_device_release_bindless_pool(r->device, out);
		r->bindless_allocator = pgs_renderer_get_bindless_pool(r);
	}
	else if (!r->bindless_allocator)
		r->bindless_allocator = pgs_renderer_get_bindless_pool(r);
	return r->bindless_allocator;
}

/* What pgs_bind.c reads of the renderer, for one pass: @ds the dispatch
 * context of the shading's command buffer (kept by the caller). */
static pgs_bind_ctx pgs_renderer_bind_ctx(pgs_renderer *r, const pgs_dispatch_ctx *ds)
{
	pgs_bind_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.dispatch = ds;
	ctx.triangle_setup = r->triangle_setup_cmd;
	ctx.heuristic = r->heuristic_cmd;
	ctx.binning = r->binning_cmd;
	ctx.has_16bit = r->has_16bit;
	ctx.has_indexing = r->has_indexing;
	ctx.scratch_alloc = pgs_bind_scratch_alloc;
	ctx.indirect_alloc = pgs_bind_indirect_alloc;
	ctx.qword_clear = pgs_bind_qword_clear;
	ctx.bindless_pool = pgs_bind_bindless_pool;
	ctx.user = r;
	ctx.fixed_rcp_lut = &r->buffers.fixed_rcp_lut_view;
	ctx.float_rcp_lut = &r->buffers.float_rcp_lut_view;
	ctx.phase_lut = r->buffers.phase_lut;
	ctx.blank_texture = r->blank_texture;
	ctx.pos.buffer = r->buffers.pos_scratch.gpu_buffer;
	ctx.pos.offset = r->buffers.pos_scratch.host.offset;
	ctx.pos.size = 0;
	ctx.attr.buffer = r->buffers.attr_scratch.gpu_buffer;
	ctx.attr.offset = r->buffers.attr_scratch.host.offset;
	ctx.attr.size = 0;
	ctx.prim.buffer = r->buffers.prim_scratch.gpu_buffer;
	ctx.prim.offset = r->buffers.prim_scratch.host.offset;
	ctx.prim.size = 0;
	return ctx;
}

/* (a range of the device scratch, held with the buffer it was cut from:
 * the scratch may have moved on to another arena since) */
static void pgs_renderer_scratch_from_range(pgs_scratch_ref *scratch, const pgs_buffer_range *range)
{
	pgs_buffer_range_hold(&scratch->buffer, range);
	scratch->offset = range->offset;
	scratch->size = range->size;
}

/* What the passes in C (pgs_dispatch.c) read of the renderer, for one
 * call; @cmd may be NULL where no command is recorded. */
pgs_dispatch_ctx pgs_renderer_dispatch_ctx(const pgs_renderer *r, granite_cmdbuf *cmd)
{
	pgs_dispatch_ctx ctx;
	const granite_device_features *features = &r->device->ext;
	memset(&ctx, 0, sizeof(ctx));
	ctx.cmd = cmd;
	ctx.vram = r->buffers.gpu;
	ctx.vram_size = r->vram_size;
	ctx.prim = r->buffers.prim;
	ctx.pos = r->buffers.pos;
	ctx.attr = r->buffers.attr;
	ctx.subgroup_caps = &r->device->pipeline_builder.caps;
	ctx.subgroup_size = features->vk11_props.subgroupSize;
	ctx.max_workgroup_size_x = r->device->gpu_props.limits.maxComputeWorkGroupSize[0];
	ctx.max_workgroup_invocations = r->device->gpu_props.limits.maxComputeWorkGroupInvocations;
	ctx.bound_texture_has_array = r->bound_texture_has_array;
	ctx.field_aware_super_sampling = r->field_aware_super_sampling;
	ctx.super_sampled_copies_only = r->super_sampled_copies_only;
	ctx.debug_markers = r->device->debug_marker_sensitive;
	ctx.can_super_sample = pgs_renderer_can_super_sample(r);
	ctx.ubershader = r->ubershader_program;
	ctx.ubershader_dynamic = r->ubershader_dynamic;
	ctx.work_list_single_sample = r->work_list_single_sample.buffer;
	ctx.work_list_single_sample_offset = r->work_list_single_sample.offset;
	ctx.work_list_super_sample = r->work_list_super_sample.buffer;
	ctx.work_list_super_sample_offset = r->work_list_super_sample.offset;
	ctx.variant_missing = r->variant_running ? pgs_renderer_variant_missing : NULL;
	ctx.user = (void *)r;
	ctx.clut = r->buffers.clut;
	ctx.caches = &r->device->caches;
	return ctx;
}

void pgs_renderer_set_binning_subgroup_config(const pgs_renderer *r, granite_cmdbuf *cmd, uint32_t hier_factor)
{
	const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, cmd);
	pgs_dispatch_binning_subgroup_config(&ctx, hier_factor);
}

/* --- the copy stage ---------------------------------------------------------- */

static const granite_buffer_handle *pgs_renderer_copy_source(const pgs_renderer *r, const pgs_pending_copy *copy)
{
	return copy->copy.trxdir.desc.XDIR == HOST_TO_LOCAL ? copy->buffer : r->buffers.gpu;
}

static void pgs_renderer_emit_copy_vram(pgs_renderer *r, granite_cmdbuf *cmd, const uint32_t *dispatch_order,
	uint32_t num_dispatches, int prepare_only)
{
	const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, cmd);
	r->dynamic_copies += pgs_dispatch_copy_vram(
		&ctx, r->vram_copy_program, r->pending_copies, sizeof(pgs_pending_copy), dispatch_order, num_dispatches,
		r->use_bda ? NULL : pgs_renderer_copy_source(r, &r->pending_copies[dispatch_order[0]]),
		r->buffers.vram_copy_atomics, r->buffers.vram_copy_payloads, prepare_only);
}

static int pgs_renderer_upload_ring_holds(const pgs_renderer *r, const void *p)
{
	const uint8_t *q = (const uint8_t *)p;
	return r->upload_ring_host && q >= r->upload_ring_host && q < r->upload_ring_host + r->upload_ring.size;
}

uint8_t *pgs_renderer_upload_ring_begin(pgs_renderer *r, size_t bytes)
{
	/* (pgs_upload_ring.c; without the buffer, its size is 0) */
	const uint64_t start = pgs_upload_ring_begin(&r->upload_ring, bytes, pgs_renderer_query_timeline(r));
	return start == PGS_UPLOAD_RING_NONE ? NULL : r->upload_ring_host + start;
}

void pgs_renderer_upload_ring_end(pgs_renderer *r)
{
	pgs_upload_ring_end(&r->upload_ring);
}

/* Only the native byte-layout view the game's PSMT8 colour lookups read;
 * geometry and depth keep their full-height backing. Its program and
 * sole pipeline are made by the boot warm-up. */
void pgs_renderer_materialize_rr5_native_view(pgs_renderer *r, uint32_t source_page, uint32_t destination_page,
	uint32_t width, uint32_t depth_mode)
{
	uint32_t push[5];
	granite_cmdbuf *cmd;
	push[0] = source_page;
	push[1] = destination_page;
	push[2] = width;
	push[3] = width == 720 ? 12u : 10u;
	push[4] = depth_mode;
	pgs_renderer_flush_transfer(r);
	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	cmd = r->direct_cmd;
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
	                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	granite_cmdbuf_set_program(cmd, r->rr5_mirror_program);
	granite_cmdbuf_set_storage_buffer(cmd, 0, 0, r->buffers.gpu);
	granite_cmdbuf_push_constants(cmd, push, 0, sizeof(push));
	granite_cmdbuf_dispatch(cmd, 80, 28, 1);
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}

/* Cable's expanded depth wraps over 28 native colour-view pages: those
 * depth words kept on the GPU while a native view holds the pages. */
void pgs_renderer_copy_rr5_wrapped_depth(pgs_renderer *r, unsigned preserve)
{
	granite_cmdbuf *cmd;
	pgs_renderer_flush_transfer(r);
	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	cmd = r->direct_cmd;
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_TRANSFER_BIT,
	                       VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
	granite_cmdbuf_copy_buffer(cmd, preserve ? r->rr5_depth_spill : r->buffers.gpu, 0,
	                           preserve ? r->buffers.gpu : r->rr5_depth_spill, 0, 28u * PGS_PAGE_SIZE);
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}

void pgs_renderer_copy_vram(pgs_renderer *r, const pgs_copy_descriptor *desc, const pgs_page_rect *damage_rect)
{
	pgs_pending_copy *copy;
	uint8_t *ring;
	/* The copies pending go first if this one would take them past the
	 * limit; its own threads count towards the next batch. */
	const uint32_t threads = desc->trxreg.desc.RRW * desc->trxreg.desc.RRH;
	if (r->stats.num_copy_threads + threads > PGS_MAX_PENDING_COPY_THREADS)
		pgs_renderer_flush_transfer(r);
	r->stats.num_copy_threads += threads;
	/* (room for one past the flush limit, made at init: the limit flushes
	 * in check_flush_stats below) */
	if (r->num_pending_copies > PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH)
		pgs_renderer_flush_transfer(r);

	copy = &r->pending_copies[r->num_pending_copies];
	memset(copy, 0, sizeof(*copy));
	copy->copy = *desc;

	if (desc->trxdir.desc.XDIR == HOST_TO_LOCAL)
	{
		const size_t first = pgs_host_copy_first(desc->host_data_size, desc->host_data_size_offset,
		                                         desc->bitbltbuf.desc.DPSM == PSMCT24 ||
		                                         desc->bitbltbuf.desc.DPSM == PSMZ24,
		                                         pgs_copy_fused_nibble(desc), desc->trxreg.desc.RRW);
		/* The packets went straight into the upload ring: copied from
		 * there, what came since the last part made visible. */
		if (pgs_renderer_upload_ring_holds(r, desc->host_data))
		{
			granite_buffer_retain(r->upload_ring_buffer);
			copy->buffer = r->upload_ring_buffer;
			copy->host = (uint8_t *)desc->host_data;
			copy->offset = (VkDeviceSize)(copy->host - r->upload_ring_host);
			copy->padded_size = desc->host_data_size;
			granite_device_unmap_buffer_range(r->device, r->upload_ring_buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT,
			                                  copy->offset + first, desc->host_data_size - first);
		}
		/* Without buffer device address a dispatch reads one buffer, and
		 * scratch comes in blocks of 64 KiB, each its own: the ring takes
		 * these too while it has room, so they share a dispatch. */
		else if (!r->use_bda && (ring = pgs_renderer_upload_ring_begin(r, desc->host_data_size)) != NULL)
		{
			pgs_renderer_upload_ring_end(r);
			granite_buffer_retain(r->upload_ring_buffer);
			copy->buffer = r->upload_ring_buffer;
			copy->host = ring;
			copy->offset = (VkDeviceSize)(ring - r->upload_ring_host);
			copy->padded_size = desc->host_data_size;
			memcpy(ring + first, (const uint8_t *)desc->host_data + first, desc->host_data_size - first);
			granite_device_unmap_buffer_range(r->device, r->upload_ring_buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT,
			                                  copy->offset + first, desc->host_data_size - first);
		}
		else
		{
			granite_block_allocation alloc;
			/* Bound as a whole buffer without buffer device address, the
			 * source cannot start before its scratch: it keeps the room. */
			if (r->use_bda)
				copy->host_base = first;
			pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
			r->stats.allocated_scratch_memory += desc->host_data_size - copy->host_base;
			granite_device_scratch(r->direct_cmd, desc->host_data_size - copy->host_base, &alloc);
			copy->host = alloc.host;
			copy->buffer = (granite_buffer_handle *)alloc.buffer;
			copy->offset = alloc.offset;
			copy->padded_size = alloc.padded_size;
			memcpy(copy->host + (first - copy->host_base), (const uint8_t *)desc->host_data + first,
			       desc->host_data_size - first);
		}
	}
	r->num_pending_copies++;

	if (desc->trxreg.desc.RRW + desc->trxpos.desc.DSAX > 2048 || desc->trxreg.desc.RRH + desc->trxpos.desc.DSAY > 2048)
	{
		/* A copy that wraps scatters its writes and is not tracked by
		 * page exactly: every page taken as written. */
		size_t i;
		for (i = 0; i < r->num_page_words; i++)
			r->vram_copy_write_pages[i] = UINT32_MAX;
	}
	else
	{
		uint32_t x, y;
		for (y = 0; y < damage_rect->page_height; y++)
			for (x = 0; x < damage_rect->page_width; x++)
			{
				uint32_t effective_page = damage_rect->base_page + y * damage_rect->page_stride + x;
				effective_page &= r->vram_size / PGS_PAGE_SIZE - 1;
				r->vram_copy_write_pages[effective_page / 32] |= 1u << (effective_page & 31);
			}
	}

	r->stats.num_copies++;
	pgs_renderer_check_flush_stats(r);
}

void pgs_renderer_mark_shadow_page_sync(pgs_renderer *r, uint32_t page_index)
{
	r->sync_vram_shadow_pages[page_index / 32u] |= 1u << (page_index & 31u);
}

void pgs_renderer_flush_transfer(pgs_renderer *r)
{
	granite_cmdbuf *cmd;
	TransferDescriptor *ubo;
	uint32_t copy_keys[PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH + 1];
	uint64_t copy_sources[PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH + 1];
	uint32_t dispatch_order[PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH + 1];
	uint32_t dispatch_scratch[PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH + 1];
	pgs_copy_range dispatches[PGS_MAX_PENDING_COPIES_WITHOUT_FLUSH + 1];
	uint32_t num_copies, num_dispatches, i;

	pgs_page_tracker_clear_copy_pages(r->tracker);
	r->stats.num_copy_threads = 0;

	if (!r->num_pending_copies)
		return;

	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	cmd = r->direct_cmd;

	granite_cmdbuf_begin_region(cmd, "vram-copy", NULL);
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
	                       VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

	/* the atomic buffer prepared for a new linked list */
	{
		pgs_range_merger merger;
		VkDeviceSize offset, range;
		uint32_t bits;
		unsigned bit = 0, run = 0;
		size_t w;
		pgs_range_merger_init(&merger);

		granite_cmdbuf_begin_region(cmd, "reset-vram-copy-state", NULL);
		/* the atomic counter, and the hazard bits */
		granite_cmdbuf_fill_buffer(cmd, r->buffers.vram_copy_atomics, 0, 0, PGS_VALID_PAGE_COPY_WRITE_OFFSET);
		granite_cmdbuf_fill_buffer(cmd, r->buffers.vram_copy_atomics, 0,
		                           PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET + r->vram_size, r->vram_size / 32);

		/* (run by run of pages: a word all set, as a copy that wraps leaves
		 * them, is one push) */
		for (w = 0; w < r->num_page_words; w++)
		{
			for (bits = r->vram_copy_write_pages[w]; bits;
			     bits &= ~(run == 32 ? UINT32_MAX : ((1u << run) - 1u) << bit))
			{
				run = pgs_bits_lowest_run(bits, &bit);
				if (pgs_range_merger_push(&merger, (VkDeviceSize)(w * 32 + bit) * PGS_PAGE_SIZE,
				                          (VkDeviceSize)run * PGS_PAGE_SIZE, &offset, &range))
					granite_cmdbuf_fill_buffer(cmd, r->buffers.vram_copy_atomics, UINT32_MAX,
					                           offset + PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET, range);
			}
			r->vram_copy_write_pages[w] = 0;
		}
		if (pgs_range_merger_flush(&merger, &offset, &range))
			granite_cmdbuf_fill_buffer(cmd, r->buffers.vram_copy_atomics, UINT32_MAX,
			                           offset + PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET, range);
		granite_cmdbuf_end_region(cmd);
	}

	/* The upper half of VRAM is for read-only caching. */
	{
		const VkDeviceSize read_only_offset = r->buffers.gpu->state.info.size / 2;
		pgs_range_merger merger;
		granite_copy_batch copies;
		VkDeviceSize offset, range;
		uint32_t bits;
		unsigned bit = 0, run = 0;
		size_t w;

		granite_copy_batch_init(&copies, r->buffers.gpu->state.buffer, r->buffers.gpu->state.buffer);
		pgs_range_merger_init(&merger);
		granite_cmdbuf_begin_region(cmd, "shadow-vram-cache", NULL);
		for (w = 0; w < r->num_page_words; w++)
		{
			for (bits = r->sync_vram_shadow_pages[w]; bits;
			     bits &= ~(run == 32 ? UINT32_MAX : ((1u << run) - 1u) << bit))
			{
				run = pgs_bits_lowest_run(bits, &bit);
				if (pgs_range_merger_push(&merger, (VkDeviceSize)(w * 32 + bit) * PGS_PAGE_SIZE,
				                          (VkDeviceSize)run * PGS_PAGE_SIZE, &offset, &range))
					granite_cmd_copy_batch_push(cmd->table, cmd->cmd, &copies, offset + read_only_offset, offset, range);
			}
			r->sync_vram_shadow_pages[w] = 0;
		}
		if (pgs_range_merger_flush(&merger, &offset, &range))
			granite_cmd_copy_batch_push(cmd->table, cmd->cmd, &copies, offset + read_only_offset, offset, range);
		granite_cmd_copy_batch_flush(cmd->table, cmd->cmd, &copies);
		granite_cmdbuf_end_region(cmd);
	}

	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
	                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
	                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT);

	/* The descriptors written straight into the constant data, and the
	 * copies' pipeline keys and sources for their dispatch order. */
	num_copies = (uint32_t)r->num_pending_copies;
	ubo = (TransferDescriptor *)granite_cmdbuf_allocate_constant_data(cmd, 0, 3,
	                                                                  num_copies * sizeof(TransferDescriptor));
	for (i = 0; i < num_copies; i++)
	{
		const pgs_pending_copy *copy = &r->pending_copies[i];
		const pgs_copy_descriptor *desc = &copy->copy;
		uint64_t source_bda;
		uint32_t source_size;

		/* BDA gives the buffers bindless (robustness is handled anyway);
		 * without it an offset into the buffer emit_copy_vram binds. */
		if (desc->trxdir.desc.XDIR == HOST_TO_LOCAL)
		{
			source_bda = (r->use_bda ? copy->buffer->state.bda : 0) + copy->offset - copy->host_base;
			source_size = (uint32_t)desc->host_data_size;
		}
		else
		{
			const VkDeviceSize offset = desc->needs_shadow_vram ? r->buffers.gpu->state.info.size / 2 : 0;
			source_bda = (r->use_bda ? r->buffers.gpu->state.bda : 0) + offset;
			source_size = UINT32_MAX;
		}
		pgs_transfer_descriptor(desc->bitbltbuf.bits, desc->trxpos.bits, desc->trxreg.bits,
		                        (uint32_t)(desc->host_data_size_offset / sizeof(uint64_t)), i, source_bda, source_size,
		                        ubo + i);

		copy_keys[i] = pgs_copy_key(desc);
		copy_sources[i] = (uint64_t)(uintptr_t)pgs_renderer_copy_source(r, copy);
	}

	/* sorted and batched by shader; without buffer device address a
	 * dispatch reads one bound source buffer, so by that too */
	num_dispatches = pgs_copy_dispatches(copy_keys, r->use_bda ? NULL : copy_sources, num_copies, dispatch_order,
	                                     dispatch_scratch, dispatches);

	/* (the first pass reads no source: one dispatch for all that differ
	 * only by its buffer or its format, next to each other in the order) */
	granite_cmdbuf_begin_region(cmd, "prepare-copy", NULL);
	for (i = 0; i < num_dispatches;)
	{
		const uint32_t first = dispatches[i].offset;
		const uint32_t key = copy_keys[dispatch_order[first]] & ~PGS_COPY_KEY_SPSM;
		uint32_t range = 0;
		do
			range += dispatches[i++].range;
		while (i < num_dispatches && (copy_keys[dispatch_order[dispatches[i].offset]] & ~PGS_COPY_KEY_SPSM) == key);
		pgs_renderer_emit_copy_vram(r, cmd, dispatch_order + first, range, 1);
	}
	granite_cmdbuf_end_region(cmd);

	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);

	granite_cmdbuf_begin_region(cmd, "actual-copy", NULL);
	for (i = 0; i < num_dispatches; i++)
		pgs_renderer_emit_copy_vram(r, cmd, dispatch_order + dispatches[i].offset, dispatches[i].range, 0);
	granite_cmdbuf_end_region(cmd);

	pgs_renderer_drop_pending_copies(r);

	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
	                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
	                       VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
	granite_cmdbuf_end_region(cmd);
}

/* --- the CLUT ------------------------------------------------------------------ */

void pgs_renderer_mark_clut_read(pgs_renderer *r, uint32_t clut_instance)
{
	/* Only the latest upload matters for use: a new one marks all older
	 * ones as committed. */
	if (clut_instance == r->next_clut_instance)
		r->last_clut_update_is_read = 1;
}

void pgs_renderer_rewind_clut_instance(pgs_renderer *r, uint32_t index)
{
	assert(!r->num_palette_uploads);

	if (index != r->next_clut_instance)
	{
		pgs_page_rect_clut clut;
		memset(&clut, 0, sizeof(clut));
		clut.csa_mask = UINT32_MAX;
		pgs_page_tracker_register_cached_clut_clobber(r->tracker, &clut);
		pgs_page_tracker_invalidate_texture_cache(r->tracker, index);
	}

	r->base_clut_instance = index;
	r->next_clut_instance = index;
}

uint32_t pgs_renderer_update_palette_cache(pgs_renderer *r, const pgs_palette_upload *desc)
{
	if (!r->last_clut_update_is_read && r->num_palette_uploads &&
	    pgs_palette_upload_replaces(desc, &r->palette_uploads[r->num_palette_uploads - 1]))
	{
		pgs_palette_upload *back = &r->palette_uploads[r->num_palette_uploads - 1];
		const uint32_t old_incoming = back->incoming_clut_instance;
		*back = *desc;
		back->incoming_clut_instance = old_incoming;
	}
	else
	{
		r->next_clut_instance = (r->next_clut_instance + 1) % PGS_CLUT_INSTANCES;
		if (pgs_grow((void **)&r->palette_uploads, &r->palette_uploads_capacity, r->num_palette_uploads + 1,
		             sizeof(pgs_palette_upload)))
			r->palette_uploads[r->num_palette_uploads++] = *desc;
		r->stats.num_palette_updates++;
		pgs_renderer_check_flush_stats(r);
	}

	r->last_clut_update_is_read = 0;
	return r->next_clut_instance;
}

static void pgs_renderer_flush_palette_upload(pgs_renderer *r)
{
	pgs_dispatch_ctx ctx;
	if (!r->num_palette_uploads)
		return;
	ctx = pgs_renderer_dispatch_ctx(r, r->direct_cmd);
	pgs_dispatch_palette_upload(&ctx, r->clut_write_program, r->palette_uploads, (uint32_t)r->num_palette_uploads,
	                            r->base_clut_instance, PGS_CLUT_INSTANCES);
	r->base_clut_instance = r->next_clut_instance;
	r->num_palette_uploads = 0;
}

void pgs_renderer_flush_cache_upload(pgs_renderer *r)
{
	pgs_dispatch_ctx ctx;
	pgs_page_tracker_clear_cache_pages(r->tracker);
	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	pgs_renderer_flush_palette_upload(r);
	ctx = pgs_renderer_dispatch_ctx(r, r->direct_cmd);
	pgs_upload_queue_flush(&r->texture_uploads, &ctx, r->upload_programs);
}

/* --- rendering ------------------------------------------------------------------ */

static const char *pgs_reason_name(uint32_t reason)
{
	switch (reason)
	{
	case PGS_FLUSH_REASON_SUBMISSION_FLUSH:
		return "Submission";
	case PGS_FLUSH_REASON_TEXTURE_HAZARD:
		return "TextureHazard";
	case PGS_FLUSH_REASON_COPY_HAZARD:
		return "CopyHazard";
	case PGS_FLUSH_REASON_OVERFLOW:
		return "Overflow";
	case PGS_FLUSH_REASON_FB_POINTER:
		return "FBPointer";
	case PGS_FLUSH_REASON_HOST_ACCESS:
		return "HostAccess";
	default:
		return "";
	}
}

static void pgs_renderer_label_states(granite_cmdbuf *cmd, const pgs_render_pass *rp)
{
	uint32_t i;
	for (i = 0; i < rp->num_states; i++)
	{
		const StateVector *state = &rp->states[i];
		pgs_begin_region(cmd, "State #%u", i);
		pgs_insert_label(cmd, "  TME: %u", (state->combiner & COMBINER_TME_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  TCC: %u", (state->combiner & COMBINER_TCC_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  FOG: %u", (state->combiner & COMBINER_FOG_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  COMBINER: %u",
		                 (state->combiner >> COMBINER_MODE_OFFSET) & ((1u << COMBINER_MODE_BITS) - 1));
		pgs_insert_label(cmd, "  ABE: %u", (state->blend_mode & BLEND_MODE_ABE_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  DATE: %u", (state->blend_mode & BLEND_MODE_DATE_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  DATM: %u", (state->blend_mode & BLEND_MODE_DATM_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  DTHE: %u", (state->blend_mode & BLEND_MODE_DTHE_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  FBA: %u", (state->blend_mode & BLEND_MODE_FB_ALPHA_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  PABE: %u", (state->blend_mode & BLEND_MODE_PABE_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  ATE: %u", (state->blend_mode & BLEND_MODE_ATE_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  ATEMODE: %u",
		                 (state->blend_mode >> BLEND_MODE_ATE_MODE_OFFSET) & ((1u << BLEND_MODE_ATE_MODE_BITS) - 1u));
		pgs_insert_label(cmd, "  AFAIL: %u",
		                 (state->blend_mode >> BLEND_MODE_AFAIL_MODE_OFFSET) & ((1u << BLEND_MODE_AFAIL_MODE_BITS) - 1u));
		pgs_insert_label(cmd, "  COLCLAMP: %u", (state->blend_mode & BLEND_MODE_COLCLAMP_BIT) ? 1 : 0);
		pgs_insert_label(cmd, "  A: %u",
		                 (state->blend_mode >> BLEND_MODE_A_MODE_OFFSET) & ((1u << BLEND_MODE_A_MODE_BITS) - 1u));
		pgs_insert_label(cmd, "  B: %u",
		                 (state->blend_mode >> BLEND_MODE_B_MODE_OFFSET) & ((1u << BLEND_MODE_B_MODE_BITS) - 1u));
		pgs_insert_label(cmd, "  C: %u",
		                 (state->blend_mode >> BLEND_MODE_C_MODE_OFFSET) & ((1u << BLEND_MODE_C_MODE_BITS) - 1u));
		pgs_insert_label(cmd, "  D: %u",
		                 (state->blend_mode >> BLEND_MODE_D_MODE_OFFSET) & ((1u << BLEND_MODE_D_MODE_BITS) - 1u));
		pgs_insert_label(cmd, "  DIMX: %016llx", ((unsigned long long)state->dimx.y << 32) | state->dimx.x);
		granite_cmdbuf_end_region(cmd);
	}
}

static void pgs_renderer_flush_instance(pgs_renderer *r, const pgs_render_pass *rp, uint32_t instance,
	uint32_t base_primitive, uint32_t num_primitives)
{
	granite_cmdbuf *cmd = r->direct_cmd;
	const int markers = r->device->debug_marker_sensitive;
	{
		const pgs_dispatch_ctx ds = pgs_renderer_dispatch_ctx(r, cmd);
		const pgs_bind_ctx bc = pgs_renderer_bind_ctx(r, &ds);
		pgs_buffer_range single, super;
		memset(&single, 0, sizeof(single));
		memset(&super, 0, sizeof(super));
		pgs_bind_frame_resources_instanced(&bc, rp, instance, num_primitives, r->bindless_base);
		pgs_bind_scratch_instanced(&bc, rp, instance, num_primitives, &single, &super);
		pgs_renderer_scratch_from_range(&r->work_list_single_sample, &single);
		if (super.buffer)
			pgs_renderer_scratch_from_range(&r->work_list_super_sample, &super);
	}

	if (markers)
		pgs_begin_region(r->binning_cmd, "Binning %u[%u] [%u, %u)", rp->label_key, instance, base_primitive,
		                 base_primitive + num_primitives);
	{
		const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, r->binning_cmd);
		pgs_dispatch_binning(&ctx, rp, r->binning_program, instance, base_primitive, num_primitives);
	}
	if (markers)
		granite_cmdbuf_end_region(r->binning_cmd);

	if (markers)
	{
		const pgs_render_pass_instance *inst = &rp->instances[instance];
		const uint32_t depth_psm = pgs_zbuf_psm(inst->fb.zbuf) | (3u << 4);
		pgs_begin_region(cmd,
		                 "RP %u[%u] - %u prims - %u tex%s - %ux%u + (%u, %u) - %ux%u - FB 0x%x %s - Z 0x%x %s - %s",
		                 rp->label_key, instance, num_primitives, rp->num_textures,
		                 (rp->feedback_mode != PGS_RENDER_PASS_FEEDBACK_NONE ? " (feedback)" : ""),
		                 inst->coarse_tiles_width << rp->coarse_tile_size_log2,
		                 inst->coarse_tiles_height << rp->coarse_tile_size_log2, inst->base_x, inst->base_y,
		                 1u << rp->coarse_tile_size_log2, 1u << rp->coarse_tile_size_log2,
		                 pgs_frame_page(inst->fb.frame, r->vram_size) * PGS_PAGE_ALIGNMENT_BYTES,
		                 pgs_psm_name(pgs_frame_psm(inst->fb.frame)),
		                 (inst->z_sensitive ? pgs_zbuf_page(inst->fb.zbuf, r->vram_size) * PGS_PAGE_ALIGNMENT_BYTES : ~0u),
		                 pgs_psm_name(depth_psm), pgs_reason_name(rp->flush_reason));
		if (instance == 0)
			pgs_renderer_label_states(cmd, rp);
	}

	{
		/* a shading dispatch: with its own variant, else the dynamic one */
		const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, cmd);
		r->dynamic_dispatches += pgs_dispatch_shading(&ctx, rp, instance, base_primitive, num_primitives);
	}

	if (markers)
		granite_cmdbuf_end_region(cmd);

	pgs_scratch_ref_clear(&r->work_list_single_sample);
	pgs_scratch_ref_clear(&r->work_list_super_sample);

	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	r->stats.num_render_passes++;
}

static int pgs_compute_instance_hazard_mask(uint8_t *mask, const pgs_render_pass_instance *instance,
	uint32_t num_instances, uint32_t coarse_tile_size_log2, uint32_t vram_size)
{
	pgs_page_rect fb_rects[PGS_MAX_RENDER_PASS_INSTANCES];
	pgs_page_rect z_rects[PGS_MAX_RENDER_PASS_INSTANCES];
	uint8_t z_flags[PGS_MAX_RENDER_PASS_INSTANCES];
	uint32_t i;

	for (i = 0; i < num_instances; i++)
	{
		const pgs_render_pass_instance *inst = &instance[i];
		fb_rects[i] = pgs_compute_page_rect(pgs_frame_page(inst->fb.frame, vram_size) * PGS_BLOCKS_PER_PAGE,
		                                    inst->base_x, inst->base_y,
		                                    inst->coarse_tiles_width << coarse_tile_size_log2,
		                                    inst->coarse_tiles_height << coarse_tile_size_log2,
		                                    pgs_frame_fbw(inst->fb.frame), pgs_frame_psm(inst->fb.frame));
		z_flags[i] = (uint8_t)((inst->z_sensitive ? PGS_INSTANCE_Z_SENSITIVE : 0u) |
		                       (inst->z_write ? PGS_INSTANCE_Z_WRITE : 0u));
		if (inst->z_sensitive)
			z_rects[i] = pgs_compute_page_rect(pgs_zbuf_page(inst->fb.zbuf, vram_size) * PGS_BLOCKS_PER_PAGE,
			                                   inst->base_x, inst->base_y,
			                                   inst->coarse_tiles_width << coarse_tile_size_log2,
			                                   inst->coarse_tiles_height << coarse_tile_size_log2,
			                                   pgs_frame_fbw(inst->fb.frame), pgs_zbuf_psm(inst->fb.zbuf));
	}
	return pgs_instance_hazard_mask(fb_rects, z_rects, z_flags, num_instances, mask) != 0;
}

void *pgs_renderer_upscaler_begin(pgs_renderer *r, VkDeviceSize size)
{
	uint8_t *mapped;
	pgs_renderer_reserve_attribute_scratch(r, size, &r->buffers.pos_scratch);
	mapped = (uint8_t *)granite_device_map_buffer(r->device, r->buffers.pos_scratch.host.buffer,
	                                              GRANITE_MEMORY_ACCESS_WRITE_BIT);
	return mapped ? mapped + r->buffers.pos_scratch.host.offset : NULL;
}

VkDeviceSize pgs_renderer_upscaler_end(pgs_renderer *r, VkDeviceSize size)
{
	/* (on a storage buffer's alignment, as the passes' are) */
	const VkDeviceSize offset = r->buffers.pos_scratch.host.offset;
	const VkDeviceSize alignment = r->buffers.ssbo_alignment ? r->buffers.ssbo_alignment : 1;
	pgs_renderer_commit_attribute_scratch(r, (size + alignment - 1) / alignment * alignment, &r->buffers.pos_scratch);
	return offset;
}

void pgs_renderer_reserve_primitive_buffers(pgs_renderer *r, uint32_t num_primitives)
{
	uint8_t *mapped;
	pgs_renderer_reserve_attribute_scratch(r, (VkDeviceSize)num_primitives * 3 * sizeof(VertexPosition),
	                                       &r->buffers.pos_scratch);
	pgs_renderer_reserve_attribute_scratch(r, (VkDeviceSize)num_primitives * 3 * sizeof(VertexAttribute),
	                                       &r->buffers.attr_scratch);
	pgs_renderer_reserve_attribute_scratch(r, (VkDeviceSize)num_primitives * sizeof(PrimitiveAttribute),
	                                       &r->buffers.prim_scratch);

	mapped = (uint8_t *)granite_device_map_buffer(r->device, r->buffers.pos_scratch.host.buffer,
	                                              GRANITE_MEMORY_ACCESS_WRITE_BIT);
	r->buffers.pos = (VertexPosition *)(mapped + r->buffers.pos_scratch.host.offset);
	mapped = (uint8_t *)granite_device_map_buffer(r->device, r->buffers.attr_scratch.host.buffer,
	                                              GRANITE_MEMORY_ACCESS_WRITE_BIT);
	r->buffers.attr = (VertexAttribute *)(mapped + r->buffers.attr_scratch.host.offset);
	mapped = (uint8_t *)granite_device_map_buffer(r->device, r->buffers.prim_scratch.host.buffer,
	                                              GRANITE_MEMORY_ACCESS_WRITE_BIT);
	r->buffers.prim = (PrimitiveAttribute *)(mapped + r->buffers.prim_scratch.host.offset);
}

VertexPosition *pgs_renderer_vertex_positions(const pgs_renderer *r)
{
	return r->buffers.pos;
}

VertexAttribute *pgs_renderer_vertex_attributes(const pgs_renderer *r)
{
	return r->buffers.attr;
}

PrimitiveAttribute *pgs_renderer_primitive_attributes(const pgs_renderer *r)
{
	return r->buffers.prim;
}

void pgs_renderer_flush_rendering(pgs_renderer *r, const pgs_render_pass *rp)
{
	granite_cmdbuf *cmd;
	granite_constant_range tex_infos, states;
	int needs_single_sample_heuristic = 0;
	const int markers = r->device->debug_marker_sensitive;
	uint32_t i;

	if (rp->num_primitives == 0)
		return;
	assert(rp->num_primitives <= PGS_MAX_PRIMITIVES_PER_FLUSH);

	pgs_renderer_ensure_clear_cmd(r);
	pgs_renderer_ensure_cmd(r, &r->triangle_setup_cmd, GRANITE_QUEUE_GRAPHICS);
	for (i = 0; i < rp->num_instances; i++)
		if (rp->instances[i].sampling_rate_y_log2 != 0)
		{
			pgs_renderer_ensure_cmd(r, &r->heuristic_cmd, GRANITE_QUEUE_GRAPHICS);
			needs_single_sample_heuristic = 1;
			break;
		}
	pgs_renderer_ensure_cmd(r, &r->binning_cmd, GRANITE_QUEUE_GRAPHICS);
	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	cmd = r->direct_cmd;

	{
		const pgs_dispatch_ctx ds = pgs_renderer_dispatch_ctx(r, cmd);
		const pgs_bind_ctx bc = pgs_renderer_bind_ctx(r, &ds);
		pgs_buffer_range heuristic;
		uint8_t has_array = 0;
		memset(&heuristic, 0, sizeof(heuristic));
		VK_ASSERT(rp->num_textures <= pgs_renderer_max_textures(r));
		pgs_bind_textures(&bc, rp, &tex_infos, &has_array, &r->bindless_base);
		r->bound_texture_has_array = has_array != 0;
		pgs_bind_frame_resources(&bc, rp, &states);
		pgs_renderer_commit_attribute_scratch(r, (VkDeviceSize)rp->num_primitives * 3 * sizeof(VertexPosition),
		                                      &r->buffers.pos_scratch);
		pgs_renderer_commit_attribute_scratch(r, (VkDeviceSize)rp->num_primitives * 3 * sizeof(VertexAttribute),
		                                      &r->buffers.attr_scratch);
		pgs_renderer_commit_attribute_scratch(r, (VkDeviceSize)rp->num_primitives * sizeof(PrimitiveAttribute),
		                                      &r->buffers.prim_scratch);
		pgs_bind_scratch(&bc, rp, &heuristic);
		if (heuristic.buffer)
			pgs_renderer_scratch_from_range(&r->indirect_single_sample_heuristic, &heuristic);
	}

	if (markers)
		pgs_begin_region(r->triangle_setup_cmd, "TriangleSetup %u", rp->label_key);
	{
		uint32_t *opaque_fbmasks = (uint32_t *)granite_cmdbuf_allocate_constant_data(
			r->triangle_setup_cmd, 0, BINDING_OPAQUE_FBMASKS, PGS_MAX_RENDER_PASS_INSTANCES * sizeof(uint32_t));
		const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, r->triangle_setup_cmd);
		pgs_dispatch_triangle_setup(&ctx, rp, r->triangle_setup_program, opaque_fbmasks);
	}
	if (markers)
		granite_cmdbuf_end_region(r->triangle_setup_cmd);

	if (needs_single_sample_heuristic)
	{
		const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, r->heuristic_cmd);
		if (markers)
			pgs_begin_region(r->heuristic_cmd, "Heuristic %u", rp->label_key);
		pgs_dispatch_single_sample_heuristic(&ctx, rp, r->single_sample_program,
		                                     r->indirect_single_sample_heuristic.buffer->state.buffer,
		                                     r->indirect_single_sample_heuristic.offset);
		if (markers)
			granite_cmdbuf_end_region(r->heuristic_cmd);
	}
	pgs_scratch_ref_clear(&r->indirect_single_sample_heuristic);

	if (r->num_texture_analysis)
	{
		const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, r->binning_cmd);
		pgs_buffer_range state_range, tex_info_range;
		state_range.buffer = states.buffer;
		state_range.offset = states.offset;
		state_range.size = states.padded_size;
		tex_info_range.buffer = tex_infos.buffer;
		tex_info_range.offset = tex_infos.offset;
		tex_info_range.size = tex_infos.padded_size;
		if (markers)
			pgs_begin_region(r->binning_cmd, "Texture analysis %u", rp->label_key);
		pgs_dispatch_texture_analysis(&ctx, rp, r->sampler_feedback_program, r->texture_analysis,
		                              (uint32_t)r->num_texture_analysis, &state_range, &tex_info_range,
		                              r->use_bda ? NULL : &r->analysis_dispatches,
		                              r->use_bda ? NULL : &r->analysis_lists);
		if (markers)
			granite_cmdbuf_end_region(r->binning_cmd);
		r->num_texture_analysis = 0;
		pgs_renderer_release_analysis_buffers(r);
	}

	/* the rendering work */
	if (rp->num_instances == 1)
		pgs_renderer_flush_instance(r, rp, 0, 0, rp->num_primitives);
	else
	{
		uint8_t hazard_mask[PGS_MAX_RENDER_PASS_INSTANCES];
		const int has_hazards = pgs_compute_instance_hazard_mask(hazard_mask, rp->instances, rp->num_instances,
		                                                         rp->coarse_tile_size_log2, r->vram_size);
		if (has_hazards)
		{
			/* Instances run together until one collides with one running;
			 * the next run waits on the last (pgs_backbuffer.c). */
			uint32_t cursor = 0, base_primitive, count, active_instances, bits;
			int first_run = 1;
			while (pgs_instance_next_run(r->buffers.prim, rp->num_primitives, hazard_mask, &cursor, &base_primitive,
			                             &count, &active_instances))
			{
				if (!first_run)
					granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
					                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
					                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
				first_run = 0;
				for (bits = active_instances; bits; bits &= bits - 1)
					pgs_renderer_flush_instance(r, rp, compat_ctz(bits), base_primitive, count);
			}
		}
		else
		{
			/* (what matters for workarounds like colour/Z aliasing) each
			 * instance's effective range */
			uint32_t prim_lo[PGS_MAX_RENDER_PASS_INSTANCES];
			uint32_t prim_hi[PGS_MAX_RENDER_PASS_INSTANCES];
			pgs_instance_ranges(r->buffers.prim, rp->num_primitives, rp->num_instances, prim_lo, prim_hi);
			for (i = 0; i < rp->num_instances; i++)
				if (prim_lo[i] != UINT32_MAX)
					pgs_renderer_flush_instance(r, rp, i, prim_lo[i], prim_hi[i] - prim_lo[i] + 1);
		}
	}

	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	                       VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
	                       VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
	                       VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
	                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

	r->stats.num_primitives += rp->num_primitives;
	pgs_renderer_check_flush_stats(r);

	pgs_renderer_move_images_to_slab(r);
}
