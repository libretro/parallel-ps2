/* SPDX-FileCopyrightText: 2024 Hans-Kristian Arntzen
 * SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS as the core's GS renderer (gs_pgs_open, GSBackend.h): the
 * frontend's Vulkan context (or D3D12 device, through
 * PGSFrontendD3D12.c, or Metal device, through PGSFrontendMetal.c), the GS (pgs_gs.h) over it, the scanout
 * handed to the frontend, save states, and the pipelines kept across
 * sessions. MSVC C89. */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../Vulkan/VKLoaderPlatformDefines.h"
#include "pgs_gs.h"
#include <libretro.h>
#include <libretro_vulkan.h>
#include <streams/file_stream.h>
#include <file/file_path.h>

#include "common/Pcsx2Defs.h"
#include "GS/GSBackend.h"
#include "Config.h"
#include "SaveState.h"
#include "thread_id.h"
#include "logging.h"
#include "PGSPipelineList.h"
#include "PGSHandover.h"
#include "PGSFrontendD3D12.h"
#include "PGSFrontendMetal.h"
#include "PGSFrontendUpscaler.h"
#include "../../parallel-gs/d3d12/pgs_vk_d3d12.h"
#include "../../parallel-gs/metal/pgs_vk_metal.h"
#include "PGSState.h"
#include "PGSStateVRAM.h"
#include "../../GSLibretroHooks.h"
#include "../../../../libretro/patch_manager.h"
#include "../../../../patch_manager/ridge_racer_v/render.h"

/* GSLocalMemory.h's and GSStateFile.h's, which this unit cannot include:
 * their registers (GSRegs.h) have the names pgs_gs.h's do */
u32 gs_local_memory_boot_size(void);
u32 gs_state_size_for_memory(u32 bytes);
u32 gs_state_wire_version_for_memory(u32 bytes);
u32 gs_state_header_size_for_memory(u32 bytes);
int gs_state_validate_for_memory(const u8 *data, size_t size, u32 bytes);
/* GS.h's: a load of a state run-ahead saved in this instance */
extern bool GSSnapshotLoad;

#ifdef ENABLE_PCSX2_PROFILER
#include "Profiler.h"
#else
#define PROFILE_ZONE_BEGIN(z) 0
#define PROFILE_ZONE_END(z, prev) do { (void)(prev); } while (0)
#endif

/* (NULL on a D3D12 or a Metal frontend: PGSFrontendD3D12.h,
 * PGSFrontendMetal.h) */
static struct retro_hw_render_interface_vulkan *hw_render_iface;
/* The instance and the device (context.c), held here: made by
 * pgs_create_instance, freed by vulkan_ctx_free; NULL when there is none. */
static granite_context vulkan_ctx_storage;
static granite_context *vulkan_ctx = NULL;

static void vulkan_ctx_free(void)
{
	if (vulkan_ctx)
		granite_context_free(vulkan_ctx);
	vulkan_ctx = NULL;
}

#define PGS_THREAD_INDEX_COUNT 4

/* The images handed to the frontend, one per frontend sync index.
 *
 * The frontend reads the image it was handed on its own schedule: on a
 * threaded video path that is a frame or more after set_image(), and
 * under fast-forward many frames after. Holding only the newest image let
 * each previous one drop to Granite's deferred delete as soon as the next
 * VSync replaced it - deferred by Granite's own frame fences, which cover
 * this core's submissions and not the frontend's - so the frontend's later
 * read hit a destroyed image: a GPU page fault, and a device loss. The
 * libretro Vulkan interface's sync index is the answer to exactly that:
 * the frontend says which of its slots this frame goes into,
 * wait_sync_index() returns once it has finished reading whatever that
 * slot held before, and only then is that image let go. Nothing is
 * copied. */
static pgs_sync_ring vsync_ring = { { { NULL, 0, 0 } }, UINT32_MAX, { { { NULL, 0, 0 } }, 0 } };
/* The retro_vulkan_image the frontend was pointed at, per slot: the
 * frontend keeps the pointer (a cached-frame replay dereferences it
 * again), so it must stay valid as long as the slot's image does. One per
 * bit of the sync index mask, never moved. */
static struct retro_vulkan_image vsync_descs[PGS_SYNC_SLOTS_MAX];

static void pgs_release_vsync_images(void)
{
	pgs_sync_ring_release(&vsync_ring, &granite_image_ops);
	pgs_frontend_upscaler_release_images();
	memset(vsync_descs, 0, sizeof(vsync_descs));
}

/* --- the frontend's Vulkan context (GSLibretroHooks.h) -------------------- */

void pgs_set_hwrender_interface(struct retro_hw_render_interface_vulkan *iface)
{
	hw_render_iface = iface;
}

const VkApplicationInfo *pgs_get_application_info(void)
{
	static VkApplicationInfo app;
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pNext = NULL;
	app.pApplicationName = "PCSX2";
	app.applicationVersion = VK_MAKE_VERSION(1, 7, 0);
	app.pEngineName = "Granite";
	app.engineVersion = 0;
	app.apiVersion = VK_API_VERSION_1_1;
	return &app;
}

bool pgs_create_device(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu,
	VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **required_device_extensions,
	unsigned num_required_device_extensions, const char **required_device_layers, unsigned num_required_device_layers,
	const VkPhysicalDeviceFeatures *required_features)
{
	/* (only the v2 interface is expected) */
	(void)context;
	(void)instance;
	(void)gpu;
	(void)surface;
	(void)get_instance_proc_addr;
	(void)required_device_extensions;
	(void)num_required_device_extensions;
	(void)required_device_layers;
	(void)num_required_device_layers;
	(void)required_features;
	return false;
}

void pgs_destroy_device(void)
{
	pgs_release_vsync_images();
	vulkan_ctx_free();
	pgs_d3d12_close();
	pgs_metal_close();
	hw_render_iface = NULL;
}

VkInstance pgs_create_instance(PFN_vkGetInstanceProcAddr get_instance_proc_addr, const VkApplicationInfo *app,
	retro_vulkan_create_instance_wrapper_t create_instance_wrapper, void *opaque)
{
	vulkan_ctx_free();

	/* Reloaded every time: each instance may come with its own
	 * vkGetInstanceProcAddr. */
	if (!granite_vulkan_loader_init(get_instance_proc_addr))
		return VK_NULL_HANDLE;

	vulkan_ctx = &vulkan_ctx_storage;
	granite_context_init(vulkan_ctx);
	/* One command pool per recording thread per frame: the GS thread
	 * (index 0, registered by granite_device_set_context) and whichever
	 * other thread records - the EE/VM thread on a readback, say. The pools
	 * are small, and a thread past this count would share pool 0 with the
	 * GS thread, which Vulkan forbids. Compile threads register 0
	 * themselves and never record. */
	vulkan_ctx->num_thread_indices = PGS_THREAD_INDEX_COUNT;
	granite_thread_index_count(PGS_THREAD_INDEX_COUNT);
	granite_context_set_application_info(vulkan_ctx, app);

	/* (the frontend's wrapper is the context's callback as it is) */
	if (!granite_context_init_instance(vulkan_ctx, create_instance_wrapper, opaque))
	{
		vulkan_ctx_free();
		return VK_NULL_HANDLE;
	}

	/* (the frontend's to destroy) */
	vulkan_ctx->owned_instance = 0;
	return vulkan_ctx->instance;
}

bool pgs_create_device2(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu,
	VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
	retro_vulkan_create_device_wrapper_t create_device_wrapper, void *opaque)
{
	/* (create_instance has been called by now) */
	if (!vulkan_ctx)
		return false;

	/* the inputs checked */
	if (vulkan_ctx->instance != instance)
		return false;
	if (granite_vulkan_instance_proc_addr() != get_instance_proc_addr)
		return false;

	if (!granite_context_init_device(vulkan_ctx, gpu, surface, create_device_wrapper, opaque))
		return false;

	/* (the frontend's to destroy) */
	vulkan_ctx->owned_device = 0;
	context->gpu = vulkan_ctx->gpu;
	context->device = vulkan_ctx->device;
	context->presentation_queue = vulkan_ctx->queue_info.queues[GRANITE_QUEUE_GRAPHICS];
	context->presentation_queue_family_index = vulkan_ctx->queue_info.family_indices[GRANITE_QUEUE_GRAPHICS];
	context->queue = vulkan_ctx->queue_info.queues[GRANITE_QUEUE_GRAPHICS];
	context->queue_family_index = vulkan_ctx->queue_info.family_indices[GRANITE_QUEUE_GRAPHICS];
	return true;
}

/* --- the frontend's D3D12 context (GSLibretroHooks.h) --------------------- */

#if defined(_WIN32) && defined(HAVE_D3D12)
/* The context as Vulkan's negotiation makes it, of the functions that
 * answer with the frontend's D3D12 device (pgs_vk_d3d12.h). */
bool pgs_open_d3d12_device(void)
{
	hw_render_iface = NULL;
	vulkan_ctx_free();
	if (!pgs_d3d12_open())
		return false;
	if (pgs_create_instance(pgs12_get_instance_proc_addr, pgs_get_application_info(), NULL, NULL) != VK_NULL_HANDLE &&
	    granite_context_init_device(vulkan_ctx, VK_NULL_HANDLE, VK_NULL_HANDLE, NULL, NULL))
	{
		vulkan_ctx->owned_device = 0;
		return true;
	}
	vulkan_ctx_free();
	pgs_d3d12_close();
	return false;
}
#endif

/* --- the frontend's Metal context (GSLibretroHooks.h) --------------------- */

#if defined(ENABLE_METAL)
/* (as D3D12's) */
bool pgs_open_metal_device(void)
{
	hw_render_iface = NULL;
	vulkan_ctx_free();
	if (!pgs_metal_open())
		return false;
	if (pgs_create_instance(pgsm_get_instance_proc_addr, pgs_get_application_info(), NULL, NULL) != VK_NULL_HANDLE &&
	    granite_context_init_device(vulkan_ctx, VK_NULL_HANDLE, VK_NULL_HANDLE, NULL, NULL))
	{
		vulkan_ctx->owned_device = 0;
		return true;
	}
	vulkan_ctx_free();
	pgs_metal_close();
	return false;
}

void pgs_withdraw_metal_image(void)
{
	pgs_metal_set_image(0);
}
#endif

/* --- the renderer ------------------------------------------------------------ */

typedef struct pgs_backend
{
	PrivRegisterState *priv;
	granite_device dev;
	pgs_gs iface;

	/* The list of pipelines in use and the device's pipeline cache, as
	 * read at init (PGSPipelineList.h): kept to merge into, and to leave a
	 * file that has not changed alone. */
	void *pipeline_list_file; /* the list's records are lent from it */
	size_t pipeline_list_file_size;
	int pipeline_files_migrate; /* read from the two files before it */
	const granite_compute_pipeline_record *pipeline_list;
	unsigned pipeline_list_count;
	const granite_graphics_pipeline_record *pipeline_list_graphics;
	unsigned pipeline_list_graphics_count;
	int pipelines_persist;

	uint32_t current_super_sampling;
	int current_ordered_super_sampling;
	int current_super_sample_textures;
	int sampling_pending; /* the rate wanted is not ready yet */

	/* The geometry last given to the frontend, this session's: a session
	 * after it starts from the frontend's av_info, not from these. */
	struct retro_game_geometry geom;
	float last_aspect;
	uint32_t last_base_width;
	uint32_t last_base_height;
} pgs_backend;

/* The one renderer (gs_pgs_open), which the op table calls through */
static pgs_backend *pgs_renderer_instance = NULL;

/* ------------------------------------------------------------------------
 *  Pipelines kept across sessions: the device's VkPipelineCache, which a
 *  new driver throws away, and the list of pipelines in use, compute and
 *  graphics, which it does not - the next session builds those ahead
 *  first.
 *
 *  The list's format is PGSPipelineList.h's; its records are lent from
 *  the buffer it was read into.
 * ------------------------------------------------------------------------ */

#define PGS_LIST_MAX (2u * GRANITE_COMPUTE_PIPELINE_RECORDS)
#define PGS_LIST_MAX_GFX (2u * GRANITE_GRAPHICS_PIPELINE_RECORDS)
#define PGS_REC_COMPUTE ((uint32_t)sizeof(granite_compute_pipeline_record))
#define PGS_REC_GRAPHICS ((uint32_t)sizeof(granite_graphics_pipeline_record))
#define PGS_ALIGNOF(type) offsetof(struct { char c; type t; }, t)
/* (the records lent from the list's buffer are at their alignment) */
typedef char pgs_list_alignment[(PGS_LIST_HEADER % PGS_ALIGNOF(granite_compute_pipeline_record) == 0 &&
                                 PGS_REC_COMPUTE % PGS_ALIGNOF(granite_graphics_pipeline_record) == 0 &&
                                 PGS_LIST_HEADER % PGS_ALIGNOF(granite_graphics_pipeline_record) == 0) ? 1 : -1];

/* (a device's cache on Vulkan is nothing to one on D3D12 or Metal) */
#define PGS_PIPELINES_FILE (pgs_d3d12_is_open() ? "pgs_pipelines_d3d12.bin" : \
                            pgs_metal_is_open() ? "pgs_pipelines_metal.bin" : "pgs_pipelines.bin")

static int pgs_pipeline_path(char *out, size_t size, const char *name)
{
	if (!EmuFolders.Cache[0])
		return 0;
	fill_pathname_join(out, EmuFolders.Cache, name, size);
	return 1;
}

/* The list as the session before left it, the old two files' worth
 * (PGS_LIST_VERSION_NO_CACHE and its cache file) when there is none. */
static void pgs_load_pipelines(pgs_backend *b)
{
	char path[PCSX2_PATH_MAX];
	void *data = NULL;
	int64_t len = 0;
	const uint8_t *compute = NULL, *graphics = NULL, *cache = NULL;
	size_t cache_size = 0;
	void *old_cache = NULL;

	if (pgs_pipeline_path(path, sizeof(path), PGS_PIPELINES_FILE) && filestream_read_file(path, &data, &len))
	{
		if (!pgs_pipeline_list_parse((const uint8_t *)data, len, PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
		                             PGS_LIST_MAX_GFX, &compute, &b->pipeline_list_count, &graphics,
		                             &b->pipeline_list_graphics_count, &cache, &cache_size))
		{
			pgs_log(2, "Ignoring a damaged pipeline list (%s).\n", path);
			free(data);
			data = NULL;
		}
	}
	else if (!pgs_d3d12_is_open() && !pgs_metal_is_open() && pgs_pipeline_path(path, sizeof(path), "pgs_pipeline_list.bin"))
	{
		int64_t old_len = 0;
		free(data);
		data = NULL;
		b->pipeline_files_migrate = 1;
		if (filestream_read_file(path, &data, &len) &&
		    !pgs_pipeline_list_parse((const uint8_t *)data, len, PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
		                             PGS_LIST_MAX_GFX, &compute, &b->pipeline_list_count, &graphics,
		                             &b->pipeline_list_graphics_count, &cache, &cache_size))
		{
			free(data);
			data = NULL;
		}
		if (pgs_pipeline_path(path, sizeof(path), "pgs_pipeline_cache.bin") &&
		    filestream_read_file(path, &old_cache, &old_len) && old_len > 0)
		{
			cache = (const uint8_t *)old_cache;
			cache_size = (size_t)old_len;
		}
	}
	else
	{
		free(data);
		data = NULL;
	}

	if (data)
	{
		/* The records lent from the file's buffer, kept while they are
		 * used (PGSPipelineList.c). */
		b->pipeline_list_file = data;
		b->pipeline_list_file_size = (size_t)len;
		b->pipeline_list = (const granite_compute_pipeline_record *)compute;
		b->pipeline_list_graphics = (const granite_graphics_pipeline_record *)graphics;
	}
	/* A cache another driver made, or a damaged one, starts empty. */
	granite_device_init_pipeline_cache(&b->dev, cache, cache_size);
	free(old_cache);
}

/* Ascending by pipeline hash, then by position: the first of equal hashes
 * is the one kept. The device's cache is written straight into the file's
 * buffer, after the records; a file the same as the one read is not
 * written again. */
static void pgs_save_pipelines(pgs_backend *b)
{
	const granite_compute_pipeline_record *session = NULL;
	const granite_graphics_pipeline_record *session_graphics = NULL;
	char path[PCSX2_PATH_MAX];
	size_t cache_size, records, size;
	unsigned num_session, num_session_graphics, nc, ng;
	uint8_t *out;

	if (!pgs_pipeline_path(path, sizeof(path), PGS_PIPELINES_FILE))
		return;
	cache_size = granite_device_pipeline_cache_size(&b->dev);
	if (cache_size > UINT32_MAX)
		cache_size = 0;
	num_session = granite_device_compute_pipeline_records(&b->dev, &session);
	num_session_graphics = granite_device_graphics_pipeline_records(&b->dev, &session_graphics);
	if (!num_session && !num_session_graphics && !cache_size)
		return;
	/* The list: this session's first, then the ones before it that this
	 * session did not use, each pipeline once. */
	out = (uint8_t *)malloc(PGS_LIST_HEADER + (size_t)(num_session + b->pipeline_list_count) * PGS_REC_COMPUTE +
	                        (size_t)(num_session_graphics + b->pipeline_list_graphics_count) * PGS_REC_GRAPHICS +
	                        cache_size);
	if (!out)
		return;
	nc = pgs_pipeline_list_merge(out + PGS_LIST_HEADER, (const uint8_t *)session, num_session,
	                             (const uint8_t *)b->pipeline_list, b->pipeline_list_count, PGS_REC_COMPUTE,
	                             PGS_LIST_MAX);
	ng = pgs_pipeline_list_merge(out + PGS_LIST_HEADER + (size_t)nc * PGS_REC_COMPUTE,
	                             (const uint8_t *)session_graphics, num_session_graphics,
	                             (const uint8_t *)b->pipeline_list_graphics, b->pipeline_list_graphics_count,
	                             PGS_REC_GRAPHICS, PGS_LIST_MAX_GFX);
	records = PGS_LIST_HEADER + (size_t)nc * PGS_REC_COMPUTE + (size_t)ng * PGS_REC_GRAPHICS;
	if (cache_size && !granite_device_pipeline_cache_data(&b->dev, out + records, cache_size))
		cache_size = 0;
	if (nc || ng || cache_size)
	{
		size = pgs_pipeline_list_finish(out, PGS_REC_COMPUTE, nc, PGS_REC_GRAPHICS, ng, (uint32_t)cache_size);
		if (size != b->pipeline_list_file_size || memcmp(out, b->pipeline_list_file, size) != 0)
			filestream_write_file_atomic(path, out, (int64_t)size);
		/* The two files this one replaces, once it is there */
		if (b->pipeline_files_migrate)
		{
			if (pgs_pipeline_path(path, sizeof(path), "pgs_pipeline_list.bin"))
				filestream_delete(path);
			if (pgs_pipeline_path(path, sizeof(path), "pgs_pipeline_cache.bin"))
				filestream_delete(path);
		}
	}
	free(out);
}

/* The super-sampling the option asks for (PGSHandover.c) */
static uint32_t pgs_super_sampling_option(int *ordered)
{
	int grid;
	const uint32_t samples = pgs_handover_super_sampling(GSConfig.PGSSuperSampling, &grid);
	*ordered = grid != 0;
	return samples;
}

/* The options' hacks, at init and when they change */
static void pgs_apply_hacks(pgs_backend *b)
{
	pgs_gs_hacks hacks;
	memset(&hacks, 0, sizeof(hacks));
	hacks.disable_mipmaps = GSConfig.PGSDisableMipmaps != 0;
	hacks.backbuffer_promotion = GSConfig.PGSSharpBackbuffer != 0;
	/* The unsynchronized-readback download mode honoured, as the other
	 * renderers treat HWDownloadMode. Without it every GS->host transfer
	 * (memory-card save images, say) forces a full GPU flush and timeline
	 * wait in init_transfer, which serialises the GS and EE threads via
	 * WaitGS and tanks the frame rate on readback-heavy screens. */
	hacks.unsynced_readbacks = GSConfig.HWDownloadMode >= GS_DOWNLOAD_UNSYNCHRONIZED;
	pgs_gs_set_hacks(&b->iface, &hacks);
}

/* The frontend's queue held around Granite's submits (granite_device_set_queue_lock) */
static void pgs_lock_frontend_queue(void *user)
{
	(void)user;
	if (hw_render_iface)
		hw_render_iface->lock_queue(hw_render_iface->handle);
}

static void pgs_unlock_frontend_queue(void *user)
{
	(void)user;
	if (hw_render_iface)
		hw_render_iface->unlock_queue(hw_render_iface->handle);
}

/* The super-sampling frames are drawn with from here on: what the
 * frontend's temporal upscaler asks for, else the option's */
static void pgs_update_sampling(pgs_backend *b, int loading)
{
	int ordered;
	uint32_t super_sampling = pgs_super_sampling_option(&ordered);
	int textures = GSConfig.PGSSuperSampleTextures != 0;
	if (pgs_frontend_upscaler_begin(&b->iface, &super_sampling, loading))
	{
		/* Spend the ordered grid on input pixels. Keep exact copies at
		 * that resolution without feeding jittered samples into effects. */
		ordered = 1;
		textures = 0;
	}
	b->sampling_pending = !super_sampling;
	if (b->sampling_pending)
		return;

	if (super_sampling != b->current_super_sampling || ordered != b->current_ordered_super_sampling ||
	    textures != b->current_super_sample_textures)
	{
		/* (never waited for here: the frames go on at the rate they have) */
		if (!pgs_gs_prepare_super_sampling_rate(&b->iface, super_sampling, ordered, loading))
		{
			b->sampling_pending = 1;
			return;
		}
		pgs_gs_set_super_sampling_rate(&b->iface, super_sampling, ordered, textures);
		b->current_super_sampling = super_sampling;
		b->current_ordered_super_sampling = ordered;
		b->current_super_sample_textures = textures;
	}
}

static int pgs_backend_init(pgs_backend *b)
{
	pgs_gs_options opts;
	int ordered;

	if (!vulkan_ctx)
		return 0;

	granite_device_set_context(&b->dev, vulkan_ctx);
	/* (a lot of these cycled through) */
	granite_device_init_frame_contexts(&b->dev, 12);
	pgs_load_pipelines(b);
	granite_device_set_queue_lock(&b->dev, pgs_lock_frontend_queue, pgs_unlock_frontend_queue, NULL);

	memset(&opts, 0, sizeof(opts));
	opts.vram_size = gs_local_memory_boot_size();
	if ((GSConfig.RR5DisplayWidth == 640 || GSConfig.RR5DisplayWidth == 720) &&
	    (GSConfig.RR5DisplayMode == 1 || GSConfig.RR5DisplayMode == 2))
	{
		opts.vram_size = 8u * 1024u * 1024u;
		opts.field_display_width = GSConfig.RR5DisplayWidth;
		opts.field_display_mode = GSConfig.RR5DisplayMode;
	}
#if defined(ENABLE_PCSX2_PROFILER) && defined(LRPS2_TEST_PGS_VRAM_BYTES)
	opts.vram_size = LRPS2_TEST_PGS_VRAM_BYTES;
#endif

	opts.super_sampling = pgs_super_sampling_option(&ordered);
	opts.ordered_super_sampling = ordered;
	opts.dynamic_super_sampling = 1;
	opts.super_sampled_textures = GSConfig.PGSSuperSampleTextures != 0;
	opts.temporal_upscaler = pgs_frontend_upscaler_possible();
	opts.variants_on_demand = pgs_d3d12_is_open() || pgs_metal_is_open();
	opts.prebuild = b->pipeline_list;
	opts.num_prebuild = b->pipeline_list_count;
	opts.prebuild_graphics = b->pipeline_list_graphics;
	opts.num_prebuild_graphics = b->pipeline_list_graphics_count;
	if (!pgs_gs_init(&b->iface, &b->dev, &opts))
		return 0;
	b->pipelines_persist = 1;

	/* (all three as set, so the config sets the rate again only when one
	 * of them changes) */
	b->current_super_sampling = opts.super_sampling;
	b->current_ordered_super_sampling = opts.ordered_super_sampling;
	b->current_super_sample_textures = opts.super_sampled_textures;

	pgs_apply_hacks(b);
	pgs_update_sampling(b, 1);
	return 1;
}

static void pgs_backend_free(pgs_backend *b)
{
	if (b->pipelines_persist)
	{
		/* Nothing builds into the cache or records while it is read. */
		pgs_gs_stop_compilation_tasks(&b->iface);
		pgs_save_pipelines(b);
	}
	free(b->pipeline_list_file);
	pgs_release_vsync_images();
	pgs_frontend_upscaler_close(&b->iface);
	pgs_gs_destroy(&b->iface);
	granite_device_free(&b->dev);
}

static int pgs_save_state_size(const pgs_backend *b)
{
	return (int)gs_state_size_for_memory(b->iface.vram_size);
}

/* PGSState.c's view of RegisterState and GIFPath */
typedef char pgs_state_register_offsets[(sizeof(ContextState) == 96 &&
	offsetof(RegisterState, ctx) == PGS_STATE_CTX0 && offsetof(RegisterState, prim) == PGS_STATE_PRIM &&
	offsetof(RegisterState, rgbaq) == PGS_STATE_RGBAQ && offsetof(RegisterState, st) == PGS_STATE_ST &&
	offsetof(RegisterState, uv) == PGS_STATE_UV && offsetof(RegisterState, fog) == PGS_STATE_FOG &&
	offsetof(RegisterState, prmodecont) == PGS_STATE_PRMODECONT &&
	offsetof(RegisterState, texclut) == PGS_STATE_TEXCLUT && offsetof(RegisterState, texa) == PGS_STATE_TEXA &&
	offsetof(RegisterState, fogcol) == PGS_STATE_FOGCOL && offsetof(RegisterState, dimx) == PGS_STATE_DIMX &&
	offsetof(RegisterState, dthe) == PGS_STATE_DTHE && offsetof(RegisterState, colclamp) == PGS_STATE_COLCLAMP &&
	offsetof(RegisterState, pabe) == PGS_STATE_PABE && offsetof(RegisterState, bitbltbuf) == PGS_STATE_BITBLTBUF &&
	offsetof(RegisterState, trxpos) == PGS_STATE_TRXPOS && offsetof(RegisterState, trxreg) == PGS_STATE_TRXREG &&
	offsetof(RegisterState, trxdir) == PGS_STATE_TRXDIR && offsetof(RegisterState, scanmsk) == PGS_STATE_SCANMSK) ?
	1 : -1];
typedef char pgs_state_context_offsets[(offsetof(ContextState, tex1) == 8 &&
	offsetof(ContextState, miptbl_1_3) == 32 && offsetof(ContextState, miptbl_4_6) == 40 &&
	offsetof(ContextState, scissor) == 48 && offsetof(ContextState, alpha) == 56 &&
	offsetof(ContextState, test) == 64 && offsetof(ContextState, fba) == 72 && offsetof(ContextState, frame) == 80 &&
	offsetof(ContextState, zbuf) == 88) ? 1 : -1];
typedef char pgs_state_gif_path[(sizeof(GIFTagBits) == 16 && offsetof(GIFPath, reg) == 16 &&
	offsetof(GIFPath, loop) == 20 && sizeof(GIFPath) == 24) ? 1 : -1];

static int pgs_freeze(pgs_backend *b, freezeData *data, int sizeonly)
{
	const u32 bytes = b->iface.vram_size;
	const void *vram;
	u32 transfer_xy[2];
	if (!data || !pgs_save_state_size(b))
		return -1;
	if (sizeonly)
	{
		data->size = pgs_save_state_size(b);
		return 0;
	}

	if (!data->data || data->size < pgs_save_state_size(b))
		return -1;

	/* (a transfer in flight: what has come of it goes to local memory,
	 * and where it has got to into the state) */
	pgs_gs_transfer_state_position(&b->iface, &transfer_xy[0], &transfer_xy[1]);

	vram = pgs_gs_map_vram_read(&b->iface, 0, bytes);
	if (!vram)
		return -1;

	/* The header, registers, local memory, GIF paths and internal Q
	 * (PGSState.c) */
	pgs_state_write(data->data, gs_state_wire_version_for_memory(bytes), gs_state_header_size_for_memory(bytes), bytes,
	                &b->iface.registers, vram, &b->iface.paths[0], b->iface.registers.internal_q);
	/* the transfer's x and y: the registers' last eight bytes */
	memcpy(data->data + gs_state_header_size_for_memory(bytes) + PGS_STATE_REGS_BYTES - sizeof(transfer_xy), transfer_xy,
	       sizeof(transfer_xy));
	return 0;
}

static int pgs_defrost(pgs_backend *b, freezeData *data)
{
	const u32 bytes = b->iface.vram_size;
	const u8 *cur, *ptr;
	u32 version;
	u32 transfer_xy[2];

	if (!data || !data->data || data->size <= 0)
		return -1;

	if (!gs_state_validate_for_memory(data->data, (size_t)data->size, bytes))
		return -1;

	/* Local memory as it is, to write only the pages the state changes;
	 * without it nothing of the state is taken. */
	cur = (const u8 *)pgs_gs_map_vram_read(&b->iface, 0, bytes);
	if (!cur)
		return -1;

	ptr = data->data;
	memcpy(&version, ptr, sizeof(version));

	if (version != gs_state_wire_version_for_memory(bytes))
	{
		log_cb(RETRO_LOG_ERROR, "GS: Savestate version is incompatible.  Load aborted.\n");
		return -1;
	}
	ptr += gs_state_header_size_for_memory(bytes);

	/* The registers, local memory and the GIF paths (PGSState.c) */
	pgs_state_read_regs(ptr, &b->iface.registers);
	ptr += PGS_STATE_REGS_BYTES;
	memcpy(transfer_xy, ptr - sizeof(transfer_xy), sizeof(transfer_xy));

	/* Only the pages the state changes are written: an unchanged page
	 * keeps its texture cache and super samples, and is not uploaded. */
	{
		const u8 *next = ptr;
		size_t offset = 0, size;

		while ((offset = pgs_next_changed_run(cur, next, bytes, PGS_PAGE_SIZE, offset, &size)) < bytes)
		{
			memcpy(pgs_gs_map_vram_write(&b->iface, offset, size), next + offset, size);
			pgs_gs_end_vram_write(&b->iface, offset, size);
			offset += size;
		}
		ptr += bytes;
	}

	/* The GIF paths and internal Q (PGSState.c) */
	pgs_state_read_tail(ptr, &b->iface.paths[0], &b->iface.registers.internal_q);

	pgs_gs_clobber_register_state(&b->iface);
	/* (the transfer the state was taken in the middle of, in flight again) */
	pgs_gs_transfer_state_resume(&b->iface, transfer_xy[0], transfer_xy[1]);
	/* (run-ahead goes back a frame, to draw the same one) */
	if (!GSSnapshotLoad)
		pgs_frontend_upscaler_reset();
	return 0;
}

static void pgs_update_config(pgs_backend *b)
{
	pgs_update_sampling(b, 0);
	pgs_apply_hacks(b);
}

/* DISPFB moved to the field display's derived raster (patch_manager/ridge_racer_v) */
static void pgs_rr5_dispfb(DISPFBBits *reg, uint32_t width)
{
	uint64_t raw;
	memcpy(&raw, reg, sizeof(raw));
	raw = rr5_render_dispfb(raw, width);
	memcpy(reg, &raw, sizeof(raw));
}

/* The frontend's slot for a scanout image, and the image handed over on
 * it: geometry told when it changed */
static void pgs_hand_over(pgs_backend *b, pgs_scanout_result *vsync)
{
	struct retro_vulkan_image *vkimage;
	pgs_image_ref handed;
	int geom_changed = 0;
	const uint32_t new_base_width = granite_image_width(vsync->image, 0);
	const uint32_t new_base_height = granite_image_height(vsync->image, 0);
	/* What follows is the frontend's: its slot, the wait on it, set_image
	 * and the video callback, which on a threaded video path holds until a
	 * slot frees. Its own zone, so the vsync zone is the render. */
	const int zone = PROFILE_ZONE_BEGIN(ZONE_GS_HANDOVER);
	/* The frontend's slot for this frame, and the wait that says it is
	 * done with what the slot held before. Its mask is a contiguous run of
	 * bits; the ring has room for every one (pgs_scanout_images.c). */
	const int vulkan = hw_render_iface != NULL;
	uint32_t sync_mask;
	uint32_t sync_index = vulkan ? hw_render_iface->get_sync_index(hw_render_iface->handle) :
	                      pgs_metal_is_open() ? pgs_metal_sync_index(&sync_mask) : pgs_d3d12_sync_index(&sync_mask);
	/* A mask, not a count: bit i set means index i can be returned, so
	 * the slots needed are one past the highest set bit. Adding one to the
	 * mask asked for eight where the usual 0b111 needs three. Same as
	 * GSDeviceVK (2005b82dc). */
	const uint32_t sync_slots = pgs_handover_sync_slots(
		vulkan ? hw_render_iface->get_sync_index_mask(hw_render_iface->handle) : sync_mask, &sync_index);
	/* The slots the frontend went through since the last image was handed
	 * over showed that image again - a frame it repeated on its own, or a
	 * dupe - and hold it until they come round, as its own slot does. */
	pgs_sync_ring_repeat(&vsync_ring, sync_slots, sync_index, &granite_image_ops);
	pgs_frontend_upscaler_repeat(sync_slots, sync_index);
	if (vulkan)
		hw_render_iface->wait_sync_index(hw_render_iface->handle);
	else if (pgs_metal_is_open())
		pgs_metal_wait_sync_index();
	else
		pgs_d3d12_wait_sync_index();

	granite_device_flush_frame(&b->dev);

	vkimage = &vsync_descs[sync_index];
	memset(vkimage, 0, sizeof(*vkimage));
	vkimage->image_view = vsync->image->views.view;
	vkimage->image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	vkimage->create_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	vkimage->create_info.image = vsync->image->state.image;
	vkimage->create_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vkimage->create_info.format = VK_FORMAT_R8G8B8A8_UNORM;
	vkimage->create_info.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
	vkimage->create_info.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
	vkimage->create_info.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
	vkimage->create_info.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
	vkimage->create_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vkimage->create_info.subresourceRange.levelCount = 1;
	vkimage->create_info.subresourceRange.layerCount = 1;

	if (new_base_width != b->last_base_width)
	{
		geom_changed = 1;
		b->geom.base_width = new_base_width;
	}
	if (new_base_height != b->last_base_height)
	{
		geom_changed = 1;
		b->geom.base_height = new_base_height;
	}

	b->geom.aspect_ratio = pgs_handover_aspect(setting_hint_widescreen, vsync->internal_width, vsync->mode_width,
	                                           vsync->internal_height, vsync->mode_height);
	if (b->last_aspect != b->geom.aspect_ratio)
		geom_changed = 1;
	if (geom_changed)
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &b->geom);

	pgs_frontend_upscaler_inputs(vsync);
	if (vulkan)
		hw_render_iface->set_image(hw_render_iface->handle, vkimage, 0, NULL, hw_render_iface->queue_index);
	else if (pgs_metal_is_open())
		pgs_metal_set_image((uint64_t)(uintptr_t)vsync->image->state.image);
	else
		pgs_d3d12_set_image((uint64_t)(uintptr_t)vsync->image->state.image);
	video_cb(RETRO_HW_FRAME_BUFFER_VALID, new_base_width, new_base_height, 0);
	/* The image this slot held is offered back here, after the wait above
	 * said the frontend is done with it; the one just handed over stays
	 * until this slot comes round again. */
	handed.image = vsync->image;
	handed.width = new_base_width;
	handed.height = new_base_height;
	vsync->image = NULL;
	pgs_sync_ring_hand_over(&vsync_ring, sync_slots, sync_index, handed, &granite_image_ops);
	pgs_frontend_upscaler_hand_over(sync_slots, sync_index, vsync);
	b->last_base_width = new_base_width;
	b->last_base_height = new_base_height;
	b->last_aspect = b->geom.aspect_ratio;
	PROFILE_ZONE_END(ZONE_GS_HANDOVER, zone);
}

static void pgs_vsync(pgs_backend *b, u32 field, bool registers_written)
{
	pgs_vsync_info info;
	pgs_scanout_options options;
	pgs_scanout_result vsync;
	unsigned i;
	(void)registers_written;

	pgs_gs_flush(&b->iface);
	b->iface.priv_registers = *b->priv;
	if (GSConfig.RR5DisplayWidth && b->iface.vram_size == 8u * 1024u * 1024u)
	{
		PrivRegisterState *scanout = &b->iface.priv_registers;
		uint64_t display1, display2;
		pgs_rr5_dispfb(&scanout->dispfb1, GSConfig.RR5DisplayWidth);
		pgs_rr5_dispfb(&scanout->dispfb2, GSConfig.RR5DisplayWidth);
		/* The full derived raster (PGSHandover.c). */
		memcpy(&display1, &scanout->display1, sizeof(display1));
		memcpy(&display2, &scanout->display2, sizeof(display2));
		pgs_handover_rr5_display(GSConfig.RR5DisplayWidth, &display1, &display2);
		memcpy(&scanout->display1, &display1, sizeof(display1));
		memcpy(&scanout->display2, &display2, sizeof(display2));
	}

	memset(&info, 0, sizeof(info));

	/* The field, deinterlacing and high-resolution scanout the options ask
	 * for (PGSHandover.c). */
	pgs_handover_scanout_options(field, (int)GSConfig.InterlaceMode, GSConfig.PGSHighResScanout, &options);
	info.phase = options.phase;
	info.skip_deinterlace = options.skip_deinterlace != 0;
	info.deinterlace = options.deinterlace;

	info.anti_blur = GSConfig.PCRTCAntiBlur;
	info.force_progressive = 1;
	info.fields_shown_whole = lrps2_patch_fields_shown_whole != 0;
	info.overscan = GSConfig.PCRTCOverscan;
	info.crtc_offsets = GSConfig.PCRTCOffsets;
	info.dst_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
	info.dst_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	/* (on D3D12, the state the frontend asks for it in) */
	info.dst_layout = pgs_d3d12_is_open() ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	/* (the scaling blur is technically a blur) */
	info.adapt_to_internal_horizontal_resolution = GSConfig.PCRTCAntiBlur;
	info.raw_circuit_scanout = 1;
	info.recycle = &vsync_ring.spares;
	info.high_resolution_scanout = options.high_resolution;
	info.high_res_scanout_filtered = options.high_res_filtered != 0;
	info.high_res_scanout_full_field = options.high_res_full_field != 0;
	pgs_frontend_upscaler_scanout(&info);
	vsync = pgs_gs_vsync(&b->iface, &info);
	pgs_frontend_upscaler_shown(&vsync);

	if (hw_render_iface || pgs_d3d12_is_open() || pgs_metal_is_open())
	{
		if (vsync.image)
			pgs_hand_over(b, &vsync);
		else
		{
			const int zone = PROFILE_ZONE_BEGIN(ZONE_GS_HANDOVER);
			video_cb(NULL, 0, 0, 0);
			PROFILE_ZONE_END(ZONE_GS_HANDOVER, zone);
		}
	}
	/* (an image not handed over is let go) */
	if (vsync.image)
		granite_image_release(vsync.image);
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
		if (vsync.upscaler_images[i])
			granite_image_release(vsync.upscaler_images[i]);
	/* (the frontend may turn its upscaler on or off, or ask for another
	 * size, at any frame) */
	if (b->sampling_pending || pgs_frontend_upscaler_possible())
		pgs_update_sampling(b, 0);
	/* pgs_gs_vsync ended with a flush that already moved the device to its
	 * next frame context; nothing was submitted since. */
}

/* --- the table GSEntry.c calls through (gs_renderer_ops, GSBackend.h) ----
 * Plain functions over the one renderer. No entry for the unsynchronised
 * local-memory read: this renderer takes that from its own copy of GS
 * memory. */

static void pgs_op_reset(bool hardware_reset)
{
	(void)hardware_reset;
	pgs_gs_reset_context_state(&pgs_renderer_instance->iface);
}

static void pgs_op_read_fifo(u8 *mem, u32 size)
{
	pgs_gs_read_transfer_fifo(&pgs_renderer_instance->iface, mem, size);
}

static void pgs_op_transfer(const u8 *mem, u32 size)
{
	pgs_gs_gif_transfer(&pgs_renderer_instance->iface, 3, mem, (size_t)size * 16);
}

static void pgs_op_vsync(u32 field, bool reg_written)
{
	pgs_vsync(pgs_renderer_instance, field, reg_written);
}

static void pgs_op_update_config(void)
{
	pgs_update_config(pgs_renderer_instance);
}

static u8 *pgs_op_regs_mem(void)
{
	return (u8 *)pgs_renderer_instance->priv;
}

static int pgs_op_freeze(int mode, freezeData *data)
{
	if (mode == (int)FREEZE_SAVE)
		return pgs_freeze(pgs_renderer_instance, data, 0);
	if (mode == (int)FREEZE_SIZE)
		return pgs_freeze(pgs_renderer_instance, data, 1);
	return pgs_defrost(pgs_renderer_instance, data);
}

static const struct gs_renderer_ops pgs_renderer_ops = {
	pgs_op_reset,
	pgs_op_read_fifo,
	NULL, /* read_local_memory_unsync */
	pgs_op_transfer,
	pgs_op_vsync,
	pgs_op_freeze,
	pgs_op_update_config,
	pgs_op_regs_mem
};

/* (one that fails init is kept to gs_pgs_close, which frees it) */
const struct gs_renderer_ops *gs_pgs_open(u8 *basemem)
{
	pgs_backend *b = (pgs_backend *)calloc(1, sizeof(*b));
	if (!b)
		return NULL;
	pgs_renderer_instance = b;
	b->priv = (PrivRegisterState *)basemem;
	b->current_super_sampling = 1;
	granite_device_init(&b->dev);
	pgs_gs_create(&b->iface);
	if (!pgs_backend_init(b))
		return NULL;
	return &pgs_renderer_ops;
}

void gs_pgs_close(void)
{
	if (!pgs_renderer_instance)
		return;
	pgs_backend_free(pgs_renderer_instance);
	free(pgs_renderer_instance);
	pgs_renderer_instance = NULL;
}
