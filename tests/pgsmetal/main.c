/* A headless libretro host with a Metal device: paraLLEl-GS's pictures on
 * a Metal frontend, against the ones it draws on Vulkan (tests/pgsgolden).
 * tests/pgsmetal/build.sh runs it.
 *
 *   pgsmetal core scratch_dir bios
 *
 * On a Mac the device is the machine's. Anywhere else it is a stand-in
 * (mtlsim.h), linked in here with the Objective-C runtime's few functions,
 * which the core finds in this program: it runs the AIR the core makes and
 * fails on a broken rule of Metal's.
 *
 * It serves retro_hw_render_interface_metal as RetroArch does, with three
 * sync indices, boots @bios for PM_FRAMES frames and prints the last
 * picture's size and hash, as tests/vknegotiate prints them with
 * VN_HASH_IMAGE and VN_HASH_RGB: "image: WxH, hash H". Every image is read
 * when its sync index comes round, the last moment a frontend may, and
 * must be the picture it was when it was handed over.
 *
 * PM_OPTIONS, "key=value;key=value": core options. PM_RENDERER: another
 * renderer than paraLLEl-GS. PM_VERBOSE: the core's log. PM_DUMP: a file
 * the last picture is written to (PPM). PM_RUNAHEAD: each frame run twice,
 * from a state. PM_RESET_AT: the context destroyed and made again before
 * that frame. PM_HASH_LOG: each frame's hash, or that it was a dupe. C89. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <dlfcn.h>
#include <sys/stat.h>

#include <libretro.h>
#include <libretro_metal.h>

#include <objc/message.h>
#include <objc/runtime.h>

#ifdef __APPLE__
extern id MTLCreateSystemDefaultDevice(void);
#else
#include "mtlsim_host.h"
#define MTLCreateSystemDefaultDevice mtlsim_device
#endif

#define PM_INDICES 3

typedef unsigned long pm_uint;
typedef struct { pm_uint width, height, depth; } pm_size;
typedef struct { pm_uint x, y, z; } pm_origin;

/* objc_msgSend() is called as what the method is */
static void (*pm_message)(void) = (void (*)(void))objc_msgSend;
#define PM_SEND(ret, params) ((ret (*) params)pm_message)
#define PM_SEL(name) sel_registerName(name)
static id pm_send(id o, const char *name) { return PM_SEND(id, (id, SEL))(o, PM_SEL(name)); }

typedef struct pm_slot
{
	id texture;
	unsigned width, height;
	unsigned long long hash;
} pm_slot;

static id pm_device, pm_queue;
static struct retro_hw_render_callback pm_hw;
static struct retro_hw_render_interface_metal pm_iface;
static pm_slot pm_slots[PM_INDICES], pm_last;
static unsigned pm_index, pm_images, pm_dupes, pm_changed, pm_run;
static int pm_handed, pm_drew;
static char pm_dir[512];
static uint8_t *pm_pixels;

static void pm_fail(const char *what)
{
	printf("pgsmetal: FAIL: %s\n", what);
	fflush(stdout);
	_Exit(1);
}

/* @slot's picture, copied to a buffer and hashed (FNV-1a, the colour of
 * its rows); its texels in pm_pixels. */
static unsigned long long pm_read(const pm_slot *slot)
{
	const pm_uint pitch = ((pm_uint)slot->width * 4 + 255) & ~255ul;
	const id pool = pm_send((id)objc_getClass("NSAutoreleasePool"), "new");
	unsigned long long h = ((unsigned long long)0xcbf29ce4ul << 32) | 0x84222325ul;
	const unsigned long long prime = ((unsigned long long)0x100ul << 32) | 0x1b3ul;
	id buffer, commands, blit;
	const uint8_t *at;
	pm_size size;
	pm_origin from;
	unsigned x, y, c;
	memset(&from, 0, sizeof(from));
	size.width = slot->width;
	size.height = slot->height;
	size.depth = 1;
	buffer = PM_SEND(id, (id, SEL, pm_uint, pm_uint))(pm_device, PM_SEL("newBufferWithLength:options:"),
		pitch * slot->height, 0);
	commands = pm_send(pm_queue, "commandBuffer");
	blit = pm_send(commands, "blitCommandEncoder");
	PM_SEND(void, (id, SEL, id, pm_uint, pm_uint, pm_origin, pm_size, id, pm_uint, pm_uint, pm_uint))(blit,
		PM_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
			"toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
		slot->texture, 0, 0, from, size, buffer, 0, pitch, pitch * slot->height);
	pm_send(blit, "endEncoding");
	pm_send(commands, "commit");
	pm_send(commands, "waitUntilCompleted");
	at = PM_SEND(const uint8_t *, (id, SEL))(buffer, PM_SEL("contents"));
	pm_pixels = (uint8_t *)realloc(pm_pixels, (size_t)slot->width * slot->height * 3);
	for (y = 0; y < slot->height; y++)
		for (x = 0; x < slot->width; x++)
			for (c = 0; c < 3; c++)
			{
				const uint8_t v = at[(size_t)y * pitch + x * 4 + c];
				pm_pixels[((size_t)y * slot->width + x) * 3 + c] = v;
				h = (h ^ v) * prime;
			}
	pm_send(buffer, "release");
	pm_send(pool, "drain");
	return h;
}

static void pm_let_go(pm_slot *slot)
{
	if (slot->texture)
		pm_send(slot->texture, "release");
	memset(slot, 0, sizeof(*slot));
}

static void pm_set_texture(void *handle, void *texture)
{
	pm_slot *slot = &pm_slots[pm_index];
	(void)handle;
	pm_let_go(slot);
	if (!texture)
	{
		unsigned i;
		for (i = 0; i < PM_INDICES; i++)
			pm_let_go(&pm_slots[i]);
		pm_handed = 0;
		return;
	}
#ifndef __APPLE__
	{
		unsigned w, h;
		if (!mtlsim_texture_size((id)texture, &w, &h))
			pm_fail("a frame that is no texture a frontend can show");
	}
#endif
	slot->texture = pm_send((id)texture, "retain");
	pm_handed = 1;
}

static unsigned pm_get_sync_index(void *handle)
{
	(void)handle;
	return pm_index;
}

static unsigned pm_get_sync_index_mask(void *handle)
{
	(void)handle;
	return (1u << PM_INDICES) - 1;
}

/* The image this index carried is read now, and is what it was. */
static void pm_check(pm_slot *slot)
{
	if (!slot->texture)
		return;
	if (slot->width && pm_read(slot) != slot->hash)
	{
		printf("  image %u of index %u changed while the frontend had it\n", pm_images, pm_index);
		pm_changed++;
	}
	pm_let_go(slot);
}

static void pm_wait_sync_index(void *handle)
{
	(void)handle;
	pm_check(&pm_slots[pm_index]);
}

static void pm_video(const void *data, unsigned width, unsigned height, size_t pitch)
{
	(void)pitch;
	if (data != RETRO_HW_FRAME_BUFFER_VALID)
	{
		pm_dupes++;
		if (getenv("PM_HASH_LOG"))
			printf("  run %u: dupe\n", pm_run);
		return;
	}
	if (!pm_handed)
		pm_fail("a frame with no texture handed over");
	pm_handed = 0;
	pm_drew = 1;
	pm_images++;
	pm_slots[pm_index].width = width;
	pm_slots[pm_index].height = height;
	pm_slots[pm_index].hash = pm_read(&pm_slots[pm_index]);
	pm_last = pm_slots[pm_index];
	if (getenv("PM_HASH_LOG"))
		printf("  run %u: %ux%u, hash %016llx\n", pm_run, width, height, pm_last.hash);
	pm_index = (pm_index + 1) % PM_INDICES;
}

static void pm_log(enum retro_log_level level, const char *fmt, ...)
{
	va_list ap;
	if (level < RETRO_LOG_WARN && !getenv("PM_VERBOSE"))
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static const char *pm_option(const char *key)
{
	static char values[8][128];
	static unsigned next;
	const char *opts = getenv("PM_OPTIONS");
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

static bool pm_environment(unsigned cmd, void *data)
{
	switch (cmd)
	{
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = pm_log;
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = pm_dir;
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
		*(enum retro_hw_context_type *)data = RETRO_HW_CONTEXT_METAL;
		return true;
	case RETRO_ENVIRONMENT_SET_HW_RENDER:
		if (((struct retro_hw_render_callback *)data)->context_type != RETRO_HW_CONTEXT_METAL)
			return false;
		memcpy(&pm_hw, data, sizeof(pm_hw));
		return true;
	case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
		*(const struct retro_hw_render_interface_metal **)data = &pm_iface;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
		if (!getenv("PM_RUNAHEAD"))
			return false;
		if (data)
			*(int *)data = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE:
	{
		struct retro_variable *var = (struct retro_variable *)data;
		var->value = !strcmp(var->key, "pcsx2_bios") ? "bios.bin" :
		             !strcmp(var->key, "pcsx2_renderer") ?
		                 (getenv("PM_RENDERER") ? getenv("PM_RENDERER") : "paraLLEl-GS") : pm_option(var->key);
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

static void pm_audio(int16_t l, int16_t r)
{
	(void)l;
	(void)r;
}

static size_t pm_audio_batch(const int16_t *data, size_t frames)
{
	(void)data;
	return frames;
}

static void pm_poll(void)
{
}

static int16_t pm_input(unsigned port, unsigned device, unsigned index, unsigned id)
{
	(void)port;
	(void)device;
	(void)index;
	(void)id;
	return 0;
}

static void pm_symbol(void *core, void *function, const char *name)
{
	void *at = dlsym(core, name);
	if (!at)
		pm_fail(name);
	memcpy(function, &at, sizeof(at));
}

#define PM_SYMBOL(v, name) pm_symbol(core, &v, name)

static void pm_copy(const char *from, const char *to)
{
	static char bytes[65536];
	FILE *in = fopen(from, "rb"), *out = fopen(to, "wb");
	size_t n;
	if (!in || !out)
		pm_fail("the BIOS could not be copied");
	while ((n = fread(bytes, 1, sizeof(bytes), in)) > 0)
		fwrite(bytes, 1, n, out);
	fclose(in);
	fclose(out);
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
	void *core, *state = NULL;
	size_t size = 0;
	char path[1024];
	unsigned i;
	id pool;
	const unsigned frames = getenv("PM_FRAMES") ? (unsigned)atoi(getenv("PM_FRAMES")) : 40;
	const char *reset_at = getenv("PM_RESET_AT");

	if (argc != 4 || strlen(argv[2]) > sizeof(pm_dir) - 1)
	{
		printf("pgsmetal core scratch_dir bios\n");
		return 2;
	}
	strcpy(pm_dir, argv[2]);
	sprintf(path, "%s/pcsx2", pm_dir);
	mkdir(path, 0777);
	sprintf(path, "%s/pcsx2/bios", pm_dir);
	mkdir(path, 0777);
	sprintf(path, "%s/pcsx2/bios/bios.bin", pm_dir);
	pm_copy(argv[3], path);

	pool = pm_send((id)objc_getClass("NSAutoreleasePool"), "new");
	pm_device = MTLCreateSystemDefaultDevice();
	if (!pm_device)
	{
		printf("pgsmetal: skip: no Metal device\n");
		return 77;
	}
	pm_queue = pm_send(pm_device, "newCommandQueue");
	pm_send(pool, "drain");

	core = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
	if (!core)
	{
		printf("%s\n", dlerror());
		pm_fail("the core does not load");
	}
	PM_SYMBOL(set_environment, "retro_set_environment");
	PM_SYMBOL(set_video, "retro_set_video_refresh");
	PM_SYMBOL(set_audio, "retro_set_audio_sample");
	PM_SYMBOL(set_audio_batch, "retro_set_audio_sample_batch");
	PM_SYMBOL(set_poll, "retro_set_input_poll");
	PM_SYMBOL(set_input, "retro_set_input_state");
	PM_SYMBOL(init, "retro_init");
	PM_SYMBOL(deinit, "retro_deinit");
	PM_SYMBOL(unload, "retro_unload_game");
	PM_SYMBOL(run, "retro_run");
	PM_SYMBOL(load, "retro_load_game");
	PM_SYMBOL(state_size, "retro_serialize_size");
	PM_SYMBOL(save, "retro_serialize");
	PM_SYMBOL(restore, "retro_unserialize");
	set_environment(pm_environment);
	set_video(pm_video);
	set_audio(pm_audio);
	set_audio_batch(pm_audio_batch);
	set_poll(pm_poll);
	set_input(pm_input);
	init();
	if (!load(NULL))
		pm_fail("retro_load_game");
	if (pm_hw.context_type != RETRO_HW_CONTEXT_METAL)
		pm_fail("the core asked for no Metal context");
	pm_iface.interface_type = RETRO_HW_RENDER_INTERFACE_METAL;
	pm_iface.interface_version = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
	pm_iface.handle = &pm_iface;
	pm_iface.device = pm_device;
	pm_iface.command_queue = pm_queue;
	pm_iface.set_texture = pm_set_texture;
	pm_iface.get_sync_index = pm_get_sync_index;
	pm_iface.get_sync_index_mask = pm_get_sync_index_mask;
	pm_iface.wait_sync_index = pm_wait_sync_index;
	pm_hw.context_reset();
	for (i = 0; i < frames; i++)
	{
		pool = pm_send((id)objc_getClass("NSAutoreleasePool"), "new");
		pm_run = i;
		if (reset_at && (unsigned)atoi(reset_at) == i)
		{
			pm_hw.context_destroy();
			pm_hw.context_reset();
		}
		if (getenv("PM_RUNAHEAD"))
		{
			if (!state)
				state = malloc(size = state_size());
			if (!state || !save(state, size))
				pm_fail("run-ahead: no state");
			run();
			if (!restore(state, size))
				pm_fail("run-ahead: the state does not load");
		}
		run();
		pm_send(pool, "drain");
	}
	free(state);
	printf("  %u frames run, %u as images, %u duped\n", frames, pm_images, pm_dupes);
	if (pm_images)
		printf("  image: %ux%u, hash %016llx\n", pm_last.width, pm_last.height, pm_last.hash);
	if (pm_images && getenv("PM_DUMP"))
	{
		FILE *f = fopen(getenv("PM_DUMP"), "wb");
		if (f)
		{
			fprintf(f, "P6\n%u %u\n255\n", pm_last.width, pm_last.height);
			fwrite(pm_pixels, 3, (size_t)pm_last.width * pm_last.height, f);
			fclose(f);
		}
	}
	for (i = 0; i < PM_INDICES; i++)
		pm_check(&pm_slots[i]);
	/* RetroArch's order: context, content, device */
	pm_hw.context_destroy();
	unload();
	deinit();
	pm_send(pm_queue, "release");
	pm_send(pm_device, "release");
	free(pm_pixels);
#ifndef __APPLE__
	printf("  metal: %u draws, %u passes, %u pipelines, %u objects left, %u rules broken\n", mtlsim_draws,
		mtlsim_passes, mtlsim_pipelines, mtlsim_alive(), mtlsim_errors);
	if (mtlsim_errors || mtlsim_alive())
		pm_fail("a rule of Metal's was broken, or objects were left");
#endif
	if (pm_changed)
		pm_fail("an image the frontend held changed");
	printf("pgsmetal: ok\n");
	return 0;
}
