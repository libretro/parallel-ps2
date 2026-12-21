// SPDX-FileCopyrightText: 2024 Arntzen Software AS
// SPDX-FileContributor: Hans-Kristian Arntzen
// SPDX-FileContributor: Runar Heyer
// SPDX-License-Identifier: LGPL-3.0+

#pragma once

#include "pgs_page_tracker.h"
#include "pgs_renderer.h"
#include "gs_registers.hpp"
#include "pgs_feedback.h"
#include "pgs_palette_memo.h"
#include "granite_device.hpp"
#include "intrusive_hash_map.hpp"
#include "pgs_util.h"
#include <stddef.h>
#include <vector>
#include <type_traits>
#include <memory>
#include "../../../../patch_manager/ridge_racer_v/render.h"

/* Vertex-kick kernels; plain C, so it goes in ahead of the namespace. */
#include "pgs_vertex_kernels.h"

namespace ParallelGS
{
/* A vsync's picture, its image a handle (pgs_scanout_result's otherwise). */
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

typedef pgs_texture_rect TexRect;

/* pgs_texture_descriptor, its registers typed */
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
static_assert(sizeof(TextureDescriptor) == sizeof(pgs_texture_descriptor) &&
              offsetof(TextureDescriptor, clamp) == offsetof(pgs_texture_descriptor, clamp) &&
              offsetof(TextureDescriptor, palette_bank) == offsetof(pgs_texture_descriptor, palette_bank) &&
              offsetof(TextureDescriptor, hash) == offsetof(pgs_texture_descriptor, hash) &&
              offsetof(TextureDescriptor, rect) == offsetof(pgs_texture_descriptor, rect),
              "TextureDescriptor is pgs_texture_descriptor");

/* (pgs_palette_memo.h: the registers as their bits) */
typedef pgs_palette_upload PaletteUploadDescriptor;
/* (pgs_copy.h) */
typedef pgs_copy_descriptor CopyDescriptor;
/* (pgs_render_pass.h: FRAME and ZBUF as their bits) */
typedef pgs_fb_descriptor FBDescriptor;
/* A render pass and what it draws with (pgs_render_pass.h) */
typedef pgs_texture_info TextureInfo;
typedef pgs_render_pass RenderPass;

/* (pgs_renderer.h) */
static constexpr uint32_t MaxPrimitivesPerFlush = PGS_MAX_PRIMITIVES_PER_FLUSH;
static constexpr uint32_t MaxStateVectors = PGS_MAX_STATE_VECTORS;
static constexpr uint32_t MaxTextures = PGS_MAX_TEXTURES;
static constexpr uint32_t CLUTInstances = PGS_CLUT_INSTANCES;
static constexpr uint32_t PageSize = PGS_PAGE_SIZE;
static constexpr uint32_t CLUTSize = PGS_CLUT_SIZE;
static constexpr uint32_t MaxRenderPassInstances = PGS_MAX_RENDER_PASS_INSTANCES;
static constexpr uint32_t MaxSamplingRateLog2 = PGS_MAX_SAMPLING_RATE_LOG2;

enum class SuperSampling
{
	X1 = 1,
	X2 = 2,
	X4 = 4,
	X8 = 8,
	X16 = 16,
	X32 = 32
};

struct ContextState
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEX1Bits> tex1;
	Reg64<CLAMPBits> clamp;
	Reg64<XYOFFSETBits> xyoffset;
	Reg64<MIPTBPBits> miptbl_1_3;
	Reg64<MIPTBPBits> miptbl_4_6;
	Reg64<SCISSORBits> scissor;
	Reg64<ALPHABits> alpha;
	Reg64<TESTBits> test;
	Reg64<FBABits> fba;
	Reg64<FRAMEBits> frame;
	Reg64<ZBUFBits> zbuf;
};
static_assert(sizeof(ContextState) == 96 && offsetof(ContextState, tex0) == 0 &&
              offsetof(ContextState, clamp) == 16 && offsetof(ContextState, xyoffset) == 24 &&
              offsetof(ContextState, scissor) == 48 && offsetof(ContextState, frame) == 80 &&
              offsetof(ContextState, zbuf) == 88, "field context adapter layout");

struct RegisterState
{
	ContextState ctx[2];
	Reg64<PRIMBits> prim;
	Reg64<RGBAQBits> rgbaq;
	Reg64<STBits> st;
	Reg64<UVBits> uv;
	Reg64<FOGBits> fog;
	Reg64<PRMODECONTBits> prmodecont;
	Reg64<TEXCLUTBits> texclut;
	Reg64<TEXABits> texa;
	Reg64<FOGCOLBits> fogcol;
	Reg64<DIMXBits> dimx;
	Reg64<DTHEBits> dthe;
	Reg64<COLCLAMPBits> colclamp;
	Reg64<PABEBits> pabe;
	Reg64<BITBLTBUFBits> bitbltbuf;
	Reg64<TRXPOSBits> trxpos;
	Reg64<TRXREGBits> trxreg;
	Reg64<TRXDIRBits> trxdir;
	Reg64<SCANMSKBits> scanmsk;
	// XYZ and XYZF are consumed inline in vertex kick.

	float internal_q = 1.0f;
	uint32_t cached_cbp[2] = {};
};

struct GIFPath
{
	GIFTagBits tag;
	uint32_t reg;
	uint32_t loop;
};

struct PrivRegisterState
{
	union
	{
		struct
		{
			alignas(16) PMODEBits pmode;
			alignas(16) SMODE1Bits smode1;
			alignas(16) SMODE2Bits smode2;
			alignas(16) DummyBits srfsh;
			alignas(16) DummyBits synch1;
			alignas(16) DummyBits synch2;
			alignas(16) SYNCVBits syncv;
			alignas(16) DISPFBBits dispfb1;
			alignas(16) DISPLAYBits display1;
			alignas(16) DISPFBBits dispfb2;
			alignas(16) DISPLAYBits display2;
			alignas(16) EXTBUFBits extbuf;
			alignas(16) EXTDATABits extdata;
			alignas(16) EXTWRITEBits extwrite;
			alignas(16) BGCOLORBits bgcolor;
		};
		uint64_t qwords_lo[0x200];
	};

	union
	{
		struct
		{
			alignas(16) CSRBits csr;
			alignas(16) IMRBits imr;
			uint64_t pad0_[5];
			alignas(16) BUSDIRBits busdir;
			uint64_t pad1_[7];
			alignas(16) SIGLBLIDBits siglblid;
		};
		uint64_t qwords_hi[0x200];
	};
};

enum StateDirtyFlagBits : uint32_t
{
	STATE_DIRTY_FB_BIT = 1 << 0,
	STATE_DIRTY_TEX_BIT = 1 << 1,
	STATE_DIRTY_STATE_BIT = 1 << 2,
	STATE_DIRTY_PRIM_TEMPLATE_BIT = 1 << 3,
	STATE_DIRTY_FEEDBACK_BIT = 1 << 4,
	STATE_DIRTY_DEGENERATE_BIT = 1 << 5,
	STATE_DIRTY_SCISSOR_BIT = 1 << 6,
	STATE_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT = 1 << 7,
	STATE_DIRTY_ALL_BITS = STATE_DIRTY_FB_BIT |
	                       STATE_DIRTY_TEX_BIT |
	                       STATE_DIRTY_STATE_BIT |
	                       STATE_DIRTY_PRIM_TEMPLATE_BIT |
	                       STATE_DIRTY_FEEDBACK_BIT |
	                       STATE_DIRTY_DEGENERATE_BIT |
	                       STATE_DIRTY_SCISSOR_BIT |
	                       STATE_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT
};
using StateDirtyFlags = uint32_t;

struct PromotedBackbuffer
{
	uint32_t FBP;
	Vulkan::ImageHandle img;
	/* The last copy out of use (a transfer into the frame buffer, or a
	 * pass about to make the next), made into again by the next that fits */
	Vulkan::ImageHandle kept;
};

// How an interlaced scanout's fields become a frame (weave.frag's method).
enum class DeinterlaceMethod : uint32_t
{
	// Motion-adaptive: weave where the fields agree, bob where they move.
	FastMAD = 0,
	// The other line from the previous field.
	Weave = 1,
	// The other line from the current field's lines around it.
	Bob = 2,
	// The last two fields line-doubled and averaged.
	Blend = 3
};

struct VSyncInfo
{
	uint32_t phase;
	VkImageLayout dst_layout;
	VkPipelineStageFlags2 dst_stage;
	VkAccessFlags2 dst_access;

	// Attempts to force progressive scan when possible, i.e. INT = 1, FFMD = 0.
	// Rather than scanning out every other line as prescribed, just scan out the full resolution as-is.
	bool force_progressive;
	// If true, includes the overscan area. This results in black borders.
	bool overscan;
	// Tries to counteract field blending.
	// For force_progressive or super-sampling, setting this to true is usually a good idea.
	bool anti_blur;
	// Honor CRTC offsets. Otherwise, tries to avoid any slight pixel shifts causing small black borders.
	// Especially relevant in no-overscan mode.
	bool crtc_offsets;

	// The game draws fields but shows each of them whole, non-interlaced.
	// With super-sampling, sprites then take their samples at half-line steps as they do for a field.
	bool fields_shown_whole;

	// Use MAGH to deduce desired scanout resolution horizontally.
	// Generally, analog video does not have a fixed horizontal resolution, so we're free to fudge it a bit.
	// Avoids extra bi-linear blur for 512x448 games, but will interact funny with integer scaling for example.
	bool adapt_to_internal_horizontal_resolution;

	// If only one circuit is active (usually requires anti_blur to force single circuit),
	// no deinterlacing is required, CRTC offsets are disabled, overscan is disabled,
	// and there's no blending against background color,
	// the final circuit merge step is skipped.
	// This can help games which don't scan out the full 224 lines for example.
	// This will look funny if the game is constantly changing vertical scanout resolution.
	bool raw_circuit_scanout;

	// Images the caller has finished with, offered back: the scanout result
	// is rendered into one of these when its size matches, instead of a fresh
	// image every frame. Taken ones are removed from the list
	// (pgs_scanout_images.c).
	pgs_image_spares *recycle = nullptr;

	// When using SSAA, attempt to scan out a higher resolution image based on the super samples.
	// This only works well if the game is rendering 3D geometry directly to the frame buffer which is used to scanout.
	// Some games blit the real framebuffer to scanout location using textures, which will lose the SSAA information necessary to scanout,
	// and the result will look like pixelated nearest-neighbor upscaling instead.
	// Requires a minimum of 4x SSAA to work. 8x SSAA and 16x SSAA adds some super-sampling over the double resolution scanout.
	// For best results, force_progressive must also be used.
	// Requested log2 of the scanout upsample factor (0 = off, 1 = 2x, 2 = 4x).
	// Clamped internally to what the super-sampling grid can feed.
	uint32_t high_resolution_scanout;
	// At 4x, reconstruct each output pixel with a 9-tap tent over the
	// neighboring grid samples instead of the single point sample. Real
	// texture anti-aliasing at full resolution, for about half a pixel
	// of softness. Ignored below 4x.
	bool high_res_scanout_filtered;
	// A field-rendered game at 4x takes every row of samples its field
	// lines carry, up to the frame at four times its height, instead of
	// stopping at twice. Needs a grid with eight rows of samples per
	// pixel; on a smaller grid the scanout is what that grid gives.
	bool high_res_scanout_full_field;

	// If using interlaced, defer any attempt to deinterlace and just return the raw output as-is with phase information.
	// User is responsible for deinterlacing in whatever way is appropriate.
	bool skip_deinterlace;
	// Otherwise, how the fields are deinterlaced.
	DeinterlaceMethod deinterlace;
};

struct GSOptions
{
	SuperSampling super_sampling = SuperSampling::X1;
	uint32_t vram_size = 4 * 1024 * 1024; // This should generally not be touched.
	uint32_t field_display_width = 0;
	uint32_t field_display_mode = 0;
	bool dynamic_super_sampling = false; // If super sampling rate can be toggled in-flight.
	bool ordered_super_sampling = true; // Prefers ordered grid. Aids debugging.
	bool super_sampled_textures = false;
	/* Compute pipelines a device recorded before, built ahead of every
	 * other variant; read during init only. */
	const Vulkan::Device::ComputePipelineRecord *prebuild = nullptr;
	unsigned num_prebuild = 0;
	/* The same for the graphics pipelines, whose render passes are made
	 * again during init. */
	const Vulkan::Device::GraphicsPipelineRecord *prebuild_graphics = nullptr;
	unsigned num_prebuild_graphics = 0;
};

// Pragmatic hacks which may or may not be useful.
// Not accurate. Use at your own risk.
struct Hacks
{
	// Forces LOD0 to be read. Can break games which don't populate LOD0 with meaningful data.
	// Can be useful when up-scaling to retain more texture detail.
	bool disable_mipmaps = false;

	// Disables FIFO readbacks if sync is required and replace them with all zero bytes.
	// Will mostly likely cause wrong/glitched results,
	// but may work around otherwise unusable performance on low-power devices or
	// be useful to triage bad performance behavior.
	bool unsynced_readbacks = false;

	// Many games do a scaled "blit" at the end of a frame before handing it to CRTC.
	// Common examples include:
	// - Scaling 512x448 to 640x448 for stupid reasons, since CRTC can do that for you anyway.
	// - Blit a backbuffer to a 16-bit frame buffer with dither, likely to save VRAM on scanout.
	// When enabled, the code will attempt to detect blit patterns, and replace the scanout with the original input texture.
	// This can lead to much improved image quality, but is not accurate and could cause issues in some odd cases.
	bool backbuffer_promotion = false;

	// Try to detect some render passes with extreme overlapping blending.
	// This can happen for fogging effects which will end up running with super-sampling
	// despite most likely not making any difference for the visual output.
	// Can squeeze out more performance on lower powered devices in some cases
	// where games abuse the GS's fill rate for e.g. ridiculously expensive fogging effects.
	bool allow_blend_demote = false;
};

class GSInterface final
{
public:
	GSInterface();
	~GSInterface();
	bool init(Vulkan::Device *device, const GSOptions &options);
	void reset_context_state();
	/* Stops the threads that build pipelines ahead and joins them. */
	void stop_compilation_tasks();

	void set_super_sampling_rate(SuperSampling super_sampling, bool ordered_grid, bool super_sampled_textures);
	void set_hacks(const Hacks &hacks);

	// GIF payload format.
	void gif_transfer(uint32_t path, const void *data, size_t size);

	// Manually tickle register state and perform any work associated with accessing said register.
	void write_register(RegisterAddr addr, uint64_t payload);

	template <typename T>
	void write_register(RegisterAddr addr, const T &t)
	{
		static_assert(std::is_pod<T>::value &&
		              sizeof(T) == sizeof(uint64_t), "Type is not 64-bit POD union");

		Reg64<T> reg{t};
		write_register(addr, reg.bits);
	}

	void *map_vram_write(size_t offset, size_t size);
	void end_vram_write(size_t offset, size_t size);
	const void *map_vram_read(size_t offset, size_t size);
	uint32_t get_vram_size() const { return vram_size; }

	void flush();

	void clobber_register_state();

	RegisterState &get_register_state();

	PrivRegisterState &get_priv_register_state();

	GIFPath &get_gif_path(uint32_t path);

	ScanoutResult vsync(const VSyncInfo &info);

	void read_transfer_fifo(void *data, uint32_t num_128b_words);

private:
	friend struct PageTrackerHostGlue;
	void flush(uint32_t flags, pgs_flush_reason reason);
	void sync_host_vram_page(uint32_t page_index, uint32_t block_mask);
	void sync_vram_host_page(uint32_t page_index);
	void sync_shadow_page(uint32_t page_index);
	void invalidate_texture_hash(granite_hash hash, bool clut);
	void forget_in_render_pass_memoization();
	void recycle_image_handle(Vulkan::ImageHandle image);
	void forget_short_term_textures();
	void flush_render_pass(pgs_flush_reason reason);
	uint64_t query_timeline();

	void mark_texture_state_dirty();
	void mark_texture_state_dirty_with_flush();

	/* (the page tracker, let go after the renderer: pgs_page_tracker.c) */
	struct Tracker
	{
		explicit Tracker(GSInterface &cb);
		~Tracker();
		Tracker(const Tracker &) = delete;
		void operator=(const Tracker &) = delete;
		pgs_page_tracker t;
	} tracker;
	/* (pgs_renderer.c; made and let go with the interface) */
	struct Renderer
	{
		explicit Renderer(pgs_page_tracker &tracker);
		~Renderer();
		Renderer(const Renderer &) = delete;
		void operator=(const Renderer &) = delete;
		pgs_renderer r;
	} renderer;
	uint32_t vram_size = 0;
	uint32_t field_display_width = 0;
	bool field_full_overlay = false;
	uint32_t field_display_mode = 0;
	rr5_render_cache *field_context_cache = nullptr;
	uint64_t field_colour_epoch[2] = {};
	uint64_t field_mirror_epoch[2] = { UINT64_MAX, UINT64_MAX };
	uint64_t field_depth_epoch = 0;
	uint64_t field_native_depth_epoch = UINT64_MAX;
	bool field_depth_spilled = false;
	void prepare_rr5_native_depth(unsigned force);
	void restore_rr5_wrapped_depth();
	std::unique_ptr<ContextState[]> field_context_views;
	/* Keep native draws out of the derived-view cache and its code. */
	inline ContextState &rendering_context(uint32_t index)
	{
		if (!field_context_cache) return registers.ctx[index];
		return rendering_context_derived(index);
	}
	inline const ContextState &rendering_context(uint32_t index) const
	{
		if (!field_context_cache) return registers.ctx[index];
		return rendering_context_derived(index);
	}
	RR5_RENDER_NOINLINE ContextState &rendering_context_derived(uint32_t index);
	RR5_RENDER_NOINLINE const ContextState &rendering_context_derived(uint32_t index) const;
	void finish_field_vertex(VertexPosition &pos, VertexAttribute &attr);
	Hacks hacks;

	std::vector<uint32_t> sync_host_vram_blocks;
	std::vector<uint32_t> sync_vram_host_pages;

	struct TransferState
	{
		std::vector<uint64_t> host_to_local_payload;
		/* A transfer whose data came in one packet is flushed from the
		 * packet itself, not from a copy of it in the vector above. */
		const uint64_t *direct = nullptr;
		size_t direct_qwords = 0;
		/* Else in the renderer's upload ring, the copies' source, when it
		 * has room for the transfer: the vector above is not used. */
		uint64_t *ring = nullptr;
		uint32_t ring_qwords = 0;
		bool host_to_local_active = false;
		uint32_t required_qwords = 0;
		uint32_t last_flushed_qwords = 0;
		CopyDescriptor copy = {};
		/* (room for local memory's whole size, the most a readback reads:
		 * pgs_transfer_readback_bytes; allocated at init) */
		uint8_t *fifo_readback = nullptr;
		uint32_t fifo_readback_128b_offset = 0;
		uint32_t fifo_readback_128b_size = 0;
		/* The bytes of a local-to-host transfer, read from local memory
		 * when the FIFO is first read: straight into the reader's buffer
		 * when it takes them all at once, into fifo_readback otherwise. */
		uint32_t fifo_readback_bytes = 0;
		bool fifo_readback_pending = false;
	} transfer_state;

	void fifo_readback_into(uint8_t *dst, uint32_t bytes);
	void fifo_readback_materialize();
	void flush_pending_transfer(bool keep_alive);
	void transfer_append(const uint64_t *payload, size_t count);
	size_t transfer_payload_qwords() const;
	void check_pending_transfer();
	void init_transfer();

	RegisterState registers = {};
	PrivRegisterState priv_registers = {};

	// What a texture of the render pass reads: its TEX0 and the CLAMP it is
	// sampled with.
	struct TextureSource
	{
		TEX0Bits tex0;
		CLAMPBits clamp;
	};

	// Tracks state for a render pass
	/* A pass can cycle through more than sixteen read-only palettes.
	 * Keep 64 entries: the bounded CLUT history and invalidation rules
	 * still apply; only capacity evictions are reduced. */
	enum { NumMemoizedPalettes = PGS_PALETTE_MEMO_SIZE };
	struct RenderPassState
	{
		VertexPosition *positions = nullptr;
		VertexAttribute *attributes = nullptr;
		PrimitiveAttribute *prim = nullptr;
		uint32_t primitive_count = 0;

		std::vector<StateVector> state_vectors;
		std::vector<Vulkan::ImageHandle> held_images;
		std::vector<TextureInfo> tex_infos;
		std::vector<TextureSource> tex_sources;

		bool tex_infos_has_super_samples = false;

		uint32_t clut_instance = 0;
		uint32_t latest_clut_instance = 0;

		/* (flat map entries: the key first) */
		struct StateVectorToIndex
		{
			uint64_t key;
			uint32_t index;
			uint32_t state_vector_pad;
		};

		struct TextureStateToLocalIndex
		{
			uint64_t key;
			uint64_t valid_at_texflush;
			uint32_t index;
			bool long_term;
			bool valid;
		};

		Util::FlatMap<StateVectorToIndex> state_vector_map;
		Util::FlatMap<TextureStateToLocalIndex> texture_map;

		uint32_t pending_palette_updates = 0;
		// The first of the two lines of the last palette forwarded from the
		// lines that drew it, or UINT32_MAX.
		uint32_t forwarded_palette_lines = UINT32_MAX;

		/* the palettes uploaded, newest last (pgs_palette_memo.c) */
		pgs_palette_memo memoized_palettes;

		// Modifying FRAME register can still be batched as long as we can express it
		// in terms of simple coordinate offsets.
		// Important optimization for some games which use FRAME register to do viewport shifts.
		struct Instance
		{
			ivec4 bb = { INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN };
			Reg64<FRAMEBits> frame = {};
			Reg64<ZBUFBits> zbuf = {};
			uint32_t color_write_mask = 0;
			bool z_sensitive = false;
			bool z_write = false;
			bool z_feedback = false;
			bool has_channel_shuffle = false;
			uint32_t fb_page_width_log2 = 0;
			uint32_t fb_page_height_log2 = 0;
			uint32_t z_page_width_log2 = 0;
			uint32_t z_page_height_log2 = 0;
		};
		Instance instances[MaxRenderPassInstances];
		uint32_t num_instances = 1;
		uint32_t current_instance = 0;

		bool last_triangle_is_parallelogram_candidate = false;
		bool is_color_feedback = false;
		bool is_depth_feedback = false;
		bool is_awkward_color_feedback = false;
		bool is_potential_feedback = false;
		bool is_potential_channel_shuffle = false;
		bool current_primitive_is_channel_shuffle = false;

		// For potential feedback, we need crude UV bb analysis to see if we're
		// actually straddling into framebuffer territory.
		pgs_potential_feedback potential_feedback = {}; /* (pgs_feedback.h) */

		pgs_render_pass_feedback feedback_mode = PGS_RENDER_PASS_FEEDBACK_NONE;
		bool has_aa1 = false;
		bool has_scanmsk = false;
		bool has_hazardous_short_term_texture_caching = false;
		bool has_optimized_short_term_texture_caching = false;
		bool field_aware_rendering = false;

		pgs_prim_order last_triangle_parallelogram_order;

		uint32_t feedback_psm = 0;
		uint32_t feedback_cpsm = 0;

		// For debug
		uint32_t label_key = 0;

		int32_t ofx = 0;
		int32_t ofy = 0;

		ivec2 scissor_lo;
		ivec2 scissor_hi;
		int scissor_hi_x_fb;
		bool can_fb_wraparound;
	} render_pass;

	// Register handlers

	using RegListHandler = void (GSInterface::*)(uint64_t payload);
	using PackedHandler = void (GSInterface::*)(const void *words);
	RegListHandler ad_handlers[128] = {};
	RegListHandler reglist_handlers[16] = {};
	PackedHandler packed_handlers[16] = {};
	void setup_handlers();

	void reglist_nop(uint64_t payload);
	void packed_nop(const void *words);

	template <RegListHandler Handler> void packed_a_d_forward(const void *words);
	void packed_RGBAQ(const void *words);
	void packed_ST(const void *words);
	void packed_UV(const void *words);
	void packed_FOG(const void *words);

#define DECL_REG(reg, addr) void a_d_##reg(uint64_t payload);
#include "gs_register_addr.h"
#undef DECL_REG
	template <int CTX> void a_d_TEX2(uint64_t payload);

	void shift_vertex_queue();
	void gather_kick_regs(::pgs_kick_regs &g) const;
	void vertex_kick_xyz(Reg64<XYZBits> xyz);
	void vertex_kick_xyzf(Reg64<XYZFBits> xyzf, uint32_t packed_z = 0, bool packed_ftoi4 = false);
	template <bool ADC> void packed_XYZF(const void *words);
	template <bool ADC> void packed_XYZ(const void *words);
	template <bool ADC, bool FOG, PRIMType PRIM> void packed_XYZ(const void *words);
	void drawing_kick(bool adc);
	template <PRIMType PRIM>
	void drawing_kick(bool adc);
	void reset_vertex_queue();

	using DrawHandler = void (GSInterface::*)(bool adc);
	// Specialized handlers that come up again and again.
	// Idea is from GSdx, but the concept is very obvious when you see some dumps.
	using OptimizedPacketHandler = void (GSInterface::*)(const void *words, uint32_t nloops);
	DrawHandler draw_handler = nullptr;
	// One per GIFPath.
	OptimizedPacketHandler optimized_draw_handler[4] = {};

	// Optimized handlers.
	template <bool FOG, PRIMType PRIM, int factor>
	void packed_STQRGBAXYZ(const void *words, uint32_t num_vertices);
	template <bool FOG, PRIMType PRIM, int factor>
	void packed_UVRGBAXYZ(const void *words, uint32_t num_vertices);
	template <int count>
	void packed_ADONLY(const void *words, uint32_t num_loops);
	template <bool FOG>
	void packed_STXYZSTRGBAXYZ_sprite(const void *workds, uint32_t num_loops);

	void update_draw_handler();
	void update_optimized_gif_handler(uint32_t path);

	enum class FBFeedbackMode
	{
		None = PGS_FB_FEEDBACK_NONE,
		Pixel = PGS_FB_FEEDBACK_PIXEL,
		Sliced = PGS_FB_FEEDBACK_SLICED,
		BypassHazards = PGS_FB_FEEDBACK_BYPASS_HAZARDS
	};

	uint32_t drawing_kick_update_texture(FBFeedbackMode feedback_mode, const ivec4 &uv_bb, const ivec4 &bb);

	struct PrimitiveTemplate
	{
		uint32_t state, tex, tex2;
	};

	struct StateTracker
	{
		PrimitiveTemplate prim_template = {};

		/* The per-primitive record with everything a state change decides
		 * already in place; a kick copies it and fills in the bits that
		 * belong to the primitive itself. Rebuilt with prim_template, so
		 * every register it reads must dirty STATE_DIRTY_PRIM_TEMPLATE_BIT:
		 * FRAME, ALPHA, TEST and FOGCOL for both contexts, and PRIM when it
		 * switches context. */
		PrimitiveAttribute prim_attr_base = {};
		StateDirtyFlags dirty_flags = STATE_DIRTY_ALL_BITS;
		bool degenerate_draw = false;

		StateVector last_state_vector = {};
		uint32_t last_state_index = 0;
		TextureDescriptor last_texture_descriptor = {};
		uint32_t last_texture_index = 0;
		uint64_t last_texture_index_valid_at_texflush = 0;
		uint64_t texflush_counter = 1;
		bool texflush_counter_pending = false;

		struct StateTrackerTexture
		{
			pgs_page_rect page_rects[7];
			TexRect rect;
			pgs_texture_level levels[7];
		} tex = {};

		uint32_t last_transfer_DBP = UINT32_MAX;
		uint32_t last_cpu_compatible_cache_TBP0 = UINT32_MAX;
		uint32_t max_copy_cache_hazard_counter = 0;
		uint32_t current_copy_cache_hazard_counter = 0;

		uint32_t has_complex_scanmsk_timeout = 0;
	} state_tracker;

	void update_internal_register(uint64_t &reg, uint64_t value, StateDirtyFlags flags);

	void update_texture_page_rects();
	void texture_page_rects_read_safe_region();
	void texture_page_rects_read_region(const ivec4 &uv_bb);
	void texture_page_rects_read_uv(const ivec4 &uv_bb);
	void texture_page_rects_read_full();
	bool get_and_clear_dirty_flag(StateDirtyFlags flags);

	void check_frame_buffer_state();
	void mark_render_pass_has_texture_feedback(const TEX0Bits &tex0, pgs_render_pass_feedback mode);
	bool draw_is_degenerate();
	uint32_t find_or_place_unique_state_vector(const StateVector &state);
	uint32_t drawing_kick_update_state_vector();

	void drawing_kick_update_state(FBFeedbackMode feedback_mode, const ivec4 &uv_bb, const ivec4 &bb);
	bool state_is_z_sensitive() const;

	template <bool quad, unsigned num_vertices>
	FBFeedbackMode deduce_color_feedback_mode(const VertexPosition *pos, const VertexAttribute *attr,
	                                          const ContextState &ctx, const PRIMBits &prim,
	                                          ivec4 &uv_bb, const ivec4 &bb);

	template <bool list_primitive, bool fan_primitive, bool quad, unsigned num_vertices>
	void drawing_kick_primitive(bool adc);
	template <bool list_primitive, bool fan_primitive, bool quad, unsigned num_vertices>
	void drawing_kick_append(const VertexPosition *derived_pos = nullptr, const VertexAttribute *derived_attr = nullptr);
	template <bool list_primitive, bool fan_primitive, bool quad, unsigned num_vertices>
	void drawing_kick_maintain_queue();

	void drawing_kick_invalid(bool);
	void post_draw_kick_handler();

	/* A sliding window of at most three vertices. Strips move the window by
	 * one on every kick, so the window is addressed through a rolling head
	 * and the entries that stay live are never copied. One slot spare keeps
	 * the wrap a mask rather than a compare. */
	struct
	{
		enum { MaxEntries = 4 };
		VertexPosition pos[MaxEntries];
		VertexAttribute attr[MaxEntries];
		unsigned count = 0;
		unsigned head = 0;

		/* Slot holding the i'th oldest live vertex. */
		unsigned slot(unsigned i) const
		{
			return (head + i) & (MaxEntries - 1);
		}
	} vertex_queue;

	void handle_tex0_write(uint32_t ctx);
	void handle_clut_upload(uint32_t ctx);
	void handle_miptbl_gen(uint32_t ctx);

	void rewrite_forwarded_clut_upload(const ContextState &ctx, pgs_palette_upload &upload,
	                                   uint32_t &palette_width, uint32_t &palette_height);

	pgs_page_rect compute_fb_rect() const;
	pgs_page_rect compute_z_rect() const;

	GIFPath paths[4] = {};
	void a_d_HWREG_multi(const uint64_t *payload, size_t count);

	void update_color_feedback_state();

	uint32_t sampling_rate_x_log2 = 0;
	uint32_t sampling_rate_y_log2 = 0;
	bool super_sampled_textures = false;
	/* Super-sampled textures read per sample only where a sprite copies
	 * texel for pixel; the rest read single-sampled. On whenever super
	 * sampling is and the full per-sample textures are not. */
	bool super_sampled_copies = false;

	void reset_context_state_registers();

	enum { MaxPromotedBackbuffers = 4 };
	PromotedBackbuffer promoted_backbuffers[MaxPromotedBackbuffers];
	uint32_t num_promoted_backbuffers = 0;
	void promote_render_pass_to_backbuffer(const RenderPass &rp);
	void register_backbuffer_promotion_fbp(uint32_t fbp);
	PromotedBackbuffer *find_promoted_backbuffer(uint32_t fbp);
	void invalidate_promoted_backbuffer(uint32_t fbp);

};
}
