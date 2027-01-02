/* A headless libretro host with a D3D12 device: paraLLEl-GS's pictures on
 * a D3D12 frontend, against the ones it draws on Vulkan
 * (tests/pgsgolden). A Windows program; tests/pgsd3d12/build.sh runs it
 * under Wine, with vkd3d-proton on whatever Vulkan device there is.
 *
 *   pgsd3d12 core.dll scratch_dir bios
 *
 * It serves retro_hw_render_interface_d3d12 as RetroArch does, version 2
 * with three sync indices (PD_VERSION=1: an older frontend's version 1),
 * boots @bios for PD_FRAMES frames and prints the last picture's size and
 * hash, as tests/vknegotiate prints them with VN_HASH_IMAGE and
 * VN_HASH_RGB: "image: WxH, hash H". Every image is read when its sync
 * index comes round, the last moment a frontend may, and must be the
 * picture it was when it was handed over.
 *
 * PD_OPTIONS, "key=value;key=value": core options. PD_RENDERER: another
 * renderer than paraLLEl-GS. PD_VERBOSE: the core's log. PD_DUMP: a file
 * the last picture is written to (PPM). PD_RUNAHEAD: each frame run twice,
 * from a state. PD_CONTENT, PD_LOAD_STATE: a game to load, and a state of it
 * (what retro_serialize wrote) to start from. PD_PAD, "run:button:runs;...":
 * a joypad button of the first pad held from a retro_run on. PD_HASH_LOG:
 * each frame's hash, or that it was a dupe. PD_DEBUG: D3D12's debug layer, where there is one; what it
 * reports fails the run. C89. */
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <libretro.h>
#include <libretro_d3d12.h>
#include "../pgsupscaler/upscaler_host.h"

static const GUID pd_iid_device = { 0x189819f1, 0x1db6, 0x4b57, { 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7 } };
static const GUID pd_iid_queue = { 0x0ec870a6, 0x5d7e, 0x4c22, { 0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed } };
static const GUID pd_iid_allocator = { 0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 } };
static const GUID pd_iid_list = { 0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 } };
static const GUID pd_iid_fence = { 0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 } };
static const GUID pd_iid_resource = { 0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad } };
static const GUID pd_iid_debug = { 0x344488b7, 0x6846, 0x474b, { 0xb9, 0x89, 0xf0, 0x27, 0x44, 0x82, 0x45, 0xe0 } };
static const GUID pd_iid_info_queue = { 0x0742a90b, 0xc387, 0x483f, { 0xb9, 0x46, 0x30, 0xa7, 0xe4, 0xe6, 0x14, 0x58 } };

#define PD_INDICES 3

typedef struct pd_slot
{
	ID3D12Resource *texture;
	ID3D12Fence *fence;
	UINT64 value;
	unsigned width, height;
	unsigned long long hash;
} pd_slot;

static ID3D12Device *pd_device;
static ID3D12CommandQueue *pd_queue;
static ID3D12CommandAllocator *pd_allocator;
static ID3D12GraphicsCommandList *pd_list;
static ID3D12Fence *pd_fence;
static UINT64 pd_value;
static struct retro_hw_render_callback pd_hw;
static struct retro_hw_render_interface_d3d12 pd_iface;
static unsigned pd_offer = 2, pd_wanted = 1;
static pd_slot pd_slots[PD_INDICES], pd_last;
static unsigned pd_index, pd_images, pd_dupes, pd_changed, pd_run;
static int pd_handed;
static char pd_dir[512];
static uint8_t *pd_pixels;

static void pd_fail(const char *what)
{
	printf("pgsd3d12: FAIL: %s\n", what);
	fflush(stdout);
	ExitProcess(1);
}

static void pd_wait(ID3D12Fence *fence, UINT64 value)
{
	if (fence && ID3D12Fence_GetCompletedValue(fence) < value)
		ID3D12Fence_SetEventOnCompletion(fence, value, NULL);
}

static void pd_idle(void)
{
	ID3D12CommandQueue_Signal(pd_queue, pd_fence, ++pd_value);
	pd_wait(pd_fence, pd_value);
}

/* @slot's picture, copied to a buffer and hashed (FNV-1a, the colour of
 * its rows); its texels in pd_pixels. */
static uint8_t *pd_raw; /* (or its texels as they are, pd_texel bytes each, here) */
static unsigned pd_texel = 4;
static DXGI_FORMAT pd_format = DXGI_FORMAT_R8G8B8A8_UNORM;
static unsigned long long pd_read(const pd_slot *slot)
{
	const unsigned pitch = (slot->width * pd_texel + 255u) & ~255u;
	unsigned long long h = 14695981039346656037ull;
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	D3D12_RESOURCE_BARRIER barrier;
	D3D12_TEXTURE_COPY_LOCATION from, to;
	D3D12_BOX box;
	ID3D12CommandList *lists[1];
	ID3D12Resource *buffer = NULL;
	uint8_t *at = NULL;
	unsigned x, y, c;

	memset(&heap, 0, sizeof(heap));
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	memset(&desc, 0, sizeof(desc));
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = (UINT64)pitch * slot->height;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	if (FAILED(ID3D12Device_CreateCommittedResource(pd_device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
			D3D12_RESOURCE_STATE_COPY_DEST, NULL, &pd_iid_resource, (void **)&buffer)))
		pd_fail("no buffer to read a frame back to");
	pd_wait(slot->fence, slot->value);
	ID3D12CommandAllocator_Reset(pd_allocator);
	ID3D12GraphicsCommandList_Reset(pd_list, pd_allocator, NULL);
	memset(&barrier, 0, sizeof(barrier));
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = slot->texture;
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = pd_iface.required_state;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
	ID3D12GraphicsCommandList_ResourceBarrier(pd_list, 1, &barrier);
	memset(&from, 0, sizeof(from));
	memset(&to, 0, sizeof(to));
	from.pResource = slot->texture;
	from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	to.pResource = buffer;
	to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	to.PlacedFootprint.Footprint.Format = pd_format;
	to.PlacedFootprint.Footprint.Width = slot->width;
	to.PlacedFootprint.Footprint.Height = slot->height;
	to.PlacedFootprint.Footprint.Depth = 1;
	to.PlacedFootprint.Footprint.RowPitch = pitch;
	memset(&box, 0, sizeof(box));
	box.right = slot->width;
	box.bottom = slot->height;
	box.back = 1;
	ID3D12GraphicsCommandList_CopyTextureRegion(pd_list, &to, 0, 0, 0, &from, &box);
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
	barrier.Transition.StateAfter = pd_iface.required_state;
	ID3D12GraphicsCommandList_ResourceBarrier(pd_list, 1, &barrier);
	ID3D12GraphicsCommandList_Close(pd_list);
	lists[0] = (ID3D12CommandList *)pd_list;
	ID3D12CommandQueue_ExecuteCommandLists(pd_queue, 1, lists);
	pd_idle();
	if (FAILED(ID3D12Resource_Map(buffer, 0, NULL, (void **)&at)))
		pd_fail("a frame could not be read back");
	if (pd_raw)
	{
		for (y = 0; y < slot->height; y++)
			memcpy(pd_raw + (size_t)y * slot->width * pd_texel, at + (size_t)y * pitch, (size_t)slot->width * pd_texel);
		ID3D12Resource_Unmap(buffer, 0, NULL);
		ID3D12Resource_Release(buffer);
		return 0;
	}
	pd_pixels = (uint8_t *)realloc(pd_pixels, (size_t)slot->width * slot->height * 3);
	for (y = 0; y < slot->height; y++)
		for (x = 0; x < slot->width; x++)
			for (c = 0; c < 3; c++)
			{
				const uint8_t v = at[(size_t)y * pitch + x * 4 + c];
				pd_pixels[((size_t)y * slot->width + x) * 3 + c] = v;
				h = (h ^ v) * 1099511628211ull;
			}
	ID3D12Resource_Unmap(buffer, 0, NULL);
	ID3D12Resource_Release(buffer);
	return h;
}

/* PD_UPSCALER, PD_UPSCALER_AT: as tests/vknegotiate's VN_UPSCALER */
static const uint8_t *uh_read(const struct retro_hw_upscaler_image *image, unsigned bytes)
{
	static uint8_t *texels;
	pd_slot slot;
	texels = (uint8_t *)realloc(texels, (size_t)image->width * image->height * bytes);
	memset(&slot, 0, sizeof(slot));
	slot.texture = (ID3D12Resource *)(uintptr_t)image->image;
	slot.width = image->width;
	slot.height = image->height;
	if (image->state != (unsigned)pd_iface.required_state)
		pd_fail("an upscaler's image in another state than the frame's");
	pd_raw = texels;
	pd_texel = bytes;
	pd_format = (DXGI_FORMAT)image->format;
	pd_read(&slot);
	pd_raw = NULL;
	pd_texel = 4;
	pd_format = DXGI_FORMAT_R8G8B8A8_UNORM;
	return texels;
}

static void pd_let_go(pd_slot *slot)
{
	if (slot->texture)
		ID3D12Resource_Release(slot->texture);
	if (slot->fence)
		ID3D12Fence_Release(slot->fence);
	memset(slot, 0, sizeof(*slot));
}

static void pd_set_texture_fenced(void *handle, ID3D12Resource *texture, DXGI_FORMAT format, ID3D12Fence *fence,
	UINT64 value)
{
	pd_slot *slot = &pd_slots[pd_index];
	(void)handle;
	if (!texture || format != DXGI_FORMAT_R8G8B8A8_UNORM)
		pd_fail("a frame of no texture, or not of 8 bits a channel");
	pd_let_go(slot);
	ID3D12Resource_AddRef(texture);
	if (fence)
		ID3D12Fence_AddRef(fence);
	slot->texture = texture;
	slot->fence = fence;
	slot->value = value;
	pd_handed = 1;
}

static void pd_set_texture(void *handle, ID3D12Resource *texture, DXGI_FORMAT format)
{
	pd_set_texture_fenced(handle, texture, format, NULL, 0);
}

static unsigned pd_get_sync_index(void *handle)
{
	(void)handle;
	return pd_index;
}

static unsigned pd_get_sync_index_mask(void *handle)
{
	(void)handle;
	return (1u << PD_INDICES) - 1;
}

/* The image this index carried is read now, and is what it was. */
static void pd_check(pd_slot *slot)
{
	if (!slot->texture)
		return;
	if (pd_read(slot) != slot->hash)
	{
		printf("  image %u of index %u changed while the frontend had it\n", pd_images, pd_index);
		pd_changed++;
	}
	pd_let_go(slot);
}

static void pd_wait_sync_index(void *handle)
{
	(void)handle;
	pd_check(&pd_slots[pd_index]);
}

static void pd_video(const void *data, unsigned width, unsigned height, size_t pitch)
{
	(void)pitch;
	if (data != RETRO_HW_FRAME_BUFFER_VALID)
	{
		pd_dupes++;
		if (getenv("PD_HASH_LOG"))
			printf("  run %u: dupe\n", pd_run);
		return;
	}
	if (!pd_handed)
		pd_fail("a frame with no texture handed over");
	pd_handed = 0;
	pd_images++;
	pd_slots[pd_index].width = width;
	pd_slots[pd_index].height = height;
	pd_slots[pd_index].hash = pd_read(&pd_slots[pd_index]);
	pd_last = pd_slots[pd_index];
	if (getenv("PD_HASH_LOG"))
		printf("  run %u: %ux%u, hash %016llx\n", pd_run, width, height, pd_last.hash);
	uh_report(width, height, pd_pixels, 3);
	if (pd_iface.interface_version >= 2)
		pd_index = (pd_index + 1) % PD_INDICES;
	else
		pd_let_go(&pd_slots[pd_index]);
}

static void pd_log(enum retro_log_level level, const char *fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_WARN && !getenv("PD_VERBOSE"))
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static const char *pd_option(const char *key)
{
	static char values[8][128];
	static unsigned next;
	const char *opts = getenv("PD_OPTIONS");
	const size_t klen = strlen(key);
	while (opts && *opts)
	{
		const char *end = strchr(opts, ';');
		const size_t len = end ? (size_t)(end - opts) : strlen(opts);
		if (len > klen && opts[klen] == '=' && !strncmp(opts, key, klen) && len - klen - 1 < sizeof(values[0]))
		{
			char *v = values[next++ % 8];
			memcpy(v, opts + klen + 1, len - klen - 1);
			v[len - klen - 1] = '\0';
			return v;
		}
		opts = end ? end + 1 : NULL;
	}
	return NULL;
}

static bool pd_environment(unsigned cmd, void *data)
{
	switch (cmd)
	{
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = pd_log;
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = pd_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_LANGUAGE:
		*(unsigned *)data = RETRO_LANGUAGE_ENGLISH;
		return true;
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned *)data = 2;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
	case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
		return true;
	case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
		*(enum retro_hw_context_type *)data = RETRO_HW_CONTEXT_D3D12;
		return true;
	case RETRO_ENVIRONMENT_SET_HW_RENDER:
		if (((struct retro_hw_render_callback *)data)->context_type != RETRO_HW_CONTEXT_D3D12)
			return false;
		memcpy(&pd_hw, data, sizeof(pd_hw));
		return true;
	case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
		((struct retro_hw_render_context_negotiation_interface *)data)->interface_version = pd_offer >= 2 ? 1 : 0;
		return pd_offer >= 2;
	case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
		pd_wanted =
			((const struct retro_hw_render_context_negotiation_interface_d3d12 *)data)->max_render_interface_version;
		return true;
	case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
		return uh_get_interface(data, getenv("PD_UPSCALER"), getenv("PD_UPSCALER_AT"));
	case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
		*(const struct retro_hw_render_interface_d3d12 **)data = &pd_iface;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
		if (!getenv("PD_RUNAHEAD"))
			return false;
		if (data)
			*(int *)data = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE:
	{
		struct retro_variable *var = (struct retro_variable *)data;
		var->value = !strcmp(var->key, "pcsx2_bios") ? "bios.bin" :
		             !strcmp(var->key, "pcsx2_renderer") ?
		                 (getenv("PD_RENDERER") ? getenv("PD_RENDERER") : "paraLLEl-GS") : pd_option(var->key);
		if (!var->value && !strcmp(var->key, "pcsx2_fastboot"))
			var->value = "disabled";
		return var->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	default:
		return false;
	}
}

static void pd_audio(int16_t l, int16_t r)
{
	(void)l;
	(void)r;
}

static size_t pd_audio_batch(const int16_t *data, size_t frames)
{
	(void)data;
	return frames;
}

static void pd_poll(void)
{
}

/* PD_PAD, "frame:button:frames;...": the first pad's joypad button held
 * from that retro_run for that many */
static int16_t pd_input(unsigned port, unsigned device, unsigned index, unsigned id)
{
	const char *s = getenv("PD_PAD");
	unsigned held = 0;
	(void)index;
	if (port != 0 || device != RETRO_DEVICE_JOYPAD)
		return 0;
	while (s && *s)
	{
		unsigned from = 0, button = 0, count = 0;
		if (sscanf(s, "%u:%u:%u", &from, &button, &count) == 3 && button < 16 && pd_run >= from && pd_run < from + count)
			held |= 1u << button;
		s = strchr(s, ';');
		if (s)
			s++;
	}
	/* (one button, or all of them as a mask) */
	if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
		return (int16_t)held;
	return id < 16 ? (int16_t)((held >> id) & 1u) : 0;
}

/* What the debug layer had to say, if it is on: 0 for nothing */
static unsigned pd_messages(void)
{
	ID3D12InfoQueue *info = NULL;
	UINT64 i, count;
	unsigned bad = 0;
	if (FAILED(ID3D12Device_QueryInterface(pd_device, &pd_iid_info_queue, (void **)&info)))
		return 0;
	count = ID3D12InfoQueue_GetNumStoredMessages(info);
	for (i = 0; i < count; i++)
	{
		SIZE_T size = 0;
		D3D12_MESSAGE *m;
		ID3D12InfoQueue_GetMessage(info, i, NULL, &size);
		m = (D3D12_MESSAGE *)malloc(size);
		if (m && SUCCEEDED(ID3D12InfoQueue_GetMessage(info, i, m, &size)) &&
			m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
		{
			printf("  D3D12: %.*s\n", (int)m->DescriptionByteLength, m->pDescription);
			bad++;
		}
		free(m);
	}
	ID3D12InfoQueue_Release(info);
	return bad;
}

static void pd_symbol(HMODULE core, void *function, const char *name)
{
	const FARPROC at = GetProcAddress(core, name);
	if (!at)
		pd_fail(name);
	memcpy(function, &at, sizeof(at));
}

#define PD_SYMBOL(v, name) pd_symbol(core, &v, name)

/* PD_LOAD_STATE's bytes into the core */
static int pd_load_state(bool (*restore)(const void *, size_t), const char *path)
{
	FILE *f = fopen(path, "rb");
	long bytes;
	void *data;
	int loaded;
	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	bytes = ftell(f);
	fseek(f, 0, SEEK_SET);
	data = bytes > 0 ? malloc((size_t)bytes) : NULL;
	loaded = data && fread(data, 1, (size_t)bytes, f) == (size_t)bytes && restore(data, (size_t)bytes);
	free(data);
	fclose(f);
	return loaded;
}

int main(int argc, char **argv)
{
	void (*set_environment)(retro_environment_t);
	void (*set_video)(retro_video_refresh_t);
	void (*set_audio)(retro_audio_sample_t);
	void (*set_audio_batch)(retro_audio_sample_batch_t);
	void (*set_poll)(retro_input_poll_t);
	void (*set_input)(retro_input_state_t);
	void (*init)(void), (*deinit)(void), (*unload)(void), (*run)(void);
	bool (*load)(const struct retro_game_info *);
	size_t (*state_size)(void);
	bool (*save)(void *, size_t), (*restore)(const void *, size_t);
	D3D12_COMMAND_QUEUE_DESC desc;
	struct retro_game_info game;
	HMODULE core;
	void *state = NULL;
	size_t size = 0;
	char path[1024];
	unsigned i, messages;
	const unsigned frames = getenv("PD_FRAMES") ? (unsigned)atoi(getenv("PD_FRAMES")) : 40;

	if (argc != 4 || strlen(argv[2]) > sizeof(pd_dir) - 1)
	{
		printf("pgsd3d12 core.dll scratch_dir bios\n");
		return 2;
	}
	if (getenv("PD_VERSION"))
		pd_offer = (unsigned)atoi(getenv("PD_VERSION"));
	strcpy(pd_dir, argv[2]);
	sprintf(path, "%s/pcsx2", pd_dir);
	CreateDirectoryA(path, NULL);
	sprintf(path, "%s/pcsx2/bios", pd_dir);
	CreateDirectoryA(path, NULL);
	sprintf(path, "%s/pcsx2/bios/bios.bin", pd_dir);
	if (!CopyFileA(argv[3], path, FALSE))
		pd_fail("the BIOS could not be copied");

	if (getenv("PD_DEBUG"))
	{
		ID3D12Debug *debug = NULL;
		if (FAILED(D3D12GetDebugInterface(&pd_iid_debug, (void **)&debug)))
			pd_fail("no debug layer");
		ID3D12Debug_EnableDebugLayer(debug);
		ID3D12Debug_Release(debug);
	}
	memset(&desc, 0, sizeof(desc));
	desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	if (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &pd_iid_device, (void **)&pd_device)))
	{
		printf("pgsd3d12: skip: no D3D12 device\n");
		return 77;
	}
	if (FAILED(ID3D12Device_CreateCommandQueue(pd_device, &desc, &pd_iid_queue, (void **)&pd_queue)) ||
		FAILED(ID3D12Device_CreateCommandAllocator(pd_device, D3D12_COMMAND_LIST_TYPE_DIRECT, &pd_iid_allocator,
			(void **)&pd_allocator)) ||
		FAILED(ID3D12Device_CreateCommandList(pd_device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, pd_allocator, NULL,
			&pd_iid_list, (void **)&pd_list)) ||
		FAILED(ID3D12Device_CreateFence(pd_device, 0, D3D12_FENCE_FLAG_NONE, &pd_iid_fence, (void **)&pd_fence)))
		pd_fail("the device could not be set up");
	ID3D12GraphicsCommandList_Close(pd_list);

	core = LoadLibraryA(argv[1]);
	if (!core)
		pd_fail("the core does not load");
	PD_SYMBOL(set_environment, "retro_set_environment");
	PD_SYMBOL(set_video, "retro_set_video_refresh");
	PD_SYMBOL(set_audio, "retro_set_audio_sample");
	PD_SYMBOL(set_audio_batch, "retro_set_audio_sample_batch");
	PD_SYMBOL(set_poll, "retro_set_input_poll");
	PD_SYMBOL(set_input, "retro_set_input_state");
	PD_SYMBOL(init, "retro_init");
	PD_SYMBOL(deinit, "retro_deinit");
	PD_SYMBOL(unload, "retro_unload_game");
	PD_SYMBOL(run, "retro_run");
	PD_SYMBOL(load, "retro_load_game");
	PD_SYMBOL(state_size, "retro_serialize_size");
	PD_SYMBOL(save, "retro_serialize");
	PD_SYMBOL(restore, "retro_unserialize");
	set_environment(pd_environment);
	set_video(pd_video);
	set_audio(pd_audio);
	set_audio_batch(pd_audio_batch);
	set_poll(pd_poll);
	set_input(pd_input);
	init();
	memset(&game, 0, sizeof(game));
	game.path = getenv("PD_CONTENT");
	if (getenv("PD_FAILED_LOAD"))
	{
		/* A frontend may destroy the requested context even though
		 * the game never loaded and context_reset never ran. */
		game.path = "missing-disc.iso";
		if (load(&game) || !pd_hw.context_destroy)
			pd_fail("expected a failed load after SET_HW_RENDER");
		pd_hw.context_destroy();
		deinit();
		printf("pgsd3d12: failed load closed\n");
		return 0;
	}
	if (!load(game.path ? &game : NULL))
		pd_fail("retro_load_game");
	if (pd_hw.context_type != RETRO_HW_CONTEXT_D3D12)
		pd_fail("the core asked for no D3D12 context");
	pd_iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D12;
	pd_iface.interface_version = pd_offer >= 2 && pd_wanted >= 2 ? 2 : 1;
	pd_iface.handle = &pd_iface;
	pd_iface.device = pd_device;
	pd_iface.queue = pd_queue;
	pd_iface.required_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	pd_iface.set_texture = pd_set_texture;
	pd_iface.get_sync_index = pd_get_sync_index;
	pd_iface.get_sync_index_mask = pd_get_sync_index_mask;
	pd_iface.wait_sync_index = pd_wait_sync_index;
	pd_iface.set_texture_fenced = pd_set_texture_fenced;
	uh_loading = 0;
	pd_hw.context_reset();
	for (i = 0; i < frames; i++)
	{
		pd_run = i;
		/* (once the machine has run) */
		if (i == 1 && getenv("PD_LOAD_STATE") && !pd_load_state(restore, getenv("PD_LOAD_STATE")))
			pd_fail("PD_LOAD_STATE does not load");
		if (getenv("PD_RUNAHEAD"))
		{
			if (!state)
				state = malloc(size = state_size());
			if (!state || !save(state, size))
				pd_fail("run-ahead: no state");
			run();
			if (!restore(state, size))
				pd_fail("run-ahead: the state does not load");
		}
		run();
	}
	printf("  %u frames run, %u as images, %u duped\n", frames, pd_images, pd_dupes);
	if (pd_images)
		printf("  image: %ux%u, hash %016llx\n", pd_last.width, pd_last.height, pd_last.hash);
	if (pd_images && getenv("PD_DUMP"))
	{
		FILE *f = fopen(getenv("PD_DUMP"), "wb");
		if (f)
		{
			fprintf(f, "P6\n%u %u\n255\n", pd_last.width, pd_last.height);
			fwrite(pd_pixels, 3, (size_t)pd_last.width * pd_last.height, f);
			fclose(f);
		}
	}
	for (i = 0; i < PD_INDICES; i++)
		pd_check(&pd_slots[i]);
	/* RetroArch's order: context, content, device */
	pd_hw.context_destroy();
	unload();
	deinit();
	pd_idle();
	messages = pd_messages();
	if (pd_changed || messages)
		pd_fail(pd_changed ? "an image the frontend held changed" : "the debug layer had something to say");
	printf("pgsd3d12: ok\n");
	fflush(stdout);
	return 0;
}
