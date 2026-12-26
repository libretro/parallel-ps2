/* mtlfront.h: the Metal part of a frontend, for tests/glnegotiate's
 * (GN_METAL): the interface of libretro_metal.h over a device and a queue,
 * and the picture handed over read back. It is a frontend's on a Mac, and
 * with mtlsim one anywhere else. It holds the core to that contract: a
 * texture it may draw from, given before the frame is.
 *
 * MTLFRONT_LAG command buffers are left for the GPU to get to (2): on a Mac
 * the frontend waits for the one that many frames back, as a display would
 * have it, and mtlsim runs the others. */
#ifndef MTLFRONT_H
#define MTLFRONT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <objc/message.h>
#include <objc/runtime.h>

#include <libretro.h>
#include <libretro_metal.h>

#ifndef __APPLE__
#include "mtlsim.h"
#else
extern id MTLCreateSystemDefaultDevice(void);
#endif

typedef unsigned long mf_uint;
typedef struct { mf_uint width, height, depth; } mf_size;
typedef struct { mf_uint x, y, z; } mf_origin;

/* (through a variable, so that no compiler sees what is called) */
static void (*volatile mf_message)(void) = (void (*)(void))objc_msgSend;
#define MF_MSG(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))mf_message)
#define MF_SEL(name) sel_registerName(name)
#define MF_INDICES 3
#define MF_FRAMES 8

static struct
{
	id device, queue;
	id shown;             /* what the core gave, kept */
	id fences[MF_FRAMES]; /* a command buffer behind each frame */
	unsigned frame, index, given, failures, lag;
	struct retro_hw_render_interface_metal iface;
} mf;

static id mf_pool(void) { return MF_MSG(id)((id)objc_getClass("NSAutoreleasePool"), MF_SEL("new")); }
static void mf_drain(id pool) { MF_MSG(void)(pool, MF_SEL("drain")); }
static void mf_release(id* o)
{
	if (*o)
		MF_MSG(void)(*o, MF_SEL("release"));
	*o = NULL;
}

static void mf_set_texture(void* handle, void* texture)
{
	(void)handle;
	if (texture)
		MF_MSG(id)((id)texture, MF_SEL("retain"));
	mf_release(&mf.shown);
	mf.shown = (id)texture;
	mf.given = 1;
#ifndef __APPLE__
	if (texture && !mtlsim_shown_ok((id)texture))
		mf.failures++;
#endif
}
static unsigned mf_get_sync_index(void* handle) { (void)handle; return mf.index; }
static unsigned mf_get_sync_index_mask(void* handle) { (void)handle; return (1u << MF_INDICES) - 1; }
static void mf_wait_sync_index(void* handle) { (void)handle; }

static int mf_open(void)
{
	id pool   = mf_pool();
	mf.device = MTLCreateSystemDefaultDevice();
	if (mf.device)
		mf.queue = MF_MSG(id)(mf.device, MF_SEL("newCommandQueue"));
	mf_drain(pool);
	mf.lag = getenv("MTLFRONT_LAG") ? (unsigned)atoi(getenv("MTLFRONT_LAG")) : 2;
	if (mf.lag >= MF_FRAMES)
		mf.lag = MF_FRAMES - 1;
#ifndef __APPLE__
	{
		/* apple (as it is), refused, wrong, mac, plain; old before any of
		 * them: a system with no AIR 2.0; one: blends by no second colour */
		const char* gpu = getenv("MTLSIM_GPU");
		if (gpu && !strncmp(gpu, "old", 3))
		{
			mtlsim_old = 1;
			gpu += 3;
		}
		else if (gpu && !strncmp(gpu, "one", 3))
		{
			mtlsim_one_colour = 1;
			gpu += 3;
		}
		if (gpu && !strcmp(gpu, "refused"))
			mtlsim_fetch = 1;
		else if (gpu && !strcmp(gpu, "wrong"))
			mtlsim_fetch = 2;
		else if (gpu && (!strcmp(gpu, "mac") || !strcmp(gpu, "plain")))
		{
			mtlsim_apple    = 0;
			mtlsim_barriers = gpu[0] == 'm';
		}
	}
#endif
	mf.iface.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
	mf.iface.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
	mf.iface.handle              = &mf;
	mf.iface.device              = mf.device;
	mf.iface.command_queue       = mf.queue;
	mf.iface.set_texture         = mf_set_texture;
	mf.iface.get_sync_index      = mf_get_sync_index;
	mf.iface.get_sync_index_mask = mf_get_sync_index_mask;
	mf.iface.wait_sync_index     = mf_wait_sync_index;
	return mf.queue != NULL;
}

/* A frame was shown: the next index, and the GPU let get so far */
static void mf_frame(void)
{
	id pool = mf_pool();
	id* f   = &mf.fences[mf.frame % MF_FRAMES];
	mf_release(f);
	*f = MF_MSG(id)(MF_MSG(id)(mf.queue, MF_SEL("commandBuffer")), MF_SEL("retain"));
	MF_MSG(void)(*f, MF_SEL("commit"));
	mf.frame++;
	mf.index = mf.frame % MF_INDICES;
	/* (between the core's frames: not a wait of its) */
#ifdef __APPLE__
	if (mf.frame > mf.lag)
		MF_MSG(void)(mf.fences[(mf.frame - 1 - mf.lag) % MF_FRAMES], MF_SEL("waitUntilCompleted"));
#else
	mtlsim_advance(mf.queue, mf.lag * 2);
#endif
	mf_drain(pool);
}

/* The picture the frontend has, RGBA by rows from the top (the caller's to
 * free): 0 when there is none */
static int mf_read(unsigned* w, unsigned* h, unsigned char** rgba)
{
	id pool = mf_pool(), buffer, commands, blit;
	mf_size size;
	mf_origin from = {0, 0, 0};
	if (!mf.shown)
	{
		mf_drain(pool);
		return 0;
	}
#ifdef __APPLE__
	*w = (unsigned)MF_MSG(mf_uint)(mf.shown, MF_SEL("width"));
	*h = (unsigned)MF_MSG(mf_uint)(mf.shown, MF_SEL("height"));
	size.width = *w; size.height = *h; size.depth = 1;
	buffer   = MF_MSG(id, mf_uint, mf_uint)(mf.device, MF_SEL("newBufferWithLength:options:"), (mf_uint)*w * *h * 4, 0);
	commands = MF_MSG(id)(mf.queue, MF_SEL("commandBuffer"));
	blit     = MF_MSG(id)(commands, MF_SEL("blitCommandEncoder"));
	MF_MSG(void, id, mf_uint, mf_uint, mf_origin, mf_size, id, mf_uint, mf_uint, mf_uint)(blit,
		MF_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
			"toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
		mf.shown, 0, 0, from, size, buffer, 0, (mf_uint)*w * 4, (mf_uint)*w * *h * 4);
	MF_MSG(void)(blit, MF_SEL("endEncoding"));
	MF_MSG(void)(commands, MF_SEL("commit"));
	MF_MSG(void)(commands, MF_SEL("waitUntilCompleted"));
	*rgba = (unsigned char*)malloc((size_t)*w * *h * 4);
	memcpy(*rgba, MF_MSG(void*)(buffer, MF_SEL("contents")), (size_t)*w * *h * 4);
	mf_release(&buffer);
	mf_drain(pool);
	return 1;
#else
	(void)size; (void)from; (void)buffer; (void)commands; (void)blit;
	mf_drain(pool);
	mtlsim_advance(mf.queue, 0);
	return mtlsim_texture_read(mf.shown, w, h, rgba);
#endif
}

/* 0 if the core left something of Metal's, or broke a rule of it */
static int mf_close(void)
{
	int ok = 1, i;
#ifndef __APPLE__
	mtlsim_advance(mf.queue, 0);
#endif
	mf_release(&mf.shown);
	for (i = 0; i < MF_FRAMES; i++)
		mf_release(&mf.fences[i]);
	mf_release(&mf.queue);
	mf_release(&mf.device);
	if (mf.failures)
		ok = 0;
#ifndef __APPLE__
	printf("  metal: %u draws, %u passes, %u waits, %u pipeline states (%u during play), %u objects left, %u rules broken\n",
		mtlsim_draws, mtlsim_passes, mtlsim_waits, mtlsim_pipelines, mtlsim_pipelines_playing, mtlsim_alive(), mtlsim_errors);
	if (mtlsim_errors || mtlsim_alive())
		ok = 0;
#endif
	return ok;
}

#endif
