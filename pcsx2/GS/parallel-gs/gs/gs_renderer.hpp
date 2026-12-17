// SPDX-FileCopyrightText: 2024 Arntzen Software AS
// SPDX-FileContributor: Hans-Kristian Arntzen
// SPDX-FileContributor: Runar Heyer
// SPDX-License-Identifier: LGPL-3.0+

#pragma once

#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <retro_spsc.h>
#include "gs_registers.hpp"
#include "device.hpp"
#include "image.hpp"
#include "page_tracker.hpp"
#include "pgs_scanout_images.h"
#include "pgs_upload_ring.h"
#include "pgs_scratch_pool.h"
#include "shaders/data_structures.h"
#include "shaders/slangmosh_iface.hpp"
#include <memory>
#include "pgs_image_slab.h"

namespace ParallelGS
{
/* Granite's images to pgs_scanout_images.c: each pointer one reference,
 * counted by add_reference and release_reference */
extern const pgs_image_ops granite_image_ops;

struct ScanoutResult
{
	Vulkan::ImageHandle image;
	// Always reported in the single-sampled domain.
	uint32_t internal_width;
	uint32_t internal_height;
	// This is relevant for aspect ratio correction.
	// If only a fraction of the horizontal or vertical region was scanned out,
	// we have to adjust the input aspect ratio.
	// Mode width/height are used as reference for the target output aspect ratio.
	uint32_t mode_width;
	uint32_t mode_height;

	// Log2 of the scanout upsample factor actually used (0 = native).
	uint32_t high_resolution_scanout;

	// If the result was interlaced.
	// The result may already be deinterlaced automatically unless it was skipped.
	bool interlaced;

	// Signals that the output is using progressive scan over composite, i.e. "240p".
	// Aspect ratio computation might need to change.
	bool double_strike;

	// If interlaced, top (0) or bottom (1).
	uint32_t interlace_phase;

	// Pixel clock rate. Generally 13.5 MHz for interlaced 640x480 video and 27 MHz for progressive 640x480.
	// If high_resolution_scanout is used, this may lower a bit to compensate. E.g. 512x448 might be 10.8 MHz.
	float sampling_rate_mhz;
};

struct FlushStats
{
	VkDeviceSize allocated_scratch_memory;
	VkDeviceSize allocated_image_memory;
	uint32_t num_primitives;
	uint32_t num_render_passes;
	uint32_t num_palette_updates;
	uint32_t num_copies;
	uint32_t num_copy_threads;
};

struct TexRect
{
	uint32_t x, y, width, height;
	uint32_t levels;
};

struct TextureDescriptor
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEX1Bits> tex1;
	Reg64<MIPTBPBits> miptbp1_3;
	Reg64<MIPTBPBits> miptbp4_6;
	Reg64<TEXABits> texa;
	Reg64<CLAMPBits> clamp;
	uint32_t palette_bank;
	uint32_t samples;
	uint32_t latest_palette_bank; // Purely for debug, so we can observe CLUT memoization.
	granite_hash hash; // Purely for debug.

	// This information is purely implied from the desc, so don't compare or hash it.
	TexRect rect;

	inline bool operator==(const TextureDescriptor &other) const
	{
		return tex0.bits == other.tex0.bits &&
		       tex1.bits == other.tex1.bits &&
		       miptbp1_3.bits == other.miptbp1_3.bits &&
		       miptbp4_6.bits == other.miptbp4_6.bits &&
		       texa.bits == other.texa.bits &&
		       clamp.bits == other.clamp.bits &&
		       palette_bank == other.palette_bank &&
		       samples == other.samples;
	}

};

struct PaletteUploadDescriptor
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEXCLUTBits> texclut;
	// Allows for certain FB forwarding techniques.
	uint32_t csm2_x_bias;
	uint32_t csm2_x_offsets[4];
	uint32_t csm1_reference_base;
	uint32_t csm1_mask;
	uint32_t incoming_clut_instance;
	bool fully_replaces_clut_upload(const PaletteUploadDescriptor &old) const;
};

struct CopyDescriptor
{
	Reg64<BITBLTBUFBits> bitbltbuf;
	Reg64<TRXPOSBits> trxpos;
	Reg64<TRXREGBits> trxreg;
	Reg64<TRXDIRBits> trxdir;

	const void *host_data;
	size_t host_data_size;
	size_t host_data_size_offset;
	size_t host_data_size_required;
	bool needs_shadow_vram;
};

struct FBDescriptor
{
	Reg64<FRAMEBits> frame;
	Reg64<ZBUFBits> z;
};

static constexpr uint32_t MaxPrimitivesPerFlush = 64 * 1024;
static constexpr uint32_t MaxStateVectors = Vulkan::VULKAN_MAX_UBO_SIZE / sizeof(StateVector);
static constexpr uint32_t MaxTextures = std::min<uint32_t>(
		Vulkan::VULKAN_MAX_UBO_SIZE / sizeof(TexInfo), Vulkan::VULKAN_NUM_BINDINGS_BINDLESS_VARYING);
static constexpr uint32_t CLUTInstances = 1024;
static constexpr uint32_t PageSize = 8 * 1024;
static constexpr uint32_t CLUTSize = 1024; // This cannot be larger unless we also increase texture index bits.
static constexpr uint32_t MaxRenderPassInstances = 8;

// While 64x MSAA is theoretically possible,
// it can only work on AMD since we'd need wave size of 64.
// It would also be far too slow to be practical.
static constexpr uint32_t MaxSamplingRateLog2 = 2;

struct TextureInfo
{
	const Vulkan::ImageView *view;
	TexInfo info;
};

struct RenderPass
{
	struct Instance
	{
		FBDescriptor fb;
		uint32_t base_x, base_y;
		uint32_t coarse_tiles_width;
		uint32_t coarse_tiles_height;
		uint32_t opaque_fbmask;

		// 0, 1 or 2.
		uint32_t sampling_rate_x_log2;
		uint32_t sampling_rate_y_log2;
		bool z_sensitive;
		bool z_write;
		bool channel_shuffle;
	};
	Instance instances[MaxRenderPassInstances];
	uint32_t num_instances;

	uint32_t coarse_tile_size_log2;

	uint32_t num_primitives;

	const StateVector *states;
	uint32_t num_states;

	const TextureInfo *textures;
	uint32_t num_textures;

	uint32_t label_key;

	bool has_aa1;
	bool has_scanmsk;
	bool allow_blend_demote;

	// For debugging. Aids capture tools.

	enum Feedback
	{
		None,
		Color,
		Depth
	};

	Feedback feedback_mode;

	uint32_t feedback_texture_psm;
	uint32_t feedback_texture_cpsm;
	FlushReason flush_reason;
};

struct PrivRegisterState;
struct VSyncInfo;

enum class SuperSampling
{
	X1 = 1,
	X2 = 2,
	X4 = 4,
	X8 = 8,
	X16 = 16,
	X32 = 32
};

struct GSOptions;
class PageTracker;

class GSRenderer
{
public:
	explicit GSRenderer(PageTracker &tracker);
	bool init(Vulkan::Device *device, const GSOptions &options);
	~GSRenderer();
	/* Stops the threads that build pipelines ahead and joins them. */
	void stop_compilation_tasks();

	void reserve_primitive_buffers(uint32_t num_primitives);
	VertexPosition *get_reserved_vertex_positions() const;
	VertexAttribute *get_reserved_vertex_attributes() const;
	PrimitiveAttribute *get_reserved_primitive_attributes() const;

	// Copies host VRAM into GPU VRAM.
	// First logical stage.
	/* The blocks set in @block_masks (@num_words words, a bit a block, in
	 * order) copied from the host's VRAM; the masks are cleared as they
	 * are walked. */
	void flush_host_vram_copy(uint32_t *block_masks, size_t num_words);

	// Caching stage.
	uint32_t update_palette_cache(const PaletteUploadDescriptor &desc);
	void mark_clut_read(uint32_t clut_instance);
	void rewind_clut_instance(uint32_t index);

	Vulkan::ImageHandle create_cached_texture(const TextureDescriptor &desc);
	// Should always be called after create_cached_texture().
	// We'll be able to do some last minute modifications to the upload descriptor
	// depending on the page tracker state, e.g. to enable shadow copy strategy.
	void promote_cached_texture_upload_cpu(const PageRect &rect);
	void commit_cached_texture(uint32_t tex_info_index, bool sampler_feedback);

	/* A copy of @rect of @img, made into @previous (the last frame's) when
	 * it is the same kind of image, so a promoted backbuffer copied every
	 * frame is not a new image every frame */
	Vulkan::ImageHandle copy_cached_texture(const Vulkan::Image &img, const VkRect2D &rect,
	                                        Vulkan::ImageHandle previous);

	// Creating 1k+ VkImages per frame can be a noticeable CPU burden on drivers.
	// Computing swizzling layouts and stuff is quite complicated and slow.
	// It's not just about memory allocation.
	void recycle_image_handle(Vulkan::ImageHandle image);
	// Uploads to CLUT cache and texture cache. Only reads VRAM.
	void flush_cache_upload();

	// Copy stage.
	/* A host-to-local transfer of bytes: room in the upload ring its
	 * packets go straight into and its copies read, or null (no room: the
	 * caller gathers them). One at a time; upload_ring_end once it is
	 * over, its room back when the submission copying from it is done. */
	uint8_t *upload_ring_begin(size_t bytes);
	void upload_ring_end();
	void copy_vram(const CopyDescriptor &desc, const PageRect &damage_rect);
	void flush_transfer();
	void transfer_overlap_barrier();

	// To deal with local -> local hazards.
	void mark_shadow_page_sync(uint32_t page_index);

	// FB stage.
	void flush_rendering(const RenderPass &rp);

	// Readback stage.
	/* The pages set in @page_masks (a bit a page) read back to the host's
	 * VRAM; the masks are cleared as they are walked. */
	void flush_readback(uint32_t *page_masks, size_t num_words);

	// Submit to GPU and signal when done.
	void flush_submit(uint64_t timeline);

	// Wait until timeline reaches value. After waiting, it may be safe to read from host VRAM.
	void wait_timeline(uint64_t value);
	// Query current timeline value.
	uint64_t query_timeline();

	// Cache management mostly on GPUs that need it.
	void *begin_host_vram_access();
	void end_host_write_vram_access();

	ScanoutResult vsync(const PrivRegisterState &priv, const VSyncInfo &info,
	                    uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,
	                    const Vulkan::Image *promoted1, const Vulkan::Image *promoted2);

	static TexRect compute_effective_texture_rect(const TextureDescriptor &desc);


	void invalidate_super_sampling_state(uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2, bool copies_only);
	/* Builds ahead the pipelines draws at this sampling rate and at the
	 * native one look up, the recorded ones of @options first; without
	 * @options, again only once a rate other than the one built for is
	 * set, and only what is not built yet. */
	void kick_compilation_tasks(const GSOptions *options,
	                            uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2);

	SuperSampling get_max_supported_super_sampling() const;
	uint32_t get_max_textures() const
	{
		return has_indexing ? MaxTextures : uint32_t(PGS_FIXED_TEXTURES);
	}

	void set_field_aware_super_sampling(bool enable);
	void materialize_rr5_native_view(uint32_t source_page, uint32_t destination_page, uint32_t width, uint32_t depth_mode);
	void copy_rr5_wrapped_depth(unsigned preserve);

private:
	PageTracker &tracker;
	Vulkan::Device *device = nullptr;
	Vulkan::CommandBufferHandle direct_cmd;
	Vulkan::CommandBufferHandle async_transfer_cmd;
	Vulkan::CommandBufferHandle triangle_setup_cmd;
	Vulkan::CommandBufferHandle clear_cmd;
	Vulkan::CommandBufferHandle heuristic_cmd;
	Vulkan::CommandBufferHandle binning_cmd;
	uint32_t vram_size = 0;
	uint32_t field_display_width = 0;
	uint32_t next_clut_instance = 0;
	uint32_t base_clut_instance = 0;

	Vulkan::Semaphore timeline;
	/* Without timeline semaphores, each value submitted signals a fence
	 * of these, made at init, which the waiter thread waits for in turn:
	 * a slot is reset and signalled again only once the value
	 * MaxSubmitFences on has been waited for. */
	enum { MaxSubmitFences = 64 };
	VkFence submit_fences[MaxSubmitFences] = {};
	sthread_t *timeline_thread = nullptr;
	void timeline_waiter_loop();
	static void timeline_waiter_entry(void *renderer);
	/* The last timeline value submitted (UINT64_MAX: stop), which the
	 * waiter thread parks on, and the last one it has seen signalled,
	 * which wait_timeline parks on: each published with a release and
	 * an eventcount notify, so neither side takes a lock. */
	retro_atomic_64_t last_submitted_timeline;
	retro_atomic_64_t timeline_value;
	retro_eventcount_t submitted_event;
	retro_eventcount_t signalled_event;

	bool last_clut_update_is_read = false;
	bool field_aware_super_sampling = false;
	bool super_sampled_copies_only = false;

	std::vector<VkImageMemoryBarrier2> pre_image_barriers;
	std::vector<VkImageMemoryBarrier2> post_image_barriers;
	std::vector<PaletteUploadDescriptor> palette_uploads;
	std::vector<VkDeviceAddress> qword_clears;
	/* Without buffer device address the clears are fills of these. */
	struct QwordFill
	{
		Vulkan::BufferHandle buffer;
		VkDeviceSize offset;
	};
	std::vector<QwordFill> qword_fills;
	bool use_bda = true;
	void push_qword_clear(const Vulkan::BufferHandle &buffer, VkDeviceSize offset);
	Vulkan::Program *vram_copy_program = nullptr;
	/* Without 8-bit storage, the _no8 variants. */
	bool has_8bit = true;
	Vulkan::Program *ubershader_program = nullptr;
	/* Without descriptor indexing, the fixed-array ubershaders, a render
	 * pass of at most PGS_FIXED_TEXTURES textures, and a blank texture for
	 * the array's unused bindings. */
	bool has_indexing = true;
	Vulkan::ImageHandle blank_texture;
	Vulkan::Program *upload_programs[2] = {};
	/* Without 16-bit storage or shaderInt16, the _no16 variants, which also
	 * go without 8-bit storage and BDA, and a word per primitive list
	 * entry. */
	bool has_16bit = true;
	Vulkan::Program *binning_program = nullptr;
	Vulkan::Program *triangle_setup_program = nullptr;
	Vulkan::Program *single_sample_program = nullptr;
	Vulkan::Program *clut_write_program = nullptr;
	Vulkan::Program *rr5_mirror_program = nullptr;
	Vulkan::BufferHandle rr5_depth_spill;

	struct Scratch
	{
		Vulkan::BufferHandle buffer;
		VkDeviceSize offset = 0;
		VkDeviceSize size = 0;
	};


	/* The upload ring: a host-cached buffer, its rooms in use oldest
	 * first, each with the value whose submission is the last to read it
	 * (UINT64_MAX until one carries a value; open, while its transfer
	 * still takes packets). */
	struct
	{
		Vulkan::BufferHandle buffer;
		uint8_t *host = nullptr;
		/* (its rooms: pgs_upload_ring.c) */
		pgs_upload_ring rooms = {};
	} upload_ring;
	bool upload_ring_holds(const void *p) const;
	/* Scratch buffers filled up and set aside (pgs_scratch_pool.c): the
	 * device scratches' (four, as many as there are scratches), and the
	 * attribute scratches' (six: each of the three and its host copy) */
	pgs_scratch_pool retired_scratch = {};
	pgs_scratch_pool retired_attribute_scratch = {};
	VkDeviceSize attribute_scratch_size = 0;
	void retire_scratch(Scratch &scratch, Vulkan::BufferDomain domain);
	Vulkan::BufferHandle take_retired_scratch(VkDeviceSize size, Vulkan::BufferDomain domain);

	struct AttributeScratch : Scratch
	{
		Vulkan::BufferHandle gpu_buffer;
		VkDeviceSize flushed_to = 0;
	};

	struct TextureUpload
	{
		Vulkan::ImageHandle image;
		TextureDescriptor desc;
		Scratch scratch;
		struct
		{
			Vulkan::BufferHandle buffer;
			VkDeviceSize offset;
			VkDeviceSize size;
			Vulkan::BufferHandle indirect;
			VkDeviceSize indirect_offset;
		} indirection;
	};

	struct TextureAnalysis
	{
		VkDeviceAddress indirect_dispatch_va;
		VkDeviceAddress indirect_workgroups_va;
		VkDeviceAddress indirect_bitmask_va;
		uvec2 size_minus_1;
		uint32_t base_xy;
		uint32_t block_stride_layers;
		uint32_t flags;
		enum { ENABLED_BIT = 1 << 0 };
	};
	static_assert(sizeof(TextureAnalysis) % 16 == 0, "Unaligned TextureAnalysis");
	static_assert(offsetof(TextureAnalysis, base_xy) == 32 &&
	              offsetof(TextureAnalysis, block_stride_layers) == 36 &&
	              offsetof(TextureAnalysis, flags) == 40 &&
	              sizeof(TextureAnalysis) == 48, "TextureAnalysis no longer matches sampler_feedback.comp's std140 layout");
	static_assert(sizeof(TextureAnalysis) * MaxTextures <= Vulkan::VULKAN_MAX_UBO_SIZE, "Too large analysis struct.");

	std::vector<TextureUpload> texture_uploads;
	std::vector<TextureAnalysis> texture_analysis;

	struct
	{
		Vulkan::BufferHandle clut;
		Vulkan::BufferHandle gpu;
		Vulkan::BufferHandle cpu;
		Vulkan::BufferHandle vram_copy_atomics;
		Vulkan::BufferHandle vram_copy_payloads;

		Scratch device_scratch, rebar_scratch;

		VkDeviceSize ssbo_alignment = 0;

		Vulkan::BufferHandle fixed_rcp_lut;
		Vulkan::BufferViewHandle fixed_rcp_lut_view;
		Vulkan::BufferHandle float_rcp_lut;
		Vulkan::BufferViewHandle float_rcp_lut_view;
		Vulkan::ImageHandle phase_lut;


		// Attribute buffers, for zero-copy on UMA and single copy on dGPU.
		AttributeScratch pos_scratch, attr_scratch, prim_scratch;
		VertexPosition *pos = nullptr;
		VertexAttribute *attr = nullptr;
		PrimitiveAttribute *prim = nullptr;
	} buffers;

	Scratch indirect_single_sample_heuristic;
	Scratch work_list_single_sample;
	Scratch work_list_super_sample;

	VkDeviceSize allocate_device_scratch(VkDeviceSize size, Scratch &scratch, const void *data);
	void reserve_attribute_scratch(VkDeviceSize size, AttributeScratch &scratch);
	void commit_attribute_scratch(VkDeviceSize size, AttributeScratch &scratch);
	void flush_attribute_scratch(AttributeScratch &scratch);

	Vulkan::BindlessDescriptorPoolHandle bindless_allocator;
	struct ExhaustedDescriptorPool
	{
		Vulkan::BindlessDescriptorPoolHandle exhausted_pool;
		uint64_t timeline = 0;
	};
	/* The pools used up, oldest first, each handed back once the GPU is
	 * past its value: room for EXHAUSTED_POOLS, made with the renderer (one
	 * past it lets the oldest go, destroyed when the GPU is done). And the
	 * pools made at init past the first, taken before one is made in play. */
	enum { EXHAUSTED_POOLS = 16, SPARE_POOLS = 3 };
	struct ExhaustedPoolRing
	{
		ExhaustedDescriptorPool e[EXHAUSTED_POOLS];
		unsigned first = 0, count = 0;
		bool empty() const { return count == 0; }
		ExhaustedDescriptorPool &front() { return e[first]; }
		ExhaustedDescriptorPool &back() { return e[(first + count - 1) % EXHAUSTED_POOLS]; }
		void pop()
		{
			e[first] = {};
			first = (first + 1) % EXHAUSTED_POOLS;
			count--;
		}
		void push(ExhaustedDescriptorPool &&p)
		{
			if (count == EXHAUSTED_POOLS)
				pop();
			e[(first + count) % EXHAUSTED_POOLS] = std::move(p);
			count++;
		}
	} exhausted_descriptor_pools;
	Vulkan::BindlessDescriptorPoolHandle spare_pools[SPARE_POOLS];
	unsigned num_spare_pools = 0;
	Vulkan::BindlessDescriptorPoolHandle get_bindless_pool();
	Vulkan::Semaphore descriptor_timeline;
	uint64_t next_descriptor_timeline_signal = 1;

	// The two CRTC circuit images, kept from one vsync to the next and
	// recreated only when their size changes. One that is handed out as
	// the raw scanout is dropped from here, since the caller then holds it.
	Vulkan::ImageHandle scanout_circuits[2];
	Vulkan::ImageHandle acquire_scanout_image(Vulkan::ImageHandle &slot, const Vulkan::ImageCreateInfo &info,
	                                          pgs_image_spares *recycle);

	void ensure_command_buffer(Vulkan::CommandBufferHandle &cmd, Vulkan::CommandBuffer::Type type);
	void init_luts();
	void init_phase_lut(uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2);
	void init_vram(const GSOptions &options);
	Vulkan::BufferHandle create_vram_buffer(VkDeviceSize size, bool &host_visible);

	void upload_texture(const TextureUpload &upload);
	Vulkan::BufferBlockAllocation bind_textures(Vulkan::CommandBuffer &cmd, const RenderPass &rp);

	bool bound_texture_has_array = false;
	// Where this pass's textures start in the bound bindless set.
	uint32_t bindless_base = 0;

	Vulkan::BufferBlockAllocation bind_frame_resources(const RenderPass &rp);
	void bind_frame_resources_instanced(const RenderPass &rp, uint32_t instance, uint32_t num_primitives);
	void allocate_scratch_buffers(Vulkan::CommandBuffer &cmd, const RenderPass &rp);
	void allocate_scratch_buffers_instanced(Vulkan::CommandBuffer &cmd, const RenderPass &rp,
	                                        uint32_t instance, uint32_t num_primitives);
	void dispatch_triangle_setup(Vulkan::CommandBuffer &cmd, const RenderPass &rp);
	void dispatch_binning(Vulkan::CommandBuffer &cmd, const RenderPass &rp, uint32_t instance,
	                      uint32_t base_primitive, uint32_t num_primitives);
	void dispatch_single_sample_heuristic(Vulkan::CommandBuffer &cmd, const RenderPass &rp);
	void dispatch_texture_analysis(Vulkan::CommandBuffer &cmd, const RenderPass &rp,
	                               const Vulkan::BufferBlockAllocation &states,
	                               const Vulkan::BufferBlockAllocation &tex_infos);
	void dispatch_shading(Vulkan::CommandBuffer &cmd, const RenderPass &rp, uint32_t instance,
	                      uint32_t base_primitive, uint32_t num_primitives);

	void dispatch_shading_commands(Vulkan::CommandBuffer &cmd,
	                               const RenderPass &rp,
	                               uint32_t instance,
	                               bool post_barrier,
	                               uint32_t base_primitive,
	                               uint32_t num_primitives);

	void dispatch_read_aliased_depth_passes(
			Vulkan::CommandBuffer &cmd, const RenderPass &rp, uint32_t instance, uint32_t depth_psm,
			ShadingDescriptor &push,
			uint32_t base_primitive, uint32_t first_z_sensitive, uint32_t num_primitives);

	void flush_palette_upload();

	bool render_pass_instance_is_deduced_blur(const RenderPass &rp, uint32_t instance) const;


	void dispatch_cache_read_only_depth(Vulkan::CommandBuffer &cmd, const RenderPass &rp, uint32_t depth_psm, uint32_t instance);

	void flush_rendering(const RenderPass &rp, uint32_t instance, uint32_t base_primitive, uint32_t num_primitives);

	struct SamplingRect
	{
		VkExtent2D valid_extent;
		VkExtent2D image_extent;
		uint32_t phase_offset;
		uint32_t phase_stride;
	};

	void sample_crtc_circuit(Vulkan::CommandBuffer &cmd, const Vulkan::Image &img,
	                         const DISPFBBits &dispfb, const SamplingRect &rect, uint32_t super_samples,
	                         uint32_t scale_x_log2, uint32_t scale_y_log2, bool filtered,
	                         const Vulkan::Image *promoted);

	static SamplingRect compute_circuit_rect(const PrivRegisterState &priv, uint32_t phase,
	                                         const DISPLAYBits &display, bool force_progressive,
	                                         const Vulkan::Image *promoted);

	void copy_blocks(Vulkan::CommandBuffer &cmd, const Vulkan::Buffer &dst, const Vulkan::Buffer &src,
	                 uint32_t *masks, size_t first_word, size_t num_words, bool invalidate_super_sampling,
	                 uint32_t block_size);

	struct CopyDescriptorPayload
	{
		CopyDescriptor copy;
		Vulkan::BufferBlockAllocation alloc;
		/* The payload byte alloc starts at (pgs_host_copy.h). */
		size_t host_base;
	};
	std::vector<CopyDescriptorPayload> pending_copies;
	const Vulkan::Buffer *copy_source_buffer(const CopyDescriptorPayload &copy) const;
	void emit_copy_vram(Vulkan::CommandBuffer &cmd,
	                    const uint32_t *dispatch_order,
	                    uint32_t num_dispatches, bool prepare_only);

	FlushStats stats = {};
	void check_flush_stats();

	// The last fields the deinterlacer reads, and the one that fell out of
	// the ring, written next (pgs_scanout_images.c).
	pgs_field_ring vsync_fields = {};
	Vulkan::ImageHandle fastmad_deinterlace(Vulkan::CommandBuffer &cmd, const VSyncInfo &vsync);

	// Slangmosh
	Shaders<> shaders;
	Vulkan::Program *blit_quad = nullptr;
	Vulkan::Program *sample_quad[2] = {};
	Vulkan::Program *weave_quad = nullptr;

	void drain_compilation_tasks();
	void drain_compilation_tasks_nonblock();
	/* The rate kick_compilation_tasks built for, x | y << 4. */
	uint32_t prebuilt_sampling_rate = UINT32_MAX;
	retro_atomic_int_t compilation_tasks_active;
	/* The device's pipeline handoff is open until every builder is
	 * joined. */
	bool handoff_open = false;

	/* std::async's future was asked for three things here: run the batch
	 * on another thread, ask whether it has finished without blocking
	 * (drain_compilation_tasks_nonblock), and join
	 * (drain_compilation_tasks).  An rthreads thread plus a flag the
	 * worker releases as its last act covers all three; the task carries
	 * what the thread builds, so starting it allocates nothing more.  Held
	 * by pointer because the flag is neither copyable nor movable and the
	 * vector grows. */
	struct CompilationTask
	{
		GSRenderer *renderer = nullptr;
		sthread_t *thread = nullptr;
		retro_atomic_int_t done;
		unsigned builder = 0;
		size_t num_small = 0;
		std::vector<Vulkan::DeferredPipelineCompile> dealt;
		CompilationTask() { retro_atomic_int_init(&done, 0); }
		~CompilationTask()
		{
			if (thread)
				sthread_join(thread);
		}
	};
	void compilation_task_run(CompilationTask &task);
	static void compilation_task_entry(void *task);
	std::vector<std::unique_ptr<CompilationTask>> compilation_tasks;
	/* The small passes' pipelines built so far (kick_compilation_tasks
	 * waits for all of them), and their eventcount. */
	retro_atomic_size_t small_built;
	retro_eventcount_t small_built_event;
	/* The small passes themselves, taken one at a time by whichever
	 * thread gets there first -- the builders, and the thread waiting
	 * for them -- with one atomic add on the next one's index. */
	std::vector<Vulkan::DeferredPipelineCompile> small_compile_tasks;
	retro_atomic_size_t small_compile_next;

	/* A shading dispatch whose own variant is not built draws with the
	 * dynamic ubershader (its formats and flags in the push constants,
	 * one pipeline a sampling rate, built before the first frame) while
	 * the variant builder, a thread of its own, builds the variant. Room
	 * for VARIANT_JOBS asked and not yet taken back, made at init: the
	 * frame never allocates, never waits, and when the room is taken the
	 * next dispatch asks again. A local copy between two formats whose
	 * pipeline is not built does the same with the copy whose source
	 * format is the descriptor's (one a destination format). */
	enum { VARIANT_JOBS = 32 };
	struct VariantBuilt
	{
		Vulkan::Program *program;
		granite_hash hash;
		Vulkan::Pipeline pipeline;
	};
	Vulkan::Program *ubershader_dynamic = nullptr;
	retro_spsc_t variant_jobs;    /* frame -> builder: DeferredPipelineCompile */
	retro_spsc_t variant_results; /* builder -> frame: VariantBuilt */
	retro_eventcount_t variant_wake;
	retro_atomic_int_t variant_stop;
	sthread_t *variant_thread = nullptr;
	void variant_builder_loop();
	static void variant_builder_entry(void *renderer);
	bool variant_running = false;
	/* the frame's: what is asked and not taken back */
	granite_hash variant_pending[VARIANT_JOBS];
	unsigned variant_in_flight = 0;
	/* LRPS2_TEST_PGS_DYNAMIC: every shading dispatch and copy between
	 * two formats with the dynamic one */
	bool test_dynamic = false;
	uint64_t dynamic_dispatches = 0;
	uint64_t dynamic_copies = 0;
	uint64_t variants_asked = 0;
	void start_variant_builder();
	void stop_variant_builder();
	void take_built_variants();
	bool variant_missing(Vulkan::CommandBuffer &cmd, bool record);
	bool use_dynamic_shading(Vulkan::CommandBuffer &cmd);
	void dispatch_shading_indirect(Vulkan::CommandBuffer &cmd, const Vulkan::Buffer &buffer, VkDeviceSize offset);

	uint64_t query_timeline(const Vulkan::Semaphore &sem) const;

	std::vector<Vulkan::ImageHandle> recycled_image_handles;
	/* 4096 startup-sized handle slots shared by all shapes. The C89
	 * index hashes exact dimensions and tracks oldest-first exhaustion;
	 * a hot shape is not capped to a single bucket's 64 slots. */
	enum { RECYCLED_IMAGE_BUCKETS = PGS_IMAGE_SLAB_BUCKETS, RECYCLED_IMAGE_BUCKET_ROOM = PGS_IMAGE_SLAB_SLOTS / PGS_IMAGE_SLAB_BUCKETS, RECYCLED_IMAGE_MAX_DIM = 4096 };
	struct RecycledImage
	{
		uint32_t width;
		uint32_t height;
		uint32_t levels;
		uint32_t layers;
		Vulkan::ImageHandle image;
	};
	std::vector<RecycledImage> recycled_image_pool[RECYCLED_IMAGE_BUCKETS];
	std::unique_ptr<pgs_image_slab_index> image_slab_index;
	static VkDeviceSize recycled_image_size(uint32_t width, uint32_t height, uint32_t layers);
	void move_image_handles_to_slab();
	Vulkan::ImageHandle pull_image_handle_from_slab(uint32_t width, uint32_t height, uint32_t levels, uint32_t samples);
	VkDeviceSize total_image_slab_size = 0;
	VkDeviceSize max_image_slab_size = 0;
	VkDeviceSize max_allocated_image_memory_per_flush = 0;
	VkDeviceSize image_slab_high_water_mark = 0;
	void flush_slab_cache();

	std::vector<uint32_t> vram_copy_write_pages;
	std::vector<uint32_t> sync_vram_shadow_pages;

	bool can_potentially_super_sample() const;


	bool scanout_is_interlaced(const PrivRegisterState &priv, const VSyncInfo &info) const;
	uint32_t get_target_hierarchical_binning(uint32_t num_primitives, uint32_t coarse_tiles_width, uint32_t coarse_tiles_height) const;
	void set_hierarchical_binning_subgroup_config(Vulkan::CommandBuffer &cmd, uint32_t hier_factor) const;

	void allocate_upload_indirection(TextureAnalysis &analysis, TextureUpload &upload);

	void flush_qword_clears();
	void ensure_clear_cmd();
};
}
