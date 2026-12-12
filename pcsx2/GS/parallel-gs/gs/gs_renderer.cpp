#include "../../../../patch_manager/patch_manager.h"
// SPDX-FileCopyrightText: 2024 Arntzen Software AS
// SPDX-FileContributor: Hans-Kristian Arntzen
// SPDX-FileContributor: Runar Heyer
// SPDX-License-Identifier: LGPL-3.0+

#include "thread_prims.hpp"
#include <features/features_cpu.h>
#include "gs_renderer.hpp"
#include "../../../../patch_manager/ridge_racer_v/mirror/generated.h"
#include "pgs_vertex_kernels.h"
#include "pgs_host_copy.h"
#include "pgs_crtc_mode.h"
#include <cstdlib>
/* The profiler lives in the emulator tree, which this vendored library does
 * not otherwise include. Only reach for it when profiling is being built;
 * otherwise define the macro away so the library stays self-contained. */
#ifdef ENABLE_PCSX2_PROFILER
#include "pcsx2/Profiler.h"
#else
#define PROFILE_SCOPE(z) do {} while (0)
#endif
#include "logging.hpp"
#include "gs_interface.hpp"
#include "bitops.hpp"
#include "shaders/slangmosh.hpp"
#include <retro_spsc.h>
#include "shaders/swizzle_utils.h"
#include "thread_id.hpp"
#include "gs_util.hpp"
#include <rthreads/rthreads.h>
#include <utility>
#include <algorithm>
#include <cmath>
#include <climits>

namespace ParallelGS
{
#include "shaders/ubershader_dynamic.inc"
}

/* The specialisation constants the dynamic ubershader keeps: the sampling
 * rate (0, 1) and the VRAM mask (4). */
#define PGS_DYNAMIC_SPEC_MASK ((1u << 0) | (1u << 1) | (1u << 4))

/* vram_copy's SOURCE_FMT (SOURCE_FMT_DYNAMIC there, no PSM) for a source
 * format read from the copy's descriptor. */
#define VRAM_COPY_SOURCE_DYNAMIC 0xffffffffu

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wformat-security"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wformat-security"
#endif

namespace ParallelGS
{
// If we've seen a normal render pass, just flush right away.
// Normal 3D games seem to be between 4k and 40k primitives per frame.
static constexpr uint32_t MinimumPrimitivesForFlush = 4096;
// If there is a lot of back to back (small render passes). This should only trigger first for insane feedback loops.
static constexpr uint32_t MinimumRenderPassForFlush = 1024;
// If someone spams the scratch allocators too hard, we have to yield eventually.
static constexpr VkDeviceSize MaximumAllocatedScratchMemory = 100 * 1000 * 1000;
static constexpr uint32_t MaxPendingPaletteUploads = 4096;
static constexpr uint32_t MaxPendingCopies = 16 * 1024;
static constexpr uint32_t MaxPendingCopyThreads = 4 * 1024 * 1024; // 22 bits.
static constexpr uint32_t MaxPendingCopiesWithoutFlush = 1023; // 10 bits. Reserve highest value for unlinked node.

// Pink-ish. Intended to look good in RenderDoc's default light theme.
static constexpr float LabelColor[] = { 1.0f, 0.8f, 0.8f, 1.0f };

static const char *psm_to_str(uint32_t psm)
{
	switch (psm)
	{
	case PSMCT32: return "PSMCT32";
	case PSMCT24: return "PSMCT24";
	case PSMCT16: return "PSMCT16";
	case PSMCT16S: return "PSMCT16S";
	case PSMT8: return "PSMT8";
	case PSMT4: return "PSMT4";
	case PSMT8H: return "PSMT8H";
	case PSMT4HL: return "PSMT4HL";
	case PSMT4HH: return "PSMT4HH";
	case PSMZ32: return "PSMTZ32";
	case PSMZ24: return "PSMTZ24";
	case PSMZ16: return "PSMTZ16";
	case PSMZ16S: return "PSMTZ16S";
	default: return "?";
	}
}

template <typename... Args>
static void insert_label(Vulkan::CommandBuffer &cmd, const char *fmt, Args... args)
{
	char label[256];
	if (!cmd.get_device().consumes_debug_markers())
		return;
	snprintf(label, sizeof(label), fmt, args...);
	cmd.insert_label(label, LabelColor);
}

template <typename... Args>
static void begin_region(Vulkan::CommandBuffer &cmd, const char *fmt, Args... args)
{
	char label[256];
	if (!cmd.get_device().consumes_debug_markers())
		return;
	snprintf(label, sizeof(label), fmt, args...);
	cmd.begin_region(label);
}

/* Ranges pushed in increasing order, merged where one continues the last.
 * A push that does not continue it hands the merged range back (true) in
 * out_offset/out_range and starts a new one; flush hands back the last. */
struct RangeMerger
{
	VkDeviceSize merged_offset;
	VkDeviceSize merged_range;
};

static void range_merger_init(RangeMerger *m)
{
	m->merged_offset = 0;
	m->merged_range = 0;
}

static bool range_merger_push(RangeMerger *m, VkDeviceSize new_offset, VkDeviceSize new_range,
                              VkDeviceSize *out_offset, VkDeviceSize *out_range)
{
	if (!m->merged_range)
	{
		m->merged_offset = new_offset;
		m->merged_range = new_range;
		return false;
	}
	if (m->merged_offset + m->merged_range == new_offset)
	{
		m->merged_range += new_range;
		return false;
	}
	*out_offset = m->merged_offset;
	*out_range = m->merged_range;
	m->merged_offset = new_offset;
	m->merged_range = new_range;
	return true;
}

static bool range_merger_flush(RangeMerger *m, VkDeviceSize *out_offset, VkDeviceSize *out_range)
{
	if (!m->merged_range)
		return false;
	*out_offset = m->merged_offset;
	*out_range = m->merged_range;
	m->merged_range = 0;
	return true;
}

static constexpr int MaxSamples = 32;
static constexpr int PhaseLUTGridSize = 64;
static constexpr int MaxPhaseLUTResults = MaxSamples * 3 * 3;

struct PhaseLUTResult
{
	int sample_id;
	ivec2 texel_offset;
	ivec2 dist;
	int max_dist;
};

static int compute_sample_points(
	ivec2 *sample_points, uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2, bool nearest)
{
	int num_sample_points = 1 << (sampling_rate_x_log2 + sampling_rate_y_log2);

	// Generate the same sampling patterns as ubershader.
	// Sparse sampling grid.
	if (sampling_rate_y_log2 - sampling_rate_x_log2 == 2)
	{
		for (int i = 0; i < num_sample_points; i++)
		{
			constexpr int sparse_offsets[4] = {0, 2, 3, 1};
			sample_points[i] = ivec2{ i / 8, i % 8 };
			sample_points[i].x *= 4;
			sample_points[i].x += sparse_offsets[i % 4];
		}
	}
	else
	{
		// The ordered 4x8 grid has a third row bit and keeps its columns
		// in line: its samples sit at every other position across, like
		// the checkerboards' do, but the same ones on every row.
		const bool ordered_4x8 = sampling_rate_x_log2 == 2 && sampling_rate_y_log2 == 3;

		for (int i = 0; i < num_sample_points; i++)
		{
			sample_points[i].y = (i >> 0) & 1;
			sample_points[i].x = (i >> 1) & 1;
			sample_points[i].y += ((i >> 2) & 1) * 2;
			sample_points[i].x += ((i >> 3) & 1) * 2;
			sample_points[i].y += ((i >> 4) & 1) * 4;

			// Checkerboards
			if (sampling_rate_y_log2 - sampling_rate_x_log2 == 1)
			{
				sample_points[i].x *= 2;
				if (!ordered_4x8)
					sample_points[i].x += i % 2;
			}
		}
	}

	// Rescale sampling points to grid.
	for (int i = 0; i < num_sample_points; i++)
	{
		int scale_factor = PhaseLUTGridSize >> sampling_rate_y_log2;
		sample_points[i].x *= scale_factor;
		sample_points[i].y *= scale_factor;
		if (nearest)
		{
			sample_points[i].x += (scale_factor - 1) >> 1;
			sample_points[i].y += (scale_factor - 1) >> 1;
		}
	}

	return num_sample_points;
}

static int compute_phase_lut_samples(
	int x, int y,
	const ivec2 *sample_points, int num_sample_points,
	int texel_support,
	PhaseLUTResult *results)
{
	int num_results = 0;

	for (int i = 0; i < num_sample_points; i++)
	{
		for (int texel_y = -texel_support; texel_y <= texel_support; texel_y++)
		{
			for (int texel_x = -texel_support; texel_x <= texel_support; texel_x++)
			{
				int dist_x = (sample_points[i].x + PhaseLUTGridSize * texel_x) - x;
				int dist_y = (sample_points[i].y + PhaseLUTGridSize * texel_y) - y;

				PhaseLUTResult &result = results[num_results++];
				result.sample_id = i;
				result.texel_offset = ivec2{ texel_x, texel_y };
				result.dist = ivec2{ std::abs(dist_x), std::abs(dist_y) };
				result.max_dist = std::max(result.dist.x, result.dist.y);
			}
		}
	}

	std::sort(results, results + num_results, [](const PhaseLUTResult &a, const PhaseLUTResult &b)
	{
		if (a.max_dist == b.max_dist)
			return a.dist.y < b.dist.y;
		else
			return a.max_dist < b.max_dist;
	});

	return num_results;
}

void GSRenderer::init_phase_lut(uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2)
{
	uvec2 samples[PhaseLUTGridSize][PhaseLUTGridSize] = {};
	uvec2 samples_nearest[PhaseLUTGridSize / 2][PhaseLUTGridSize / 2] = {};
	const Vulkan::ImageInitialData level_data[2] = {{samples}, {samples_nearest}};
	Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::immutable_2d_image(
		PhaseLUTGridSize, PhaseLUTGridSize, VK_FORMAT_R32G32_UINT);
	info.levels = 2;

	if (!sampling_rate_x_log2 && !sampling_rate_y_log2)
	{
		// Just need to bind something to be spec compliant.
		info.width = 1;
		info.height = 1;
		info.levels = 1;
		buffers.phase_lut = device->create_image(info, level_data);
		return;
	}

	ivec2 sample_points[MaxSamples];
	ivec2 sample_points_nearest[MaxSamples];
	int num_sample_points = compute_sample_points(sample_points, sampling_rate_x_log2, sampling_rate_y_log2, false);
	compute_sample_points(sample_points_nearest, sampling_rate_x_log2, sampling_rate_y_log2, true);
	PhaseLUTResult results[MaxPhaseLUTResults];

	int falloff_dist = INT_MAX;

	// Figure out how wide the filter kernel can be. The window must be small enough that
	// only the nearest 4 samples have kernel support.
	for (int y = 0; y < PhaseLUTGridSize; y++)
	{
		for (int x = 0; x < PhaseLUTGridSize; x++)
		{
			compute_phase_lut_samples(x, y, sample_points, num_sample_points, 1, results);
			falloff_dist = std::min<int>(falloff_dist, results[4].max_dist);
		}
	}

	for (int y = 0; y < PhaseLUTGridSize; y++)
	{
		for (int x = 0; x < PhaseLUTGridSize; x++)
		{
			int num_results = compute_phase_lut_samples(x, y, sample_points, num_sample_points, 1, results);

			if (results[0].texel_offset.x != 0 || results[0].texel_offset.y != 0)
			{
				for (int i = 1; i < num_results; i++)
				{
					// Ensure that the first sample has texel offset (0, 0).
					if (results[i].texel_offset.x == 0 && results[i].texel_offset.y == 0)
					{
						if (i < 4)
						{
							// Found candidate in-bounds.
							std::swap(results[0], results[i]);
						}
						else
						{
							// There were no in-bounds samples for this phase.
							// Throw away the lowest weight OOB sample.
							std::swap(results[3], results[i]);
							std::swap(results[0], results[3]);
						}

						break;
					}
				}
			}

			assert(results[0].texel_offset.x == 0 && results[0].texel_offset.y == 0);

			float weights[4];
			float weight_sum = 0.0f;

			// Encode a filter kernel in 64-bit.
			// .x: lower 16 bits encode 4 sample IDs.
			// .x: higher 16 bits encode 4 i2x2 texel offsets.
			// .y: Kernel weights in unorm8x4.
			// Past 16 samples an ID takes 5 bits: the four IDs fill the
			// low 20 bits and the three offsets that can be non-zero the
			// high 12 (the first sample's offset is always zero).
			const bool wide_ids = num_sample_points > 16;
			for (int i = 0; i < 4; i++)
			{
				int sample_id = results[i].sample_id;
				ivec2 &texel_offset = results[i].texel_offset;
				if (wide_ids)
				{
					samples[y][x].x |= sample_id << (5 * i);
					if (i > 0)
					{
						samples[y][x].x |= (texel_offset.x & 3u) << (4 * (i - 1) + 20 + 0);
						samples[y][x].x |= (texel_offset.y & 3u) << (4 * (i - 1) + 20 + 2);
					}
				}
				else
				{
					samples[y][x].x |= sample_id << (4 * i);
					samples[y][x].x |= (texel_offset.x & 3u) << (4 * i + 16 + 0);
					samples[y][x].x |= (texel_offset.y & 3u) << (4 * i + 16 + 2);
				}
				vec2 dist = vec2{ float(results[i].dist.x) / float(falloff_dist),
				                  float(results[i].dist.y) / float(falloff_dist) };
				weights[i] = std::max(0.0f, 1.0f - dist.x) * std::max(0.0f, 1.0f - dist.y);
				weight_sum += weights[i];
			}

			// Safe-guard against a case where all samples end up at the falloff outer edge.
			if (weight_sum < 0.001f)
			{
				for (float &w : weights)
					w = 1.0f;
				weight_sum = 4.0f;
			}

			uint32_t unorm_sum = 0;

			for (int i = 0; i < 3; i++)
			{
				uint32_t weight = uint32_t(weights[i] * 255.0f / weight_sum + 0.5f);
				weight = std::min<uint32_t>(weight, 255 - unorm_sum);
				unorm_sum += weight;
				samples[y][x].y |= weight << (8 * i);
			}

			// Error redistribution. Ensure that the sum in unorm8 space is 255.
			assert(unorm_sum <= 255);
			samples[y][x].y |= (255 - unorm_sum) << 24;
		}
	}

	for (int y = 0; y < PhaseLUTGridSize / 2; y++)
	{
		for (int x = 0; x < PhaseLUTGridSize / 2; x++)
		{
			compute_phase_lut_samples(2 * x, 2 * y, sample_points_nearest, num_sample_points, 0, results);
			samples_nearest[y][x].x = results[0].sample_id;
		}
	}

	buffers.phase_lut = device->create_image(info, level_data);
}

static VkDeviceSize vram_buffer_size(uint32_t vram_size, SuperSampling super_sampling)
{
	// One copy of VRAM for single-rate, one reference copy of VRAM, and
	// one per sample, doubled for the shadow copy the feedback hazards
	// read from.
	VkDeviceSize size = vram_size;
	if (super_sampling != SuperSampling::X1)
		size *= 1 + 1 + int(super_sampling);
	return size * 2;
}

void GSRenderer::invalidate_super_sampling_state(
    uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2, bool copies_only)
{
	super_sampled_copies_only = copies_only;
	if (!device || !buffers.gpu)
		return;

	// A grid with more samples than the buffer holds copies for: replace
	// the buffer with one that does, carrying the live VRAM across. The
	// sample copies and the shadow are cleared below either way.
	SuperSampling needed = SuperSampling(1u << (sampling_rate_x_log2 + sampling_rate_y_log2));
	if (vram_buffer_size(vram_size, needed) > buffers.gpu->get_create_info().size)
	{
		flush_submit(0);
		device->wait_idle();

		bool host_visible = false;
		Vulkan::BufferHandle grown = create_vram_buffer(vram_buffer_size(vram_size, needed), host_visible);
		Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
		cmd->copy_buffer(*grown, 0, *buffers.gpu, 0, vram_size);
		cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
		             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
		device->submit(cmd);
		device->wait_idle();

		if (buffers.cpu == buffers.gpu)
			buffers.cpu = grown;
		buffers.gpu = std::move(grown);
	}

	VkDeviceSize clear_size = buffers.gpu->get_create_info().size - vram_size;
	if (!clear_size)
		return;

	flush_submit(0);

	// Clear reference values and all super sample memory to 0.
	Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
	cmd->begin_region("invalidate-super-sampling");
	cmd->barrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
	             VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	cmd->fill_buffer(*buffers.gpu, 0, vram_size, clear_size);
	cmd->barrier(VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
	             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	cmd->end_region();
	device->submit(cmd);

	init_phase_lut(sampling_rate_x_log2, sampling_rate_y_log2);

	flush_slab_cache();
	device->wait_idle();
}

SuperSampling GSRenderer::get_max_supported_super_sampling() const
{
	SuperSampling max_ssaa = SuperSampling::X4;
	if (device->supports_subgroup_size_log2(true, 3, 6))
		max_ssaa = SuperSampling::X8;
	if (device->supports_subgroup_size_log2(true, 4, 6))
		max_ssaa = SuperSampling::X16;
	if (device->supports_subgroup_size_log2(true, 5, 6))
		max_ssaa = SuperSampling::X32;

	return max_ssaa;
}

void GSRenderer::set_field_aware_super_sampling(bool enable)
{
	field_aware_super_sampling = enable;
}

Vulkan::BufferHandle GSRenderer::create_vram_buffer(VkDeviceSize size, bool &host_visible)
{
	Vulkan::BufferCreateInfo info = {};
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	info.size = size;
	// Ideally we just have one big memory pool.
	// On iGPU there should be no need to copy memory around.
	info.domain = Vulkan::BufferDomain::UMACachedCoherentPreferDevice;
	info.misc = Vulkan::BUFFER_MISC_ZERO_INITIALIZE_BIT;
	Vulkan::BufferHandle buffer = device->create_buffer(info);
	device->set_name(*buffer, "vram-gpu");
	host_visible = device->map_host_buffer(*buffer, 0) != nullptr;
	return buffer;
}

void GSRenderer::init_vram(const GSOptions &options)
{
	// The sample copies are held for the grid in use, and for the
	// grids up to 16 samples when the rate can change in flight, so a
	// change among them costs no reallocation. The 32-sample grid is
	// reserved only when configured from the start; selected later, the
	// buffer grows for it then.
	SuperSampling reserved = options.super_sampling;
	if (options.dynamic_super_sampling)
	{
		reserved = get_max_supported_super_sampling();
		if (reserved > SuperSampling::X16 && options.super_sampling <= SuperSampling::X16)
			reserved = SuperSampling::X16;
	}
	reserved = SuperSampling(std::min<uint32_t>(uint32_t(reserved), uint32_t(get_max_supported_super_sampling())));

	bool host_visible = false;
	buffers.gpu = create_vram_buffer(vram_buffer_size(vram_size, reserved), host_visible);

	if (!host_visible)
	{
		Vulkan::BufferCreateInfo info = {};
		info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		info.domain = Vulkan::BufferDomain::CachedHost;
		info.misc = Vulkan::BUFFER_MISC_ZERO_INITIALIZE_BIT;
		info.size = vram_size;
		buffers.cpu = device->create_buffer(info);
		device->set_name(*buffers.cpu, "vram-cpu");
		LOGI("Discrete GPU detected. Opting in for PCI-e copies to keep CPU/GPU in sync.\n");
	}
	else
	{
		LOGI("UMA-style device detected. Avoiding redundant readback copies.\n");
		buffers.cpu = buffers.gpu;
	}

	Vulkan::BufferCreateInfo info = {};
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	info.domain = Vulkan::BufferDomain::Device;
	info.size = CLUTInstances * CLUTSize;
	buffers.clut = device->create_buffer(info);
	device->set_name(*buffers.clut, "clut");

	info.misc = 0;
	// - One atomic counter
	// - VRAM (one u32 atomic variable per u32 dword of VRAM memory)
	// - One bit per u32 dword of VRAM memory.
	info.size = PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET + vram_size + vram_size / 32;
	buffers.vram_copy_atomics = device->create_buffer(info);
	device->set_name(*buffers.vram_copy_atomics, "vram-copy-atomics");
	info.size = MaxPendingCopyThreads * sizeof(LinkedVRAMCopyWrite);
	buffers.vram_copy_payloads = device->create_buffer(info);
	device->set_name(*buffers.vram_copy_payloads, "vram-copy-payloads");

	/* Twice the largest transfer (LRPS2_TEST_PGS_UPLOAD_RING: bytes) */
	{
		Vulkan::BufferCreateInfo ring = {};
		const char *test = getenv("LRPS2_TEST_PGS_UPLOAD_RING");
		ring.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		ring.domain = Vulkan::BufferDomain::CachedHost;
		ring.size = test && atoi(test) > 0 ? VkDeviceSize(atoi(test)) : 2 * VkDeviceSize(vram_size);
		upload_ring.buffer = device->create_buffer(ring);
		upload_ring.host = upload_ring.buffer ? static_cast<uint8_t *>(
				device->map_host_buffer(*upload_ring.buffer, Vulkan::MEMORY_ACCESS_WRITE_BIT)) : nullptr;
		upload_ring.size = upload_ring.host ? ring.size : 0;
		upload_ring.first = upload_ring.count = 0;
		if (upload_ring.buffer)
			device->set_name(*upload_ring.buffer, "upload-ring");
	}

	uint32_t num_pages = vram_size / PageSize;
	uint32_t num_pages_u32 = (num_pages + 31) / 32;
	sync_vram_shadow_pages.resize(num_pages_u32);
	vram_copy_write_pages.resize(num_pages_u32);

#if 0
	info.size = sizeof(uint32_t);
	info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	info.domain = Vulkan::BufferDomain::CachedHost;
	info.misc = Vulkan::BUFFER_MISC_ZERO_INITIALIZE_BIT;
	buffers.bug_feedback = device->create_buffer(info);
#endif
}

void GSRenderer::drain_compilation_tasks()
{
	compilation_tasks_active = false;
	for (std::unique_ptr<CompilationTask> &task : compilation_tasks)
		task->thread.join();
	compilation_tasks.clear();
	/* What they built and nothing took is the programs' to destroy. */
	if (device)
		device->close_pipeline_handoff();
}

void GSRenderer::stop_compilation_tasks()
{
	drain_compilation_tasks();
	stop_variant_builder();
}

/* ---- shading variants built while a frame draws ---- */

void GSRenderer::start_variant_builder()
{
	if (variant_running || !ubershader_dynamic)
		return;
	if (!retro_spsc_init(&variant_jobs, VARIANT_JOBS * sizeof(Vulkan::DeferredPipelineCompile)))
		return;
	if (!retro_spsc_init(&variant_results, VARIANT_JOBS * sizeof(VariantBuilt)))
		goto fail_jobs;
	if (!retro_eventcount_init(&variant_wake))
		goto fail_results;
	variant_stop.store(false, PGS::memory_order_relaxed);
	variant_in_flight = 0;
	variant_thread = PGS::thread([this]() {
		// As the compile threads: pipelines only, no command buffer.
		Util::register_thread_index(0);
		sthread_setname("PGS-Variant");
		for (;;)
		{
			Vulkan::DeferredPipelineCompile job;
			VariantBuilt built;
			if (variant_stop.load(PGS::memory_order_acquire))
				break;
			if (retro_spsc_read_avail(&variant_jobs) < sizeof(job))
			{
				const int key = retro_eventcount_prepare_wait(&variant_wake);
				if (retro_spsc_read_avail(&variant_jobs) >= sizeof(job) || variant_stop.load(PGS::memory_order_acquire))
					retro_eventcount_cancel_wait(&variant_wake);
				else
					retro_eventcount_commit_wait(&variant_wake, key);
				continue;
			}
			retro_spsc_read(&variant_jobs, &job, sizeof(job));
			built.program  = job.program;
			built.hash     = job.hash;
			built.pipeline = Vulkan::CommandBuffer::build_compute_pipeline(
					device, job, Vulkan::CommandBuffer::CompileMode::AsyncThread);
			/* (answered built or not; room for every job asked) */
			retro_spsc_write(&variant_results, &built, sizeof(built));
		}
	});
	variant_running = true;
	return;

fail_results:
	retro_spsc_free(&variant_results);
fail_jobs:
	retro_spsc_free(&variant_jobs);
}

void GSRenderer::stop_variant_builder()
{
	if (!variant_running)
		return;
	variant_stop.store(true, PGS::memory_order_release);
	retro_eventcount_notify(&variant_wake);
	variant_thread.join();
	/* what it built and nothing took is the programs' to destroy */
	take_built_variants();
	retro_eventcount_free(&variant_wake);
	retro_spsc_free(&variant_results);
	retro_spsc_free(&variant_jobs);
	variant_in_flight = 0;
	variant_running   = false;
}

/* The frame's thread: what the builder finished, staged for the miss
 * that takes it. */
void GSRenderer::take_built_variants()
{
	VariantBuilt built;
	unsigned i;

	while (retro_spsc_read_avail(&variant_results) >= sizeof(built))
	{
		retro_spsc_read(&variant_results, &built, sizeof(built));
		for (i = 0; i < variant_in_flight; i++)
			if (variant_pending[i] == built.hash)
			{
				variant_pending[i] = variant_pending[--variant_in_flight];
				break;
			}
		if (built.pipeline.pipeline != VK_NULL_HANDLE)
			built.program->stage_pipeline(built.hash, built.pipeline);
	}
}

/* The frame's thread, the builder running: true when the pipeline the
 * state bound stands for is not built (asked of the builder if it is not
 * asked yet, and with record listed for the next session then, whether
 * or not this one gets to draw with it), or under LRPS2_TEST_PGS_DYNAMIC. */
bool GSRenderer::variant_missing(Vulkan::CommandBuffer &cmd, bool record)
{
	Vulkan::DeferredPipelineCompile job;
	unsigned i;

	take_built_variants();
	if (test_dynamic)
		return true;
	cmd.extract_pipeline_state(job);
	if (job.program->has_pipeline(job.hash))
		return false;
	device->collect_built_pipelines();
	if (job.program->has_pipeline(job.hash))
		return false;
	for (i = 0; i < variant_in_flight; i++)
		if (variant_pending[i] == job.hash)
			break;
	if (i == variant_in_flight && variant_in_flight < VARIANT_JOBS
	    && retro_spsc_write_avail(&variant_jobs) >= sizeof(job))
	{
		retro_spsc_write(&variant_jobs, &job, sizeof(job));
		variant_pending[variant_in_flight++] = job.hash;
		variants_asked++;
		retro_eventcount_notify(&variant_wake);
		if (record)
			device->record_compute_pipeline(job);
	}
	return true;
}

/* Before a shading dispatch: true, with the dynamic ubershader bound and
 * the variant it stands for pushed, when the dispatch's own variant is
 * not built (asked of the builder if it is not asked yet); the caller
 * binds the ubershader and the mask back after the dispatch. False, with
 * nothing changed, when the variant is there, or there is no builder or
 * no dynamic ubershader (debug captures have none). */
bool GSRenderer::use_dynamic_shading(Vulkan::CommandBuffer &cmd)
{
	ShadingVariant variant;

	if (!variant_running || cmd.get_program() != ubershader_program)
		return false;
	if (!variant_missing(cmd, false))
		return false;

	variant.fb_fmt        = cmd.get_specialization_constant(2);
	variant.zb_fmt        = cmd.get_specialization_constant(3);
	variant.flags         = cmd.get_specialization_constant(5);
	variant.feedback_psm  = cmd.get_specialization_constant(6);
	variant.feedback_cpsm = cmd.get_specialization_constant(7);
	cmd.set_program(ubershader_dynamic);
	cmd.set_specialization_constant_mask(PGS_DYNAMIC_SPEC_MASK);
	cmd.push_constants(&variant, sizeof(ShadingDescriptor), sizeof(variant));
	dynamic_dispatches++;
	return true;
}

/* Ascending, for the binary search below. */
static int compare_hash(const void *a, const void *b)
{
	const Util::Hash x = *static_cast<const Util::Hash *>(a);
	const Util::Hash y = *static_cast<const Util::Hash *>(b);
	return x < y ? -1 : (x > y ? 1 : 0);
}

void GSRenderer::drain_compilation_tasks_nonblock()
{
	std::vector<std::unique_ptr<CompilationTask>>::iterator itr = std::remove_if(compilation_tasks.begin(), compilation_tasks.end(),
	                          [](std::unique_ptr<CompilationTask> &task) {
		/* The worker publishes done last, so acquiring it means its
		 * writes are visible and the join below cannot block. */
		if (!task->done.load(PGS::memory_order_acquire))
			return false;
		task->thread.join();
		return true;
	});
	compilation_tasks.erase(itr, compilation_tasks.end());
	if (handoff_open && compilation_tasks.empty())
	{
		device->close_pipeline_handoff();
		handoff_open = false;
	}
}

bool GSRenderer::can_potentially_super_sample() const
{
	return buffers.gpu->get_create_info().size > vram_size * 2;
}

void GSRenderer::kick_compilation_tasks(const GSOptions *options,
                                        uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2)
{
	const uint32_t rate = sampling_rate_x_log2 | (sampling_rate_y_log2 << 4);
	const Vulkan::Device::ComputePipelineRecord *prebuild = options ? options->prebuild : nullptr;
	const Vulkan::Device::GraphicsPipelineRecord *prebuild_graphics = options ? options->prebuild_graphics : nullptr;
	const unsigned num_prebuild = options ? options->num_prebuild : 0;
	const unsigned num_prebuild_graphics = options ? options->num_prebuild_graphics : 0;

	if (!options && (prebuilt_sampling_rate == UINT32_MAX || prebuilt_sampling_rate == rate))
		return;
	/* What the builders have not reached yet is enumerated again below. */
	drain_compilation_tasks();
	prebuilt_sampling_rate = rate;

	// Pre-prime all potential shader variants early.
	std::vector<Vulkan::DeferredPipelineCompile> tasks;
	/* What every frame dispatches, built before the first (the caller
	 * waits for them): the binning passes, and the small ones below. */
	std::vector<Vulkan::DeferredPipelineCompile> small_tasks;
	compilation_tasks_active = true;

	{
		Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
		cmd->set_program(ubershader_program);
		Vulkan::DeferredPipelineCompile deferred = {};

		/* The native rate, which a pass that cannot super-sample drops
		 * to, and the one set. */
		struct pgs_sampling_rate { uint32_t sample_x, sample_y; } sampling_rates[2];
		const unsigned num_rates = rate ? 2 : 1;
		unsigned r;
		sampling_rates[0].sample_x = 0;
		sampling_rates[0].sample_y = 0;
		sampling_rates[1].sample_x = sampling_rate_x_log2;
		sampling_rates[1].sample_y = sampling_rate_y_log2;

		static const uint32_t variant_flags[] = {
			0,
			VARIANT_FLAG_HAS_AA1_BIT,
			VARIANT_FLAG_HAS_SCANMSK_BIT,
			VARIANT_FLAG_HAS_AA1_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
			VARIANT_FLAG_FEEDBACK_BIT,
			VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_AA1_BIT,
			VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
			VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_AA1_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
		};

		// Prime all common combinations.
		struct PrimeFormat { uint32_t color_psm, depth_psm; };
		static const PrimeFormat formats[] = {
			{ PSMCT24, PSMZ24 },
			{ PSMCT32, PSMZ24 },
			{ PSMCT16S, PSMZ24 },
			{ PSMCT24, PSMZ16S },
			{ PSMCT32, PSMZ16S },
			{ PSMCT16S, PSMZ16S },
			{ PSMCT24, UINT32_MAX },
			{ PSMCT32, UINT32_MAX },
			{ PSMCT16S, UINT32_MAX },
			{ PSMZ24, UINT32_MAX },
			{ PSMZ32, UINT32_MAX },
			{ PSMZ16S, UINT32_MAX },
			{ PSMZ16, UINT32_MAX },
		};

		struct PrimeFeedback { uint32_t feedback_psm, feedback_cpsm; };
		static const PrimeFeedback feedbacks[] = {
			{ PSMCT32, 0 },
			{ PSMCT24, 0 },
			{ PSMCT16S, 0 },
			{ PSMT4HL, PSMCT32 },
			{ PSMT4HL, PSMCT16 },
			{ PSMT4HH, PSMCT32 },
			{ PSMT4HH, PSMCT16 },
			{ PSMT8H, PSMCT32 },
			{ PSMT8H, PSMCT16 },
		};

		cmd->set_specialization_constant_mask(0xff);
		cmd->enable_subgroup_size_control(true);

		/* Each rate with the subgroup size its shading pass asks for. */
		for (r = 0; r < num_rates; r++)
		{
			const struct pgs_sampling_rate *rates = &sampling_rates[r];
			const uint32_t minimum_subgroup_size_log2 = rates->sample_x + rates->sample_y;
			if (device->supports_subgroup_size_log2(true, 6, 6))
				cmd->set_subgroup_size_log2(true, 6, 6);
			else if (device->supports_subgroup_size_log2(true, minimum_subgroup_size_log2, 6))
				cmd->set_subgroup_size_log2(true, minimum_subgroup_size_log2, 6);
			else
				continue;

			for (const PrimeFormat &format : formats)
			{
				for (const uint32_t &flags : variant_flags)
				{
					for (const PrimeFeedback &feedback : feedbacks)
					{
						if ((flags & VARIANT_FLAG_FEEDBACK_BIT) != 0)
						{
							if (swizzle_compat_key(feedback.feedback_psm) != swizzle_compat_key(format.color_psm))
								continue;
						}
						else if (feedback.feedback_psm != 0 || feedback.feedback_cpsm != 0)
							continue;

						cmd->set_specialization_constant(0, rates->sample_x);
						cmd->set_specialization_constant(1, rates->sample_y);
						cmd->set_specialization_constant(2, format.color_psm);
						cmd->set_specialization_constant(3, format.depth_psm);
						cmd->set_specialization_constant(4, vram_size - 1);
						cmd->set_specialization_constant(6, feedback.feedback_psm);
						cmd->set_specialization_constant(7, feedback.feedback_cpsm);

						uint32_t active_flags =
								flags | (rates->sample_y ? VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT : 0);
						cmd->set_specialization_constant(5, active_flags);
						cmd->extract_pipeline_state(deferred);
						/* (the plain variants, which nearly every draw
						 * takes, are waited for) */
						if (flags == 0)
							small_tasks.push_back(deferred);
						else
							tasks.push_back(deferred);

						if (rates->sample_y != 0)
						{
							active_flags |= VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT;
							cmd->set_specialization_constant(5, active_flags);
							cmd->extract_pipeline_state(deferred);
							if (flags == 0)
								small_tasks.push_back(deferred);
							else
								tasks.push_back(deferred);

							/* The same pass's single-sample dispatch: the
							 * native rate, with the pass's subgroup size. */
							cmd->set_specialization_constant(0, 0);
							cmd->set_specialization_constant(1, 0);
							for (unsigned array = 0; array < 2; array++)
							{
								cmd->set_specialization_constant(5, flags | VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT |
								                                    (array ? VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT : 0));
								cmd->extract_pipeline_state(deferred);
								if (flags == 0)
									small_tasks.push_back(deferred);
								else
									tasks.push_back(deferred);
							}
						}

						if (rates->sample_x == 0 && rates->sample_y == 0 && can_potentially_super_sample())
						{
							cmd->set_specialization_constant(
								5, flags | VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT);
							cmd->extract_pipeline_state(deferred);
							if (flags == 0)
								small_tasks.push_back(deferred);
							else
								tasks.push_back(deferred);
						}
					}
				}
			}

			/* The dynamic ubershader at this rate, and the native rate
			 * the pass's single-sample dispatch drops to, with the pass's
			 * subgroup size: whatever variant a pass needs draws at once. */
			if (ubershader_dynamic)
			{
				cmd->set_program(ubershader_dynamic);
				cmd->set_specialization_constant_mask(PGS_DYNAMIC_SPEC_MASK);
				cmd->set_specialization_constant(0, rates->sample_x);
				cmd->set_specialization_constant(1, rates->sample_y);
				cmd->set_specialization_constant(4, vram_size - 1);
				cmd->extract_pipeline_state(deferred);
				small_tasks.push_back(deferred);
				if (rates->sample_y != 0)
				{
					cmd->set_specialization_constant(0, 0);
					cmd->set_specialization_constant(1, 0);
					cmd->extract_pipeline_state(deferred);
					small_tasks.push_back(deferred);
				}
				cmd->set_program(ubershader_program);
				cmd->set_specialization_constant_mask(0xff);
			}
		}

		device->submit_discard(cmd);
	}

	{
		Vulkan::DeferredPipelineCompile deferred = {};
		Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
		cmd->set_program(vram_copy_program);

		struct CopyFormat { uint32_t wg_size, psm; };
		static const CopyFormat formats[] = {
			{ 64, PSMCT32 },
			{ 64, PSMCT24 },
			{ 64, PSMCT16 },
			{ 64, PSMCT16S },
			{ 64, PSMZ32 },
			{ 64, PSMZ24 },
			{ 64, PSMZ16 },
			{ 64, PSMZ16S },
			{ 64, PSMT8 },
			{ 64, PSMT8H },
			{ 64, PSMT4HH },
			{ 64, PSMT4HL },
			{ 32, PSMT4 },
			{ 64, PSMT4 },
		};

		/* (each with the state the dispatch sets in full; waited for, as
		 * the first frames upload and copy. A host transfer and a copy's
		 * first pass are keyed on the destination's format alone, a copy
		 * between two formats draws with the source format the
		 * descriptor's while its own is built; a readback is no copy.) */
		static const uint32_t directions[] = { HOST_TO_LOCAL, LOCAL_TO_LOCAL };
		cmd->enable_subgroup_size_control(false);
		cmd->set_specialization_constant_mask(0x7f);
		cmd->set_specialization_constant(3, vram_size - 1);
		cmd->set_specialization_constant(5, uint32_t(can_potentially_super_sample()));

		for (const uint32_t &direction : directions)
		{
			cmd->set_specialization_constant(4, direction);
			for (const CopyFormat &format : formats)
			{
				cmd->set_specialization_constant(0, format.wg_size);
				cmd->set_specialization_constant(1, format.psm);
				cmd->set_specialization_constant(2, format.psm);

				for (unsigned prepare_only = 0; prepare_only < 2; prepare_only++)
				{
					cmd->set_specialization_constant(6, prepare_only);
					cmd->extract_pipeline_state(deferred);
					small_tasks.push_back(deferred);
				}
				if (direction == LOCAL_TO_LOCAL)
				{
					cmd->set_specialization_constant(1, VRAM_COPY_SOURCE_DYNAMIC);
					cmd->set_specialization_constant(6, 0);
					cmd->extract_pipeline_state(deferred);
					small_tasks.push_back(deferred);
				}
			}
		}

		device->submit_discard(cmd);
	}

	{
		Vulkan::DeferredPipelineCompile deferred = {};
		Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
		cmd->enable_subgroup_size_control(false);
		cmd->set_specialization_constant_mask(0xf);

		struct UploadFormat { uint32_t psm; uint32_t cpsm; };
		static const UploadFormat formats[] = {
			{ PSMCT32, 0 },
			{ PSMCT24, 0 },
			{ PSMCT16, 0 },
			{ PSMCT16S, 0 },
			{ PSMZ32, 0 },
			{ PSMZ24, 0 },
			{ PSMZ16, 0 },
			{ PSMZ16S, 0 },
			{ PSMT8, PSMCT32 },
			{ PSMT8, PSMCT16 },
			{ PSMT8H, PSMCT32 },
			{ PSMT8H, PSMCT16 },
			{ PSMT4, PSMCT32 },
			{ PSMT4, PSMCT16 },
			{ PSMT4HH, PSMCT32 },
			{ PSMT4HH, PSMCT16 },
			{ PSMT4HL, PSMCT32 },
			{ PSMT4HL, PSMCT16 },
		};

		const uint32_t vram_masks[] = { PageSize - 1, vram_size - 1 };

		for (const UploadFormat &format : formats)
		{
			cmd->set_specialization_constant(0, format.psm);
			cmd->set_specialization_constant(2, format.cpsm);

			for (uint32_t mask : vram_masks)
			{
				cmd->set_specialization_constant(1, mask);
				for (Vulkan::Program *prog : upload_programs)
				{
					unsigned indirection;
					cmd->set_program(prog);
					for (indirection = 0; indirection < 2; indirection++)
					{
						cmd->set_specialization_constant(3, uint32_t(indirection));
						cmd->extract_pipeline_state(deferred);
						small_tasks.push_back(deferred);
					}
				}
			}
		}

		device->submit_discard(cmd);
	}

	{
		Vulkan::DeferredPipelineCompile deferred = {};
		Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
		cmd->set_program(binning_program);
		cmd->set_specialization_constant_mask(0x1f);
		cmd->enable_subgroup_size_control(true);

		for (uint32_t hier_binning_size = 1; hier_binning_size <= 4; hier_binning_size *= 2)
		{
			for (uint32_t sampling_rate_non_zero = 0; sampling_rate_non_zero < 2; sampling_rate_non_zero++)
			{
				for (uint32_t prim_size = 1; prim_size <= 64; prim_size *= 2)
				{
					if (prim_size != 1 && hier_binning_size == 1)
						continue;

					set_hierarchical_binning_subgroup_config(*cmd, hier_binning_size);
					cmd->set_specialization_constant(2, sampling_rate_non_zero);
					cmd->set_specialization_constant(3, hier_binning_size);
					cmd->set_specialization_constant(4, prim_size);

					for (uint32_t feedback = 0; feedback < 2; feedback++)
					{
						cmd->set_specialization_constant(1, feedback);
						cmd->extract_pipeline_state(deferred);
						small_tasks.push_back(deferred);
					}
				}
			}
		}

		device->submit_discard(cmd);
	}

	/* The pipelines recorded before go first, so what was in use is built
	 * before the variants that may never be; the enumeration then skips
	 * them. A record whose program is gone or whose state no longer
	 * hashes to its key is left out. (The list was made without
	 * duplicates.) The render passes of the graphics ones are made
	 * again here, before any thread is handed one. */
	std::vector<Vulkan::DeferredPipelineCompile> ordered;
	Util::Hash *first = nullptr;
	size_t num_first = 0;
	size_t i;

	ordered.reserve(tasks.size() + num_prebuild + num_prebuild_graphics);
	if (num_prebuild + num_prebuild_graphics)
		first = static_cast<Util::Hash *>(malloc((num_prebuild + num_prebuild_graphics) * sizeof(*first)));
	for (i = 0; first && i < num_prebuild; i++)
	{
		Vulkan::DeferredPipelineCompile compile;
		if (!device->resolve_compute_pipeline_record(prebuild[i], compile))
			continue;
		/* A copy between two formats the last session drew is built
		 * with the small passes, before the device is handed over, as
		 * its first frames may copy so too. */
		if (compile.program == vram_copy_program)
		{
			size_t j;
			for (j = 0; j < small_tasks.size() && small_tasks[j].hash != compile.hash; j++)
				;
			if (j == small_tasks.size())
				small_tasks.push_back(compile);
		}
		else
			ordered.push_back(compile);
		first[num_first++] = compile.hash;
	}
	for (i = 0; first && i < num_prebuild_graphics; i++)
	{
		Vulkan::DeferredPipelineCompile compile;
		if (!device->resolve_graphics_pipeline_record(prebuild_graphics[i], compile))
			continue;
		ordered.push_back(compile);
		first[num_first++] = compile.hash;
	}
	/* The scanout's, which every frame draws with: all of them drawn
	 * into the 8-bit RGBA images every circuit, merge and deinterlace
	 * pass renders to - the four display formats at each super-sample
	 * count the device can take, read from the buffer or a promoted
	 * image; the merge's opaque, alpha-blended and PMODE.ALP-blended
	 * blits (the last with its constant dynamic); the weave.
	 * They are built with the small passes, before the device is
	 * handed over. */
	std::vector<Vulkan::DeferredPipelineCompile> scanout_tasks;
	{
		Vulkan::RenderPassSignature sig;
		const Vulkan::RenderPass *pass;
		memset(&sig, 0, sizeof(sig));
		sig.formats[0]    = VK_FORMAT_R8G8B8A8_UNORM;
		sig.samples[0]    = VK_SAMPLE_COUNT_1_BIT;
		sig.num_color     = 1;
		pass = device->recreate_render_pass(sig);
		/* The passes the scanout begins: storing, and clearing first */
		{
			Vulkan::RenderPassInfo ops;
			ops.store_attachments = 1u << 0;
			device->recreate_render_pass(sig, &ops);
			ops.clear_attachments = 1u << 0;
			device->recreate_render_pass(sig, &ops);
		}
		if (pass)
		{
			static const uint32_t psms[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S };
			static const uint32_t super_samples[] = { 1, 4, 8, 16, 32 };
			const uint32_t max_super_samples = can_potentially_super_sample()
				? uint32_t(get_max_supported_super_sampling()) : 1u;
			Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
			Vulkan::DeferredPipelineCompile deferred = {};
			unsigned promoted, s, f;

			for (promoted = 0; promoted < 2; promoted++)
				for (s = 0; s < 5 && super_samples[s] <= max_super_samples; s++)
					for (f = 0; f < 4; f++)
					{
						cmd->set_opaque_sprite_state();
						cmd->set_program(sample_quad[promoted]);
						cmd->set_specialization_constant_mask(0x7);
						cmd->set_specialization_constant(0, psms[f]);
						cmd->set_specialization_constant(1, vram_size - 1);
						cmd->set_specialization_constant(2, super_samples[s]);
						cmd->extract_graphics_pipeline_state(deferred, *pass);
						scanout_tasks.push_back(deferred);
					}

			cmd->set_specialization_constant_mask(0);
			cmd->set_opaque_sprite_state();
			cmd->set_program(blit_quad);
			cmd->extract_graphics_pipeline_state(deferred, *pass);
			scanout_tasks.push_back(deferred);
			cmd->set_blend_enable(true);
			cmd->set_blend_op(VK_BLEND_OP_ADD);
			cmd->set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
			                       VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ZERO);
			cmd->extract_graphics_pipeline_state(deferred, *pass);
			scanout_tasks.push_back(deferred);
			{
				static const float no_alp[4] = {};
				cmd->set_blend_factors(VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE,
				                       VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_ZERO);
				cmd->set_dynamic_blend_constants(no_alp);
				cmd->extract_graphics_pipeline_state(deferred, *pass);
				scanout_tasks.push_back(deferred);
			}

			cmd->set_opaque_sprite_state();
			cmd->set_program(weave_quad);
			cmd->extract_graphics_pipeline_state(deferred, *pass);
			scanout_tasks.push_back(deferred);
			device->submit_discard(cmd);
		}
	}

	/* The small passes every frame dispatches, each with all the state
	 * it is dispatched with (the dispatch sets each in full): triangle
	 * setup at each rate with or without a texture array, field render
	 * and super-sampled copies; the qword clears; the single-sample
	 * heuristic; CLUT writes; texture analysis; EXTWRITE. */
	{
		Vulkan::CommandBufferHandle cmd = device->request_command_buffer();
		Vulkan::DeferredPipelineCompile deferred = {};
		const uint32_t rates[2][2] = { { 0, 0 }, { sampling_rate_x_log2, sampling_rate_y_log2 } };
		static const uint8_t arrays[5][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 1, 0, 1 }, { 1, 1, 1 } };
		unsigned r, a;

		cmd->enable_subgroup_size_control(false);
		cmd->set_program(triangle_setup_program);
		cmd->set_specialization_constant_mask(0x1f);
		for (r = 0; r < (rate ? 2u : 1u); r++)
			for (a = 0; a < 5; a++)
			{
				cmd->set_specialization_constant(0, rates[r][0]);
				cmd->set_specialization_constant(1, rates[r][1]);
				cmd->set_specialization_constant(2, uint32_t(arrays[a][0]));
				cmd->set_specialization_constant(3, uint32_t(arrays[a][1]));
				cmd->set_specialization_constant(4, uint32_t(arrays[a][2]));
				cmd->extract_pipeline_state(deferred);
				small_tasks.push_back(deferred);
			}

		cmd->set_specialization_constant_mask(0);
		if (use_bda)
		{
			cmd->set_program(shaders.qword_clear);
			cmd->extract_pipeline_state(deferred);
			small_tasks.push_back(deferred);
			cmd->set_program(shaders.sampler_feedback);
			cmd->extract_pipeline_state(deferred);
			small_tasks.push_back(deferred);
		}

		cmd->set_specialization_constant_mask(1);
		cmd->set_program(single_sample_program);
		cmd->set_specialization_constant(
				0, std::min<uint32_t>(512u, device->get_gpu_properties().limits.maxComputeWorkGroupSize[0]));
		cmd->extract_pipeline_state(deferred);
		small_tasks.push_back(deferred);
		cmd->set_program(clut_write_program);
		cmd->set_specialization_constant(0, vram_size - 1);
		cmd->extract_pipeline_state(deferred);
		small_tasks.push_back(deferred);

		if (rr5_mirror_program)
		{
			cmd->set_specialization_constant_mask(0);
			cmd->set_program(rr5_mirror_program);
			cmd->extract_pipeline_state(deferred);
			small_tasks.push_back(deferred);
		}

		cmd->set_specialization_constant_mask(3);
		cmd->set_program(shaders.extwrite);
		cmd->set_specialization_constant(0, vram_size - 1);
		cmd->set_specialization_constant(1, uint32_t(can_potentially_super_sample()));
		cmd->extract_pipeline_state(deferred);
		small_tasks.push_back(deferred);
		device->submit_discard(cmd);
	}

	if (num_first)
		qsort(first, num_first, sizeof(*first), compare_hash);
	for (i = 0; i < tasks.size(); i++)
		if ((!num_first || !bsearch(&tasks[i].hash, first, num_first, sizeof(*first), compare_hash)) &&
		    !tasks[i].program->has_pipeline(tasks[i].hash))
			ordered.push_back(tasks[i]);
	free(first);
	tasks.swap(ordered);
	{
		/* (the small ones ahead of all, so each thread starts on them) */
		size_t n = 0;
		for (i = 0; i < small_tasks.size(); i++)
			if (!small_tasks[i].program->has_pipeline(small_tasks[i].hash))
				small_tasks[n++] = small_tasks[i];
		small_tasks.resize(n);
		/* The scanout's with them: the first vsync draws with them. A
		 * record of one is built here, not again with the records. */
		for (i = 0; i < scanout_tasks.size(); i++)
		{
			size_t r;
			if (scanout_tasks[i].program->has_pipeline(scanout_tasks[i].hash))
				continue;
			small_tasks.push_back(scanout_tasks[i]);
			for (r = 0; r < tasks.size(); r++)
				if (tasks[r].hash == scanout_tasks[i].hash)
				{
					tasks.erase(tasks.begin() + r);
					break;
				}
		}
		tasks.insert(tasks.begin(), small_tasks.begin(), small_tasks.end());
	}
	const size_t num_small = small_tasks.size();
	retro_atomic_store_release_size(&small_built, 0);

	{
		/* Each program's room for what is built for it: grouped by
		 * program, then each group's count reserved. (At load: what this
		 * allocates is the room.) */
		std::vector<Vulkan::Program *> programs;
		size_t run;
		programs.reserve(tasks.size());
		for (i = 0; i < tasks.size(); i++)
			programs.push_back(tasks[i].program);
		std::sort(programs.begin(), programs.end());
		for (i = 0; i < programs.size(); i += run)
		{
			for (run = 1; i + run < programs.size() && programs[i + run] == programs[i]; run++)
				;
			programs[i]->reserve_pipelines(run);
		}
	}

	size_t num_tasks = tasks.size();
	size_t target_threads = (cpu_features_get_core_amount() + 1) / 2;
	if (target_threads == 0)
		target_threads = 1;

	/* Each thread hands over through a queue of its own, as long as the
	 * jobs it is dealt; without the queues nothing is built ahead. */
	{
		std::vector<size_t> jobs(target_threads);
		for (size_t thread_index = 0; thread_index < target_threads; thread_index++)
			jobs[thread_index] = (num_tasks + target_threads - 1 - thread_index) / target_threads;
		handoff_open = device->open_pipeline_handoff(unsigned(target_threads), jobs.data());
		if (!handoff_open)
			return;
	}

	for (size_t thread_index = 0; thread_index < target_threads; thread_index++)
	{
		/* Dealt in turn, so every thread starts on the recorded ones. */
		std::vector<Vulkan::DeferredPipelineCompile> deferred;
		size_t t;
		deferred.reserve(num_tasks / target_threads + 1);
		for (t = thread_index; t < num_tasks; t += target_threads)
			deferred.push_back(tasks[t]);

		std::unique_ptr<CompilationTask> async_task = std::unique_ptr<CompilationTask>(new CompilationTask);
		CompilationTask *task_state = async_task.get();
		task_state->done.store(false, PGS::memory_order_relaxed);

		const unsigned builder = unsigned(thread_index);
		const size_t first_task = thread_index;
		const size_t stride = target_threads;
		task_state->thread = PGS::thread([this, task_state, builder, first_task, stride, num_small, moved_tasks = std::move(deferred)]()
		{
			size_t index = first_task;
			// Compiles pipelines only, never records a command buffer,
			// so it can share index 0 rather than take a pool of its own.
			Util::register_thread_index(0);
			sthread_setname("PGS-Compile");
			for (const Vulkan::DeferredPipelineCompile &task: moved_tasks)
			{
				// If we destroy the device before threads are done spinning.
				if (!compilation_tasks_active)
					break;
				Vulkan::Pipeline built = task.program->get_shader(Vulkan::ShaderStage::Compute)
					? Vulkan::CommandBuffer::build_compute_pipeline(
							device, task, Vulkan::CommandBuffer::CompileMode::AsyncThread)
					: Vulkan::CommandBuffer::build_graphics_pipeline(
							device, task, Vulkan::CommandBuffer::CompileMode::AsyncThread);
				if (built.pipeline != VK_NULL_HANDLE)
					device->hand_over_pipeline(builder, task.program, task.hash, built);
				if (index < num_small)
				{
					retro_atomic_fetch_add_size(&small_built, 1);
					retro_eventcount_notify(&small_built_event);
				}
				index += stride;
			}
			// Published last: the non-blocking drain joins on seeing this.
			task_state->done.store(true, PGS::memory_order_release);
		});

		compilation_tasks.push_back(std::move(async_task));
	}

	/* The small passes before any frame dispatches one. */
	while (retro_atomic_load_acquire_size(&small_built) < num_small)
	{
		const int key = retro_eventcount_prepare_wait(&small_built_event);
		if (retro_atomic_load_acquire_size(&small_built) >= num_small)
		{
			retro_eventcount_cancel_wait(&small_built_event);
			break;
		}
		retro_eventcount_commit_wait(&small_built_event, key);
	}
}

GSRenderer::GSRenderer(PageTracker &tracker_)
	: tracker(tracker_), compilation_tasks_active(false)
{
	timeline_value = 0;
	last_submitted_timeline = 0;
	if (!retro_eventcount_init(&submitted_event) || !retro_eventcount_init(&signalled_event)
	    || !retro_eventcount_init(&small_built_event))
		LOGE("Failed to create the timeline waiter's eventcounts.\n");
	retro_atomic_size_init(&small_built, 0);
	timeline_thread = PGS::thread([this]() {
		sthread_setname("PGS-Waiter");
		uint64_t last_waited = 0;

		for (;;)
		{
			uint64_t submitted = last_submitted_timeline.load(PGS::memory_order_acquire);
			if (last_waited >= submitted)
			{
				int key = retro_eventcount_prepare_wait(&submitted_event);
				submitted = last_submitted_timeline.load(PGS::memory_order_acquire);
				if (last_waited < submitted)
					retro_eventcount_cancel_wait(&submitted_event);
				else
				{
					retro_eventcount_commit_wait(&submitted_event, key);
					continue;
				}
			}

			if (submitted == UINT64_MAX)
				break;

			last_waited++;
			if (timeline)
				device->wait_timeline(timeline, last_waited);
			else
			{
				VkFence fence = submit_fences[last_waited % MaxSubmitFences];
				device->get_device_table().vkWaitForFences(device->get_device(), 1, &fence, VK_TRUE, UINT64_MAX);
			}

			timeline_value.store(last_waited, PGS::memory_order_release);
			retro_eventcount_notify(&signalled_event);
		}
	});
}

/* Hands the bank's modules to the device, leaving out those declaring
 * PhysicalStorageBufferAddresses when the BDA paths are not taken, or
 * StorageBuffer8BitAccess without 8-bit storage, or RuntimeDescriptorArray
 * without descriptor indexing, or StorageBuffer16BitAccess or Int16 without
 * both 16-bit features: such a module cannot be made there, and its
 * _nobda, _no8, _noindex or _no16 variant is used. */
struct BankDevice
{
	Vulkan::Device &device;
	bool bda;
	bool storage8;
	bool indexing;
	bool storage16;

	bool usable(const uint32_t *code, size_t size) const
	{
		size_t i, n = size / sizeof(uint32_t);
		for (i = 5; !(bda && storage8 && indexing && storage16) && i + 1 < n; i += code[i] >> 16)
		{
			uint32_t op = code[i] & 0xffffu;
			if ((code[i] >> 16) == 0 || (op != 17 && op != 10))
				break;
			if (op == 17 && ((!bda && code[i + 1] == 5347) || (!storage8 && code[i + 1] == 4448) ||
			                 (!indexing && code[i + 1] == 5302) ||
			                 (!storage16 && (code[i + 1] == 4433 || code[i + 1] == 22))))
				return false;
		}
		return true;
	}

	Vulkan::Program *request_program(const uint32_t *code, size_t size, const Vulkan::ResourceLayout *layout)
	{
		return usable(code, size) ? device.request_program(code, size, layout) : nullptr;
	}

	Vulkan::Shader *request_shader(const uint32_t *code, size_t size, const Vulkan::ResourceLayout *layout)
	{
		return usable(code, size) ? device.request_shader(code, size, layout) : nullptr;
	}
};

bool GSRenderer::init(Vulkan::Device *device_, const GSOptions &options)
{
	drain_compilation_tasks();
	stop_variant_builder();
#ifdef ENABLE_PCSX2_PROFILER
	pcsx2_profile_pipeline_handover_reset();
#endif

	/* The _no16 variants go without 8-bit storage too. */
	has_16bit = device_->get_device_features().vk11_features.storageBuffer16BitAccess &&
	            device_->get_device_features().enabled_features.shaderInt16;
	/* vram_copy's source reads through BDA are scalar laid out and 8-bit. */
	has_8bit = has_16bit && device_->get_device_features().vk12_features.storageBuffer8BitAccess != VK_FALSE;
	use_bda = device_->get_device_features().vk12_features.bufferDeviceAddress &&
	          device_->get_device_features().vk12_features.scalarBlockLayout && has_8bit;
	Vulkan::ResourceLayout layout;
	has_indexing = device_->get_device_features().vk12_features.descriptorIndexing != VK_FALSE;
	BankDevice bank_device = { *device_, use_bda, has_8bit, has_indexing, has_16bit };
	shaders = Shaders<>(bank_device, layout, 0);
	vram_copy_program = !has_16bit ? shaders.vram_copy_nobda_no16 : !has_8bit ? shaders.vram_copy_nobda_no8 :
	                    use_bda ? shaders.vram_copy : shaders.vram_copy_nobda;
	if (!has_16bit)
		ubershader_program = has_indexing ? shaders.ubershader_no16[0][0] : shaders.ubershader_no16_noindex[0][0];
	else if (has_indexing)
		ubershader_program = has_8bit ? shaders.ubershader[0][0] : shaders.ubershader_no8[0][0];
	else
		ubershader_program = has_8bit ? shaders.ubershader_noindex[0][0] : shaders.ubershader_no8_noindex[0][0];
	upload_programs[0] = !has_16bit ? shaders.upload_no16[0] : has_8bit ? shaders.upload[0] : shaders.upload_no8[0];
	upload_programs[1] = !has_16bit ? shaders.upload_no16[1] : has_8bit ? shaders.upload[1] : shaders.upload_no8[1];
	binning_program = has_16bit ? shaders.binning : shaders.binning_no16;
	triangle_setup_program = has_16bit ? shaders.triangle_setup : shaders.triangle_setup_no16;
	single_sample_program = has_16bit ? shaders.single_sample_heuristic : shaders.single_sample_heuristic_no16;
	clut_write_program = has_16bit ? shaders.clut_write : shaders.clut_write_no16;
	/* The ubershader's resources, with room for the variant pushed after
	 * the descriptor. */
	{
		Vulkan::ResourceLayout dynamic_layout =
				ubershader_program->get_shader(Vulkan::ShaderStage::Compute)->get_layout();
		dynamic_layout.push_constant_size = sizeof(ShadingDescriptor) + sizeof(ShadingVariant);
		dynamic_layout.spec_constant_mask = PGS_DYNAMIC_SPEC_MASK;
		const uint32_t *code = has_8bit ? pgs_ubershader_dynamic : pgs_ubershader_dynamic_no8;
		size_t size = has_8bit ? sizeof(pgs_ubershader_dynamic) : sizeof(pgs_ubershader_dynamic_no8);
		if (!has_indexing)
		{
			code = has_8bit ? pgs_ubershader_dynamic_noindex : pgs_ubershader_dynamic_no8_noindex;
			size = has_8bit ? sizeof(pgs_ubershader_dynamic_noindex) : sizeof(pgs_ubershader_dynamic_no8_noindex);
		}
		if (!has_16bit)
		{
			code = has_indexing ? pgs_ubershader_dynamic_no16 : pgs_ubershader_dynamic_no16_noindex;
			size = has_indexing ? sizeof(pgs_ubershader_dynamic_no16) : sizeof(pgs_ubershader_dynamic_no16_noindex);
		}
		ubershader_dynamic = device_->request_program(code, size, &dynamic_layout);
	}
	blit_quad = device_->request_program(shaders.quad, shaders.blit_circuit);
	sample_quad[0] = device_->request_program(shaders.quad,
	                                          has_16bit ? shaders.sample_circuit[0] : shaders.sample_circuit_no16[0]);
	sample_quad[1] = device_->request_program(shaders.quad, shaders.sample_circuit[1]);
	weave_quad = device_->request_program(shaders.quad, shaders.weave);

	flush_submit(0);
	// Wave-ops is critical.
	constexpr VkSubgroupFeatureFlags required_subgroup_flags =
			VK_SUBGROUP_FEATURE_ARITHMETIC_BIT |
			VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
			VK_SUBGROUP_FEATURE_VOTE_BIT |
			VK_SUBGROUP_FEATURE_BALLOT_BIT |
			VK_SUBGROUP_FEATURE_BASIC_BIT;

	const Vulkan::DeviceFeatures &ext = device_->get_device_features();
	if ((ext.vk11_props.subgroupSupportedOperations & required_subgroup_flags) != required_subgroup_flags ||
	    !device_->supports_subgroup_size_log2(true, 2, 6) ||
	    device_->get_gpu_properties().limits.maxComputeSharedMemorySize < 32 * 1024)
	{
		LOGE("Minimum requirements for parallel-gs are not met.\n");
		LOGE("  - Arithmetic / Shuffle / Vote / Ballot / Basic subgroup operations\n");
		LOGE("  - Subgroups of 4 to 64 invocations (any size in range with subgroup size control)\n");
		LOGE("  - 32 KiB shared memory\n");
		return false;
	}

	buffers = {};
	retired_scratch.clear();
	device = device_;
	vram_size = options.vram_size;
	field_display_width = options.field_display_width;
	if (field_display_width)
	{
		Vulkan::ResourceLayout mirror_layout = {};
		mirror_layout.sets[0].storage_buffer_mask = 1;
		mirror_layout.sets[0].meta[0].array_size = 1;
		mirror_layout.push_constant_size = 20;
		rr5_mirror_program = device->request_program(rr5_mirror_spirv, sizeof(rr5_mirror_spirv), &mirror_layout);
		if (!rr5_mirror_program)
			return false;
		if (field_display_width == 720)
		{
			Vulkan::BufferCreateInfo spill = {};
			spill.size = 28u * PageSize;
			spill.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
			spill.domain = Vulkan::BufferDomain::Device;
			rr5_depth_spill = device->create_buffer(spill);
			if (!rr5_depth_spill)
				return false;
		}
	}
	next_clut_instance = 0;
	base_clut_instance = 0;

	buffers.ssbo_alignment =
			std::max<VkDeviceSize>(16, device->get_gpu_properties().limits.minStorageBufferOffsetAlignment);

	init_vram(options);
	if (!has_indexing)
	{
		static const uint32_t blank = 0;
		Vulkan::ImageInitialData initial = {};
		initial.data = &blank;
		blank_texture = device->create_image(
				Vulkan::ImageCreateInfo::immutable_2d_image(1, 1, VK_FORMAT_R8G8B8A8_UNORM), &initial);
	}
	prebuilt_sampling_rate = UINT32_MAX;
	/* Without timeline semaphores, both are left empty: values are fences. */
	if (device->get_device_features().vk12_features.timelineSemaphore)
	{
		timeline = device->request_semaphore(VK_SEMAPHORE_TYPE_TIMELINE);
		descriptor_timeline = device->request_semaphore(VK_SEMAPHORE_TYPE_TIMELINE);
	}
	else
	{
		VkFenceCreateInfo info = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		for (auto &fence : submit_fences)
			if (fence == VK_NULL_HANDLE &&
			    device->get_device_table().vkCreateFence(device->get_device(), &info, nullptr, &fence) != VK_SUCCESS)
				return false;
	}
	init_luts();

	// Reserve 1/3 of our budget to slab-allocate image handles.
	Vulkan::HeapBudget budgets[VK_MAX_MEMORY_HEAPS] = {};
	device->get_memory_budget(budgets);
	for (uint32_t i = 0; i < device->get_memory_properties().memoryHeapCount; i++)
	{
		if ((device->get_memory_properties().memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0)
		{
			max_image_slab_size = std::max<VkDeviceSize>(
					max_image_slab_size, budgets[i].budget_size / 3);
			max_allocated_image_memory_per_flush =
					std::max<VkDeviceSize>(max_allocated_image_memory_per_flush, budgets[i].budget_size / 20);
		}
	}

	LOGI("Using image slab size of %llu MiB.\n",
	     static_cast<unsigned long long>(max_image_slab_size / (1024 * 1024)));
	LOGI("Using max allocated image memory per flush of %llu MiB.\n",
	     static_cast<unsigned long long>(max_allocated_image_memory_per_flush / (1024 * 1024)));

	/* What a flush fills, sized now for as much as one holds rather than
	 * as play first gets there (AGENTS.md, "No allocation mid-game"): a
	 * texture's upload, analysis and barriers, the copies queued (flushed
	 * at MaxPendingCopiesWithoutFlush), the images taken back, and the
	 * first bindless pool. */
	texture_uploads.reserve(MaxTextures);
	texture_analysis.reserve(MaxTextures);
	pre_image_barriers.reserve(MaxTextures);
	post_image_barriers.reserve(MaxTextures);
	qword_clears.reserve(4 * MaxTextures);
	qword_fills.reserve(4 * MaxTextures);
	palette_uploads.reserve(CLUTInstances);
	pending_copies.reserve(MaxPendingCopiesWithoutFlush + 1);
	recycled_image_handles.reserve(MaxTextures);
	retired_scratch.reserve(RETIRED_SCRATCH_MAX);
	for (auto &bucket : recycled_image_pool)
		bucket.reserve(RECYCLED_IMAGE_BUCKET_ROOM);
	/* (the images and views those buckets and a pass's textures hold) */
	if (!device->reserve_image_handles(RECYCLED_IMAGE_BUCKETS * RECYCLED_IMAGE_BUCKET_ROOM + MaxTextures))
		return false;
	if (has_indexing && !bindless_allocator)
		bindless_allocator = get_bindless_pool();
	if (has_indexing)
		while (num_spare_pools < SPARE_POOLS)
		{
			spare_pools[num_spare_pools] = device->create_bindless_descriptor_pool(
					Vulkan::BindlessResourceType::Image, 1, Vulkan::VULKAN_NUM_BINDINGS_BINDLESS_VARYING);
			if (!spare_pools[num_spare_pools])
				break;
			num_spare_pools++;
		}

	start_variant_builder();
	test_dynamic = variant_running && getenv("LRPS2_TEST_PGS_DYNAMIC") != nullptr;
	return true;
}

void GSRenderer::check_flush_stats()
{
	// Make sure that we flush as soon as there is a reasonable amount of work in flight.
	// We also want to keep memory usage under control. We have to garbage collect memory.

	if (stats.num_primitives >= MinimumPrimitivesForFlush ||
	    stats.num_render_passes >= MinimumRenderPassForFlush ||
	    stats.allocated_image_memory >= max_allocated_image_memory_per_flush ||
	    stats.allocated_scratch_memory >= MaximumAllocatedScratchMemory ||
	    stats.num_copies >= MaxPendingCopies ||
	    stats.num_palette_updates >= MaxPendingPaletteUploads)
	{
		tracker.mark_memory_pressure();
	}

	// The copy limits hold under pressure too: the flush pressure asks for
	// waits for a TEX0 write, and copies keep coming until then.
	if (pending_copies.size() >= MaxPendingCopiesWithoutFlush || stats.num_copy_threads >= MaxPendingCopyThreads)
		flush_transfer();
}

static VkDeviceSize align_offset(VkDeviceSize offset, VkDeviceSize align)
{
	return (offset + align - 1) & ~(align - 1);
}

void GSRenderer::flush_attribute_scratch(AttributeScratch &scratch)
{
	if (!scratch.buffer || scratch.offset == scratch.flushed_to)
		return;

	// Flush CPU caches if needed.
	device->unmap_host_buffer(*scratch.buffer, Vulkan::MEMORY_ACCESS_WRITE_BIT,
	                          scratch.flushed_to, scratch.offset - scratch.flushed_to);

	// Do PCI-e transfer if needed.
	if (scratch.gpu_buffer != scratch.buffer)
	{
		bool first_command = !async_transfer_cmd;
		ensure_command_buffer(async_transfer_cmd, Vulkan::CommandBuffer::Type::AsyncTransfer);
		if (first_command)
			async_transfer_cmd->begin_region("AsyncTransfer");

		async_transfer_cmd->begin_region("AttributeFlush");
		async_transfer_cmd->copy_buffer(*scratch.gpu_buffer, scratch.flushed_to,
		                                *scratch.buffer, scratch.flushed_to,
		                                scratch.offset - scratch.flushed_to);
		async_transfer_cmd->end_region();
	}

	scratch.flushed_to = scratch.offset;
}

void GSRenderer::reserve_attribute_scratch(VkDeviceSize size, AttributeScratch &scratch)
{
	VkDeviceSize align = buffers.ssbo_alignment;
	scratch.offset = align_offset(scratch.offset, align);

	if (!scratch.buffer || scratch.offset + size > scratch.size)
	{
		flush_attribute_scratch(scratch);

		Vulkan::BufferCreateInfo info = {};
		constexpr VkDeviceSize DefaultScratchBufferSize = 32 * 1024 * 1024;
		info.size = std::max<VkDeviceSize>(size, DefaultScratchBufferSize);
		info.domain = Vulkan::BufferDomain::UMACachedCoherentPreferDevice;
		info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

		scratch.gpu_buffer = device->create_buffer(info);
		scratch.offset = 0;
		scratch.size = info.size;
		scratch.flushed_to = 0;

		if (device->map_host_buffer(*scratch.gpu_buffer, 0))
		{
			scratch.buffer = scratch.gpu_buffer;
		}
		else
		{
			info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
			info.domain = Vulkan::BufferDomain::CachedHost;
			scratch.buffer = device->create_buffer(info);
		}
	}
}

void GSRenderer::commit_attribute_scratch(VkDeviceSize size, AttributeScratch &scratch)
{
	stats.allocated_scratch_memory += size;
	scratch.offset += size;
}

/* The scratch's buffer, when it has one, set aside for the GPU to finish
 * with; the oldest set aside goes when there are too many. */
void GSRenderer::retire_scratch(Scratch &scratch, Vulkan::BufferDomain domain)
{
	RetiredScratch retired;
	size_t i;
	if (!scratch.buffer)
		return;
	if (retired_scratch.size() >= RETIRED_SCRATCH_MAX)
	{
		for (i = 1; i < retired_scratch.size(); i++)
			retired_scratch[i - 1] = std::move(retired_scratch[i]);
		retired_scratch.pop_back();
	}
	retired.buffer = std::move(scratch.buffer);
	retired.size = scratch.size;
	retired.domain = domain;
	retired.release_value = UINT64_MAX;
	retired_scratch.push_back(std::move(retired));
	scratch.buffer = {};
}

/* A buffer set aside that the GPU has finished with, large enough and
 * of the domain, or none. */
Vulkan::BufferHandle GSRenderer::take_retired_scratch(VkDeviceSize size, Vulkan::BufferDomain domain)
{
	const uint64_t done = timeline_value.load(PGS::memory_order_acquire);
	size_t i;
	for (i = 0; i < retired_scratch.size(); i++)
	{
		RetiredScratch &r = retired_scratch[i];
		Vulkan::BufferHandle buffer;
		if (r.release_value > done || r.size < size || r.domain != domain)
			continue;
		buffer = std::move(r.buffer);
		if (i + 1 != retired_scratch.size())
			retired_scratch[i] = std::move(retired_scratch.back());
		retired_scratch.pop_back();
		return buffer;
	}
	return {};
}

VkDeviceSize GSRenderer::allocate_device_scratch(VkDeviceSize size, Scratch &scratch, const void *data)
{
	// Trivial linear allocator. Reduces pressure on Granite allocator.
	// It's important that we don't allocate too huge buffers here, then we don't get suballocation in Granite
	// (which would be quite bad).
	VkDeviceSize align = buffers.ssbo_alignment;
	stats.allocated_scratch_memory += size;

	scratch.offset = align_offset(scratch.offset, align);
	if (!scratch.buffer || scratch.offset + size > scratch.size)
	{
		Vulkan::BufferCreateInfo info = {};
		constexpr VkDeviceSize DefaultScratchBufferSize = 32 * 1024 * 1024;
		info.size = std::max<VkDeviceSize>(size, DefaultScratchBufferSize);
		info.domain = data ? Vulkan::BufferDomain::LinkedDeviceHostPreferDevice : Vulkan::BufferDomain::Device;
		info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		             VK_BUFFER_USAGE_TRANSFER_DST_BIT |
		             VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

		retire_scratch(scratch, info.domain);
		scratch.buffer = take_retired_scratch(info.size, info.domain);
		if (!scratch.buffer)
			scratch.buffer = device->create_buffer(info);
		scratch.offset = 0;
		scratch.size = scratch.buffer->get_create_info().size;
	}

	VkDeviceSize offset = scratch.offset;

	if (data)
	{
		uint8_t *mapped = static_cast<uint8_t *>(device->map_host_buffer(*scratch.buffer, Vulkan::MEMORY_ACCESS_WRITE_BIT));

		if (mapped)
		{
			memcpy(mapped + offset, data, size);
		}
		else
		{
			// Fallback when sufficient ReBAR is not available.
			// This also happens when capturing with RenderDoc since persistently mapped ReBAR is horrible for capture perf.
			bool first_command = !async_transfer_cmd;
			ensure_command_buffer(async_transfer_cmd, Vulkan::CommandBuffer::Type::AsyncTransfer);
			if (first_command)
				async_transfer_cmd->begin_region("AsyncTransfer");
			memcpy(async_transfer_cmd->update_buffer(*scratch.buffer, offset, size), data, size);
		}
	}

	scratch.offset += size;
	return offset;
}

GSRenderer::~GSRenderer()
{
	// Need to get rid of any command buffer handles at the very least. Otherwise, we deadlock the device.
	flush_submit(0);
	drain_compilation_tasks();
	stop_variant_builder();
#ifdef ENABLE_PCSX2_PROFILER
	LOGI("Pipeline handovers: %llu results returned to their owning programs.\n",
	     static_cast<unsigned long long>(pcsx2_profile_pipeline_handover_count()));
#endif
	if (upload_ring.gathered || upload_ring.without_room)
		LOGI("Uploads: %llu gathered in the upload ring, %llu without room there.\n",
		     static_cast<unsigned long long>(upload_ring.gathered),
		     static_cast<unsigned long long>(upload_ring.without_room));
	if (dynamic_dispatches || dynamic_copies || variants_asked)
		LOGI("Shading: %llu dispatches drawn with the dynamic ubershader, %llu copies with the dynamic source format, %llu variants asked of the builder.\n",
		     static_cast<unsigned long long>(dynamic_dispatches), static_cast<unsigned long long>(dynamic_copies),
		     static_cast<unsigned long long>(variants_asked));

	last_submitted_timeline.store(UINT64_MAX, PGS::memory_order_release);
	retro_eventcount_notify(&submitted_event);

	if (timeline_thread.joinable())
		timeline_thread.join();
	/* Every value was waited for by the thread before it stopped */
	if (device)
	{
		device->release_semaphore(timeline);
		device->release_semaphore(descriptor_timeline);
	}
	for (auto &fence : submit_fences)
		if (fence != VK_NULL_HANDLE)
			device->get_device_table().vkDestroyFence(device->get_device(), fence, nullptr);
	retro_eventcount_free(&submitted_event);
	retro_eventcount_free(&signalled_event);
	retro_eventcount_free(&small_built_event);

	check_bug_feedback();
}

void GSRenderer::wait_timeline(uint64_t value)
{
	/* Blocking on the GPU, not doing work. Split out so the transfer zone
	 * reports CPU cost rather than stall. */
	PROFILE_SCOPE(ZONE_GS_SYNC);
	while (timeline_value.load(PGS::memory_order_acquire) < value)
	{
		int key = retro_eventcount_prepare_wait(&signalled_event);
		if (timeline_value.load(PGS::memory_order_acquire) >= value)
		{
			retro_eventcount_cancel_wait(&signalled_event);
			break;
		}
		retro_eventcount_commit_wait(&signalled_event, key);
	}
}

uint64_t GSRenderer::query_timeline(const Vulkan::Semaphore &sem) const
{
	uint64_t value = 0;
	if (device->get_device_table().vkGetSemaphoreCounterValue(
			device->get_device(), sem.semaphore, &value) != VK_SUCCESS)
	{
		return 0;
	}
	else
		return value;
}

uint64_t GSRenderer::query_timeline()
{
	// Actually spam-calling vkGetSemaphoreValue a ton of times has serious CPU overhead.
	// We need to transition into kernel to do that.
	return timeline_value.load(PGS::memory_order_acquire);
}

void GSRenderer::push_qword_clear(const Vulkan::BufferHandle &buffer, VkDeviceSize offset)
{
	if (use_bda)
		qword_clears.push_back(buffer->get_device_address() + offset);
	else
		qword_fills.push_back({ buffer, offset });
}

void GSRenderer::flush_qword_clears()
{
	ensure_clear_cmd();

	if (!use_bda)
	{
		/* Neighbouring qwords of one buffer go as one fill. */
		size_t i = 0, n = qword_fills.size();
		while (i < n)
		{
			const Vulkan::Buffer &buffer = *qword_fills[i].buffer;
			VkDeviceSize offset = qword_fills[i].offset;
			VkDeviceSize size = 16;
			for (i++; i < n && qword_fills[i].buffer.get() == &buffer &&
			          qword_fills[i].offset == offset + size; i++)
				size += 16;
			clear_cmd->fill_buffer(buffer, 0, offset, size);
		}
		qword_fills.clear();
		return;
	}

	uint32_t count = qword_clears.size();
	VkDeviceSize offset = allocate_device_scratch(count * sizeof(qword_clears.front()), buffers.rebar_scratch, qword_clears.data());
	clear_cmd->enable_subgroup_size_control(false);
	clear_cmd->set_specialization_constant_mask(0);
	clear_cmd->set_program(shaders.qword_clear);
	clear_cmd->set_storage_buffer(0, 0, *buffers.rebar_scratch.buffer, offset, count * sizeof(qword_clears.front()));
	clear_cmd->push_constants(&count, 0, sizeof(count));

	uint32_t wgx = (count + 63) / 64;

	if (wgx <= device->get_gpu_properties().limits.maxComputeWorkGroupCount[0])
	{
		clear_cmd->dispatch(wgx, 1, 1);
	}
	else
	{
		// Shouldn't really happen, but if it does, just eat the extra dummy threads.
		clear_cmd->dispatch(0xffff, (wgx + 0xfffe) / 0xffff, 1);
	}

	qword_clears.clear();
}

void GSRenderer::flush_submit(uint64_t value)
{
	if (!device)
		return;

	total_stats.allocated_scratch_memory += stats.allocated_scratch_memory;
	total_stats.allocated_image_memory += stats.allocated_image_memory;
	total_stats.num_copies += stats.num_copies;
	total_stats.num_primitives += stats.num_primitives;
	total_stats.num_palette_updates += stats.num_palette_updates;
	total_stats.num_render_passes += stats.num_render_passes;
	total_stats.num_copy_barriers += stats.num_copy_barriers;
	total_stats.num_copy_threads += stats.num_copy_threads;
	stats = {};

	flush_attribute_scratch(buffers.pos_scratch);
	flush_attribute_scratch(buffers.attr_scratch);
	flush_attribute_scratch(buffers.prim_scratch);

	if (direct_cmd)
	{
		// Copies may hold references to scratch buffers which must not outlive pending_cmd.
		flush_transfer();
	}

	// This must come before async transfer cmd since we risk allocating a transfer.
	if (!qword_clears.empty() || !qword_fills.empty())
		flush_qword_clears();

	if (async_transfer_cmd)
	{
		Vulkan::Semaphore sem;
		async_transfer_cmd->end_region();
		device->submit(async_transfer_cmd, 1, &sem);
		device->add_wait_semaphore(Vulkan::CommandBuffer::Type::Generic, std::move(sem),
		                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, true);
	}

	if (clear_cmd)
	{
		/* Without buffer device address the clears were fills. */
		clear_cmd->barrier(use_bda ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT :
		                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
		                   use_bda ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT :
		                   VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
		                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		                   VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
		                   VK_ACCESS_INDIRECT_COMMAND_READ_BIT);

		clear_cmd->end_region();
		device->submit(clear_cmd);
	}

	if (triangle_setup_cmd)
	{
		triangle_setup_cmd->barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		                            VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
		                            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
		                            VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
		device->submit(triangle_setup_cmd);
	}

	if (heuristic_cmd)
	{
		heuristic_cmd->barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
		device->submit(heuristic_cmd);
	}

	if (binning_cmd)
	{
		binning_cmd->barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
		                     VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
		device->submit(binning_cmd);
	}

	if (direct_cmd)
		device->submit(direct_cmd);

	if (value && !timeline)
	{
		/* The slot's last fence is the value MaxSubmitFences back. */
		uint32_t slot = uint32_t(value % MaxSubmitFences);
		if (value > MaxSubmitFences)
			wait_timeline(value - MaxSubmitFences);
		if (value > MaxSubmitFences)
			device->get_device_table().vkResetFences(device->get_device(), 1, &submit_fences[slot]);
		device->submit_empty_signal(Vulkan::CommandBuffer::Type::Generic, submit_fences[slot]);
	}

	if (value)
	{
		if (timeline)
		{
			Vulkan::Semaphore binary = device->request_timeline_semaphore_as_binary(timeline, value);
			device->submit_empty(Vulkan::CommandBuffer::Type::Generic, &binary);
		}
		last_submitted_timeline.store(value, PGS::memory_order_release);
		retro_eventcount_notify(&submitted_event);
		/* Every scratch set aside so far is done with when this value
		 * signals: the command buffers using it went in above. So is
		 * every upload ring room closed since, and the open one so far. */
		{
			size_t i;
			for (i = 0; i < retired_scratch.size(); i++)
				if (retired_scratch[i].release_value == UINT64_MAX)
					retired_scratch[i].release_value = value;
			for (i = 0; i < upload_ring.count; i++)
			{
				UploadRingRoom &room = upload_ring.rooms[(upload_ring.first + i) % UPLOAD_RING_ROOMS];
				if (room.open || room.release_value == UINT64_MAX)
					room.release_value = value;
			}
		}
		// Only a pool exhausted since the last signal waits on this
		// value; otherwise the signal, an empty queue submission of its
		// own, says nothing anyone reads. The value stays until it does.
		if (descriptor_timeline && !exhausted_descriptor_pools.empty() &&
		    exhausted_descriptor_pools.back().timeline == next_descriptor_timeline_signal)
		{
			Vulkan::Semaphore binary =
					device->request_timeline_semaphore_as_binary(descriptor_timeline, next_descriptor_timeline_signal++);
			device->submit_empty(Vulkan::CommandBuffer::Type::Generic, &binary);
		}
	}

	// This is a delayed sync-point between CPU and GPU, and garbage collection can happen here.
	drain_compilation_tasks_nonblock();
	device->next_frame_context();

	check_bug_feedback();
}

void GSRenderer::check_bug_feedback()
{
#if 0
	if (!buffers.bug_feedback)
		return;

	uint32_t bug_value = *static_cast<const uint32_t *>(
			device->map_host_buffer(*buffers.bug_feedback, Vulkan::MEMORY_ACCESS_READ_BIT));
	if (bug_value != 0)
	{
		LOGE("Fatal bug detected in shaders.\n");
		abort();
	}
#endif
}

FlushStats GSRenderer::consume_flush_stats()
{
	FlushStats s = total_stats;
	total_stats = {};
	return s;
}

TexRect GSRenderer::compute_effective_texture_rect(const TextureDescriptor &desc)
{
	uint32_t width_log2 = std::min<uint32_t>(desc.tex0.desc.TW, TEX0Bits::MAX_SIZE_LOG2);
	uint32_t height_log2 = std::min<uint32_t>(desc.tex0.desc.TH, TEX0Bits::MAX_SIZE_LOG2);
	uint32_t width = 1u << width_log2;
	uint32_t height = 1u << height_log2;

	uint32_t max_levels = std::min<uint32_t>(TEX0Bits::MAX_LEVELS, std::min<uint32_t>(width_log2, height_log2) + 1);
	uint32_t levels = std::min<uint32_t>(uint32_t(desc.tex1.desc.MXL) + 1, max_levels);

	TexRect rect = { 0, 0, width, height, levels };

	Extent1D effective_u = compute_effective_texture_extent(
			width,
			uint32_t(desc.clamp.desc.WMS),
			uint32_t(desc.clamp.desc.MINU),
			uint32_t(desc.clamp.desc.MAXU), levels);

	Extent1D effective_v = compute_effective_texture_extent(
			height,
			uint32_t(desc.clamp.desc.WMT),
			uint32_t(desc.clamp.desc.MINV),
			uint32_t(desc.clamp.desc.MAXV), levels);

	rect.x = effective_u.base;
	rect.y = effective_v.base;
	rect.width = effective_u.extent;
	rect.height = effective_v.extent;

	return rect;
}

void GSRenderer::recycle_image_handle(Vulkan::ImageHandle image)
{
	// Have to defer this until render pass is flushed, since an invalidate doesn't mean the texture is
	// immune from reuse.
	if (image->get_width() <= RECYCLED_IMAGE_MAX_DIM && image->get_height() <= RECYCLED_IMAGE_MAX_DIM)
		recycled_image_handles.push_back(std::move(image));
}

Vulkan::ImageHandle GSRenderer::copy_cached_texture(const Vulkan::Image &img, const VkRect2D &rect)
{
	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	Vulkan::ImageCreateInfo info = img.get_create_info();
	info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	info.width = rect.extent.width;
	info.height = rect.extent.height;
	info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	info.misc |= Vulkan::IMAGE_MISC_FORCE_ARRAY_BIT;

	Vulkan::ImageHandle copy_img = device->create_image(info);
	device->set_name(*copy_img, "Sharp Backbuffer");

	cmd.begin_region("Sharp Backbuffer Copy");
	cmd.image_barrier(img, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
	                  VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_READ_BIT);
	cmd.image_barrier(*copy_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
					  0, 0,
	                  VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

	cmd.copy_image(*copy_img, img, {}, { rect.offset.x, rect.offset.y, 0 }, { rect.extent.width, rect.extent.height, 1 },
	               { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, info.layers }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, info.layers });

	cmd.image_barrier(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
	                  VK_PIPELINE_STAGE_2_COPY_BIT, 0,
	                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
	cmd.image_barrier(*copy_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
	                  VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
	                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
	                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

	cmd.end_region();

	return copy_img;
}

Vulkan::ImageHandle GSRenderer::create_cached_texture(const TextureDescriptor &desc)
{
	if (!device)
		return {};

	assert(desc.rect.width && desc.rect.height);

	Vulkan::ImageHandle img = pull_image_handle_from_slab(desc.rect.width, desc.rect.height, desc.rect.levels, desc.samples);

	if (!img)
	{
		Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::immutable_2d_image(
			desc.rect.width, desc.rect.height, VK_FORMAT_R8G8B8A8_UNORM);

		info.levels = desc.rect.levels;
		info.layers = desc.samples;
		if (desc.samples > 1)
			info.layers++;
		info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
		info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		info.misc |= Vulkan::IMAGE_MISC_CREATE_PER_MIP_LEVEL_VIEWS_BIT;

		// Ignore mips. This is just a crude heuristic.
		stats.allocated_image_memory += info.width * info.height * info.layers * sizeof(uint32_t);

		img = device->create_image(info);
	}

	if (device->consumes_debug_markers())
	{
		// If we're running in capture tools.
		char name_str[128];

		snprintf(name_str, sizeof(name_str), "%s%s - [%u x %u] + (%u, %u) - 0x%x - bank %u @ %u - %s",
		         psm_to_str(desc.tex0.desc.PSM),
		         desc.samples > 1 ? " (SSAA)" : "",
		         desc.rect.width, desc.rect.height,
		         desc.rect.x, desc.rect.y,
		         uint32_t(rr5_render_texture_base(desc.tex0.bits, field_display_width)) * PGS_BLOCK_ALIGNMENT_BYTES,
		         desc.palette_bank,
		         uint32_t(desc.tex0.desc.CSA),
		         psm_to_str(uint32_t(desc.tex0.desc.CSM)));
		device->set_name(*img, name_str);
	}

	VkImageMemoryBarrier2 barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
	barrier.image = img->get_image();
	barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
	barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
	barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };

	pre_image_barriers.push_back(barrier);

	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
	barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
	barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
	barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
	barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;

	post_image_barriers.push_back(barrier);
	texture_uploads.push_back({ img, desc });

	return img;
}

void GSRenderer::allocate_upload_indirection(TextureAnalysis &analysis, TextureUpload &upload)
{
	uint32_t horiz_blocks = (upload.desc.rect.width + 7) / 8;
	uint32_t vert_blocks = (upload.desc.rect.height + 7) / 8;
	uint32_t num_blocks = horiz_blocks * vert_blocks;
	uint32_t qword_blocks = (num_blocks + 127) / 128;

	analysis = {};
	analysis.flags = TextureAnalysis::ENABLED_BIT;
	analysis.block_stride_layers = horiz_blocks;
	analysis.block_stride_layers |= upload.image->get_create_info().layers << 16u;

	VkDeviceSize indirect_workgroups_offset = allocate_device_scratch(sizeof(uvec4), buffers.device_scratch, nullptr);
	analysis.indirect_dispatch_va = buffers.device_scratch.buffer->get_device_address() + indirect_workgroups_offset;
	upload.indirection.indirect = buffers.device_scratch.buffer;
	upload.indirection.indirect_offset = indirect_workgroups_offset;
	qword_clears.push_back(analysis.indirect_dispatch_va);

	VkDeviceSize bit_block_offset = allocate_device_scratch(qword_blocks * sizeof(uvec4), buffers.device_scratch, nullptr);
	analysis.indirect_bitmask_va = buffers.device_scratch.buffer->get_device_address() + bit_block_offset;

	for (uint32_t i = 0; i < qword_blocks; i++)
		qword_clears.push_back(analysis.indirect_bitmask_va + sizeof(uvec4) * i);

	VkDeviceSize workgroups_offset = allocate_device_scratch(
			sizeof(uvec4) + num_blocks * sizeof(uvec2), buffers.device_scratch, nullptr);
	analysis.indirect_workgroups_va = buffers.device_scratch.buffer->get_device_address() + workgroups_offset;
	upload.indirection.buffer = buffers.device_scratch.buffer;
	upload.indirection.offset = workgroups_offset;
	upload.indirection.size = sizeof(uvec4) + num_blocks * sizeof(uvec2);
	qword_clears.push_back(analysis.indirect_workgroups_va);

	analysis.base_xy = (upload.desc.rect.x & 0xffffu) | ((upload.desc.rect.y & 0xffffu) << 16u);
	analysis.size_minus_1 = uvec2{ upload.desc.rect.width - 1u, upload.desc.rect.height - 1u };
}

void GSRenderer::commit_cached_texture(uint32_t tex_info_index, bool sampler_feedback)
{
	// Assert that there were no stray flushes between create_cached_texture() and commit_cached_texture().
	assert(!texture_uploads.empty());

	/* Sampler feedback writes through buffer device addresses. */
	if (sampler_feedback && use_bda)
	{
		texture_analysis.resize(std::max<size_t>(texture_analysis.size(), tex_info_index + 1));
		allocate_upload_indirection(texture_analysis[tex_info_index], texture_uploads.back());
	}

	// Delay any flushing since we may want to modify the texture upload based on the page tracker later.
	check_flush_stats();
}

void GSRenderer::promote_cached_texture_upload_cpu(const PageRect &rect)
{
	// Assert that there were no stray flushed between create_cached_texture() and commit_cached_texture().
	assert(!texture_uploads.empty());
	TextureUpload &upload = texture_uploads.back();

	assert(rect.page_width == 1 && rect.page_height == 1);
	const uint8_t *vram = static_cast<const uint8_t *>(begin_host_vram_access());
	vram += (rect.base_page * PageSize) & (vram_size - 1);

	// Only copy what we need.
	uint32_t scratch_size;

	if (rect.block_mask == UINT32_MAX)
		scratch_size = 32;
	else
		scratch_size = 32 - Util::leading_zeroes(rect.block_mask);

	scratch_size *= PGS_BLOCK_ALIGNMENT_BYTES;

	upload.scratch.offset = allocate_device_scratch(scratch_size, buffers.rebar_scratch, vram);
	upload.scratch.size = scratch_size;
	upload.scratch.buffer = buffers.rebar_scratch.buffer;
}

void *GSRenderer::begin_host_vram_access()
{
	if (!device)
		return nullptr;
	return device->map_host_buffer(*buffers.cpu, Vulkan::MEMORY_ACCESS_READ_WRITE_BIT);
}

void GSRenderer::end_host_write_vram_access()
{
	if (!device)
		return;
	device->unmap_host_buffer(*buffers.cpu, Vulkan::MEMORY_ACCESS_WRITE_BIT);
}

void GSRenderer::copy_blocks(Vulkan::CommandBuffer &cmd, const Vulkan::Buffer &dst, const Vulkan::Buffer &src,
                             const uint32_t *page_indices, uint32_t num_indices, bool invalidate_super_sampling,
                             uint32_t block_size)
{
	RangeMerger merger;
	VkDeviceSize offset, range;
	uint32_t i;
	bool more;

	// page_indices is implicitly sorted, so a trivial linear merger is fine and works well.
	range_merger_init(&merger);
	for (i = 0; i <= num_indices; i++)
	{
		more = (i < num_indices) ?
		       range_merger_push(&merger, VkDeviceSize(page_indices[i]) * block_size, block_size, &offset, &range) :
		       range_merger_flush(&merger, &offset, &range);
		if (!more)
			continue;
		cmd.copy_buffer(dst, offset, src, offset, range);
		// Invalidate all super-sampling state for pixels which CPU clobber.
		if (invalidate_super_sampling)
			cmd.fill_buffer(dst, 0, offset + vram_size, range);
	}
}

void GSRenderer::flush_host_vram_copy(const uint32_t *block_indices, uint32_t num_indices)
{
	if (buffers.gpu == buffers.cpu)
		return;

	bool first_command = !async_transfer_cmd;
	ensure_command_buffer(async_transfer_cmd, Vulkan::CommandBuffer::Type::AsyncTransfer);
	Vulkan::CommandBuffer &cmd = *async_transfer_cmd;

	if (first_command)
		cmd.begin_region("AsyncTransfer");

	cmd.begin_region("flush-host-vram-copy");

	VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_COPY_BIT;
	bool invalidate_super_sampling = can_potentially_super_sample();
	if (invalidate_super_sampling)
		stages |= VK_PIPELINE_STAGE_2_CLEAR_BIT;

	copy_blocks(cmd, *buffers.gpu, *buffers.cpu, block_indices, num_indices, invalidate_super_sampling,
	            PGS_BLOCK_ALIGNMENT_BYTES);
	stats.num_copies++;

	cmd.barrier(stages, VK_ACCESS_2_TRANSFER_WRITE_BIT,
	            stages, VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);

	cmd.end_region();
	check_flush_stats();
}

void GSRenderer::flush_readback(const uint32_t *page_indices, uint32_t num_indices)
{
	if (buffers.gpu == buffers.cpu)
		return;

	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	cmd.begin_region("flush-readback");

	copy_blocks(cmd, *buffers.cpu, *buffers.gpu, page_indices, num_indices, false, PageSize);
	stats.num_copies++;

	cmd.barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
	            VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
	            VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);

	cmd.end_region();
	check_flush_stats();
}

void GSRenderer::ensure_command_buffer(Vulkan::CommandBufferHandle &cmd, Vulkan::CommandBuffer::Type type)
{
	if (!cmd)
		cmd = device->request_command_buffer(type);
}

Vulkan::BindlessDescriptorPoolHandle GSRenderer::get_bindless_pool()
{
	/* Without timeline semaphores a pool's value is the main timeline's. */
	uint64_t progress = descriptor_timeline ? query_timeline(descriptor_timeline) : query_timeline();

	if (!exhausted_descriptor_pools.empty() && progress >= exhausted_descriptor_pools.front().timeline)
	{
		Vulkan::BindlessDescriptorPoolHandle ret = std::move(exhausted_descriptor_pools.front().exhausted_pool);
		exhausted_descriptor_pools.pop();
		ret->reset();
		return ret;
	}
	else if (num_spare_pools)
		return std::move(spare_pools[--num_spare_pools]);
	else
	{
		/* One set a pool, the render passes' texture ranges within it. */
		return device->create_bindless_descriptor_pool(Vulkan::BindlessResourceType::Image, 1,
		                                               Vulkan::VULKAN_NUM_BINDINGS_BINDLESS_VARYING);
	}
}

void GSRenderer::bind_textures(Vulkan::CommandBuffer &cmd, const RenderPass &rp)
{
	VK_ASSERT(rp.num_textures <= MaxTextures);
	TexInfo *tex_infos = cmd.allocate_typed_constant_data<TexInfo>(
			0, BINDING_TEXTURE_INFO, std::max<uint32_t>(1, rp.num_textures));

	bound_texture_has_array = false;

	/* Without descriptor indexing: the pass's textures in the fixed array,
	 * the rest of it the blank texture. */
	if (!has_indexing)
	{
		VK_ASSERT(rp.num_textures <= PGS_FIXED_TEXTURES);
		for (uint32_t i = 0; i < PGS_FIXED_TEXTURES; i++)
		{
			if (i < rp.num_textures)
			{
				cmd.set_texture(DESCRIPTOR_SET_IMAGES, i, *rp.textures[i].view);
				tex_infos[i] = rp.textures[i].info;
				if (rp.textures[i].info.arrayed)
					bound_texture_has_array = true;
			}
			else
				cmd.set_texture(DESCRIPTOR_SET_IMAGES, i, blank_texture->get_view());
		}
		bindless_base = 0;
		return;
	}

	if (!bindless_allocator)
		bindless_allocator = get_bindless_pool();

	if (!bindless_allocator)
	{
		LOGE("Failed to allocate bindless set.\n");
		return;
	}

	if (rp.num_textures == 0 && bindless_allocator->get_descriptor_set())
	{
		// Just bind dummy set and forget.
		bindless_base = bindless_allocator->get_descriptor_base();
		cmd.set_bindless(DESCRIPTOR_SET_IMAGES, bindless_allocator->get_descriptor_set());
		return;
	}

	uint32_t to_allocate = std::max<uint32_t>(1, rp.num_textures);

	if (!bindless_allocator->allocate_descriptors(to_allocate))
	{
		/* Without timeline semaphores: the next value submitted, which
		 * follows every use of the pool. */
		exhausted_descriptor_pools.push({ std::move(bindless_allocator), descriptor_timeline ?
				next_descriptor_timeline_signal :
				last_submitted_timeline.load(PGS::memory_order_relaxed) + 1 });
		bindless_allocator = get_bindless_pool();
		if (!bindless_allocator || !bindless_allocator->allocate_descriptors(to_allocate))
		{
			LOGE("Failed to allocate descriptors from a fresh set.\n");
			return;
		}
	}

	for (uint32_t i = 0; i < rp.num_textures; i++)
	{
		bindless_allocator->push_texture(*rp.textures[i].view);
		tex_infos[i] = rp.textures[i].info;
		if (rp.textures[i].info.arrayed)
			bound_texture_has_array = true;
	}
	bindless_allocator->update();
	bindless_base = bindless_allocator->get_descriptor_base();
	cmd.set_bindless(DESCRIPTOR_SET_IMAGES, bindless_allocator->get_descriptor_set());
}

void GSRenderer::bind_frame_resources(const RenderPass &rp)
{
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	memcpy(cmd.allocate_typed_constant_data<StateVector>(
		       0, BINDING_STATE_VECTORS, std::max<uint32_t>(1, rp.num_states)),
	       rp.states, rp.num_states * sizeof(StateVector));
	memcpy(triangle_setup_cmd->allocate_typed_constant_data<StateVector>(
		       0, BINDING_STATE_VECTORS, std::max<uint32_t>(1, rp.num_states)),
	       rp.states, rp.num_states * sizeof(StateVector));

	cmd.set_storage_buffer(0, BINDING_CLUT, *buffers.clut);
	cmd.set_sampler(0, BINDING_SAMPLER_NEAREST, Vulkan::StockSampler::NearestWrap);
	cmd.set_sampler(0, BINDING_SAMPLER_LINEAR, Vulkan::StockSampler::LinearWrap);

	cmd.set_storage_buffer(0, BINDING_VRAM, *buffers.gpu);

	triangle_setup_cmd->set_buffer_view(0, BINDING_FIXED_RCP_LUT, *buffers.fixed_rcp_lut_view);
	triangle_setup_cmd->set_buffer_view(0, BINDING_FLOAT_RCP_LUT, *buffers.float_rcp_lut_view);
	cmd.set_texture(0, BINDING_PHASE_LUT, buffers.phase_lut->get_view(), Vulkan::StockSampler::NearestClamp);

	triangle_setup_cmd->set_storage_buffer(0, BINDING_VERTEX_POSITION, *buffers.pos_scratch.gpu_buffer,
	                                       buffers.pos_scratch.offset, rp.num_primitives * 3 * sizeof(VertexPosition));
	if (heuristic_cmd)
	{
		heuristic_cmd->set_storage_buffer(0, BINDING_VERTEX_POSITION, *buffers.pos_scratch.gpu_buffer,
		                                  buffers.pos_scratch.offset, rp.num_primitives * 3 * sizeof(VertexPosition));
	}

	triangle_setup_cmd->set_storage_buffer(0, BINDING_VERTEX_ATTRIBUTES, *buffers.attr_scratch.gpu_buffer,
	                                       buffers.attr_scratch.offset, rp.num_primitives * 3 * sizeof(VertexAttribute));

	cmd.set_storage_buffer(0, BINDING_PRIMITIVE_ATTRIBUTES, *buffers.prim_scratch.gpu_buffer,
	                       buffers.prim_scratch.offset, rp.num_primitives * sizeof(PrimitiveAttribute));
	triangle_setup_cmd->set_storage_buffer(0, BINDING_PRIMITIVE_ATTRIBUTES, *buffers.prim_scratch.gpu_buffer,
	                                       buffers.prim_scratch.offset, rp.num_primitives * sizeof(PrimitiveAttribute));

	if (heuristic_cmd)
	{
		heuristic_cmd->set_storage_buffer(0, BINDING_PRIMITIVE_ATTRIBUTES, *buffers.prim_scratch.gpu_buffer,
		                                  buffers.prim_scratch.offset, rp.num_primitives * sizeof(PrimitiveAttribute));
	}

	binning_cmd->set_storage_buffer(0, BINDING_PRIMITIVE_ATTRIBUTES, *buffers.prim_scratch.gpu_buffer,
	                                buffers.prim_scratch.offset, rp.num_primitives * sizeof(PrimitiveAttribute));

	commit_attribute_scratch(rp.num_primitives * 3 * sizeof(VertexPosition), buffers.pos_scratch);
	commit_attribute_scratch(rp.num_primitives * 3 * sizeof(VertexAttribute), buffers.attr_scratch);
	commit_attribute_scratch(rp.num_primitives * sizeof(PrimitiveAttribute), buffers.prim_scratch);
}

static uint32_t align_coarse_tiles(uint32_t num_tiles, uint32_t hier_binning)
{
	return (num_tiles + hier_binning - 1) & ~(hier_binning - 1);
}

void GSRenderer::bind_frame_resources_instanced(const RenderPass &rp, uint32_t instance, uint32_t num_primitives)
{
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	GlobalConstants constants = {};

	const RenderPass::Instance &inst = rp.instances[instance];

	uint32_t hier_binning = get_target_hierarchical_binning(
			num_primitives, inst.coarse_tiles_width, inst.coarse_tiles_height);

	constants.base_pixel.x = int(inst.base_x);
	constants.base_pixel.y = int(inst.base_y);
	constants.coarse_tile_size_log2 = int(rp.coarse_tile_size_log2);
	constants.coarse_fb_width = int(align_coarse_tiles(inst.coarse_tiles_width, hier_binning));
	constants.coarse_primitive_list_stride = int(num_primitives);
	constants.fb_color_page = int(inst.fb.frame.desc.page(vram_size));
	constants.fb_depth_page = int(inst.fb.z.desc.page(vram_size));
	constants.fb_page_stride = int(inst.fb.frame.desc.FBW);
	constants.bindless_base = int(bindless_base);

	*cmd.allocate_typed_constant_data<GlobalConstants>(0, BINDING_CONSTANTS, 1) = constants;
	*binning_cmd->allocate_typed_constant_data<GlobalConstants>(0, BINDING_CONSTANTS, 1) = constants;
}

void GSRenderer::allocate_scratch_buffers(Vulkan::CommandBuffer &cmd, const RenderPass &rp)
{
	VkDeviceSize primitive_setup_size = sizeof(PrimitiveSetup) * rp.num_primitives;
	VkDeviceSize transformed_attributes_size = sizeof(TransformedAttributes) * rp.num_primitives;

	VkDeviceSize primitive_setup_offset = allocate_device_scratch(primitive_setup_size, buffers.device_scratch, nullptr);
	cmd.set_storage_buffer(0, BINDING_PRIMITIVE_SETUP,
	                       *buffers.device_scratch.buffer, primitive_setup_offset, primitive_setup_size);
	triangle_setup_cmd->set_storage_buffer(0, BINDING_PRIMITIVE_SETUP,
	                                       *buffers.device_scratch.buffer, primitive_setup_offset, primitive_setup_size);
	binning_cmd->set_storage_buffer(0, BINDING_PRIMITIVE_SETUP,
	                                *buffers.device_scratch.buffer, primitive_setup_offset, primitive_setup_size);

	VkDeviceSize transformed_attributes_offset = allocate_device_scratch(transformed_attributes_size, buffers.device_scratch, nullptr);
	cmd.set_storage_buffer(0, BINDING_TRANSFORMED_ATTRIBUTES,
	                       *buffers.device_scratch.buffer, transformed_attributes_offset, transformed_attributes_size);
	triangle_setup_cmd->set_storage_buffer(0, BINDING_TRANSFORMED_ATTRIBUTES,
	                                       *buffers.device_scratch.buffer, transformed_attributes_offset, transformed_attributes_size);
	binning_cmd->set_storage_buffer(0, BINDING_TRANSFORMED_ATTRIBUTES,
	                                *buffers.device_scratch.buffer, transformed_attributes_offset, transformed_attributes_size);

	VkDeviceSize single_sampled_heuristic_offset =
			allocate_device_scratch(sizeof(SingleSampleHeuristic), buffers.device_scratch, nullptr);
	triangle_setup_cmd->set_storage_buffer(0, BINDING_SINGLE_SAMPLE_HEURISTIC,
	                                       *buffers.device_scratch.buffer,
	                                       single_sampled_heuristic_offset, sizeof(SingleSampleHeuristic));

	for (uint32_t i = 0; i < rp.num_instances; i++)
	{
		if (rp.instances[i].sampling_rate_y_log2 != 0)
		{
			heuristic_cmd->set_storage_buffer(0, BINDING_SINGLE_SAMPLE_HEURISTIC,
			                                  *buffers.device_scratch.buffer,
			                                  single_sampled_heuristic_offset, sizeof(SingleSampleHeuristic));

			for (VkDeviceSize bda_offset = 0; bda_offset < sizeof(SingleSampleHeuristic); bda_offset += 16)
				push_qword_clear(buffers.device_scratch.buffer, single_sampled_heuristic_offset + bda_offset);

			indirect_single_sample_heuristic = buffers.device_scratch;
			indirect_single_sample_heuristic.offset = single_sampled_heuristic_offset;
			indirect_single_sample_heuristic.size = sizeof(SingleSampleHeuristic);
			break;
		}
	}
}

uint32_t GSRenderer::get_target_hierarchical_binning(
		uint32_t num_primitives, uint32_t coarse_tiles_width, uint32_t coarse_tiles_height) const
{
#ifdef __APPLE__
	// Broken Metal drivers can't deal with the hierarchical binning for some reason.
	return 1;
#endif

	// Only bother for large number of primitives.
	// Simpler full-screen blit passes and similar should just use the simplified flat binner.
	if (num_primitives < 256)
		return 1;

	// Small resolution, we won't really be able to go wide anyway.
	if (coarse_tiles_width <= 4 || coarse_tiles_height <= 4)
		return 1;

	uint32_t target_binning = num_primitives < 4096 ? 2 : 4;
	uint32_t maximum_invocations = device->get_device_features().vk11_props.subgroupSize * target_binning * target_binning;

	// Make sure that we can support the worst case size of the workgroup.
	while (maximum_invocations > device->get_gpu_properties().limits.maxComputeWorkGroupInvocations)
	{
		maximum_invocations /= 4;
		target_binning /= 2;
	}

	assert(target_binning > 0);

	return target_binning;
}

void GSRenderer::allocate_scratch_buffers_instanced(Vulkan::CommandBuffer &cmd, const RenderPass &rp,
                                                    uint32_t instance, uint32_t num_primitives)
{
	const RenderPass::Instance &inst = rp.instances[instance];

	uint32_t hier_binning = get_target_hierarchical_binning(
			num_primitives, inst.coarse_tiles_width, inst.coarse_tiles_height);
	uint32_t aligned_width = align_coarse_tiles(inst.coarse_tiles_width, hier_binning);
	uint32_t aligned_height = align_coarse_tiles(inst.coarse_tiles_height, hier_binning);

	VkDeviceSize num_coarse_tiles = aligned_width * aligned_height;
	VkDeviceSize primitive_count_size = num_coarse_tiles * sizeof(uint32_t);
	/* Without 16-bit storage an entry is a word. */
	VkDeviceSize primitive_list_size = num_coarse_tiles * num_primitives * (has_16bit ? sizeof(uint16_t) : sizeof(uint32_t));

	VkDeviceSize primitive_count_offset = allocate_device_scratch(primitive_count_size, buffers.device_scratch, nullptr);
	cmd.set_storage_buffer(0, BINDING_COARSE_PRIMITIVE_COUNT, *buffers.device_scratch.buffer,
	                       primitive_count_offset, primitive_count_size);
	binning_cmd->set_storage_buffer(0, BINDING_COARSE_PRIMITIVE_COUNT, *buffers.device_scratch.buffer,
	                                primitive_count_offset, primitive_count_size);

	VkDeviceSize primitive_list_offset = allocate_device_scratch(primitive_list_size, buffers.device_scratch, nullptr);
	cmd.set_storage_buffer(0, BINDING_COARSE_TILE_LIST, *buffers.device_scratch.buffer,
	                       primitive_list_offset, primitive_list_size);
	binning_cmd->set_storage_buffer(0, BINDING_COARSE_TILE_LIST, *buffers.device_scratch.buffer,
	                                primitive_list_offset, primitive_list_size);

	VkDeviceSize work_list_size = 256 + aligned_width * aligned_height * sizeof(uvec2);

	VkDeviceSize work_list_scratch = allocate_device_scratch(work_list_size, buffers.device_scratch, nullptr);
	push_qword_clear(buffers.device_scratch.buffer, work_list_scratch);

	binning_cmd->set_storage_buffer(1, 0, *buffers.device_scratch.buffer, work_list_scratch, work_list_size);
	work_list_single_sample = buffers.device_scratch;
	work_list_single_sample.offset = work_list_scratch;
	work_list_single_sample.size = work_list_size;

	if (inst.sampling_rate_y_log2 != 0)
	{
		work_list_scratch = allocate_device_scratch(work_list_size, buffers.device_scratch, nullptr);
		push_qword_clear(buffers.device_scratch.buffer, work_list_scratch);
		binning_cmd->set_storage_buffer(1, 1, *buffers.device_scratch.buffer, work_list_scratch, work_list_size);
		work_list_super_sample = buffers.device_scratch;
		work_list_super_sample.offset = work_list_scratch;
		work_list_super_sample.size = work_list_size;
	}
	else
		binning_cmd->set_storage_buffer(1, 1, *buffers.device_scratch.buffer, work_list_scratch, work_list_size);
}

bool GSRenderer::render_pass_instance_is_deduced_blur(const RenderPass &rp, uint32_t instance) const
{
	// Crude heuristic to figure out if a render pass instance attempts a blur kernel.
	if (rp.num_primitives > 64)
		return false;

	uint32_t last_tex_index = UINT32_MAX;
	ivec2 phase_offset = {};

	for (uint32_t i = 0; i < rp.num_primitives; i++)
	{
		uint32_t prim_instance = (buffers.prim[i].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
		                         ((1 << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1);

		if (prim_instance != instance || (buffers.prim[i].tex & TEX_PER_SAMPLE_BIT) == 0)
			continue;
		if ((buffers.prim[i].state & (1 << STATE_BIT_PERSPECTIVE)) != 0)
			return false;

		uint32_t tex_index = (buffers.prim[i].tex >> TEX_TEXTURE_INDEX_OFFSET) &
		                     ((1 << TEX_TEXTURE_INDEX_BITS) - 1);

		ivec2 phase = ivec2{ int32_t(buffers.attr[3 * i].uv.x) - buffers.pos[3 * i].pos.x,
		                     int32_t(buffers.attr[3 * i].uv.y) - buffers.pos[3 * i].pos.y };

		if (last_tex_index == tex_index)
		{
			if (!pgs_ivec2_eq(&phase_offset, &phase))
				return true;
		}
		else
			phase_offset = phase;

		// When blurring, assume we're only using one texture.
		last_tex_index = tex_index;
	}

	return false;
}

static bool render_pass_instance_might_field_render(const RenderPass &rp, uint32_t instance)
{
	// Some "field" rendered games actually render the frame in full res first, then downsample.
	// In this case, we can deduce we should use normal snapping rules.
	// Very shaky heuristic since it obviously cannot catch every case.
	const RenderPass::Instance &inst = rp.instances[instance];
	bool is_tall_render_pass = (inst.base_y + (inst.coarse_tiles_height << rp.coarse_tile_size_log2)) > 256;
	return !is_tall_render_pass;
}

void GSRenderer::dispatch_triangle_setup(Vulkan::CommandBuffer &cmd, const RenderPass &rp)
{
	struct Push
	{
		uint32_t num_primitives;
		uint32_t z_shift_to_bucket;
		uint32_t rp_is_blur_mask;
	} push = {};

	push.num_primitives = rp.num_primitives;
	uint32_t sampling_rate_x_log2 = 0;
	uint32_t sampling_rate_y_log2 = 0;
	bool allow_field_render = false;

	unsigned int *opaque_fbmasks = cmd.allocate_typed_constant_data<uint32_t>(0, BINDING_OPAQUE_FBMASKS, MaxRenderPassInstances);

	for (uint32_t i = 0; i < rp.num_instances; i++)
	{
		const RenderPass::Instance &inst = rp.instances[i];

		opaque_fbmasks[i] = inst.opaque_fbmask;

		// If we don't know, assume 24-bit range. If Z buffer isn't used at all, it's unlikely there will be proper 3D objects anyway.
		uint32_t depth_psm = inst.z_sensitive ? (inst.fb.z.desc.PSM | ZBUFBits::PSM_MSB) : PSMZ24;

		switch (depth_psm)
		{
		case PSMZ16S:
		case PSMZ16:
			push.z_shift_to_bucket |= 1 << (4 * i);
			break;

		case PSMZ24:
			push.z_shift_to_bucket |= 2 << (4 * i);
			break;

		case PSMZ32:
			push.z_shift_to_bucket |= 3 << (4 * i);
			break;

		default:
			LOGE("Unexpected Z format: %u\n", inst.fb.z.desc.PSM);
			break;
		}

		sampling_rate_x_log2 = std::max<uint32_t>(sampling_rate_x_log2, inst.sampling_rate_x_log2);
		sampling_rate_y_log2 = std::max<uint32_t>(sampling_rate_y_log2, inst.sampling_rate_y_log2);

		if (bound_texture_has_array && render_pass_instance_is_deduced_blur(rp, i))
		{
			push.rp_is_blur_mask |= 1u << i;
			if (device->consumes_debug_markers())
				insert_label(cmd, "Instance %u, deduced blur kernel", i);
		}

		if (field_aware_super_sampling && render_pass_instance_might_field_render(rp, i))
			allow_field_render = true;
	}

	cmd.push_constants(&push, 0, sizeof(push));

	cmd.enable_subgroup_size_control(false);
	cmd.set_program(triangle_setup_program);
	cmd.set_specialization_constant_mask(0x1f);
	cmd.set_specialization_constant(0, sampling_rate_x_log2);
	cmd.set_specialization_constant(1, sampling_rate_y_log2);
	cmd.set_specialization_constant(2, bound_texture_has_array);

	cmd.set_specialization_constant(3, bound_texture_has_array && allow_field_render);
	cmd.set_specialization_constant(4, bound_texture_has_array && super_sampled_copies_only);

	cmd.dispatch((rp.num_primitives + 63) / 64, 1, 1);
}

void GSRenderer::dispatch_single_sample_heuristic(Vulkan::CommandBuffer &cmd, const RenderPass &rp)
{
	cmd.enable_subgroup_size_control(false);
	cmd.set_specialization_constant_mask(1);
	cmd.set_program(single_sample_program);

	cmd.set_specialization_constant(
			0, std::min<uint32_t>(512u, device->get_gpu_properties().limits.maxComputeWorkGroupSize[0]));

	struct Push
	{
		uint32_t num_primitives;
		uint32_t z_shift_bucket;
		uint32_t z_shift;
		uint32_t z_max;
		uint32_t instance;
	} push = {};

	push.num_primitives = rp.num_primitives;

	for (uint32_t i = 0; i < rp.num_instances; i++)
	{
		const RenderPass::Instance &inst = rp.instances[i];
		push.instance = i;

		if (inst.sampling_rate_y_log2 == 0)
			continue;

		// If we don't know, assume 24-bit range. If Z buffer isn't used at all, it's unlikely there will be proper 3D objects anyway.
		uint32_t depth_psm = inst.z_sensitive ? (inst.fb.z.desc.PSM | ZBUFBits::PSM_MSB) : PSMZ24;

		switch (depth_psm)
		{
		case PSMZ16S:
		case PSMZ16:
			push.z_shift_bucket = 8;
			push.z_shift = 0;
			push.z_max = 0xffffu;
			break;

		case PSMZ24:
			push.z_shift_bucket = 16;
			push.z_shift = 0;
			push.z_max = 0xffffffu;
			break;

		case PSMZ32:
			push.z_shift_bucket = 16;
			push.z_shift = 8;
			push.z_max = UINT32_MAX;
			break;

		default:
			LOGE("Unexpected Z format: %u\n", inst.fb.z.desc.PSM);
			break;
		}

		cmd.push_constants(&push, 0, sizeof(push));
		cmd.dispatch_indirect(*indirect_single_sample_heuristic.buffer, indirect_single_sample_heuristic.offset);
	}

	cmd.set_specialization_constant_mask(0);
}

void GSRenderer::set_hierarchical_binning_subgroup_config(Vulkan::CommandBuffer &cmd, uint32_t hier_factor) const
{
	const bool is_hierarchical = hier_factor != 1;
	const uint32_t subgroup_size = cmd.get_device().get_device_features().vk11_props.subgroupSize;

	// We cannot take good advantage of wave64 in the hierarchical binner, otherwise, we prefer large waves.
	uint32_t size_log2 = is_hierarchical ? 5 : 6;

	while (size_log2 >= 2)
	{
		if (device->supports_subgroup_size_log2(true, size_log2, size_log2))
		{
			cmd.set_subgroup_size_log2(true, size_log2, size_log2);
			uint32_t wg_size = std::min<uint32_t>(subgroup_size, 1u << size_log2);
			cmd.set_specialization_constant(0, wg_size * hier_factor * hier_factor);
			return;
		}

		size_log2--;
	}

	// Fallback case, allow whatever.
	cmd.set_subgroup_size_log2(true, 2, 7);
	cmd.set_specialization_constant(0, subgroup_size * hier_factor * hier_factor);
}

void GSRenderer::dispatch_binning(Vulkan::CommandBuffer &cmd, const RenderPass &rp,
                                  uint32_t instance, uint32_t base_primitive, uint32_t num_primitives)
{
	const RenderPass::Instance &inst = rp.instances[instance];

	uint32_t hier_binning = get_target_hierarchical_binning(
			num_primitives, inst.coarse_tiles_width, inst.coarse_tiles_height);

	cmd.enable_subgroup_size_control(true);
	cmd.set_specialization_constant_mask(0x1f);
	cmd.set_specialization_constant(1, 0u);
	cmd.set_specialization_constant(2, uint32_t(inst.sampling_rate_y_log2 != 0));
	cmd.set_specialization_constant(3, hier_binning);

	bool allow_blend_demote = false;
	constexpr uint32_t BlendDemoteBudget = 32;

	if (rp.allow_blend_demote)
	{
		allow_blend_demote = true;
		for (uint32_t i = 0; i < rp.num_states && allow_blend_demote; i++)
			if ((rp.states[i].blend_mode & BLEND_MODE_ABE_BIT) == 0)
				allow_blend_demote = false;
	}

	if (hier_binning > 1)
	{
		// Hierarchical binning is a bit more special.
		// Use POT sized shared memory to not have too many shader variants.
		// We mostly just want to avoid swarming the GPU with large LDS buffers for mid-sized render passes.
		uint32_t clamped_num_primitives = Util::next_pow2(num_primitives);
		uint32_t clamped_num_primitives_1024 = (clamped_num_primitives + 1023u) / 1024u;
		cmd.set_specialization_constant(4, clamped_num_primitives_1024);
	}
	else
	{
		cmd.set_specialization_constant(4, 1u);
	}

	set_hierarchical_binning_subgroup_config(cmd, hier_binning);

	struct Push
	{
		uint32_t base_x, base_y;
		uint32_t base_primitive;
		uint32_t instance;
		uint32_t end_primitives;
		uint32_t num_samples;
		uint32_t force_super_sample;
		uint32_t allow_blend_demote;
	} push = {
		inst.base_x, inst.base_y,
		base_primitive, instance, base_primitive + num_primitives,
		1u << (inst.sampling_rate_x_log2 + inst.sampling_rate_y_log2),
		// Technically we can decay to 2x SSAA here and splat, but that too complicated to support.
		uint32_t(field_aware_super_sampling && render_pass_instance_might_field_render(rp, instance)),
		allow_blend_demote ? BlendDemoteBudget : 0,
	};

	cmd.push_constants(&push, 0, sizeof(push));
	cmd.set_program(binning_program);

	uint32_t tiles_x = align_coarse_tiles(inst.coarse_tiles_width, hier_binning) / hier_binning;
	uint32_t tiles_y = align_coarse_tiles(inst.coarse_tiles_height, hier_binning) / hier_binning;
	cmd.dispatch(tiles_x, tiles_y, 1);

	cmd.enable_subgroup_size_control(false);
	cmd.set_specialization_constant_mask(0);
}

static uint32_t deduce_effectice_z_psm(uint32_t color_psm, uint32_t depth_psm)
{
	// Somewhat speculative, and may not be relevant anymore.
	// Probably only really relevant if color is Z swizzle and depth needs to be CT swizzle (?).

	if (color_psm == PSMCT32 || color_psm == PSMCT24 || color_psm == PSMCT16S) // Group 1
	{
		if (depth_psm == PSMCT32)
			return PSMZ32;
		else if (depth_psm == PSMCT24)
			return PSMZ24;
		else if (depth_psm == PSMCT16 || depth_psm == PSMCT16S)
			return PSMZ16S;
	}
	else if (color_psm == PSMZ32 || color_psm == PSMZ24 || color_psm == PSMZ16S)
	{
		// Whacky group 1 (does this make sense? Does color or depth win?)
		if (depth_psm == PSMZ32)
			return PSMCT32;
		else if (depth_psm == PSMZ24)
			return PSMCT24;
		else if (depth_psm == PSMZ16S || depth_psm == PSMZ16)
			return PSMCT16S;
	}

#if 0
	// Trying to fix up anything here only seems to cause issues.
	// FIXME: Figure out what is supposed to happen.
	else if (color_psm == PSMCT16) // Group 2
		return PSMZ16;
	else if (color_psm == PSMZ16) // Whacky group 2
		return PSMCT16;
#endif

	return depth_psm;
}

void GSRenderer::dispatch_cache_read_only_depth(Vulkan::CommandBuffer &cmd, const RenderPass &rp,
                                                uint32_t depth_psm, uint32_t instance)
{
	const RenderPass::Instance &inst = rp.instances[instance];
	PageRect z_rect = compute_page_rect(inst.fb.z.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE,
	                                inst.base_x, inst.base_y, inst.coarse_tiles_width << rp.coarse_tile_size_log2,
	                                inst.coarse_tiles_height << rp.coarse_tile_size_log2, inst.fb.frame.desc.FBW,
	                                depth_psm);

	uint32_t num_vram_slices = 1;
	uint32_t sample_rate_log2 = inst.sampling_rate_y_log2 + inst.sampling_rate_x_log2;
	if (sample_rate_log2 > 0)
		num_vram_slices = 2u + (1u << sample_rate_log2);

	// Upper half of VRAM is reserved for read-only caching.
	VkDeviceSize read_only_offset = buffers.gpu->get_create_info().size / 2;

	cmd.begin_region("depth-read-only-cache");
	cmd.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
				VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_READ_BIT);
	{
		RangeMerger merger;
		VkDeviceSize offset, range;
		uint32_t x, y, slice, page_index, page_offset;
		const uint32_t pages = z_rect.page_width * z_rect.page_height;
		uint32_t p;
		bool more;

		range_merger_init(&merger);
		for (p = 0; p <= pages; p++)
		{
			if (p < pages)
			{
				y = p / z_rect.page_width;
				x = p % z_rect.page_width;
				page_index = z_rect.base_page + y * z_rect.page_stride + x;
				page_offset = (page_index * PGS_PAGE_ALIGNMENT_BYTES) & (vram_size - 1);
				more = range_merger_push(&merger, page_offset, PGS_PAGE_ALIGNMENT_BYTES, &offset, &range);
			}
			else
				more = range_merger_flush(&merger, &offset, &range);
			if (!more)
				continue;
			for (slice = 0; slice < num_vram_slices; slice++)
			{
				cmd.copy_buffer(*buffers.gpu, vram_size * slice + offset + read_only_offset,
				                *buffers.gpu, vram_size * slice + offset,
				                range);
			}
		}
	}
	cmd.barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
	            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
	cmd.end_region();
}

/* A shading dispatch: with its own variant, else the dynamic one. */
void GSRenderer::dispatch_shading_indirect(Vulkan::CommandBuffer &cmd, const Vulkan::Buffer &buffer, VkDeviceSize offset)
{
	const uint32_t mask = cmd.get_specialization_constant_mask();
	if (use_dynamic_shading(cmd))
	{
		cmd.dispatch_indirect(buffer, offset);
		cmd.set_program(ubershader_program);
		cmd.set_specialization_constant_mask(mask);
	}
	else
		cmd.dispatch_indirect(buffer, offset);
}

void GSRenderer::dispatch_shading_commands(
		Vulkan::CommandBuffer &cmd, const RenderPass &rp, uint32_t instance,
		bool post_barrier, uint32_t base_primitive, uint32_t num_primitives)
{
	const RenderPass::Instance &inst = rp.instances[instance];

	(void)base_primitive;
	if (!num_primitives)
		return;

	if (inst.sampling_rate_y_log2 != 0)
	{
		cmd.set_specialization_constant(0, inst.sampling_rate_x_log2);
		cmd.set_specialization_constant(1, inst.sampling_rate_y_log2);
		cmd.set_storage_buffer(DESCRIPTOR_SET_WORKGROUP_LIST, 0,
		                       *work_list_super_sample.buffer, work_list_super_sample.offset + 256, VK_WHOLE_SIZE);
		dispatch_shading_indirect(cmd, *work_list_super_sample.buffer, work_list_super_sample.offset);
	}

	cmd.set_specialization_constant(0, 0);
	cmd.set_specialization_constant(1, 0);
	cmd.set_storage_buffer(DESCRIPTOR_SET_WORKGROUP_LIST, 0,
	                       *work_list_single_sample.buffer, work_list_single_sample.offset + 256,
	                       VK_WHOLE_SIZE);
	dispatch_shading_indirect(cmd, *work_list_single_sample.buffer, work_list_single_sample.offset);

	if (post_barrier)
	{
		cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
		            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
	}
}

void GSRenderer::dispatch_read_aliased_depth_passes(Vulkan::CommandBuffer &cmd, const RenderPass &rp,
                                                    uint32_t instance, uint32_t depth_psm,
                                                    ShadingDescriptor &push,
                                                    uint32_t base_primitive,
                                                    uint32_t next_lo_index, uint32_t num_primitives)
{
	ivec4 bb = ivec4{ INT_MAX, INT_MAX, INT_MIN, INT_MIN };

	uint32_t half_gpu_size = buffers.gpu->get_create_info().size / 2;
	if (get_bits_per_pixel(depth_psm) == 16)
		push.fb_index_depth_offset = half_gpu_size / sizeof(uint16_t);
	else
		push.fb_index_depth_offset = half_gpu_size / sizeof(uint32_t);

	for (uint32_t i = next_lo_index; i < num_primitives; i++)
	{
		uint32_t &state = buffers.prim[base_primitive + i].state;
		uint32_t prim_instance = (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
		                         ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

		// Only care about sprites here. If we're doing normal triangle rendering,
		// it's doubtful we're doing anything interesting with feedback on aliasing.
		// Most likely some kind of weird post effect if anything.
		if (instance != prim_instance || (state & (1u << STATE_BIT_SPRITE)) == 0)
			continue;

		i16vec4 &prim_bb = buffers.prim[base_primitive + i].bb;

		ivec4 hazard_bb = ivec4{std::max<int>(bb.x, prim_bb.x),
		                       std::max<int>(bb.y, prim_bb.y),
		                       std::min<int>(bb.z, prim_bb.z),
		                       std::min<int>(bb.w, prim_bb.w) };

		bool overlap = hazard_bb.x <= hazard_bb.z && hazard_bb.y <= hazard_bb.w &&
		               (state & ((1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE))) != 0;

		if (overlap)
		{
			push.lo_primitive_index = base_primitive + next_lo_index;
			push.hi_primitive_index = base_primitive + i - 1;
			cmd.push_constants(&push, 0, sizeof(push));
			dispatch_cache_read_only_depth(cmd, rp, depth_psm, instance);
			dispatch_shading_commands(cmd, rp, instance, true,
			                          push.lo_primitive_index,
			                          push.hi_primitive_index - push.lo_primitive_index + 1);

			next_lo_index = i;
			overlap = false;
			bb = ivec4{ prim_bb.x, prim_bb.y, prim_bb.z, prim_bb.w };
		}
		else
		{
			// Expand the BB.
			bb = ivec4{std::min<int>(bb.x, prim_bb.x),
			           std::min<int>(bb.y, prim_bb.y),
			           std::max<int>(bb.z, prim_bb.z),
			           std::max<int>(bb.w, prim_bb.w) };
		}
	}

	if (next_lo_index < num_primitives)
	{
		push.lo_primitive_index = base_primitive + next_lo_index;
		push.hi_primitive_index = UINT32_MAX;
		cmd.push_constants(&push, 0, sizeof(push));
		dispatch_cache_read_only_depth(cmd, rp, depth_psm, instance);
		dispatch_shading_commands(cmd, rp, instance, false, push.lo_primitive_index,
		                          (num_primitives + base_primitive) - push.lo_primitive_index);
	}
}

void GSRenderer::dispatch_shading(Vulkan::CommandBuffer &cmd, const RenderPass &rp, uint32_t instance,
                                  uint32_t base_primitive, uint32_t num_primitives)
{
	cmd.begin_region("shading");
	const RenderPass::Instance &inst = rp.instances[instance];

	// The shading itself runs at workgroup size == 64, we can handle multiple subgroups, but prefer large waves,
	// since we're doing so much scalar work.

	cmd.set_specialization_constant_mask(0xff);

	cmd.enable_subgroup_size_control(true);

	uint32_t minimum_subgroup_size_log2 = inst.sampling_rate_x_log2 + inst.sampling_rate_y_log2;

	// Prefer Wave64 if we can get away with it.
	if (device->supports_subgroup_size_log2(true, 6, 6))
		cmd.set_subgroup_size_log2(true, 6, 6);
	else if (device->supports_subgroup_size_log2(true, minimum_subgroup_size_log2, 6))
		cmd.set_subgroup_size_log2(true, minimum_subgroup_size_log2, 6);

	uint32_t color_psm = inst.fb.frame.desc.PSM;
	uint32_t depth_psm = inst.fb.z.desc.PSM | ZBUFBits::PSM_MSB;

	if (inst.z_sensitive)
	{
		depth_psm = deduce_effectice_z_psm(color_psm, depth_psm);

#ifdef PARALELL_GS_DEBUG
		if (depth_psm != (rp.fb.z.desc.PSM | ZBUFBits::PSM_MSB))
		{
			LOGW("Invalid Z format detected, changed PSM %s to %s.\n",
			     psm_to_str(rp.fb.z.desc.PSM | ZBUFBits::PSM_MSB), psm_to_str(depth_psm));
		}
#endif
	}

	cmd.set_specialization_constant(2, color_psm);
	cmd.set_specialization_constant(3, inst.z_sensitive ? depth_psm : UINT32_MAX);
	cmd.set_specialization_constant(4, vram_size - 1);

	uint32_t variant_flags = 0;

	bool fb_z_alias = inst.z_sensitive && inst.fb.frame.desc.page(vram_size) == inst.fb.z.desc.page(vram_size);
	uint32_t first_primitive_index_z_sensitive = UINT32_MAX;
	uint32_t last_primitive_index_single_step = 0;
	uint32_t last_primitive_index_z_sensitive = 0;
	bool single_primitive_step = false;

	if (fb_z_alias)
	{
		for (uint32_t i = 0; i < num_primitives; i++)
		{
			uint32_t &state = buffers.prim[base_primitive + i].state;

			uint32_t prim_instance = (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
			                         ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

			if (prim_instance != instance)
				continue;

			// If we have duelling color and Z write we're in deep trouble, so have to fall back
			// to single primitive stepping.
			if ((state & (1u << STATE_BIT_Z_WRITE)) != 0)
			{
				single_primitive_step = true;
				last_primitive_index_single_step = i;
			}

			if ((state & ((1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE))) != 0)
			{
				if (first_primitive_index_z_sensitive == UINT32_MAX)
					first_primitive_index_z_sensitive = i;
				last_primitive_index_z_sensitive = i;
			}
		}
	}

	if (rp.has_aa1)
		variant_flags |= VARIANT_FLAG_HAS_AA1_BIT;
	if (rp.has_scanmsk)
		variant_flags |= VARIANT_FLAG_HAS_SCANMSK_BIT;

	if (first_primitive_index_z_sensitive != UINT32_MAX)
		variant_flags |= VARIANT_FLAG_HAS_PRIMITIVE_RANGE_BIT;

	if (rp.feedback_mode != RenderPass::Feedback::None)
	{
		cmd.set_specialization_constant(6, rp.feedback_texture_psm);
		cmd.set_specialization_constant(7, rp.feedback_texture_cpsm);
		variant_flags |= VARIANT_FLAG_FEEDBACK_BIT;
		if (rp.feedback_mode == RenderPass::Feedback::Depth)
			variant_flags |= VARIANT_FLAG_FEEDBACK_DEPTH_BIT;
	}
	else
	{
		cmd.set_specialization_constant(6, 0);
		cmd.set_specialization_constant(7, 0);
	}

	if (can_potentially_super_sample())
		variant_flags |= VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT;

	if (bound_texture_has_array)
		variant_flags |= VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT;

	cmd.set_specialization_constant(5, variant_flags);

	assert(inst.sampling_rate_x_log2 <= 2);
	assert(inst.sampling_rate_y_log2 <= 3);

	cmd.set_program(ubershader_program);
	ivec2 snap_raster_mask = ivec2{ -(1 << inst.sampling_rate_y_log2),
	                               -(1 << inst.sampling_rate_y_log2) };
	// Snap single-sampled raster to half-texel instead.
	if (inst.sampling_rate_y_log2 && field_aware_super_sampling && render_pass_instance_might_field_render(rp, instance))
		snap_raster_mask.y >>= 1;

	// If we're doing channel shuffle, but insist on super-sampling, we must make sure
	// to never do any resolve since that leads to a non-sensical result.
	// The best we can do is to demote to single samples, but declare that the super samples
	// are still valid so that we can keep using the super samples until we're forced to decay.
	ShadingDescriptor push = {
		snap_raster_mask,
		uint32_t(inst.channel_shuffle && inst.sampling_rate_y_log2 != 0),
		base_primitive,
		base_primitive + num_primitives - 1,
		0, // Offset filled in later.
	};

	// First, dispatch any work which is not reliant on Z at all.
	if (fb_z_alias && first_primitive_index_z_sensitive != 0)
	{
		push.lo_primitive_index = base_primitive;
		push.hi_primitive_index = base_primitive + first_primitive_index_z_sensitive - 1;
		cmd.push_constants(&push, 0, sizeof(push));
		dispatch_shading_commands(cmd, rp, instance, true, push.lo_primitive_index, first_primitive_index_z_sensitive);
	}

	if (single_primitive_step)
	{
		// Pure mayhem, game will rely on non-local feedback effects due to Z swizzling.
		// Render one primitive at a time.
		// Not much we can do about this other than render two tiles in sync in a single workgroup,
		// and then do barrier() after every primitive and exchange color and depth values as needed.
		// That however, is complete insanity, but if we end up seeing content that really hammers
		// this hard, we might not have a choice ...
		for (uint32_t i = first_primitive_index_z_sensitive; i <= last_primitive_index_single_step; i++)
		{
			push.lo_primitive_index = base_primitive + i;
			push.hi_primitive_index = base_primitive + i;
			cmd.push_constants(&push, 0, sizeof(push));
			dispatch_shading_commands(cmd, rp, instance, true, push.lo_primitive_index, 1);
		}

		if (last_primitive_index_single_step + 1 < num_primitives)
		{
			if (last_primitive_index_z_sensitive > last_primitive_index_single_step)
			{
				// If there is still work to do that is read-only, use cached depth for the rest of the render pass.
				dispatch_read_aliased_depth_passes(
						cmd, rp, instance, depth_psm, push,
						base_primitive, last_primitive_index_single_step + 1,
						num_primitives);
			}
			else
			{
				// If no further primitives need to read-depth, treat it as non-depth to speed up things.
				cmd.set_specialization_constant(3, UINT32_MAX);
				push.lo_primitive_index = base_primitive + last_primitive_index_single_step + 1;
				push.hi_primitive_index = UINT32_MAX;
				cmd.push_constants(&push, 0, sizeof(push));
				dispatch_shading_commands(cmd, rp, instance, false,
				                          push.lo_primitive_index,
				                          (base_primitive + num_primitives) - push.lo_primitive_index);
			}
		}
	}
	else if (fb_z_alias)
	{
		dispatch_read_aliased_depth_passes(
				cmd, rp, instance, depth_psm, push,
				base_primitive, first_primitive_index_z_sensitive, num_primitives);
	}
	else
	{
		cmd.push_constants(&push, 0, sizeof(push));
		dispatch_shading_commands(cmd, rp, instance, false, base_primitive, num_primitives);
	}

	cmd.end_region();
	cmd.enable_subgroup_size_control(false);
}

static bool copy_is_fused_nibble(const CopyDescriptor &desc)
{
	// One thread will write two values in PSMT4 mode.
	bool is_fused_nibble = desc.bitbltbuf.desc.DPSM == PSMT4;

	// If the address offsets are quirky (i.e., do not align to an 8x8 block),
	// the fused nibble approach is not going to work (without extremely hackery).
	// Fallback to atomics in this case to get sub-byte writes.
	if (is_fused_nibble && ((desc.trxpos.desc.DSAX | desc.trxpos.desc.DSAY |
	                         desc.trxreg.desc.RRW | desc.trxreg.desc.RRH) & 7) != 0)
		is_fused_nibble = false;

	// If we need to handle broken case of different BPP in local copies,
	// have to deal with it in the fallback path.
	if (is_fused_nibble && desc.trxdir.desc.XDIR == LOCAL_TO_LOCAL &&
	    get_bits_per_pixel(desc.bitbltbuf.desc.SPSM) != 4)
	{
		is_fused_nibble = false;
	}

	return is_fused_nibble;
}

static uint32_t copy_pipeline_key(const CopyDescriptor &desc)
{
	// One thread will write two values in PSMT4 mode.
	bool is_fused_nibble = copy_is_fused_nibble(desc);

	uint32_t key = 0;
	key |= desc.bitbltbuf.desc.SPSM << 0;
	key |= desc.bitbltbuf.desc.DPSM << 8;
	key |= desc.trxdir.desc.XDIR << 16;
	key |= int(is_fused_nibble) << 24;

	return key;
}

const Vulkan::Buffer *GSRenderer::copy_source_buffer(const CopyDescriptorPayload &copy) const
{
	return copy.copy.trxdir.desc.XDIR == HOST_TO_LOCAL ? copy.alloc.buffer.get() : buffers.gpu.get();
}

void GSRenderer::emit_copy_vram(Vulkan::CommandBuffer &cmd,
								const uint32_t *dispatch_order, uint32_t num_dispatches, bool prepare_only)
{
	cmd.set_program(vram_copy_program);
	CopyDescriptor &base_desc = pending_copies[dispatch_order[0]].copy;

	// One thread will write two values in PSMT4 fused mode.
	bool is_fused_nibble = copy_is_fused_nibble(base_desc);
	const uint32_t workgroup_size = is_fused_nibble ? 32 : 64;

	const uint32_t spsm = base_desc.bitbltbuf.desc.SPSM;
	const uint32_t dpsm = base_desc.bitbltbuf.desc.DPSM;

	cmd.enable_subgroup_size_control(false);
	cmd.set_specialization_constant_mask(0x7f);
	cmd.set_specialization_constant(0, workgroup_size);
	/* A host transfer and a copy's first pass read no source format (a
	 * host transfer's SPSM is whatever was left in BITBLTBUF): keyed on
	 * the destination's, as built ahead. */
	cmd.set_specialization_constant(1, base_desc.trxdir.desc.XDIR == HOST_TO_LOCAL || prepare_only ? dpsm : spsm);
	cmd.set_specialization_constant(2, dpsm);
	cmd.set_specialization_constant(3, vram_size - 1);
	cmd.set_specialization_constant(4, base_desc.trxdir.desc.XDIR);
	cmd.set_specialization_constant(5, uint32_t(can_potentially_super_sample()));
	cmd.set_specialization_constant(6, uint32_t(prepare_only));
	/* Between two formats: the source format the descriptor's while the
	 * pair's own pipeline is built, and listed for the next session (without
	 * a builder, always). */
	if (!prepare_only && base_desc.trxdir.desc.XDIR == LOCAL_TO_LOCAL && spsm != dpsm &&
	    (!variant_running || variant_missing(cmd, true)))
	{
		cmd.set_specialization_constant(1, VRAM_COPY_SOURCE_DYNAMIC);
		dynamic_copies++;
	}

	cmd.set_storage_buffer(0, 0, *buffers.gpu);
	cmd.set_storage_buffer(0, 1, *buffers.vram_copy_atomics);
	cmd.set_storage_buffer(0, 2, *buffers.vram_copy_payloads);
	if (!use_bda)
		cmd.set_storage_buffer(0, 5, *copy_source_buffer(pending_copies[dispatch_order[0]]));
#if 0
	cmd.set_storage_buffer(0, 4, *buffers.bug_feedback);
#endif

	uint32_t max_wgs = 0;
	for (uint32_t i = 0; i < num_dispatches; i++)
	{
		CopyDescriptor &desc = pending_copies[dispatch_order[i]].copy;
		max_wgs += ((desc.trxreg.desc.RRW + 7) / 8) * ((desc.trxreg.desc.RRH + 7) / 8);
	}

	constexpr uint32_t MaxWorkgroups = 4096;

	uvec4 *work_items = cmd.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
	uint32_t num_wgs = 0;

	for (uint32_t i = 0; i < num_dispatches; i++)
	{
		CopyDescriptor &desc = pending_copies[dispatch_order[i]].copy;
		assert(copy_pipeline_key(desc) == copy_pipeline_key(base_desc));

		if (device->consumes_debug_markers())
		{
			if (base_desc.trxdir.desc.XDIR == HOST_TO_LOCAL)
			{
				insert_label(cmd, "VRAMUpload #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)",
				             dispatch_order[i],
				             desc.bitbltbuf.desc.DBP * PGS_BLOCK_ALIGNMENT_BYTES,
				             psm_to_str(desc.bitbltbuf.desc.DPSM),
				             desc.trxreg.desc.RRW, desc.trxreg.desc.RRH,
				             desc.bitbltbuf.desc.DBW * PGS_BUFFER_WIDTH_SCALE,
				             desc.trxpos.desc.DSAX, desc.trxpos.desc.DSAY);

				if (desc.host_data_size < desc.host_data_size_required || desc.host_data_size_offset)
				{
					insert_label(cmd, "  Partial %zu / %zu + %zu",
					             desc.host_data_size, desc.host_data_size_required, desc.host_data_size_offset);
				}
			}
			else if (desc.trxdir.desc.XDIR == LOCAL_TO_LOCAL)
			{
				insert_label(cmd, "LocalCopyDst #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)",
							 dispatch_order[i],
				             desc.bitbltbuf.desc.DBP * PGS_BLOCK_ALIGNMENT_BYTES,
				             psm_to_str(desc.bitbltbuf.desc.DPSM),
				             desc.trxreg.desc.RRW, desc.trxreg.desc.RRH,
				             desc.bitbltbuf.desc.DBW * PGS_BUFFER_WIDTH_SCALE,
				             desc.trxpos.desc.DSAX, desc.trxpos.desc.DSAY);

				insert_label(cmd, "LocalCopySrc #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)",
				             dispatch_order[i],
				             desc.bitbltbuf.desc.SBP * PGS_BLOCK_ALIGNMENT_BYTES,
				             psm_to_str(desc.bitbltbuf.desc.SPSM),
				             desc.trxreg.desc.RRW, desc.trxreg.desc.RRH,
				             desc.bitbltbuf.desc.SBW * PGS_BUFFER_WIDTH_SCALE,
				             desc.trxpos.desc.SSAX, desc.trxpos.desc.SSAY);
			}
		}

		uint32_t wgs_x = (desc.trxreg.desc.RRW + 7) / 8;
		uint32_t wgs_y = (desc.trxreg.desc.RRH + 7) / 8;
		for (uint32_t y = 0; y < wgs_y; y++)
		{
			for (uint32_t x = 0; x < wgs_x; x++)
			{
				if (num_wgs == MaxWorkgroups)
				{
					cmd.dispatch(num_wgs, 1, 1);
					max_wgs -= num_wgs;
					work_items = cmd.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
					num_wgs = 0;
				}
				work_items[num_wgs++] = uvec4{ x, y, dispatch_order[i], 0u };
			}
		}
	}

	if (num_wgs)
	{
		cmd.dispatch(num_wgs, 1, 1);
	}
}

bool GSRenderer::upload_ring_holds(const void *p) const
{
	const uint8_t *q = static_cast<const uint8_t *>(p);
	return upload_ring.host && q >= upload_ring.host && q < upload_ring.host + upload_ring.size;
}

uint8_t *GSRenderer::upload_ring_begin(size_t bytes)
{
	const uint64_t done = query_timeline();
	const VkDeviceSize want = (VkDeviceSize(bytes) + 255) & ~VkDeviceSize(255);
	VkDeviceSize head, tail, start;
	UploadRingRoom *room;

	/* (the rooms the GPU is done with back first) */
	while (upload_ring.count && !upload_ring.rooms[upload_ring.first].open &&
	       upload_ring.rooms[upload_ring.first].release_value <= done)
	{
		upload_ring.first = (upload_ring.first + 1) % UPLOAD_RING_ROOMS;
		upload_ring.count--;
	}
	if (!upload_ring.host || !bytes || upload_ring.count == UPLOAD_RING_ROOMS ||
	    (upload_ring.count && upload_ring.rooms[(upload_ring.first + upload_ring.count - 1) % UPLOAD_RING_ROOMS].open))
	{
		upload_ring.without_room++;
		return nullptr;
	}

	if (!upload_ring.count)
		start = want <= upload_ring.size ? 0 : VkDeviceSize(-1);
	else
	{
		tail = upload_ring.rooms[upload_ring.first].start;
		head = upload_ring.rooms[(upload_ring.first + upload_ring.count - 1) % UPLOAD_RING_ROOMS].end;
		start = VkDeviceSize(-1);
		if (head > tail)
		{
			/* after the newest, else from the start up to the oldest */
			if (upload_ring.size - head >= want)
				start = head;
			else if (tail >= want)
				start = 0;
		}
		else if (tail - head >= want)
			start = head;
	}
	if (start == VkDeviceSize(-1))
	{
		upload_ring.without_room++;
		return nullptr;
	}

	room = &upload_ring.rooms[(upload_ring.first + upload_ring.count) % UPLOAD_RING_ROOMS];
	room->start = start;
	room->end = start + want;
	room->release_value = UINT64_MAX;
	room->open = true;
	upload_ring.count++;
	upload_ring.gathered++;
	return upload_ring.host + start;
}

void GSRenderer::upload_ring_end()
{
	UploadRingRoom *room;
	if (!upload_ring.count)
		return;
	room = &upload_ring.rooms[(upload_ring.first + upload_ring.count - 1) % UPLOAD_RING_ROOMS];
	if (!room->open)
		return;
	/* (its last part is copied by the next submission with a value) */
	room->open = false;
	room->release_value = UINT64_MAX;
}

/* Materialize only the native byte-layout view consumed by the game's
 * PSMT8 color lookups. Geometry and depth keep their full-height backing.
 * This program and its sole pipeline are created by the boot warm-up. */
void GSRenderer::materialize_rr5_native_view(uint32_t source_page, uint32_t destination_page, uint32_t width, uint32_t depth_mode)
{
	uint32_t push[5] = { source_page, destination_page, width, width == 720 ? 12u : 10u, depth_mode };
	flush_transfer();
	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	Vulkan::CommandBuffer &cmd = *direct_cmd;
	cmd.barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
		VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
	cmd.enable_subgroup_size_control(false);
	cmd.set_specialization_constant_mask(0);
	cmd.set_program(rr5_mirror_program);
	cmd.set_storage_buffer(0, 0, *buffers.gpu);
	cmd.push_constants(push, 0, sizeof(push));
	cmd.dispatch(80, 28, 1);
	cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}
/* Cable's expanded depth wraps over 28 native colour-view pages. Keep
 * those depth words on the GPU while a native view occupies the pages. */
void GSRenderer::copy_rr5_wrapped_depth(unsigned preserve)
{
	flush_transfer();
	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	Vulkan::CommandBuffer &cmd = *direct_cmd;
	cmd.barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
	cmd.copy_buffer(preserve ? *rr5_depth_spill : *buffers.gpu, 0,
		preserve ? *buffers.gpu : *rr5_depth_spill, 0, 28u * PageSize);
	cmd.barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}
void GSRenderer::copy_vram(const CopyDescriptor &desc, const PageRect &damage_rect)
{
	Vulkan::BufferBlockAllocation alloc = {};
	size_t host_base = 0;
	// The copies already pending go first if this one would take them past
	// the limit; its own threads count towards the next batch.
	const uint32_t threads = desc.trxreg.desc.RRW * desc.trxreg.desc.RRH;
	if (stats.num_copy_threads + threads > MaxPendingCopyThreads)
		flush_transfer();
	stats.num_copy_threads += threads;

	if (desc.trxdir.desc.XDIR == HOST_TO_LOCAL)
	{
		size_t first = pgs_host_copy_first(desc.host_data_size, desc.host_data_size_offset,
		                                   desc.bitbltbuf.desc.DPSM == PSMCT24 ||
		                                   desc.bitbltbuf.desc.DPSM == PSMZ24,
		                                   copy_is_fused_nibble(desc), desc.trxreg.desc.RRW);
		/* The packets went straight into the upload ring: copied from
		 * there, what came since the last part made visible. */
		if (upload_ring_holds(desc.host_data))
		{
			alloc.buffer = upload_ring.buffer;
			alloc.host = const_cast<uint8_t *>(static_cast<const uint8_t *>(desc.host_data));
			alloc.offset = VkDeviceSize(alloc.host - upload_ring.host);
			alloc.padded_size = desc.host_data_size;
			device->unmap_host_buffer(*upload_ring.buffer, Vulkan::MEMORY_ACCESS_WRITE_BIT,
			                          alloc.offset + first, desc.host_data_size - first);
		}
		else
		{
			/* Bound as a whole buffer without buffer device address, the
			 * source cannot start before its scratch: it keeps the room. */
			if (use_bda)
				host_base = first;
			ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
			stats.allocated_scratch_memory += desc.host_data_size - host_base;
			alloc = direct_cmd->request_scratch_buffer_memory(desc.host_data_size - host_base);
			memcpy(alloc.host + (first - host_base), static_cast<const uint8_t *>(desc.host_data) + first,
			       desc.host_data_size - first);
		}
	}
	pending_copies.push_back({ desc, std::move(alloc), host_base });

	if (desc.trxreg.desc.RRW + desc.trxpos.desc.DSAX > 2048 || desc.trxreg.desc.RRH + desc.trxpos.desc.DSAY > 2048)
	{
		// When there's copy wraparound, we don't get exact page tracking atm, so be conservative
		// since the writes will be scattered all over the place.
		for (unsigned int &v : vram_copy_write_pages)
			v = UINT32_MAX;
	}
	else
	{
		for (uint32_t y = 0; y < damage_rect.page_height; y++)
		{
			for (uint32_t x = 0; x < damage_rect.page_width; x++)
			{
				uint32_t effective_page = damage_rect.base_page + y * damage_rect.page_stride + x;
				effective_page &= vram_size / PageSize - 1;
				vram_copy_write_pages[effective_page / 32] |= 1u << (effective_page & 31);
			}
		}
	}

	stats.num_copies++;
	check_flush_stats();
}

static const char *reason_to_str(FlushReason reason)
{
	switch (reason)
	{
	case FlushReason::SubmissionFlush:
		return "Submission";
	case FlushReason::TextureHazard:
		return "TextureHazard";
	case FlushReason::CopyHazard:
		return "CopyHazard";
	case FlushReason::Overflow:
		return "Overflow";
	case FlushReason::FBPointer:
		return "FBPointer";
	case FlushReason::HostAccess:
		return "HostAccess";
	default:
		return "";
	}
}

void GSRenderer::flush_rendering(const RenderPass &rp, uint32_t instance,
                                 uint32_t base_primitive, uint32_t num_primitives)
{
	Vulkan::CommandBuffer &cmd = *direct_cmd;
	bind_frame_resources_instanced(rp, instance, num_primitives);
	allocate_scratch_buffers_instanced(cmd, rp, instance, num_primitives);

	if (device->consumes_debug_markers())
	{
		begin_region(*binning_cmd, "Binning %u[%u] [%u, %u)", rp.label_key,
		             instance, base_primitive, base_primitive + num_primitives);
	}
	dispatch_binning(*binning_cmd, rp, instance, base_primitive, num_primitives);
	if (device->consumes_debug_markers())
		binning_cmd->end_region();

	if (device->consumes_debug_markers())
	{
		const RenderPass::Instance &inst = rp.instances[instance];
		uint32_t depth_psm = inst.fb.z.desc.PSM | (3u << 4);

		begin_region(cmd,
		             "RP %u[%u] - %u prims - %u tex%s - %ux%u + (%u, %u) - %ux%u - FB 0x%x %s - Z 0x%x %s - %s",
		             rp.label_key, instance,
		             num_primitives, rp.num_textures, (rp.feedback_mode != RenderPass::Feedback::None ? " (feedback)" : ""),
		             inst.coarse_tiles_width << rp.coarse_tile_size_log2,
		             inst.coarse_tiles_height << rp.coarse_tile_size_log2,
		             inst.base_x, inst.base_y,
		             1u << rp.coarse_tile_size_log2,
		             1u << rp.coarse_tile_size_log2,
		             inst.fb.frame.desc.page(vram_size) * PGS_PAGE_ALIGNMENT_BYTES,
		             psm_to_str(inst.fb.frame.desc.PSM),
		             (inst.z_sensitive ? inst.fb.z.desc.page(vram_size) * PGS_PAGE_ALIGNMENT_BYTES : ~0u),
		             psm_to_str(depth_psm),
		             reason_to_str(rp.flush_reason));

		for (uint32_t i = 0; i < rp.num_states && instance == 0; i++)
		{
			const StateVector &state = rp.states[i];
			begin_region(cmd, "State #%u", i);
			insert_label(cmd, "  TME: %u", (state.combiner & COMBINER_TME_BIT) ? 1 : 0);
			insert_label(cmd, "  TCC: %u", (state.combiner & COMBINER_TCC_BIT) ? 1 : 0);
			insert_label(cmd, "  FOG: %u", (state.combiner & COMBINER_FOG_BIT) ? 1 : 0);
			insert_label(cmd, "  COMBINER: %u",
			             (state.combiner >> COMBINER_MODE_OFFSET) & ((1u << COMBINER_MODE_BITS) - 1));
			insert_label(cmd, "  ABE: %u", (state.blend_mode & BLEND_MODE_ABE_BIT) ? 1 : 0);
			insert_label(cmd, "  DATE: %u", (state.blend_mode & BLEND_MODE_DATE_BIT) ? 1 : 0);
			insert_label(cmd, "  DATM: %u", (state.blend_mode & BLEND_MODE_DATM_BIT) ? 1 : 0);
			insert_label(cmd, "  DTHE: %u", (state.blend_mode & BLEND_MODE_DTHE_BIT) ? 1 : 0);
			insert_label(cmd, "  FBA: %u", (state.blend_mode & BLEND_MODE_FB_ALPHA_BIT) ? 1 : 0);
			insert_label(cmd, "  PABE: %u", (state.blend_mode & BLEND_MODE_PABE_BIT) ? 1 : 0);
			insert_label(cmd, "  ATE: %u", (state.blend_mode & BLEND_MODE_ATE_BIT) ? 1 : 0);
			insert_label(cmd, "  ATEMODE: %u", (state.blend_mode >> BLEND_MODE_ATE_MODE_OFFSET) &
			                                   ((1u << BLEND_MODE_ATE_MODE_BITS) - 1u));
			insert_label(cmd, "  AFAIL: %u", (state.blend_mode >> BLEND_MODE_AFAIL_MODE_OFFSET) &
			                                 ((1u << BLEND_MODE_AFAIL_MODE_BITS) - 1u));
			insert_label(cmd, "  COLCLAMP: %u", (state.blend_mode & BLEND_MODE_COLCLAMP_BIT) ? 1 : 0);
			insert_label(cmd, "  A: %u",
			             (state.blend_mode >> BLEND_MODE_A_MODE_OFFSET) & ((1u << BLEND_MODE_A_MODE_BITS) - 1u));
			insert_label(cmd, "  B: %u",
			             (state.blend_mode >> BLEND_MODE_B_MODE_OFFSET) & ((1u << BLEND_MODE_B_MODE_BITS) - 1u));
			insert_label(cmd, "  C: %u",
			             (state.blend_mode >> BLEND_MODE_C_MODE_OFFSET) & ((1u << BLEND_MODE_C_MODE_BITS) - 1u));
			insert_label(cmd, "  D: %u",
			             (state.blend_mode >> BLEND_MODE_D_MODE_OFFSET) & ((1u << BLEND_MODE_D_MODE_BITS) - 1u));
			insert_label(cmd, "  DIMX: %016llx",
			             (static_cast<unsigned long long>(state.dimx.y) << 32) | state.dimx.x);
			cmd.end_region();
		}
	}

	dispatch_shading(cmd, rp, instance, base_primitive, num_primitives);

	if (device->consumes_debug_markers())
		cmd.end_region();

	work_list_single_sample = {};
	work_list_super_sample = {};

	cmd.set_specialization_constant_mask(0);

	stats.num_render_passes++;
}

static bool page_rect_overlaps(const PageRect &a, const PageRect &b)
{
	// TODO: Ignore page wrapping for now ...
	uint32_t a_start_page = a.base_page;
	uint32_t a_end_page = a.base_page + (a.page_height - 1) * a.page_stride + a.page_width - 1;

	uint32_t b_start_page = b.base_page;
	uint32_t b_end_page = b.base_page + (b.page_height - 1) * b.page_stride + b.page_width - 1;

	uint32_t overlap_lo = std::max<uint32_t>(a_start_page, b_start_page);
	uint32_t overlap_hi = std::min<uint32_t>(a_end_page, b_end_page);

	return overlap_lo <= overlap_hi;
}

static bool instance_has_hazard(const RenderPass::Instance &a, const RenderPass::Instance &b,
                                const PageRect &a_fb_rect, const PageRect &a_z_rect,
                                const PageRect &b_fb_rect, const PageRect &b_z_rect)
{
	if (page_rect_overlaps(a_fb_rect, b_fb_rect))
		return true;
	if (b.z_sensitive && page_rect_overlaps(a_fb_rect, b_z_rect))
		return true;
	if (a.z_sensitive && page_rect_overlaps(b_fb_rect, a_z_rect))
		return true;
	if (a.z_sensitive && b.z_sensitive && (a.z_write || b.z_write) && page_rect_overlaps(a_z_rect, b_z_rect))
		return true;

	return false;
}

static bool compute_instance_hazard_mask(uint8_t (&mask)[MaxRenderPassInstances],
                                         const RenderPass::Instance *instance,
                                         uint32_t num_instances, uint32_t coarse_tile_size_log2, uint32_t vram_size)
{
	PageRect fb_rects[MaxRenderPassInstances];
	PageRect z_rects[MaxRenderPassInstances];
	memset(mask, 0, sizeof(mask));
	bool has_hazard = false;

	for (uint32_t i = 0; i < num_instances; i++)
	{
		const RenderPass::Instance &inst = instance[i];

		fb_rects[i] = compute_page_rect(inst.fb.frame.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE,
		                                inst.base_x, inst.base_y, inst.coarse_tiles_width << coarse_tile_size_log2,
		                                inst.coarse_tiles_height << coarse_tile_size_log2, inst.fb.frame.desc.FBW,
		                                inst.fb.frame.desc.PSM);

		if (inst.z_sensitive)
		{
			z_rects[i] = compute_page_rect(inst.fb.z.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE,
			                               inst.base_x, inst.base_y, inst.coarse_tiles_width << coarse_tile_size_log2,
			                               inst.coarse_tiles_height << coarse_tile_size_log2, inst.fb.frame.desc.FBW,
			                               inst.fb.z.desc.PSM);
		}
	}

	for (uint32_t i = 0; i < num_instances; i++)
	{
		for (uint32_t j = i + 1; j < num_instances; j++)
		{
			if (instance_has_hazard(instance[i], instance[j], fb_rects[i], z_rects[i], fb_rects[j], z_rects[j]))
			{
				mask[i] |= 1u << j;
				mask[j] |= 1u << i;
				has_hazard = true;
			}
		}
	}

	return has_hazard;
}

void GSRenderer::reserve_primitive_buffers(uint32_t num_primitives)
{
	reserve_attribute_scratch(num_primitives * 3 * sizeof(VertexPosition), buffers.pos_scratch);
	reserve_attribute_scratch(num_primitives * 3 * sizeof(VertexAttribute), buffers.attr_scratch);
	reserve_attribute_scratch(num_primitives * sizeof(PrimitiveAttribute), buffers.prim_scratch);

	{
		uint8_t *mapped = static_cast<uint8_t *>(device->map_host_buffer(*buffers.pos_scratch.buffer,
		                                                              Vulkan::MEMORY_ACCESS_WRITE_BIT));
		buffers.pos = reinterpret_cast<VertexPosition *>(mapped + buffers.pos_scratch.offset);
	}

	{
		uint8_t *mapped = static_cast<uint8_t *>(device->map_host_buffer(*buffers.attr_scratch.buffer,
		                                                              Vulkan::MEMORY_ACCESS_WRITE_BIT));
		buffers.attr = reinterpret_cast<VertexAttribute *>(mapped + buffers.attr_scratch.offset);
	}

	{
		uint8_t *mapped = static_cast<uint8_t *>(device->map_host_buffer(*buffers.prim_scratch.buffer,
		                                                              Vulkan::MEMORY_ACCESS_WRITE_BIT));
		buffers.prim = reinterpret_cast<PrimitiveAttribute *>(mapped + buffers.prim_scratch.offset);
	}
}

VertexPosition *GSRenderer::get_reserved_vertex_positions() const
{
	return buffers.pos;
}

VertexAttribute *GSRenderer::get_reserved_vertex_attributes() const
{
	return buffers.attr;
}

PrimitiveAttribute *GSRenderer::get_reserved_primitive_attributes() const
{
	return buffers.prim;
}

void GSRenderer::ensure_clear_cmd()
{
	// Attempted async compute here for binning, etc, but it's not very useful in practice.
	bool first_clear_cmd = !clear_cmd;
	ensure_command_buffer(clear_cmd, Vulkan::CommandBuffer::Type::Generic);
	if (first_clear_cmd)
		clear_cmd->begin_region("clear-memory");
}

void GSRenderer::flush_rendering(const RenderPass &rp)
{
	if (rp.num_primitives == 0)
		return;
	assert(rp.num_primitives <= MaxPrimitivesPerFlush);

	ensure_clear_cmd();

	ensure_command_buffer(triangle_setup_cmd, Vulkan::CommandBuffer::Type::Generic);
	bool needs_single_sample_heuristic = false;
	for (uint32_t i = 0; i < rp.num_instances; i++)
	{
		if (rp.instances[i].sampling_rate_y_log2 != 0)
		{
			ensure_command_buffer(heuristic_cmd, Vulkan::CommandBuffer::Type::Generic);
			needs_single_sample_heuristic = true;
			break;
		}
	}

	ensure_command_buffer(binning_cmd, Vulkan::CommandBuffer::Type::Generic);
	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	bind_textures(cmd, rp);
	bind_frame_resources(rp);
	allocate_scratch_buffers(cmd, rp);

	if (device->consumes_debug_markers())
		begin_region(*triangle_setup_cmd, "TriangleSetup %u", rp.label_key);
	dispatch_triangle_setup(*triangle_setup_cmd, rp);
	if (device->consumes_debug_markers())
		triangle_setup_cmd->end_region();

	if (needs_single_sample_heuristic)
	{
		if (device->consumes_debug_markers())
			begin_region(*heuristic_cmd, "Heuristic %u", rp.label_key);
		dispatch_single_sample_heuristic(*heuristic_cmd, rp);
		if (device->consumes_debug_markers())
			heuristic_cmd->end_region();
	}
	indirect_single_sample_heuristic = {};

	if (!texture_analysis.empty())
	{
		if (device->consumes_debug_markers())
			begin_region(*binning_cmd, "Texture analysis %u", rp.label_key);
		dispatch_texture_analysis(*binning_cmd, rp);
		if (device->consumes_debug_markers())
			binning_cmd->end_region();
		texture_analysis.clear();
	}

	// Flush rendering work.
	{

		if (rp.num_instances == 1)
		{
			flush_rendering(rp, 0, 0, rp.num_primitives);
		}
		else
		{
			uint8_t hazard_mask[MaxRenderPassInstances];
			bool has_hazards = compute_instance_hazard_mask(
					hazard_mask, rp.instances, rp.num_instances, rp.coarse_tile_size_log2, vram_size);

			if (has_hazards)
			{
				uint32_t active_instances = 0;
				uint32_t active_hazards = 0;
				uint32_t base_primitive = 0;

				for (uint32_t prim = 0; prim < rp.num_primitives; prim++)
				{
					uint32_t instance = (buffers.prim[prim].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
					                    ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

					if (active_hazards & (1u << instance))
					{
						// We have a hazard. Need to flush now. These can run in parallel.
						Util::for_each_bit(active_instances, [&](uint32_t bit)
						{
							flush_rendering(rp, bit, base_primitive, prim - base_primitive);
						});

						cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
						            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
						            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

						base_primitive = prim;
						active_instances = 0;
						active_hazards = 0;
					}

					active_instances |= 1u << instance;
					active_hazards |= hazard_mask[instance];
				}

				// Flush the rest now.
				Util::for_each_bit(active_instances, [&](uint32_t bit)
				{
					flush_rendering(rp, bit, base_primitive, rp.num_primitives - base_primitive);
				});
			}
			else
			{
				// This really matters if we need to deal with workarounds of any kind like Color/Z aliasing.
				// Compute effective stepping range.

				uint32_t prim_lo[MaxRenderPassInstances];
				uint32_t prim_hi[MaxRenderPassInstances];

				for (uint32_t i = 0; i < rp.num_instances; i++)
				{
					prim_lo[i] = UINT32_MAX;
					prim_hi[i] = 0;
				}

				for (uint32_t prim = 0; prim < rp.num_primitives; prim++)
				{
					uint32_t instance = (buffers.prim[prim].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
					                    ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

					if (prim_lo[instance] == UINT32_MAX)
						prim_lo[instance] = prim;
					prim_hi[instance] = prim;
				}

				for (uint32_t i = 0; i < rp.num_instances; i++)
					if (prim_lo[i] != UINT32_MAX)
						flush_rendering(rp, i, prim_lo[i], prim_hi[i] - prim_lo[i] + 1);
			}
		}

		cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		            VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
		            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
		            VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
		            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

		stats.num_primitives += rp.num_primitives;
		check_flush_stats();
	}

	move_image_handles_to_slab();
}

uint32_t GSRenderer::recycled_image_bucket(uint32_t width, uint32_t height, uint32_t levels, uint32_t layers)
{
	return (width * 31u + height * 17u + levels * 7u + layers) & (RECYCLED_IMAGE_BUCKETS - 1);
}

/* The size an image counts for in the slab: its base level, as before. */
VkDeviceSize GSRenderer::recycled_image_size(uint32_t width, uint32_t height, uint32_t layers)
{
	return (VkDeviceSize)width * height * layers * sizeof(uint32_t);
}

Vulkan::ImageHandle GSRenderer::pull_image_handle_from_slab(
	uint32_t width, uint32_t height,
	uint32_t levels, uint32_t samples)
{
	const uint32_t layers = samples > 1 ? samples + 1 : 1;
	std::vector<RecycledImage> &pool = recycled_image_pool[recycled_image_bucket(width, height, levels, layers)];
	size_t i;

	if (width == 0 || height == 0 || width > RECYCLED_IMAGE_MAX_DIM || height > RECYCLED_IMAGE_MAX_DIM)
		return {};

	assert(levels == 1 || samples == 1);
	assert(levels > 0);

	/* The newest first: the last given up is the likeliest still warm. */
	for (i = pool.size(); i-- > 0;)
	{
		RecycledImage &entry = pool[i];
		Vulkan::ImageHandle res;
		if (entry.width != width || entry.height != height || entry.levels != levels || entry.layers != layers)
			continue;
		res = std::move(entry.image);
		assert(total_image_slab_size >= recycled_image_size(width, height, layers));
		total_image_slab_size -= recycled_image_size(width, height, layers);
		if (i + 1 != pool.size())
			pool[i] = std::move(pool.back());
		pool.pop_back();
		return res;
	}
	return {};
}

void GSRenderer::move_image_handles_to_slab()
{
	size_t i;
	for (i = 0; i < recycled_image_handles.size(); i++)
	{
		Vulkan::ImageHandle &handle = recycled_image_handles[i];
		RecycledImage entry;
		entry.width = handle->get_width();
		entry.height = handle->get_height();
		entry.levels = handle->get_create_info().levels;
		entry.layers = handle->get_create_info().layers;
		std::vector<RecycledImage> &pool = recycled_image_pool[recycled_image_bucket(entry.width, entry.height, entry.levels, entry.layers)];
		/* A full bucket gives up its oldest, never grows. */
		if (pool.size() == RECYCLED_IMAGE_BUCKET_ROOM)
		{
			total_image_slab_size -= recycled_image_size(pool.front().width, pool.front().height, pool.front().layers);
			pool.erase(pool.begin());
		}
		total_image_slab_size += recycled_image_size(entry.width, entry.height, entry.layers);
		entry.image = std::move(handle);
		pool.push_back(std::move(entry));
	}
	recycled_image_handles.clear();

	if (total_image_slab_size > image_slab_high_water_mark)
	{
		image_slab_high_water_mark = total_image_slab_size;
	}

	// If we end up exhausting this pool, just flush everything and start over, no need to be more clever about it.
	// Shouldn't happen in normal use.
	if (total_image_slab_size > max_image_slab_size)
	{
		flush_slab_cache();

	}
}

void GSRenderer::flush_slab_cache()
{
	uint32_t b;
	for (b = 0; b < RECYCLED_IMAGE_BUCKETS; b++)
		recycled_image_pool[b].clear();
	total_image_slab_size = 0;
}

void GSRenderer::mark_clut_read(uint32_t clut_instance)
{
	// We only care about the latest upload w.r.t. usage.
	// A new CLUT upload will mark all older uploads as fully committed.
	if (clut_instance == next_clut_instance)
		last_clut_update_is_read = true;
}

bool PaletteUploadDescriptor::fully_replaces_clut_upload(const PaletteUploadDescriptor &old) const
{
	bool is_8bit = tex0.desc.PSM == PSMT8 || tex0.desc.PSM == PSMT8H;
	bool old_is_8bit = old.tex0.desc.PSM == PSMT8 || old.tex0.desc.PSM == PSMT8H;

	// Technically we could just check that new write just covers all of old's footprint, but that's too cumbersome.
	// A straight equal check is sufficient.
	return old.tex0.desc.CPSM == tex0.desc.CPSM &&
	       old.tex0.desc.CSA == tex0.desc.CSA &&
	       is_8bit == old_is_8bit;
}

void GSRenderer::rewind_clut_instance(uint32_t index)
{
	assert(palette_uploads.empty());

	if (index != next_clut_instance)
	{
		PageRectCLUT clut = {};
		clut.csa_mask = UINT32_MAX;
		tracker.register_cached_clut_clobber(clut);
		tracker.invalidate_texture_cache(index);
	}

	base_clut_instance = index;
	next_clut_instance = index;
}

uint32_t GSRenderer::update_palette_cache(const PaletteUploadDescriptor &desc)
{
	if (!last_clut_update_is_read && !palette_uploads.empty() &&
	    desc.fully_replaces_clut_upload(palette_uploads.back()))
	{
		uint32_t old_incoming = palette_uploads.back().incoming_clut_instance;
		palette_uploads.back() = desc;
		palette_uploads.back().incoming_clut_instance = old_incoming;
	}
	else
	{
		next_clut_instance = (next_clut_instance + 1) % CLUTInstances;
		palette_uploads.push_back(desc);
		stats.num_palette_updates++;
		check_flush_stats();
	}

	last_clut_update_is_read = false;
	return next_clut_instance;
}

void GSRenderer::dispatch_texture_analysis(Vulkan::CommandBuffer &cmd, const RenderPass &rp)
{
	cmd.enable_subgroup_size_control(false);
	cmd.set_specialization_constant_mask(0);
	cmd.set_program(shaders.sampler_feedback);
	memcpy(cmd.allocate_typed_constant_data<TextureAnalysis>(1, 0, texture_analysis.size()),
	       texture_analysis.data(),
	       texture_analysis.size() * sizeof(TextureAnalysis));

	memcpy(cmd.allocate_typed_constant_data<StateVector>(
			       0, BINDING_STATE_VECTORS, std::max<uint32_t>(1, rp.num_states)),
	       rp.states, rp.num_states * sizeof(StateVector));

	VK_ASSERT(rp.num_textures <= MaxTextures);
	TexInfo *tex_infos = cmd.allocate_typed_constant_data<TexInfo>(
			0, BINDING_TEXTURE_INFO, std::max<uint32_t>(1, rp.num_textures));
	for (uint32_t i = 0; i < rp.num_textures; i++)
		tex_infos[i] = rp.textures[i].info;

	uint32_t ssaa_sample_offset = 0;
	for (uint32_t i = 0; i < rp.num_instances; i++)
	{
		uint32_t max_local_coord = 1u << rp.instances[i].sampling_rate_y_log2;
		max_local_coord--;
		max_local_coord <<= (PGS_RASTER_SUBSAMPLE_BITS - rp.instances[i].sampling_rate_y_log2);
		ssaa_sample_offset = std::max<uint32_t>(ssaa_sample_offset, max_local_coord);
	}

	struct
	{
		uint32_t num_primitives;
		uint32_t num_textures;
		uint32_t ssaa_sample_offset;
	} push = { rp.num_primitives, uint32_t(texture_analysis.size()), ssaa_sample_offset };
	cmd.push_constants(&push, 0, sizeof(push));
	cmd.dispatch((rp.num_primitives + 255) / 256, 1, 1);
}

/* The CLUT format an upload pipeline is built for: upload.comp reads it
 * for a palette only, and then only whether it is 16-bit; one value for
 * each, so TEX0.CPSM's other bits make no variant of their own. */
static uint32_t upload_clut_format(uint32_t psm, uint32_t cpsm)
{
	if (psm != PSMT8 && psm != PSMT8H && psm != PSMT4 && psm != PSMT4HH && psm != PSMT4HL)
		return 0;
	return (cpsm == PSMCT16 || cpsm == PSMCT16S) ? PSMCT16 : PSMCT32;
}

void GSRenderer::upload_texture(const TextureUpload &upload)
{
	const TextureDescriptor &desc = upload.desc;
	const Vulkan::Image &img = *upload.image;
	const Scratch &scratch = upload.scratch;
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	uint32_t levels = img.get_create_info().levels;
	cmd.set_program(upload_programs[int(upload.desc.samples > 1)]);
	if (scratch.buffer)
		cmd.set_storage_buffer(0, 0, *scratch.buffer, scratch.offset, scratch.size);
	else
		cmd.set_storage_buffer(0, 0, *buffers.gpu);
	cmd.set_storage_buffer(0, BINDING_CLUT, *buffers.clut);

	if (upload.desc.samples > 1 && scratch.buffer)
	{
		LOGE("CPU scratch upload with super-sampling should never happen ...\n");
		return;
	}

	if (upload.indirection.buffer)
		cmd.set_storage_buffer(0, 2, *upload.indirection.buffer, upload.indirection.offset, upload.indirection.size);
	else
		cmd.set_storage_buffer(0, 2, *buffers.gpu);

	struct UploadInfo
	{
		uint32_t off_x, off_y;
		uint32_t width, height;
		uint32_t addr_block;
		uint32_t stride_block;
		uint32_t clut_offset;
		uint32_t aem;
		uint32_t ta0;
		uint32_t ta1;
		uint32_t instance;
		uint32_t umsk, ufix, vmsk, vfix;
	};

	UploadInfo info = {};

	info.off_x = desc.rect.x;
	info.off_y = desc.rect.y;
	info.clut_offset = uint32_t(desc.tex0.desc.CSA);
	info.aem = uint32_t(desc.texa.desc.AEM);
	info.ta0 = uint32_t(desc.texa.desc.TA0);
	info.ta1 = uint32_t(desc.texa.desc.TA1);
	info.instance = desc.palette_bank;
	info.umsk = UINT32_MAX;
	info.vmsk = UINT32_MAX;

	bool s_region_repeat = uint32_t(desc.clamp.desc.WMS) == CLAMPBits::REGION_REPEAT;
	bool t_region_repeat = uint32_t(desc.clamp.desc.WMT) == CLAMPBits::REGION_REPEAT;

	if (s_region_repeat)
	{
		info.umsk = uint32_t(desc.clamp.desc.MINU);
		info.ufix = uint32_t(desc.clamp.desc.MAXU);
	}

	if (t_region_repeat)
	{
		info.vmsk = uint32_t(desc.clamp.desc.MINV);
		info.vfix = uint32_t(desc.clamp.desc.MAXV);
	}

	const struct
	{
		uint32_t addr, stride;
	} table[] = {
		{ uint32_t(rr5_render_texture_base(desc.tex0.bits, field_display_width)), uint32_t(desc.tex0.desc.TBW) },
		{ uint32_t(desc.miptbp1_3.desc.TBP1), uint32_t(desc.miptbp1_3.desc.TBW1) },
		{ uint32_t(desc.miptbp1_3.desc.TBP2), uint32_t(desc.miptbp1_3.desc.TBW2) },
		{ uint32_t(desc.miptbp1_3.desc.TBP3), uint32_t(desc.miptbp1_3.desc.TBW3) },
		{ uint32_t(desc.miptbp4_6.desc.TBP1), uint32_t(desc.miptbp4_6.desc.TBW1) },
		{ uint32_t(desc.miptbp4_6.desc.TBP2), uint32_t(desc.miptbp4_6.desc.TBW2) },
		{ uint32_t(desc.miptbp4_6.desc.TBP3), uint32_t(desc.miptbp4_6.desc.TBW3) },
	};

	cmd.enable_subgroup_size_control(false);
	cmd.set_specialization_constant_mask(0xf);
	cmd.set_specialization_constant(0, uint32_t(desc.tex0.desc.PSM));
	cmd.set_specialization_constant(2, upload_clut_format(uint32_t(desc.tex0.desc.PSM), uint32_t(desc.tex0.desc.CPSM)));
	cmd.set_specialization_constant(3, bool(upload.indirection.buffer));

	// Makes it feasible to handle REGION_CLAMP where we only access one page, but at an offset.
	if (scratch.buffer)
		cmd.set_specialization_constant(1, PageSize - 1);
	else
		cmd.set_specialization_constant(1, vram_size - 1);

	for (uint32_t level = 0; level < levels; level++)
	{
		info.addr_block = table[level].addr;
		info.stride_block = table[level].stride;
		info.width = img.get_width(level);
		info.height = img.get_height(level);

		if (device->consumes_debug_markers())
		{
			insert_label(cmd,
			             "%s mip %u%s - 0x%x - %s - %u x %u (stride %u) + (%u, %u) - CPSM %s - CSA %u - bank %u / %u - %016llx",
			             (scratch.buffer ? "CPU" : "GPU"),
			             level, upload.desc.samples > 1 ? " (SSAA)" : "",
			             info.addr_block * PGS_BLOCK_ALIGNMENT_BYTES,
			             psm_to_str(uint32_t(desc.tex0.desc.PSM)),
			             info.width, info.height, info.stride_block * PGS_BUFFER_WIDTH_SCALE,
			             info.off_x, info.off_y,
			             psm_to_str(uint32_t(desc.tex0.desc.CPSM)),
			             uint32_t(desc.tex0.desc.CSA),
			             desc.palette_bank, desc.latest_palette_bank,
			             static_cast<unsigned long long>(desc.hash));

			insert_label(cmd, "  AEM: %u, TA0: 0x%x, TA1: 0x%x", info.aem, info.ta0, info.ta1);
		}

		cmd.set_storage_texture_level(0, 1, img.get_view(), level);
		cmd.push_constants(&info, 0, sizeof(info));

		if (upload.indirection.buffer)
			cmd.dispatch_indirect(*upload.indirection.indirect, upload.indirection.indirect_offset);
		else
			cmd.dispatch((info.width + 7) / 8, (info.height + 7) / 8, img.get_create_info().layers);

		if (levels > 1)
		{
			if (s_region_repeat)
			{
				info.ufix >>= 1;
				info.umsk >>= 1;
			}

			if (t_region_repeat)
			{
				info.vfix >>= 1;
				info.vmsk >>= 1;
			}

			info.off_x >>= 1;
			info.off_y >>= 1;
		}
	}

	cmd.set_specialization_constant_mask(0);
}

void GSRenderer::init_luts()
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

	float lut[256];
	for (int i = 0; i < 256; i++)
		lut[i] = 1.0f / (1.0f + (float(i) + 0.5f) / 256.0f);

	Vulkan::BufferCreateInfo buf_info = {};
	buf_info.size = sizeof(rcp_tab);
	buf_info.domain = Vulkan::BufferDomain::Device;
	buf_info.usage = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
	buffers.fixed_rcp_lut = device->create_buffer(buf_info, rcp_tab);

	Vulkan::BufferViewCreateInfo view_info = {};
	view_info.offset = 0;
	view_info.range = VK_WHOLE_SIZE;
	view_info.format = VK_FORMAT_R8_UINT;
	view_info.buffer = buffers.fixed_rcp_lut.get();
	buffers.fixed_rcp_lut_view = device->create_buffer_view(view_info);

	buf_info.size = sizeof(lut);
	buffers.float_rcp_lut = device->create_buffer(buf_info, lut);
	view_info.format = VK_FORMAT_R32_SFLOAT;
	view_info.buffer = buffers.float_rcp_lut.get();
	buffers.float_rcp_lut_view = device->create_buffer_view(view_info);
}

void GSRenderer::flush_palette_upload()
{
	if (palette_uploads.empty())
		return;

	Vulkan::CommandBuffer &cmd = *direct_cmd;
	cmd.enable_subgroup_size_control(false);
	cmd.set_program(clut_write_program);
	cmd.set_specialization_constant_mask(1);
	cmd.set_specialization_constant(0, vram_size - 1);

	cmd.set_storage_buffer(0, 0, *buffers.gpu);
	cmd.set_storage_buffer(0, BINDING_CLUT, *buffers.clut);
	CLUTDescriptor *desc = cmd.allocate_typed_constant_data<CLUTDescriptor>(0, 1, palette_uploads.size());

	CLUTDescriptor clut_desc = {};

	uint32_t instance = (base_clut_instance + 1) % CLUTInstances;

	for (PaletteUploadDescriptor &upload : palette_uploads)
	{
		clut_desc.tex_format = uint32_t(upload.tex0.desc.PSM);
		clut_desc.format = uint32_t(upload.tex0.desc.CPSM);
		clut_desc.base_pointer = uint32_t(upload.tex0.desc.CBP);
		clut_desc.instance = instance;
		clut_desc.co_uv = uint32_t(upload.texclut.desc.COU) | (uint32_t(upload.texclut.desc.COV) << 16);
		clut_desc.cbw = uint32_t(upload.texclut.desc.CBW);
		clut_desc.csa = uint32_t(upload.tex0.desc.CSA);
		clut_desc.csm = uint32_t(upload.tex0.desc.CSM);
		clut_desc.csm2_x_bias = upload.csm2_x_bias;
		clut_desc.csm2_x_offsets.x = upload.csm2_x_offsets[0];
		clut_desc.csm2_x_offsets.y = upload.csm2_x_offsets[1];
		clut_desc.csm2_x_offsets.z = upload.csm2_x_offsets[2];
		clut_desc.csm2_x_offsets.w = upload.csm2_x_offsets[3];
		clut_desc.csm1_reference_base = upload.csm1_reference_base;
		clut_desc.csm1_mask = upload.csm1_mask;

		if (!clut_desc.csm)
		{
			// CSM1
			clut_desc.co_uv = 0;
			clut_desc.cbw = 0;
		}

		instance = (instance + 1) % CLUTInstances;
		*desc++ = clut_desc;
	}

	struct Push
	{
		uint32_t count;
		uint32_t read_index;
		uint32_t wg_offset;
	};

	cmd.begin_region("flush-palette-upload");

	if (device->consumes_debug_markers())
	{
		for (size_t i = 0, n = palette_uploads.size(); i < n; i++)
		{
			PaletteUploadDescriptor &upload = palette_uploads[i];
			insert_label(cmd, "Bank %u - 0x%x - %s - %u colors - CSA %u - CSM %u - COU/V %u, %u - bias %u, incoming %u",
			             uint32_t(base_clut_instance + 1 + i) % CLUTInstances,
			             uint32_t(upload.tex0.desc.CBP) * PGS_BLOCK_ALIGNMENT_BYTES,
			             psm_to_str(uint32_t(upload.tex0.desc.CPSM)),
			             ((uint32_t(upload.tex0.desc.PSM) == PSMT8 ||
			               uint32_t(upload.tex0.desc.PSM) == PSMT8H) ? 256 : 16),
			             uint32_t(upload.tex0.desc.CSA),
			             uint32_t(upload.tex0.desc.CSM),
			             upload.texclut.desc.COU * 16,
			             upload.texclut.desc.COV,
			             upload.csm2_x_bias, upload.incoming_clut_instance);
		}
	}

	Push push = {};
	push.read_index = palette_uploads[0].incoming_clut_instance;

	size_t next_begin_index = 0;

	for (size_t i = 0, n = palette_uploads.size(); i < n; i++)
	{
		TEX0Bits &clut = palette_uploads[i].tex0.desc;

		uint32_t write_clut_index = (base_clut_instance + 1 + i) % CLUTInstances;
		bool full_replacement = clut.CSA == 0 && clut.CPSM == PSMCT32 && get_bits_per_pixel(clut.PSM) == 8;
		bool out_of_order_read = (palette_uploads[i].incoming_clut_instance + 1) % CLUTInstances != write_clut_index;

		assert(write_clut_index != palette_uploads[i].incoming_clut_instance);

		if (full_replacement || out_of_order_read)
		{
			if (i != next_begin_index)
			{
				// Flush all pending work.
				push.count = uint32_t(i - next_begin_index);
				push.wg_offset = next_begin_index;
				cmd.push_constants(&push, 0, sizeof(push));
				if (device->consumes_debug_markers())
					insert_label(cmd, "Split [%u, %u)", push.wg_offset, push.wg_offset + push.count);

				cmd.dispatch(1, 1, 1);

				if (out_of_order_read)
				{
					cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
					            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
				}
			}

			next_begin_index = i;
		}

		if (full_replacement)
		{
			// This will overwrite the full CLUT, so can split dispatch.
			// The next batch will start with a full CLUT clear, so no need to read from CLUT.
			push.read_index = UINT32_MAX;
		}
		else if (out_of_order_read)
		{
			push.read_index = palette_uploads[i].incoming_clut_instance;
			insert_label(cmd, "Hazard - incoming %u", push.read_index);
		}
	}

	push.count = uint32_t(palette_uploads.size() - next_begin_index);
	push.wg_offset = next_begin_index;
	cmd.push_constants(&push, 0, sizeof(push));
	if (device->consumes_debug_markers())
		insert_label(cmd, "Split [%u, %u)", push.wg_offset, push.wg_offset + push.count);
	cmd.dispatch(1, 1, 1);

	cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
	cmd.end_region();
	cmd.set_specialization_constant_mask(0);

	base_clut_instance = next_clut_instance;
	palette_uploads.clear();
}

void GSRenderer::flush_cache_upload()
{
	tracker.clear_cache_pages();

	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	flush_palette_upload();
	if (texture_uploads.empty())
		return;

	Vulkan::CommandBuffer &cmd = *direct_cmd;

	VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	dep.imageMemoryBarrierCount = pre_image_barriers.size();
	dep.pImageMemoryBarriers = pre_image_barriers.data();
	cmd.barrier(dep);

	cmd.begin_region("cache-upload");
	// TODO: We could potentially sort this based on shader key to avoid some context rolls, but eeeeeh.
	for (TextureUpload &upload : texture_uploads)
		upload_texture(upload);

	cmd.end_region();

	dep.imageMemoryBarrierCount = post_image_barriers.size();
	dep.pImageMemoryBarriers = post_image_barriers.data();
	cmd.barrier(dep);

	texture_uploads.clear();
	pre_image_barriers.clear();
	post_image_barriers.clear();
}

void GSRenderer::mark_shadow_page_sync(uint32_t page_index)
{
	sync_vram_shadow_pages[page_index / 32u] |= 1u << (page_index & 31u);
}

void GSRenderer::flush_transfer()
{
	tracker.clear_copy_pages();
	total_stats.num_copy_threads += stats.num_copy_threads;
	stats.num_copy_threads = 0;

	if (pending_copies.empty())
		return;

	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	cmd.begin_region("vram-copy");

	cmd.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
	            VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
				VK_ACCESS_TRANSFER_WRITE_BIT);

	// Prepare atomic buffer for a new linked list setup.
	{
		RangeMerger merger;
		VkDeviceSize offset, range;
		uint32_t bits, bit;
		range_merger_init(&merger);

		cmd.begin_region("reset-vram-copy-state");
		// Reset atomic counter.
		cmd.fill_buffer(*buffers.vram_copy_atomics, 0, 0, PGS_VALID_PAGE_COPY_WRITE_OFFSET);
		// Reset hazard exist bitfield.
		cmd.fill_buffer(*buffers.vram_copy_atomics, 0, PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET + vram_size, vram_size / 32);

#if 0
		// For safety reasons, make absolutely sure it's safe to traverse the linked list.
		assert(PGS_VALID_PAGE_COPY_WRITE_OFFSET + vram_copy_write_pages.size() * sizeof(uint32_t) <= PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET);
		cmd.update_buffer_inline(*buffers.vram_copy_atomics, PGS_VALID_PAGE_COPY_WRITE_OFFSET,
		                         vram_copy_write_pages.size() * sizeof(uint32_t), vram_copy_write_pages.data());
#endif

		for (size_t i = 0, n = vram_copy_write_pages.size(); i < n; i++)
		{
			for (bits = vram_copy_write_pages[i]; bits; bits &= bits - 1)
			{
				bit = Util::trailing_zeroes(bits);
				if (range_merger_push(&merger, VkDeviceSize(i * 32 + bit) * PageSize, PageSize, &offset, &range))
					cmd.fill_buffer(*buffers.vram_copy_atomics, UINT32_MAX, offset + PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET, range);
			}
			vram_copy_write_pages[i] = 0;
		}

		if (range_merger_flush(&merger, &offset, &range))
			cmd.fill_buffer(*buffers.vram_copy_atomics, UINT32_MAX, offset + PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET, range);
		cmd.end_region();
	}

	// Upper half of VRAM is reserved for read-only caching.
	{
		VkDeviceSize read_only_offset = buffers.gpu->get_create_info().size / 2;
		RangeMerger merger;
		VkDeviceSize offset, range;
		uint32_t bits, bit;

		range_merger_init(&merger);
		cmd.begin_region("shadow-vram-cache");
		for (size_t i = 0, n = sync_vram_shadow_pages.size(); i < n; i++)
		{
			for (bits = sync_vram_shadow_pages[i]; bits; bits &= bits - 1)
			{
				bit = Util::trailing_zeroes(bits);
				if (range_merger_push(&merger, VkDeviceSize(i * 32 + bit) * PageSize, PageSize, &offset, &range))
					cmd.copy_buffer(*buffers.gpu, offset + read_only_offset, *buffers.gpu, offset, range);
			}
			sync_vram_shadow_pages[i] = 0;
		}

		if (range_merger_flush(&merger, &offset, &range))
			cmd.copy_buffer(*buffers.gpu, offset + read_only_offset, *buffers.gpu, offset, range);
		cmd.end_region();
	}

	cmd.barrier(VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
	            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);

	TransferDescriptor *ubo = cmd.allocate_typed_constant_data<TransferDescriptor>(0, 3, pending_copies.size());
	uint32_t copy_index = 0;
	for (CopyDescriptorPayload &copy : pending_copies)
	{
		CopyDescriptor &desc = copy.copy;
		ubo->width = desc.trxreg.desc.RRW;
		ubo->height = desc.trxreg.desc.RRH;
		ubo->dest_x = desc.trxpos.desc.DSAX;
		ubo->dest_y = desc.trxpos.desc.DSAY;
		ubo->source_x = desc.trxpos.desc.SSAX;
		ubo->source_y = desc.trxpos.desc.SSAY;
		ubo->source_addr = desc.bitbltbuf.desc.SBP;
		ubo->dest_addr = desc.bitbltbuf.desc.DBP;
		ubo->source_stride = desc.bitbltbuf.desc.SBW;
		ubo->dest_stride = desc.bitbltbuf.desc.DBW;
		ubo->host_offset_qwords = desc.host_data_size_offset / sizeof(uint64_t);
		ubo->dispatch_order = copy_index++;

		// Use BDA to get bindless buffers.
		// We handle robustness anyway, so this is fine.
		// Without BDA, an offset into the buffer emit_copy_vram binds.
		if (desc.trxdir.desc.XDIR == HOST_TO_LOCAL)
		{
			ubo->source_bda = (use_bda ? copy.alloc.buffer->get_device_address() : 0) +
			                  copy.alloc.offset - copy.host_base;
			ubo->source_size = desc.host_data_size;
		}
		else
		{
			VkDeviceSize offset = copy.copy.needs_shadow_vram ? buffers.gpu->get_create_info().size / 2 : 0;
			ubo->source_bda = (use_bda ? buffers.gpu->get_device_address() : 0) + offset;
			ubo->source_size = UINT32_MAX;
		}

		ubo->source_psm = desc.bitbltbuf.desc.SPSM;
		ubo++;
	}

	// Sort and batch copy work that uses same shader.
	uint32_t dispatch_order[MaxPendingCopiesWithoutFlush];
	struct
	{
		uint32_t offset;
		uint32_t range;
	} dispatches[MaxPendingCopiesWithoutFlush];
	uint32_t num_dispatches = 1;

	for (size_t i = 0, n = pending_copies.size(); i < n; i++)
		dispatch_order[i] = i;

	/* Without buffer device address, a dispatch reads one bound source
	 * buffer, so copies are batched by it too. */
	std::sort(dispatch_order, dispatch_order + pending_copies.size(), [&](uint32_t a, uint32_t b) {
		uint32_t key_a = copy_pipeline_key(pending_copies[a].copy);
		uint32_t key_b = copy_pipeline_key(pending_copies[b].copy);
		if (key_a != key_b || use_bda)
			return key_a < key_b;
		return std::less<const Vulkan::Buffer *>()(copy_source_buffer(pending_copies[a]),
		                                           copy_source_buffer(pending_copies[b]));
	});

	uint32_t current_key = copy_pipeline_key(pending_copies[dispatch_order[0]].copy);
	const Vulkan::Buffer *current_source = use_bda ? nullptr : copy_source_buffer(pending_copies[dispatch_order[0]]);
	dispatches[0] = { 0, 1 };

	for (size_t i = 1, n = pending_copies.size(); i < n; i++)
	{
		uint32_t next_key = copy_pipeline_key(pending_copies[dispatch_order[i]].copy);
		const Vulkan::Buffer *next_source = use_bda ? nullptr : copy_source_buffer(pending_copies[dispatch_order[i]]);
		if (next_key == current_key && next_source == current_source)
		{
			dispatches[num_dispatches - 1].range++;
		}
		else
		{
			dispatches[num_dispatches].offset = i;
			dispatches[num_dispatches].range = 1;
			num_dispatches++;
			current_key = next_key;
			current_source = next_source;
		}
	}

	// Sort copies by pipeline key.

	cmd.begin_region("prepare-copy");
	for (uint32_t i = 0; i < num_dispatches; i++)
		emit_copy_vram(cmd, dispatch_order + dispatches[i].offset, dispatches[i].range, true);
	cmd.end_region();

	cmd.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);

	cmd.begin_region("actual-copy");
	for (uint32_t i = 0; i < num_dispatches; i++)
		emit_copy_vram(cmd, dispatch_order + dispatches[i].offset, dispatches[i].range, false);
	cmd.end_region();

	pending_copies.clear();

	cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
	            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
	            VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);

	cmd.end_region();
}

void GSRenderer::transfer_overlap_barrier()
{
	flush_transfer();
	stats.num_copy_barriers++;
}

void GSRenderer::sample_crtc_circuit(Vulkan::CommandBuffer &cmd, const Vulkan::Image &img, const DISPFBBits &dispfb,
                                     const SamplingRect &rect, uint32_t super_samples,
                                     uint32_t scale_x_log2, uint32_t scale_y_log2, bool filtered,
                                     const Vulkan::Image *promoted)
{
	// A kept image was sampled by the previous merge; order that read
	// before this write.
	cmd.image_barrier(img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
	                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

	Vulkan::RenderPassInfo rp_info;
	rp_info.num_color_attachments = 1;
	rp_info.color_attachments[0] = &img.get_view();
	rp_info.store_attachments = 1u << 0;
	if (memcmp(&rect.valid_extent, &rect.image_extent, sizeof(VkExtent2D)) != 0)
		rp_info.clear_attachments = 1u << 0;
	cmd.begin_render_pass(rp_info);

	cmd.set_opaque_sprite_state();
	cmd.set_program(sample_quad[promoted ? 1 : 0]);
	if (promoted)
		cmd.set_texture(0, 0, promoted->get_view());
	else
		cmd.set_storage_buffer(0, 0, *buffers.gpu);

	VkExtent2D valid_extent = rect.valid_extent;
	if (super_samples > 1)
	{
		valid_extent.width <<= scale_x_log2;
		valid_extent.height <<= scale_y_log2;
	}
	cmd.set_scissor({{ 0, 0 }, valid_extent });

	cmd.set_specialization_constant_mask(0x7);
	cmd.set_specialization_constant(0, uint32_t(dispfb.PSM));
	cmd.set_specialization_constant(1, vram_size - 1);
	cmd.set_specialization_constant(2, super_samples);

	struct Registers
	{
		uint32_t fbp;
		uint32_t fbw;
		uint32_t dbx;
		uint32_t dby;
		uint32_t phase;
		uint32_t phase_stride;
	} push = {};

	push.fbp = uint32_t(dispfb.page(vram_size));
	push.fbw = uint32_t(dispfb.FBW);
	push.dbx = uint32_t(dispfb.DBX);
	push.dby = uint32_t(dispfb.DBY);
	push.phase = rect.phase_offset;
	// The upper half of phase_stride carries the per-axis scanout scale
	// log2s (X in bits 16..19, Y in bits 20..23) and the tent filter flag
	// (bit 24) so the push layout (and the serialized reflection for it)
	// stays unchanged.
	push.phase_stride = rect.phase_stride | (scale_x_log2 << 16) | (scale_y_log2 << 20) |
	                    (uint32_t(filtered) << 24);
	cmd.push_constants(&push, 0, sizeof(push));

	cmd.draw(3);

	cmd.end_render_pass();
}

GSRenderer::SamplingRect GSRenderer::compute_circuit_rect(const PrivRegisterState &priv, uint32_t phase,
                                                          const DISPLAYBits &display, bool force_progressive,
                                                          const Vulkan::Image *promoted)
{
	SamplingRect rect = {};

	bool is_interlaced = priv.smode2.INT;
	bool alternative_sampling = is_interlaced && !priv.smode2.FFMD;

	if (alternative_sampling && force_progressive)
		is_interlaced = false;

	uint32_t DW = display.DW + 1;
	uint32_t DH = display.DH + 1;
	uint32_t MAGH = display.MAGH + 1;
	uint32_t MAGV = display.MAGV + 1;

	if (promoted)
	{
		DW = promoted->get_width() * MAGH;
		DH = promoted->get_height() * MAGV;
	}

	rect.image_extent.width = DW / MAGH;
	rect.image_extent.height = DH / MAGV;

	rect.valid_extent.width = rect.image_extent.width;

	if (is_interlaced)
	{
		// No idea if this makes sense. Seems to create same effect as using DY 0/1 in EN1 and EN2.
		// In FFMD mode, just sample the field as-is.
		// If DY aligns with the interlacing face, we start sampling it right away.
		rect.phase_offset = alternative_sampling ? ((display.DY ^ phase) & 1) : 0;
		rect.phase_stride = alternative_sampling ? 2 : 1;
	}
	else
	{
		// Read as-is.
		rect.phase_offset = 0;
		rect.phase_stride = 1;
	}

	if (is_interlaced)
	{
		// Half-height render. Either we read every other line, or every line, but half height (FFMD).
		// Avoid sampling beyond what the game expects us to sample.
		rect.valid_extent.height = (rect.image_extent.height - rect.phase_offset + 1) >> 1;
		rect.image_extent.height = (rect.image_extent.height + 1) >> 1;
	}
	else
	{
		rect.valid_extent.height = rect.image_extent.height;
		// Round up to nearest even number since some games have an odd number of valid lines here.
		rect.image_extent.height = (rect.image_extent.height + 1) & ~1u;
	}

	return rect;
}

bool GSRenderer::scanout_is_interlaced(const PrivRegisterState &priv, const VSyncInfo &info) const
{
	bool force_progressive = info.force_progressive;
	bool is_interlaced = priv.smode2.INT;
	bool alternative_sampling = is_interlaced && !priv.smode2.FFMD;
	if (alternative_sampling && force_progressive)
		is_interlaced = false;
	return is_interlaced;
}

bool GSRenderer::vsync_can_skip(const PrivRegisterState &priv, const VSyncInfo &info) const
{
	return !scanout_is_interlaced(priv, info);
}

Vulkan::ImageHandle GSRenderer::acquire_scanout_image(Vulkan::ImageHandle &slot, const Vulkan::ImageCreateInfo &info,
                                                      std::vector<Vulkan::ImageHandle> *recycle)
{
	// The kept one first, then one the caller gave back, then a new one.
	// Every user of these images starts from VK_IMAGE_LAYOUT_UNDEFINED, so
	// whatever a reused image held is discarded, never read.
	if (slot && slot->get_width() == info.width && slot->get_height() == info.height)
		return slot;

	slot.reset();

	if (recycle)
	{
		for (size_t i = 0, n = recycle->size(); i < n; i++)
		{
			Util::IntrusivePtr<Vulkan::Image> &img = (*recycle)[i];
			if (img->get_width() == info.width && img->get_height() == info.height)
			{
				slot = std::move(img);
				if (i + 1 != n)
					img = std::move(recycle->back());
				recycle->pop_back();
				return slot;
			}
		}
	}

	slot = device->create_image(info);
	return slot;
}

ScanoutResult GSRenderer::vsync(const PrivRegisterState &priv, const VSyncInfo &info,
                                uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,
                                const Vulkan::Image *promoted1, const Vulkan::Image *promoted2)
{
	if (!device)
		return {};

	// Assume that all pending operations have been flushed.
	ensure_command_buffer(direct_cmd, Vulkan::CommandBuffer::Type::Generic);
	Vulkan::CommandBuffer &cmd = *direct_cmd;

	cmd.begin_region("vsync");

	Vulkan::ImageCreateInfo image_info = Vulkan::ImageCreateInfo::immutable_2d_image(1, 1, VK_FORMAT_R8G8B8A8_UNORM);
	image_info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

	Vulkan::ImageHandle circuit1, circuit2;

	const bool force_progressive = info.force_progressive;
	// True to include the overscan area.
	const bool overscan = info.overscan;
	// Tries to counteract field blending. It's just a blur that is overkill.
	const bool anti_blur = info.anti_blur;
	uint32_t high_resolution_scanout = info.high_resolution_scanout;
	bool is_interlaced = scanout_is_interlaced(priv, info);
	bool force_deinterlace = !high_resolution_scanout &&
	                         (priv.smode2.FFMD && priv.smode2.INT && priv.smode1.CMOD != SMODE1Bits::CMOD_PROGRESSIVE);

	// FIELD mode.
	bool alternative_sampling = priv.smode2.INT && !priv.smode2.FFMD;

	// Signals a very rare 240p mode which almost never happens.
	// For aspect ratio purposes, the height should be doubled.
	bool double_strike = !priv.smode2.INT && priv.smode1.CMOD != SMODE1Bits::CMOD_PROGRESSIVE;

	// We have to scan out tightly packed fields or upscaling breaks.
	if (!force_progressive || priv.extwrite.WRITE ||
	    !sampling_rate_x_log2 || !sampling_rate_y_log2 ||
	    force_deinterlace)
	{
		high_resolution_scanout = 0;
	}

	// The scanout upsample factor can never exceed what the sampling grid
	// resolves per axis: 2x needs one extra position bit per axis (4x SSAA
	// ordered and up), 4x needs two (16x SSAA ordered). Clamp rather than
	// reject so a too-low grid degrades to the old behavior.
	uint32_t scanout_scale_x_log2 = high_resolution_scanout;
	uint32_t scanout_scale_y_log2 = high_resolution_scanout;
	if (high_resolution_scanout)
	{
		if (scanout_scale_x_log2 > sampling_rate_x_log2)
			scanout_scale_x_log2 = sampling_rate_x_log2;
		if (scanout_scale_y_log2 > sampling_rate_y_log2)
			scanout_scale_y_log2 = sampling_rate_y_log2;
		// A taller Y than X never helps a square output pixel, so outside
		// the field-aware case keep Y capped to X even on sparse grids
		// where the Y axis has more position bits.
		if (scanout_scale_y_log2 > scanout_scale_x_log2)
			scanout_scale_y_log2 = scanout_scale_x_log2;
		high_resolution_scanout = scanout_scale_x_log2 > scanout_scale_y_log2 ?
		                          scanout_scale_x_log2 : scanout_scale_y_log2;
	}

	bool field_aware_rendering = high_resolution_scanout &&
	                             sampling_rate_y_log2 &&
	                             priv.smode2.FFMD &&
	                             priv.smode2.INT &&
	                             priv.smode1.CMOD != SMODE1Bits::CMOD_PROGRESSIVE;

	// The field-aware path scans out one field at the frame's height: a
	// field line spans two frame lines, so the vertical factor over the
	// field is one step above the frame's, and the field's own vertical
	// samples fill it (field rendering lays them at half-line steps). It
	// takes as many as the grid has, one to an output row: 2x over the
	// field is the frame at native height, 4x is the frame at twice its
	// height, and 8x, which the full-field scanout asks for from the
	// ordered 4x8 grid, the frame at four times its height. The sparse
	// grid's vertical samples are not rows and keep 2x.
	if (field_aware_rendering)
	{
		uint32_t field_y_log2 = scanout_scale_x_log2 + 1;
		if (field_y_log2 > sampling_rate_y_log2)
			field_y_log2 = sampling_rate_y_log2;
		if (field_y_log2 > (info.high_res_scanout_full_field ? 3u : 2u))
			field_y_log2 = info.high_res_scanout_full_field ? 3u : 2u;
		if (sampling_rate_y_log2 - sampling_rate_x_log2 == 2)
			field_y_log2 = 1;
		scanout_scale_y_log2 = field_y_log2;
		high_resolution_scanout = scanout_scale_x_log2 > scanout_scale_y_log2 ?
		                          scanout_scale_x_log2 : scanout_scale_y_log2;
	}

	// The tent reconstruction only makes sense where the grid is fully
	// spent on resolution: the symmetric 4x case, and the 4x8 grid at
	// 4x, with or without the full field height.
	bool scanout_filtered = info.high_res_scanout_filtered &&
	                        scanout_scale_x_log2 == 2 &&
	                        (scanout_scale_y_log2 == 2 || scanout_scale_y_log2 == 3);

	uint32_t super_samples = 1;
	if (high_resolution_scanout)
		super_samples = 1 << (sampling_rate_x_log2 + sampling_rate_y_log2);

	if (promoted1 && promoted1->get_create_info().layers < super_samples)
		promoted1 = nullptr;
	if (promoted2 && promoted2->get_create_info().layers < super_samples)
		promoted2 = nullptr;

	uint32_t phase = 0;
	uint32_t clock_divider = 1;
	int scan_offset_x = 0;
	int scan_offset_y = 0;
	uint32_t mode_width = 0;
	uint32_t mode_height = 0;
	pgs_crtc_mode component_mode;

	if (pgs_crtc_dtv480_mode(priv.smode1.CMOD, priv.smode1.LC,
	                       priv.smode2.INT, priv.syncv.VDP, &component_mode))
	{
		mode_width = component_mode.width;
		mode_height = component_mode.height;
		clock_divider = component_mode.divider;
		scan_offset_x = component_mode.offset_x;
		scan_offset_y = component_mode.offset_y;
		insert_label(cmd, "DTV 720x480 progressive");
	}
	else if ((priv.smode1.CMOD == SMODE1Bits::CMOD_NTSC ||
	     (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE && !priv.smode2.INT)) &&
	    priv.smode1.LC == SMODE1Bits::LC_ANALOG)
	{
		if (overscan)
		{
			mode_width = 712;
			mode_height = 240;
			scan_offset_x = 123;
			scan_offset_y = 17;
		}
		else
		{
			mode_width = 640;
			mode_height = 224;
			scan_offset_x = 159;
			scan_offset_y = 25;
		}

		if (!is_interlaced && !double_strike && !force_deinterlace)
		{
			mode_height *= 2;
			scan_offset_y *= 2;
		}

		clock_divider = priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE ?
		                SMODE1Bits::CLOCK_DIVIDER_COMPONENT : SMODE1Bits::CLOCK_DIVIDER_COMPOSITE;
		insert_label(cmd, "NTSC, field %u", info.phase);
		if (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE)
			insert_label(cmd, "Progressive scan", info.phase);
	}
	else if (priv.smode1.CMOD == SMODE1Bits::CMOD_PAL && priv.smode1.LC == SMODE1Bits::LC_ANALOG)
	{
		// TODO: Does PAL output support progressive scan? I seem to recall PAL PS2s would output NTSC progressive
		// back in the day, but most TVs supported it ...
		if (overscan)
		{
			mode_width = 712;
			mode_height = 288;
			scan_offset_x = 133;
			scan_offset_y = 21;
		}
		else
		{
			mode_width = 640;
			mode_height = 256;
			scan_offset_x = 169;
			scan_offset_y = 36;
		}

		if (!is_interlaced && !double_strike && !force_deinterlace)
		{
			mode_height *= 2;
			scan_offset_y *= 2;
		}

		clock_divider = SMODE1Bits::CLOCK_DIVIDER_COMPOSITE;
		insert_label(cmd, "PAL, field %u", info.phase);
	}
	else if (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE && priv.smode1.LC == SMODE1Bits::LC_HDTV)
	{
		if (priv.smode2.INT)
		{
			mode_width = 1920;
			mode_height = 540;
			// These numbers are probably very wrong.
			// Just fiddled with it until it looked kinda ok.
			scan_offset_x = 236;
			scan_offset_y = 0;
			insert_label(cmd, "HDTV 1080i, field %u", info.phase);
		}
		else
		{
			mode_width = 1280;
			mode_height = 720;
			// These numbers are probably very wrong.
			// Just fiddled with it until it looked kinda ok.
			scan_offset_x = 300;
			scan_offset_y = 0;
			insert_label(cmd, "HDTV 720p", info.phase);
		}

		if (!is_interlaced && !double_strike && !force_deinterlace)
		{
			mode_height *= 2;
			scan_offset_y *= 2;
		}

		clock_divider = SMODE1Bits::CLOCK_DIVIDER_HDTV;

		// Scanning out high-res with these resolutions is somewhat bogus.
		high_resolution_scanout = 0;
		scanout_scale_x_log2 = 0;
		scanout_scale_y_log2 = 0;
		field_aware_rendering = false;
		super_samples = 1;
	}
	else if (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE && priv.smode1.LC == SMODE1Bits::LC_VGA)
	{
		if (overscan)
		{
			mode_width = 714;
			mode_height = 520;
			scan_offset_x = 101;
			scan_offset_y = 14;
		}
		else
		{
			mode_width = 640;
			mode_height = 480;
			// Matches the known content that uses VGA.
			scan_offset_x = 138;
			scan_offset_y = 34;
		}

		insert_label(cmd, "VGA 640x480");
		clock_divider = SMODE1Bits::CLOCK_DIVIDER_COMPONENT;
	}
	else if (priv.smode1.LC == SMODE1Bits::LC_UNKNOWN_29)
	{
		// A random dump used this and I have no idea ...
		mode_width = 640;
		mode_height = 480;
		scan_offset_x = 318;
		scan_offset_y = 50;
		insert_label(cmd, "Weird undocumented 640x480");
		clock_divider = SMODE1Bits::CLOCK_DIVIDER_COMPOSITE;
	}
	else
	{
		LOGW("Unknown video format.\n");
		cmd.end_region();
		{ PROFILE_SCOPE(ZONE_GS_VS_FLUSH); flush_submit(0); }
		return {};
	}

	mode_height = pgs_crtc_pal_movie_height(lrps2_patch_manager_display_pal_movie_rows(), mode_height,
	    priv.smode1.CMOD, priv.smode2.INT,
	    priv.pmode.EN1 && priv.dispfb1.FBW, priv.display1.DH,
	    priv.pmode.EN2 && priv.dispfb2.FBW, priv.display2.DH);
	/* The verified RR5 profile supplies a complete progressive raster.
	 * Analog component timing otherwise takes the generic 640x448 crop. */
	if (field_display_width && priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE && !priv.smode2.INT)
	{
		mode_width = field_display_width;
		mode_height = 480;
		scan_offset_x = int(priv.display2.DX + clock_divider / 2) / int(clock_divider);
		scan_offset_y = int(priv.display2.DY);
	}

	// It's possible the input had higher resolution.
	// Make a fake mode in this case that has more lines to compensate.
	if (promoted1)
		mode_height = std::max<uint32_t>(mode_height, promoted1->get_height());
	if (promoted2)
		mode_height = std::max<uint32_t>(mode_height, promoted2->get_height());

	if (device->consumes_debug_markers())
	{
		insert_label(cmd,
		             "PMODE: SLBG %u - ALP %u - MMOD %u - CRTMD %u - AMOD %u",
		             priv.pmode.SLBG,
		             priv.pmode.ALP,
		             priv.pmode.MMOD,
		             priv.pmode.CRTMD,
		             priv.pmode.AMOD);

		insert_label(cmd, "SMODE1:");

		// This is mostly just noise. Never seen this matter.
#if 0
		insert_label(cmd,
		             "  CLKSEL %u, RC %u, LC %u",
		             priv.smode1.CLKSEL, priv.smode1.RC, priv.smode1.LC);

		insert_label(cmd,
		             "  T1248 %u, SLCK %u, CMOD %u",
		             priv.smode1.T1248, priv.smode1.SLCK, priv.smode1.CMOD);

		insert_label(cmd,
		             "  EX %u, PRST %u, SINT %u, XPCK %u",
		             priv.smode1.EX, priv.smode1.PRST, priv.smode1.SINT, priv.smode1.XPCK);

		insert_label(cmd,
		             "  PCK2 %u, SPML %u, GCONT %u, PHS %u, PVS %u",
		             priv.smode1.PCK2, priv.smode1.SPML, priv.smode1.GCONT, priv.smode1.PHS, priv.smode1.PVS);

		insert_label(cmd,
		             "  PEHS %u, PEVS %u, CLKSEL %u, NVCK %u, SLCK2 %u, VCKSEL %u, VHP %u",
		             priv.smode1.PEHS, priv.smode1.PEVS,
		             priv.smode1.CLKSEL, priv.smode1.NVCK, priv.smode1.SLCK2,
		             priv.smode1.VCKSEL, priv.smode1.VHP);

		insert_label(cmd,
			 "SYNCV: VBP %u, VBPE %u, VDP %u, VFP %u, VFPE %u, VS %u",
			 priv.syncv.VBP,
			 priv.syncv.VBPE,
			 priv.syncv.VDP,
			 priv.syncv.VFP,
			 priv.syncv.VFPE,
			 priv.syncv.VS);
#endif

		insert_label(cmd,
		             "SMODE2: DPMS %u, FFMD %u, INT %u",
		             priv.smode2.DPMS, priv.smode2.FFMD, priv.smode2.INT);

		// Unimplemented.
		insert_label(cmd, "EXTWRITE: %u", priv.extwrite.WRITE);

		insert_label(cmd,
		             "EXTBUF: 0x%x - stride %u - EMODA %u - EMODC %u - FBIN %u - WDX/Y %u, %u - WFFMD %u",
		             priv.extbuf.EXBP * PGS_BLOCK_ALIGNMENT_BYTES,
		             priv.extbuf.EXBW * PGS_BUFFER_WIDTH_SCALE,
		             priv.extbuf.EMODA,
		             priv.extbuf.EMODC,
		             priv.extbuf.FBIN,
		             priv.extbuf.WDX,
		             priv.extbuf.WDY,
		             priv.extbuf.WFFMD);

		insert_label(cmd,
		             "EXTDATA: SX/Y %u, %u - SMPH/V %u, %u - WW/WH %u, %u",
		             priv.extdata.SX, priv.extdata.SY,
		             priv.extdata.SMPH, priv.extdata.SMPV,
		             priv.extdata.WW, priv.extdata.WH);
	}

	if (alternative_sampling && !force_progressive)
	{
		// Full-height input, but CRTC can only sample half the lines.
		// Some games seem to blend two layers with DY = 0 and DY = 1,
		// meaning they will effectively blend line 0 and 1 in phase 0 and line 1 and 2 in phase 1.
		// Seems like a reasonable way to do it?
		// Seems like PCSX2 tries really hard to promote this style to progressive scan.
		// Can always revisit later.
		phase = info.phase;
	}

	bool EN1 = priv.pmode.EN1;
	bool EN2 = priv.pmode.EN2;
	uint32_t MMOD = priv.pmode.MMOD;
	uint32_t ALP = priv.pmode.ALP;
	uint32_t SLBG = priv.pmode.SLBG;
	VkOffset2D crtc_shift = { INT32_MAX, INT32_MAX };
	VkRect2D crtc_rects[2] = {};
	bool skip_shift_x = false;
	bool skip_shift_y = false;

	if (EN1 && EN2 && anti_blur)
	{
		if (priv.dispfb1.page(vram_size) == priv.dispfb2.page(vram_size) &&
		    priv.dispfb1.PSM == priv.dispfb2.PSM &&
		    priv.dispfb1.FBW == priv.dispfb2.FBW &&
		    priv.dispfb1.DBX == priv.dispfb2.DBX &&
		    priv.display1.MAGH == priv.display2.MAGH &&
		    priv.display1.MAGV == priv.display2.MAGV)
		{
			// Games tend to either offset DY by 1, or DBY by one. Detect various cases and disable.
			if (MMOD == PMODEBits::MMOD_ALPHA_ALP &&
				priv.display1.DY == priv.display2.DY &&
				priv.dispfb1.DBY == priv.dispfb2.DBY &&
				priv.dispfb1.DBX == priv.dispfb2.DBX &&
				priv.display1.DX != priv.display2.DX &&
				std::abs(int(priv.display1.DX) - int(priv.display2.DX)) < 2 * (priv.display1.MAGH + 1))
			{
				// Odd-ball case where game is blurring in X direction for no good reason.
				EN2 = false;
				ALP = 0xff;
				MMOD = PMODEBits::MMOD_ALPHA_ALP;
				insert_label(cmd, "Anti-blur, force layer 0");
			}
			else if (alternative_sampling && priv.display1.DY == priv.display2.DY)
			{
				if (priv.dispfb1.DBY + 1 == priv.dispfb2.DBY)
				{
					EN2 = false;
					ALP = 0xff;
					MMOD = PMODEBits::MMOD_ALPHA_ALP;
					insert_label(cmd, "Anti-blur, force layer 0");
				}
				else if (priv.dispfb1.DBY == priv.dispfb2.DBY + 1)
				{
					EN1 = false;
					SLBG = PMODEBits::SLBG_ALPHA_BLEND_CIRCUIT2;
					insert_label(cmd, "Anti-blur, force layer 1");
				}
			}
			else if (alternative_sampling && priv.dispfb1.DBY == priv.dispfb2.DBY)
			{
				if (priv.display1.DY + 1 == priv.display2.DY)
				{
					EN2 = false;
					ALP = 0xff;
					MMOD = PMODEBits::MMOD_ALPHA_ALP;
					insert_label(cmd, "Anti-blur, force layer 0");
				}
				else if (priv.display1.DY == priv.display2.DY + 1)
				{
					EN1 = false;
					SLBG = PMODEBits::SLBG_ALPHA_BLEND_CIRCUIT2;
					insert_label(cmd, "Anti-blur, force layer 1");
				}
			}
		}
	}

	if (EN1)
	{
		if (device->consumes_debug_markers())
		{
			insert_label(cmd,
			             "EN1: 0x%x - %s - stride %u - DBX/Y %u, %u - DX/Y %u, %u - DW/H %u, %u - MAGH/V %u, %u",
			             priv.dispfb1.page(vram_size) * PGS_PAGE_ALIGNMENT_BYTES,
			             psm_to_str(priv.dispfb1.PSM),
			             priv.dispfb1.FBW * PGS_BUFFER_WIDTH_SCALE,
			             priv.dispfb1.DBX, priv.dispfb1.DBY,
			             priv.display1.DX, priv.display1.DY,
			             priv.display1.DW, priv.display1.DH,
			             priv.display1.MAGH, priv.display1.MAGV);
		}

		SamplingRect rect = compute_circuit_rect(priv, phase, priv.display1, force_progressive, promoted1);
		image_info.width = rect.image_extent.width;
		image_info.height = rect.image_extent.height;

		if (image_info.width && image_info.height)
		{
			if (high_resolution_scanout)
			{
				image_info.width <<= scanout_scale_x_log2;
				image_info.height <<= scanout_scale_y_log2;
			}
			{ PROFILE_SCOPE(ZONE_GS_VS_CIRC); circuit1 = acquire_scanout_image(scanout_circuits[0], image_info, info.recycle); }
			sample_crtc_circuit(cmd, *circuit1, priv.dispfb1, rect, super_samples,
			                    scanout_scale_x_log2, scanout_scale_y_log2, scanout_filtered, promoted1);
			device->set_name(*circuit1, "Circuit1");
		}

		// TODO: Need subpixel clock shenanigans here I think ...
		// Seen some cases where de-flicker filters shift horizontal axis by subpixels.
		int off_x = int(priv.display1.DX + clock_divider / 2) / int(clock_divider) - scan_offset_x;

		int off_y = int(priv.display1.DY + rect.phase_offset) >> int(is_interlaced);
		off_y -= scan_offset_y;

		uint32_t width = (priv.display1.DW + 1) / clock_divider;
		uint32_t height = (priv.display1.DH + 1 + int(is_interlaced)) >> int(is_interlaced);

		if (!is_interlaced)
			height = (height + 1) & ~1;

		crtc_rects[0] = {{ off_x, off_y }, { width, height }};

		// If game is not using 1:1 regions, we'll need to consider CRTC offsets.
		// We could try to center it ourselves, but it would likely break in some cases.
		if (width != mode_width)
			skip_shift_x = true;
		if (height != mode_height)
			skip_shift_y = true;

		crtc_shift.x = std::min<int32_t>(off_x, crtc_shift.x);
		crtc_shift.y = std::min<int32_t>(off_y, crtc_shift.y);
	}

	if (EN2)
	{
		if (device->consumes_debug_markers())
		{
			insert_label(cmd,
			             "EN2: 0x%x - %s - stride %u - DBX/Y %u, %u - DX/Y %u, %u - DW/H %u, %u - MAGH/V %u, %u",
			             priv.dispfb2.page(vram_size) * PGS_PAGE_ALIGNMENT_BYTES,
			             psm_to_str(priv.dispfb2.PSM),
			             priv.dispfb2.FBW * PGS_BUFFER_WIDTH_SCALE,
			             priv.dispfb2.DBX, priv.dispfb2.DBY,
			             priv.display2.DX, priv.display2.DY,
			             priv.display2.DW, priv.display2.DH,
			             priv.display2.MAGH, priv.display2.MAGV);
		}

		SamplingRect rect = compute_circuit_rect(priv, phase, priv.display2, force_progressive, promoted2);

		image_info.width = rect.image_extent.width;
		image_info.height = rect.image_extent.height;

		if (image_info.width && image_info.height)
		{
			if (high_resolution_scanout)
			{
				image_info.width <<= scanout_scale_x_log2;
				image_info.height <<= scanout_scale_y_log2;
			}
			{ PROFILE_SCOPE(ZONE_GS_VS_CIRC); circuit2 = acquire_scanout_image(scanout_circuits[1], image_info, info.recycle); }
			sample_crtc_circuit(cmd, *circuit2, priv.dispfb2, rect, super_samples,
			                    scanout_scale_x_log2, scanout_scale_y_log2, scanout_filtered, promoted2);
			device->set_name(*circuit2, "Circuit2");
		}

		// Need subpixel clock shenanigans here I think ...
		int off_x = int(priv.display2.DX + clock_divider / 2) / int(clock_divider) - scan_offset_x;

		int off_y = int(priv.display2.DY + rect.phase_offset) >> int(is_interlaced);
		off_y -= scan_offset_y;

		uint32_t width = (priv.display2.DW + 1) / clock_divider;
		uint32_t height = (priv.display2.DH + 1 + int(is_interlaced)) >> int(is_interlaced);

		if (!is_interlaced)
			height = (height + 1) & ~1;

		crtc_rects[1] = {{ off_x, off_y }, { width, height }};

		// If game is not using 1:1 regions, we'll need to consider CRTC offsets.
		// We could try to center it ourselves, but it would likely break in some cases.
		if (width != mode_width)
			skip_shift_x = true;
		if (height != mode_height)
			skip_shift_y = true;

		crtc_shift.x = std::min<int32_t>(off_x, crtc_shift.x);
		crtc_shift.y = std::min<int32_t>(off_y, crtc_shift.y);
	}

	if (!info.overscan && !info.crtc_offsets)
	{
		if (!skip_shift_x)
		{
			crtc_rects[0].offset.x -= crtc_shift.x;
			crtc_rects[1].offset.x -= crtc_shift.x;
		}

		if (!skip_shift_y)
		{
			crtc_rects[0].offset.y -= crtc_shift.y;
			crtc_rects[1].offset.y -= crtc_shift.y;
		}
	}

	uint32_t real_mode_width = mode_width;
	float sampling_rate_mhz = 54.0f / float(clock_divider);

	if (clock_divider == SMODE1Bits::CLOCK_DIVIDER_COMPOSITE && !is_interlaced)
		sampling_rate_mhz *= 2.0f;

	if (info.adapt_to_internal_horizontal_resolution)
	{
		uint32_t horiz_resolution0 = circuit1 ? circuit1->get_width() : 0;
		uint32_t horiz_resolution1 = circuit2 ? circuit2->get_width() : 0;

		// Need to do all the CRTC offset math in single sampled domain to avoid lots of confusing cases later.
		if (high_resolution_scanout)
		{
			horiz_resolution0 >>= scanout_scale_x_log2;
			horiz_resolution1 >>= scanout_scale_x_log2;
		}

		uint32_t magh1 = priv.display1.MAGH + 1;
		uint32_t magh2 = priv.display2.MAGH + 1;

		if (horiz_resolution0 == 0)
		{
			horiz_resolution0 = horiz_resolution1;
			magh1 = magh2;
		}

		if (horiz_resolution1 == 0)
		{
			horiz_resolution1 = horiz_resolution0;
			magh2 = magh1;
		}

		if (horiz_resolution0 && horiz_resolution0 == horiz_resolution1)
		{
			float width_scaling = float(clock_divider) / float(magh1);
			sampling_rate_mhz *= width_scaling;

			crtc_rects[0].offset.x = int32_t(std::round(float(crtc_rects[0].offset.x) * width_scaling));
			crtc_rects[1].offset.x = int32_t(std::round(float(crtc_rects[1].offset.x) * width_scaling));
			crtc_rects[0].extent.width = uint32_t(std::round(float(crtc_rects[0].extent.width) * width_scaling));
			crtc_rects[1].extent.width = uint32_t(std::round(float(crtc_rects[1].extent.width) * width_scaling));
			mode_width = uint32_t(std::round(float(mode_width) * width_scaling));
		}
	}

	ScanoutResult result = {};
	result.mode_width = mode_width;
	result.mode_height = mode_height;
	result.high_resolution_scanout = high_resolution_scanout;
	result.sampling_rate_mhz = sampling_rate_mhz;

	if (info.raw_circuit_scanout &&
	    !info.crtc_offsets && !info.overscan &&
	    info.adapt_to_internal_horizontal_resolution &&
	    !force_deinterlace && !is_interlaced && !priv.extwrite.WRITE)
	{
		uint32_t effective_mode_width = mode_width;
		uint32_t effective_mode_height = mode_height;

		if (high_resolution_scanout)
		{
			effective_mode_width <<= scanout_scale_x_log2;
			effective_mode_height <<= scanout_scale_y_log2;
		}

		bool is_raw_circuit1 =
				circuit1 && !circuit2 && MMOD == PMODEBits::MMOD_ALPHA_ALP && ALP == 0xff &&
				circuit1->get_width() <= effective_mode_width && circuit1->get_height() <= effective_mode_height;
		bool is_raw_circuit2 =
				circuit2 && !circuit1 && SLBG == PMODEBits::SLBG_ALPHA_BLEND_CIRCUIT2 &&
				circuit2->get_width() <= effective_mode_width && circuit2->get_height() <= effective_mode_height;

		if (is_raw_circuit1)
		{
			result.image = std::move(circuit1);
			scanout_circuits[0].reset();
		}
		else if (is_raw_circuit2)
		{
			result.image = std::move(circuit2);
			scanout_circuits[1].reset();
		}

		if (result.image)
		{
			cmd.image_barrier(*result.image, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
			                  info.dst_layout,
			                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			                  info.dst_stage, info.dst_access);

			result.internal_width = result.image->get_width() >> scanout_scale_x_log2;
			result.internal_height = result.image->get_height() >> scanout_scale_y_log2;
			result.double_strike = double_strike;

			{ PROFILE_SCOPE(ZONE_GS_VS_FLUSH); flush_submit(0); }
			return result;
		}
	}

	result.internal_width = mode_width;
	result.internal_height = mode_height;
	image_info.width = mode_width << scanout_scale_x_log2;
	image_info.height = mode_height << scanout_scale_y_log2;

	if (field_aware_rendering)
	{
		// Avoid a one line flicker due to field rendering: half a field
		// line, the offset between the two fields.
		image_info.height -= 1u << (scanout_scale_y_log2 - 1);
	}

	PROFILE_SCOPE(ZONE_GS_VS_MERGE);

	// Allocation split out from the render pass: on hardware this phase costs
	// 3-6x more in a game drawing almost nothing (FFX-2, 532-927 us/call) than
	// in one drawing a great deal (NFSU2, 144-180 us/call), which is the shape
	// of a wait or an allocator miss rather than work.
	// With deinterlacing the merged field stays here, in the field ring,
	// and the deinterlaced image is what goes to the caller; otherwise the
	// merged image itself does, and the caller offers it back once done.
	const bool should_deinterlace = !high_resolution_scanout && (is_interlaced || force_deinterlace);
	const bool will_deinterlace = !info.skip_deinterlace && should_deinterlace;

	Vulkan::ImageHandle merged;
	{
		PROFILE_SCOPE(ZONE_GS_VS_IMG);
		if (will_deinterlace)
			merged = acquire_scanout_image(scanout_field_spare, image_info, nullptr);
		else
			acquire_scanout_image(merged, image_info, info.recycle);
	}

	device->set_name(*merged, "Merged field");

	if (circuit1)
	{
		cmd.image_barrier(*circuit1, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
		                  VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
		                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
	}

	if (circuit2)
	{
		cmd.image_barrier(*circuit2, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
		                  VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
		                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
	}

	// A field taken back from the ring was sampled by the previous
	// deinterlace; order that read before this write.
	cmd.image_barrier(*merged, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);

	// Execution barrier so that we don't render to VRAM before we're done sampling.
	cmd.barrier(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0);

	Vulkan::RenderPassInfo rp = {};
	rp.num_color_attachments = 1;
	rp.color_attachments[0] = &merged->get_view();
	rp.clear_attachments = 1u << 0;
	rp.store_attachments = 1u << 0;

	// All of this is somewhat ad-hoc and incomplete. Works fine in the games I've tested so far :)

	rp.clear_color[0].float32[0] = float(priv.bgcolor.R) * (1.0f / 255.0f);
	rp.clear_color[0].float32[1] = float(priv.bgcolor.G) * (1.0f / 255.0f);
	rp.clear_color[0].float32[2] = float(priv.bgcolor.B) * (1.0f / 255.0f);

	cmd.begin_render_pass(rp);
	cmd.set_opaque_sprite_state();

	if (SLBG == PMODEBits::SLBG_ALPHA_BLEND_CIRCUIT2 && circuit2)
	{
		cmd.set_program(blit_quad);
		cmd.set_texture(0, 0, circuit2->get_view(), Vulkan::StockSampler::LinearClamp);

		if (crtc_rects[1].extent.width && crtc_rects[1].extent.height)
		{
			VkViewport vp = {};
			vp.x = float(crtc_rects[1].offset.x);
			vp.y = float(crtc_rects[1].offset.y);
			vp.width = float(crtc_rects[1].extent.width);
			vp.height = float(crtc_rects[1].extent.height);
			vp.minDepth = 0.0f;
			vp.maxDepth = 1.0f;

			if (high_resolution_scanout)
			{
				const float hrs_scale_x = float(1u << scanout_scale_x_log2);
				const float hrs_scale_y = float(1u << scanout_scale_y_log2);
				vp.x *= hrs_scale_x;
				vp.y *= hrs_scale_y;
				vp.width *= hrs_scale_x;
				vp.height *= hrs_scale_y;

				if (field_aware_rendering && !info.phase)
					vp.y -= float(1u << (scanout_scale_y_log2 - 1));
			}

			cmd.set_viewport(vp);

			cmd.draw(3);
		}
	}

	if (circuit1)
	{
		cmd.set_program(blit_quad);
		cmd.set_texture(0, 0, circuit1->get_view(), Vulkan::StockSampler::LinearClamp);

		if (crtc_rects[0].extent.width && crtc_rects[0].extent.height)
		{
			VkViewport vp = {};
			vp.x = float(crtc_rects[0].offset.x);
			vp.y = float(crtc_rects[0].offset.y);
			vp.width = float(crtc_rects[0].extent.width);
			vp.height = float(crtc_rects[0].extent.height);
			vp.minDepth = 0.0f;
			vp.maxDepth = 1.0f;

			if (high_resolution_scanout)
			{
				const float hrs_scale_x = float(1u << scanout_scale_x_log2);
				const float hrs_scale_y = float(1u << scanout_scale_y_log2);
				vp.x *= hrs_scale_x;
				vp.y *= hrs_scale_y;
				vp.width *= hrs_scale_x;
				vp.height *= hrs_scale_y;

				if (field_aware_rendering && !info.phase)
					vp.y -= float(1u << (scanout_scale_y_log2 - 1));
			}

			cmd.set_viewport(vp);

			if (MMOD == PMODEBits::MMOD_ALPHA_ALP)
			{
				// Constant blend factor blend.
				if (ALP != 0xff)
				{
					cmd.set_blend_enable(true);
					cmd.set_blend_op(VK_BLEND_OP_ADD);
					cmd.set_blend_factors(VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE,
					                      VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_ZERO);

					float alp = float(uint32_t(priv.pmode.ALP)) * (1.0f / 255.0f);
					const float alps[4] = { alp, alp, alp, alp };
					// Dynamic: one pipeline for every ALP, so a fade
					// builds none.
					cmd.set_dynamic_blend_constants(alps);
				}
			}
			else
			{
				// Normal alpha-blend.
				cmd.set_blend_enable(true);
				cmd.set_blend_op(VK_BLEND_OP_ADD);
				cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
					VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ZERO);
			}

			cmd.draw(3);
		}
	}

	cmd.end_render_pass();

	const bool need_intermediate_pass = priv.extwrite.WRITE || is_interlaced || force_deinterlace;
	VkPipelineStageFlags2 dst_stage =
			need_intermediate_pass ? VkPipelineStageFlags2(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) : info.dst_stage;
	if (priv.extwrite.WRITE)
		dst_stage |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

	cmd.image_barrier(*merged, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                  need_intermediate_pass ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : info.dst_layout,
	                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
					  dst_stage, need_intermediate_pass ? VkAccessFlags2(VK_ACCESS_2_SHADER_SAMPLED_READ_BIT) : info.dst_access);

	if (priv.extwrite.WRITE)
	{
		cmd.enable_subgroup_size_control(false);
		cmd.set_program(shaders.extwrite);
		cmd.set_specialization_constant_mask(3);
		cmd.set_specialization_constant(0, vram_size - 1);
		cmd.set_specialization_constant(1, uint32_t(can_potentially_super_sample()));

		struct Registers
		{
			uvec2 resolution;
			uint wdx;
			uint wdy;
			vec2 uv_base;
			vec2 uv_scale;
			uint exbp;
			uint exbw;
			uint wffmd;
			uint emoda;
			uint emodc;
		} push = {};

		// It seems like we should not use clock divider here ... ?
		push.resolution.x = priv.extdata.WW + 1;
		push.resolution.y = priv.extdata.WH + 1;
		push.wdx = priv.extbuf.WDX;
		push.wdy = priv.extbuf.WDY;
		push.exbp = priv.extbuf.EXBP;
		push.exbw = priv.extbuf.EXBW;
		push.wffmd = priv.extbuf.WFFMD;
		push.emoda = priv.extbuf.EMODA;
		push.emodc = priv.extbuf.EMODC;

		// When WFFMD is 0, it seems like we should treat it as number of lines to write
		// in an interlaced fashion. Just doubling the output resolution to fill in the blanks should work?
		if (!priv.extbuf.WFFMD)
			push.resolution.y *= 2;

		cmd.set_storage_buffer(0, 0, *buffers.gpu);
		const Vulkan::ImageView *view = nullptr;

		uint32_t scanout_width = real_mode_width;
		uint32_t scanout_height = merged->get_height();

		if (priv.extbuf.FBIN == 0)
			view = &merged->get_view();
		else if (circuit2)
			view = &circuit2->get_view();
		else
			view = &circuit1->get_view();

		// Not sure what should happen if we haven't enabled the output circuit.
		if (view)
		{
			// I've seen cases of WW/WH assuming that we need a clock divider, and other cases where games don't ...
			// Most likely the missing clock-divider is just a game bug and the hardware stops doing feedback writes
			// when the scanout is done. So the correct solution, might simply be to clamp the resolution.
			uint32_t max_feedback_width =
					(scanout_width * clock_divider + priv.extdata.SMPH) / (priv.extdata.SMPH + 1);
			uint32_t max_feedback_height =
					(scanout_height + priv.extdata.SMPV) / (priv.extdata.SMPV + 1);

			push.resolution.x = std::min<uint32_t>(push.resolution.x, max_feedback_width);
			push.resolution.y = std::min<uint32_t>(push.resolution.y, max_feedback_height);

			PageRect write_rect = compute_page_rect(priv.extbuf.EXBP, priv.extbuf.WDX, priv.extbuf.WDY,
			                                    push.resolution.x, push.resolution.y,
			                                    priv.extbuf.EXBW, PSMCT32);
			tracker.mark_external_write(write_rect);

			// TODO: Consider SX, SY.
			push.uv_base = vec2{ 0.5f / float(push.resolution.x),
			                     0.5f / float(push.resolution.y) };
			push.uv_scale.x = float(priv.extdata.SMPH + 1) / float(scanout_width * clock_divider);
			push.uv_scale.y = float(priv.extdata.SMPV + 1) / float(scanout_height);
			cmd.push_constants(&push, 0, sizeof(push));

			// Is the write-back filtered at all? Probably not, but whatever.
			cmd.set_texture(0, 1, *view, Vulkan::StockSampler::NearestClamp);
			cmd.dispatch((push.resolution.x + 7) / 8, (push.resolution.y + 7) / 8, 1);
			cmd.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
			            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
		}

		if (!is_interlaced && !force_deinterlace &&
		    (info.dst_stage != VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT ||
		     info.dst_access != VK_ACCESS_2_SHADER_SAMPLED_READ_BIT ||
		     info.dst_layout != VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL))
		{
			cmd.image_barrier(*merged, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, info.dst_layout,
			                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
			                  info.dst_stage, info.dst_access);
		}
	}

	if (will_deinterlace)
	{
		// The field leaving the ring is next frame's merged image, unless
		// the ring still holds it under another index (the hole filling
		// below aliases the first frames).
		scanout_field_spare.reset();
		if (vsync_last_fields[3] &&
		    vsync_last_fields[3] != vsync_last_fields[2] &&
		    vsync_last_fields[3] != vsync_last_fields[1] &&
		    vsync_last_fields[3] != vsync_last_fields[0])
		{
			scanout_field_spare = std::move(vsync_last_fields[3]);
		}
		for (int i = 3; i >= 1; i--)
			vsync_last_fields[i] = std::move(vsync_last_fields[i - 1]);
		vsync_last_fields[0] = std::move(merged);

		// Fill in holes for the first frames.
		if (!vsync_last_fields[1])
			vsync_last_fields[1] = vsync_last_fields[0];
		if (!vsync_last_fields[2])
			vsync_last_fields[2] = vsync_last_fields[0];
		if (!vsync_last_fields[3])
			vsync_last_fields[3] = vsync_last_fields[1];

		// Crude de-interlace. Get something working for now.
		merged = fastmad_deinterlace(cmd, info);
	}
	else
	{
		for (Vulkan::ImageHandle &field : vsync_last_fields)
			field.reset();
		scanout_field_spare.reset();
	}

	cmd.end_region();

	result.image = std::move(merged);
	result.interlaced = should_deinterlace;
	result.interlace_phase = info.phase;
	result.double_strike = double_strike;

	flush_submit(0);
	return result;
}

Vulkan::ImageHandle GSRenderer::fastmad_deinterlace(Vulkan::CommandBuffer &cmd, const VSyncInfo &vsync)
{
	Vulkan::ImageCreateInfo image_info = Vulkan::ImageCreateInfo::immutable_2d_image(
			vsync_last_fields[0]->get_width(), vsync_last_fields[0]->get_height() * 2, VK_FORMAT_R8G8B8A8_UNORM);
	image_info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

	Vulkan::ImageHandle deinterlaced;
	acquire_scanout_image(deinterlaced, image_info, vsync.recycle);
	device->set_name(*deinterlaced, "Deinterlaced");

	cmd.image_barrier(*deinterlaced, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                  0, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

	cmd.begin_region("deinterlace");

	Vulkan::RenderPassInfo rp_info = {};
	rp_info.num_color_attachments = 1;
	rp_info.color_attachments[0] = &deinterlaced->get_view();
	rp_info.store_attachments = 1u << 0;
	cmd.begin_render_pass(rp_info);
	cmd.set_opaque_sprite_state();
	cmd.set_program(weave_quad);

	struct Push
	{
		uint32_t phase;
		uint32_t height_minus_1;
		uint32_t method;
	} push = { vsync.phase, deinterlaced->get_height() - 1, uint32_t(vsync.deinterlace) };

	cmd.push_constants(&push, 0, sizeof(push));

	for (int i = 0; i < 4; i++)
		cmd.set_texture(0, i, vsync_last_fields[i]->get_view());

	cmd.draw(3);
	cmd.end_render_pass();

	cmd.image_barrier(*deinterlaced, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, vsync.dst_layout,
	                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
	                  vsync.dst_stage, vsync.dst_access);

	cmd.end_region();
	return deinterlaced;
}
}
