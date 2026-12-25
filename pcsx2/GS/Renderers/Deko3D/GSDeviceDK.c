/* SPDX-License-Identifier: LGPL-3.0+ */

#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <memalign.h>

#include "GSDeviceDK.h"
#include "Config.h"
#include "GS/GSBackend.h"
#include "GS/GSLibretroHooks.h"
#include "GS/Renderers/Common/GSDynamicKey.h"
#include "GS/Renderers/HW/GSObjectPool.h"

/* The rings. The largest draw is a fraction of one; the GPU holds what
 * the submissions in flight wrote. (GS_DK_SMALL is tests/dkrender's: all
 * of it so small that the device is always waiting for some.) */
#ifndef GS_DK_SMALL
#define DK_VERTEX_BUFFER_SIZE  (32u * 1024 * 1024)
#define DK_INDEX_BUFFER_SIZE   (16u * 1024 * 1024)
#define DK_UNIFORM_BUFFER_SIZE (8u * 1024 * 1024)
#define DK_UPLOAD_BUFFER_SIZE  (64u * 1024 * 1024)
#else
#define DK_VERTEX_BUFFER_SIZE  (2560u * 1024)
#define DK_INDEX_BUFFER_SIZE   (1024u * 1024)
#define DK_UNIFORM_BUFFER_SIZE (32u * 1024)
#define DK_UPLOAD_BUFFER_SIZE  (4096u * 1024)
#endif
/* The image heap: what the texture pool and the cache hold at once grows
 * with the square of the scale (gs_tex_pool_budget: six GS memories),
 * depth takes twice a colour's memory, and the textures of the guest's
 * that are kept by their hash come on top, at any scale the same: those
 * go by age alone, whatever they add up to, so the base is ample. With
 * the heap full the pool is emptied, and then a draw goes without. */
#ifndef GS_DK_SMALL
#define DK_IMAGE_BLOCK_SIZE    (64u * 1024 * 1024)
#define DK_IMAGE_HEAP_BASE     (256u * 1024 * 1024)
#define DK_IMAGE_HEAP_PER_GS   (48u * 1024 * 1024)
#else
#define DK_IMAGE_BLOCK_SIZE    (16u * 1024 * 1024)
#define DK_IMAGE_HEAP_BASE     (112u * 1024 * 1024)
#define DK_IMAGE_HEAP_PER_GS   (48u * 1024 * 1024)
#endif
#ifdef __SWITCH2__
#define DK_IMAGE_HEAP_MAX      ((u64)3 * 1024 * 1024 * 1024)
#else
#define DK_IMAGE_HEAP_MAX      ((u64)1 * 1024 * 1024 * 1024)
#endif
/* Readback buffers: the pool of their objects bounds how many, and most
 * are a page or a target at native size */
#define DK_DOWNLOAD_BLOCK_SIZE (32u * 1024 * 1024)
#define DK_DOWNLOAD_HEAP_SIZE  (64u * 1024 * 1024)

/* Memory for images and what the GPU writes: the CPU touches the one not
 * at all, and reads the other uncached (deko3d cannot invalidate) */
#define DK_IMAGE_MEMORY    (DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image)
#define DK_HOST_MEMORY     (DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)

/* A slot with fewer chunks left than this is submitted before the next
 * pass: one pass between two looks records less */
#define DK_COMMAND_CHUNKS_KEPT 2

#define DK_NONE 0xFFFFFFFFu

#define DKD(d) ((gs_device_dk*)(d))
#define DKT(t) ((gs_texture_dk*)(t))
#define DK_COUNT(a) ((u32)(sizeof(a) / sizeof((a)[0])))

/* The vertex of the utility passes, a gs_vertex's size: one layout reads
 * both */
typedef struct gs_dk_vertex_pt1
{
	float p[4];
	float t[2];
	u32 pad;
	u32 c;
} gs_dk_vertex_pt1;

#define DK_VERTEX_SIZE 32u
typedef char gs_dk_vertex_pt1_size[(sizeof(gs_dk_vertex_pt1) == DK_VERTEX_SIZE) ? 1 : -1];

gs_device_dk* gs_dk_device(void)
{
	return DKD(g_gs_device_c);
}

/* ====================================================================
 * Submissions
 * ==================================================================== */

static DkCmdBuf dk_draws(gs_device_dk* dev)
{
	const gs_dk_slot* slot = &dev->slots[dev->slot];
	return slot->draws[slot->part];
}

/* A list ran out of command memory: the slot's next chunk. (There is one:
 * DK_COMMAND_CHUNKS_KEPT.) */
static void dk_add_command_memory(void* user, DkCmdBuf cmdbuf, size_t min_size)
{
	gs_device_dk* dev = (gs_device_dk*)user;
	gs_dk_slot* slot  = &dev->slots[dev->slot];
	(void)min_size;
	if (slot->chunks_used >= GS_DK_COMMAND_CHUNKS)
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: out of command memory\n");
		return;
	}
	dkCmdBufAddMemory(cmdbuf, dev->host.mem,
		dev->command_offset + dev->slot * GS_DK_SLOT_COMMANDS + slot->chunks_used * GS_DK_COMMAND_CHUNK_SIZE,
		GS_DK_COMMAND_CHUNK_SIZE);
	slot->chunks_used++;
}

/* The barrier that has the 3D engine wait for the copy engine as well: in
 * the draws' next command buffer where this one has its share of them. What
 * is set stays set, as the GPU runs the parts in turn. */
static void dk_full_barrier(gs_device_dk* dev, u32 flags)
{
	gs_dk_slot* slot = &dev->slots[dev->slot];
	if (slot->part_barriers >= GS_DK_PART_BARRIERS && slot->part + 1 < GS_DK_DRAW_PARTS)
	{
		dkCmdBufAddMemory(slot->draws[slot->part + 1], dev->host.mem,
			dev->command_offset + dev->slot * GS_DK_SLOT_COMMANDS + GS_DK_COMMAND_CHUNKS * GS_DK_COMMAND_CHUNK_SIZE
				+ slot->part * GS_DK_PART_SIZE, GS_DK_PART_SIZE);
		slot->part++;
		slot->part_barriers = 0;
	}
	dkCmdBufBarrier(slot->draws[slot->part], DkBarrier_Full, flags);
	slot->part_barriers++;
	dev->copied = false;
}

/* What the GPU has finished, asked of the fences oldest first, and given
 * back */
static void dk_retire(gs_device_dk* dev)
{
	while (dev->completed + 1 < dev->serial
		&& dkFenceWait(&dev->slots[(dev->completed + 1) % GS_DK_SLOTS].fence, 0) == DkResult_Success)
		dev->completed++;

	while (dev->retired_count && dev->retired[dev->retired_first].serial <= dev->completed)
	{
		gs_dk_retired* r = &dev->retired[dev->retired_first];
		gs_dk_heap_free(&dev->image_heap, &r->mem);
		dev->free_descriptors[dev->free_descriptor_count++] = (u16)r->descriptor;
		dev->retired_first = (dev->retired_first + 1) % GS_DK_IMAGE_DESCRIPTORS;
		dev->retired_count--;
	}

	gs_dk_stream_retire(&dev->vertex_stream, dev->completed);
	gs_dk_stream_retire(&dev->index_stream, dev->completed);
	gs_dk_stream_retire(&dev->uniform_stream, dev->completed);
	gs_dk_stream_retire(&dev->upload_stream, dev->completed);
}

static void dk_begin_slot(gs_device_dk* dev)
{
	gs_dk_slot* slot = &dev->slots[dev->slot];
	u32 i;
	dkCmdBufClear(slot->uploads);
	for (i = 0; i <= slot->part; i++)
		dkCmdBufClear(slot->draws[i]);
	slot->part = slot->part_barriers = 0;
	slot->chunks_used = 0;
	slot->has_uploads = false;
	dk_add_command_memory(dev, slot->uploads, 0);
	dk_add_command_memory(dev, slot->draws[0], 0);
	dev->open = true;
}

void gs_dk_wait(gs_device_dk* dev, u64 serial)
{
	if (serial >= dev->serial)
		gs_dk_submit(dev);
	while (dev->completed < serial)
	{
		DkFence* fence = &dev->slots[(dev->completed + 1) % GS_DK_SLOTS].fence;
		if (dkFenceWait(fence, 0) != DkResult_Success)
		{
			dev->waits++;
			/* (a queue in error signals nothing more: gone on from, and
			 * the present reopens the device) */
			if (dkFenceWait(fence, -1) != DkResult_Success)
				dev->lost = true;
		}
		dev->completed++;
	}
	dk_retire(dev);
}

void gs_dk_submit(gs_device_dk* dev)
{
	gs_dk_slot* slot = &dev->slots[dev->slot];
	u32 i;
	if (!dev->open)
		return;

	if (slot->has_uploads)
	{
		/* the draws read what was uploaded */
		dkCmdBufBarrier(slot->uploads, DkBarrier_Full, DkInvalidateFlags_Image);
		dkQueueSubmitCommands(dev->queue, dkCmdBufFinishList(slot->uploads));
	}
	/* the fence is the 3D engine's to signal, which does not wait for copies
	 * by itself */
	if (dev->copied)
	{
		dk_full_barrier(dev, DkInvalidateFlags_Image | DkInvalidateFlags_Zcull);
		dev->copy_epoch++;
		dev->epoch++;
	}
	for (i = 0; i <= slot->part; i++)
		dkQueueSubmitCommands(dev->queue, dkCmdBufFinishList(slot->draws[i]));
	/* (the GPU's cache written back: a readback is the CPU's to read, and a
	 * frame another queue's) */
	dkQueueSignalFence(dev->queue, &slot->fence, true);
	dkQueueFlush(dev->queue);
	if (dkQueueIsInErrorState(dev->queue))
		dev->lost = true;
	dev->open = false;
	dev->submissions++;

	gs_dk_stream_submit(&dev->vertex_stream, dev->serial);
	gs_dk_stream_submit(&dev->index_stream, dev->serial);
	gs_dk_stream_submit(&dev->uniform_stream, dev->serial);
	gs_dk_stream_submit(&dev->upload_stream, dev->serial);
	/* The uniforms bound are of a submission that will complete: written
	 * anew for the next draw */
	dev->vs_cb_valid = false;
	dev->ps_cb_valid = false;
	dev->key_valid   = false;

	/* The next slot, once the GPU is done with what it held */
	dev->serial++;
	dev->slot = (u32)(dev->serial % GS_DK_SLOTS);
	if (dev->serial > GS_DK_SLOTS && dev->completed < dev->serial - GS_DK_SLOTS)
		gs_dk_wait(dev, dev->serial - GS_DK_SLOTS);
	else
		dk_retire(dev);
	dk_begin_slot(dev);
}

/* Between passes, and between a draw's parts: a slot low on command
 * memory, or on command buffers for it, is submitted */
static void dk_check_commands(gs_device_dk* dev)
{
	if (dev->slots[dev->slot].chunks_used + DK_COMMAND_CHUNKS_KEPT > GS_DK_COMMAND_CHUNKS
		|| dev->slots[dev->slot].part + 1 >= GS_DK_DRAW_PARTS)
		gs_dk_submit(dev);
}

/* The ring given room by the oldest submission still reading it, or by
 * this one */
static void dk_wait_for_stream(gs_device_dk* dev, const gs_dk_stream* s)
{
	const u64 tail = s->tail;
	gs_dk_submit(dev);
	while (s->tail == tail && s->mark_count)
		gs_dk_wait(dev, s->marks[s->mark_first].serial);
}

u8* gs_dk_reserve(gs_device_dk* dev, gs_dk_stream* s, u32 size, u32 align)
{
	u8* p;
	if (size > s->size)
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: %u bytes do not fit a ring of %u\n", (unsigned)size, (unsigned)s->size);
		return NULL;
	}
	dk_check_commands(dev);
	p = gs_dk_stream_reserve(s, size, align);
	if (p)
		return p;
	dk_retire(dev);
	while (!(p = gs_dk_stream_reserve(s, size, align)))
		dk_wait_for_stream(dev, s);
	return p;
}

/* Room for a pass that writes vertices, indices and uniforms: after this,
 * reserving that much of each neither fails nor submits */
static bool dk_make_sure(gs_device_dk* dev, u32 vertex_bytes, u32 index_bytes, u32 uniform_bytes)
{
	for (;;)
	{
		const u64 serial = dev->serial;
		if ((vertex_bytes && !gs_dk_reserve(dev, &dev->vertex_stream, vertex_bytes, DK_VERTEX_SIZE))
			|| (index_bytes && !gs_dk_reserve(dev, &dev->index_stream, index_bytes, sizeof(u16)))
			|| (uniform_bytes && !gs_dk_reserve(dev, &dev->uniform_stream, uniform_bytes, DK_UNIFORM_BUF_ALIGNMENT)))
			return false;
		/* (one of them may have submitted, after another was sure: again,
		 * until none does) */
		if (serial == dev->serial)
			return true;
	}
}

static u32 dk_uniform_size(u32 size)
{
	return (size + DK_UNIFORM_BUF_ALIGNMENT - 1) & ~(u32)(DK_UNIFORM_BUF_ALIGNMENT - 1);
}

/* Constants into the ring (room made sure of) and bound */
static void dk_bind_constants(gs_device_dk* dev, DkStage stage, u32 binding, const void* data, u32 size)
{
	const u32 room = dk_uniform_size(size);
	u8* p          = gs_dk_stream_reserve(&dev->uniform_stream, room, DK_UNIFORM_BUF_ALIGNMENT);
	memcpy(p, data, size);
	dkCmdBufBindUniformBuffer(dk_draws(dev), stage, binding,
		dev->uniform_stream.gpu + gs_dk_stream_commit(&dev->uniform_stream, room), room);
}

/* ====================================================================
 * Barriers
 * ==================================================================== */

/* What a use of a texture has to wait for: nothing, the draws before it,
 * or a copy too (the copy engine is not ordered with the draws) */
enum
{
	DK_WAIT_NONE = 0,
	DK_WAIT_DRAWS,
	DK_WAIT_ALL
};

static int dk_before_read(const gs_device_dk* dev, const gs_texture_dk* t)
{
	if (!t)
		return DK_WAIT_NONE;
	return t->copied_epoch == dev->copy_epoch ? DK_WAIT_ALL : t->drawn_epoch == dev->epoch ? DK_WAIT_DRAWS : DK_WAIT_NONE;
}

/* (draws into one target are in order among themselves) */
static int dk_before_draw(const gs_device_dk* dev, const gs_texture_dk* t)
{
	if (!t)
		return DK_WAIT_NONE;
	return (t->copied_epoch == dev->copy_epoch || t->source_epoch == dev->copy_epoch) ? DK_WAIT_ALL
		: t->read_epoch == dev->epoch                                      ? DK_WAIT_DRAWS
		                                                                   : DK_WAIT_NONE;
}

/* (copies are in order among themselves, and what a draw did is done for
 * the copy engine after a full barrier only) */
static int dk_before_copy(const gs_device_dk* dev, const gs_texture_dk* t, bool writes)
{
	return t && (t->drawn_whole == dev->copy_epoch || (writes && t->read_whole == dev->copy_epoch)) ? DK_WAIT_ALL
	                                                                                             : DK_WAIT_NONE;
}

static void dk_mark_drawn(const gs_device_dk* dev, gs_texture_dk* t)
{
	t->drawn_epoch = dev->epoch;
	t->drawn_whole = dev->copy_epoch;
}

static void dk_barrier(gs_device_dk* dev, int wait)
{
	if (wait == DK_WAIT_NONE)
		return;
	/* (what the 3D engine keeps of a depth buffer apart from it goes with
	 * a copy, which may have written one) */
	if (wait == DK_WAIT_ALL)
	{
		dk_full_barrier(dev, DkInvalidateFlags_Image | DkInvalidateFlags_Zcull);
		dev->copy_epoch++;
	}
	else
		dkCmdBufBarrier(dk_draws(dev), DkBarrier_Fragments, DkInvalidateFlags_Image);
	dev->epoch++;
}

static int dk_worse(int a, int b)
{
	return a > b ? a : b;
}

DkCmdBuf gs_dk_begin_upload(gs_device_dk* dev, gs_texture_dk* t)
{
	gs_dk_slot* slot = &dev->slots[dev->slot];
	if (t->use_serial != dev->serial)
	{
		/* Ahead of the slot's draws. What earlier submissions draw with it
		 * comes first: one barrier, before the first such upload. (Uploads
		 * are in order among themselves: deko3d has the copy engine finish
		 * each copy before the next.) */
		if (!slot->has_uploads)
			dkCmdBufBarrier(slot->uploads, DkBarrier_Full, 0);
		slot->has_uploads = true;
		t->upload_serial  = dev->serial;
		return slot->uploads;
	}
	dk_barrier(dev, dk_before_copy(dev, t, true));
	t->copied_epoch = dev->copy_epoch;
	dev->copied     = true;
	return dk_draws(dev);
}

DkCmdBuf gs_dk_begin_copy(gs_device_dk* dev, gs_texture_dk* src, gs_texture_dk* dst)
{
	dk_check_commands(dev);
	dk_barrier(dev, dk_worse(dk_before_copy(dev, src, false), dk_before_copy(dev, dst, true)));
	src->use_serial   = dev->serial;
	src->source_epoch = dev->copy_epoch;
	dev->copied       = true;
	if (dst)
	{
		dst->use_serial   = dev->serial;
		dst->copied_epoch = dev->copy_epoch;
	}
	return dk_draws(dev);
}

/* ====================================================================
 * Images
 * ==================================================================== */

bool gs_dk_image_create(gs_device_dk* dev, gs_texture_dk* t, const DkImageLayoutMaker* maker,
	const DkImageSwizzle swizzle[4])
{
	DkImageLayout layout;
	DkImageDescriptor descriptor;
	DkImageView view;
	u64 size;
	u32 align;

	dkImageLayoutInitialize(&layout, maker);
	size  = dkImageLayoutGetSize(&layout);
	align = dkImageLayoutGetAlignment(&layout);
	if (size > dev->image_heap.blocks[0].size)
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: a %dx%d image is larger than a memory block\n", t->base.m_size.x,
			t->base.m_size.y);
		return false;
	}
	/* (whole pieces of what images are aligned to: the spans between them
	 * stay usable) */
	size = (size + align - 1) & ~(u64)(align - 1);

	while (!dev->free_descriptor_count || !gs_dk_heap_alloc(&dev->image_heap, (u32)size, align, &t->mem))
	{
		/* What the GPU was still using comes back; with nothing more to
		 * come, the caller empties its pool (gs_tex_pool_fetch) */
		if (!dev->retired_count)
			return false;
		gs_dk_wait(dev, dev->retired[dev->retired_first].serial);
	}
	t->descriptor = dev->free_descriptors[--dev->free_descriptor_count];
	dkImageInitialize(&t->image, &layout, dev->image_heap.blocks[t->mem.block].mem, t->mem.offset);

	/* The descriptor is read by what is submitted from now on: a
	 * submission starts by dropping the ones the GPU has cached */
	dkImageViewDefaults(&view, &t->image);
	memcpy(view.swizzle, swizzle, sizeof(view.swizzle));
	dkImageDescriptorInitialize(&descriptor, &view, false, false);
	memcpy((u8*)dkMemBlockGetCpuAddr(dev->host.mem) + dev->image_descriptors + t->descriptor * sizeof(descriptor),
		&descriptor, sizeof(descriptor));
	return true;
}

void gs_dk_image_release(gs_device_dk* dev, gs_texture_dk* t)
{
	const u64 serial = t->use_serial > t->upload_serial ? t->use_serial : t->upload_serial;
	gs_dk_retired* r;
	if (dev->bound.rt == t || dev->bound.ds == t)
		dev->bound.targets_valid = false;
	if (serial <= dev->completed)
	{
		gs_dk_heap_free(&dev->image_heap, &t->mem);
		dev->free_descriptors[dev->free_descriptor_count++] = (u16)t->descriptor;
		return;
	}
	/* (never full: each entry has a descriptor, and there are as many of
	 * the one as of the other) */
	r = &dev->retired[(dev->retired_first + dev->retired_count) % GS_DK_IMAGE_DESCRIPTORS];
	r->mem        = t->mem;
	r->descriptor = t->descriptor;
	/* in order of serial, as they are given back: one let go of now is
	 * kept as long as any before it */
	r->serial = serial;
	if (dev->retired_count)
	{
		const gs_dk_retired* last =
			&dev->retired[(dev->retired_first + dev->retired_count - 1) % GS_DK_IMAGE_DESCRIPTORS];
		if (last->serial > serial)
			r->serial = last->serial;
	}
	dev->retired_count++;
}

bool gs_dk_download_alloc(gs_device_dk* dev, u32 size, gs_dk_alloc* a, u8** cpu, DkGpuAddr* gpu)
{
	const gs_dk_block* b;
	if (!gs_dk_heap_alloc(&dev->download_heap, (size + 0xFFF) & ~0xFFFu, 0x1000, a))
		return false;
	b    = &dev->download_heap.blocks[a->block];
	*cpu = (u8*)dkMemBlockGetCpuAddr(b->mem) + a->offset;
	*gpu = dkMemBlockGetGpuAddr(b->mem) + a->offset;
	return true;
}

/* ====================================================================
 * State
 * ==================================================================== */

static void dk_set_shaders(gs_device_dk* dev, u32 vs, u32 ps)
{
	const DkShader* shaders[2];
	if (dev->bound.vs == vs && dev->bound.ps == ps)
		return;
	dev->bound.vs = vs;
	dev->bound.ps = ps;
	shaders[0]    = &dev->shaders[vs];
	shaders[1]    = &dev->shaders[GS_DK_VS_COUNT + ps];
	dkCmdBufBindShaders(dk_draws(dev), DkStageFlag_GraphicsMask, shaders, 2);
}

static void dk_set_scissor(gs_device_dk* dev, const gs_recti* r)
{
	DkScissor s;
	if (!memcmp(&dev->bound.scissor, r, sizeof(*r)))
		return;
	dev->bound.scissor = *r;
	s.x      = (u32)(r->x > 0 ? r->x : 0);
	s.y      = (u32)(r->y > 0 ? r->y : 0);
	s.width  = r->z > (int)s.x ? (u32)r->z - s.x : 0;
	s.height = r->w > (int)s.y ? (u32)r->w - s.y : 0;
	dkCmdBufSetScissors(dk_draws(dev), 0, &s, 1);
}

static void dk_set_viewport(gs_device_dk* dev, int w, int h)
{
	DkViewport v;
	if (dev->bound.viewport_w == (u32)w && dev->bound.viewport_h == (u32)h)
		return;
	dev->bound.viewport_w = (u32)w;
	dev->bound.viewport_h = (u32)h;
	v.x      = 0.0f;
	v.y      = 0.0f;
	v.width  = (float)w;
	v.height = (float)h;
	v.near   = 0.0f;
	v.far    = 1.0f;
	dkCmdBufSetViewports(dk_draws(dev), 0, &v, 1);
}

/* A texture and a sampler (by its key) at binding i */
static void dk_set_texture(gs_device_dk* dev, u32 i, const gs_texture_dk* t, u32 sampler)
{
	const DkResHandle handle = dkMakeTextureHandle(t->descriptor, sampler);
	if (dev->bound.textures[i] == handle)
		return;
	dev->bound.textures[i] = handle;
	dkCmdBufBindTexture(dk_draws(dev), DkStage_Fragment, i, handle);
}

static void dk_set_color_mask(gs_device_dk* dev, u32 wrgba)
{
	DkColorWriteState s;
	s.masks = wrgba & 0xF;
	if (dev->bound.state_valid && dev->bound.write.masks == s.masks)
		return;
	dev->bound.write = s;
	dkCmdBufBindColorWriteState(dk_draws(dev), &s);
}

static void dk_set_blend_enable(gs_device_dk* dev, bool enable)
{
	DkColorState s;
	dkColorStateDefaults(&s);
	dkColorStateSetBlendEnable(&s, 0, enable);
	if (dev->bound.state_valid && dev->bound.color.blendEnableMask == s.blendEnableMask)
		return;
	dev->bound.color = s;
	dkCmdBufBindColorState(dk_draws(dev), &s);
}

#ifndef __SWITCH2__
/* deko3d (0.5.0 and before) gives the GPU the colour's destination factor
 * for the alpha as well (dkCmdBufBindBlendStates, gpu_3d_state.cpp). Where
 * they differ the register is written again: the 3D engine's
 * IndependentBlend[0].FuncAlphaDst. A deko3d that has it right is given what
 * it wrote already. */
static void dk_fix_alpha_factor(DkCmdBuf cmd, const DkBlendState* s)
{
	const uint32_t factor = (uint32_t)s->dstAlphaBlendFactor;
	uint32_t words[2];
	if (s->dstAlphaBlendFactor == s->dstColorBlendFactor)
		return;
	words[0] = (1u << 29) | (1u << 16) | 0x786u;
	words[1] = (factor & 0x1fu) | ((factor & 0x20u) ? 0xc000u : 0u);
	dkCmdBufReplayCmds(cmd, words, 2);
}
#endif

static void dk_set_blend_state(gs_device_dk* dev, const DkBlendState* s)
{
	dk_set_blend_enable(dev, true);
	if (dev->bound.blend_valid && !memcmp(&dev->bound.blend, s, sizeof(*s)))
		return;
	dev->bound.blend       = *s;
	dev->bound.blend_valid = true;
	dkCmdBufBindBlendState(dk_draws(dev), 0, s);
#ifndef __SWITCH2__
	dk_fix_alpha_factor(dk_draws(dev), s);
#endif
}

/* The utility passes' blend: over, the target's alpha replaced */
static void dk_set_blend_over(gs_device_dk* dev)
{
	DkBlendState s;
	memset(&s, 0, sizeof(s));
	dkBlendStateDefaults(&s);
	dk_set_blend_state(dev, &s);
}

/* (GS_HW_BLEND_*, in its order) */
static DkBlendFactor dk_blend_factor(u32 factor)
{
	static const u8 factors[16] = {DkBlendFactor_SrcColor, DkBlendFactor_InvSrcColor, DkBlendFactor_DstColor,
		DkBlendFactor_InvDstColor, DkBlendFactor_Src1Color, DkBlendFactor_InvSrc1Color, DkBlendFactor_SrcAlpha,
		DkBlendFactor_InvSrcAlpha, DkBlendFactor_DstAlpha, DkBlendFactor_InvDstAlpha, DkBlendFactor_Src1Alpha,
		DkBlendFactor_InvSrc1Alpha, DkBlendFactor_ConstColor, DkBlendFactor_InvConstColor, DkBlendFactor_One,
		DkBlendFactor_Zero};
	return (DkBlendFactor)factors[factor & 15];
}

/* (gs_hw_blend_state::IsEffective: a blend that is the source's own colour
 * and alpha, or is masked, is none) */
static bool dk_blend_is_effective(const gs_hw_blend_state* b, gs_hw_color_mask colormask)
{
	return b->enable
		&& (((colormask.key & 7u) && (b->src_factor != GS_HW_BLEND_CONST_ONE || b->dst_factor != GS_HW_BLEND_CONST_ZERO))
			|| ((colormask.key & 8u)
				&& (b->src_factor_alpha != GS_HW_BLEND_CONST_ONE || b->dst_factor_alpha != GS_HW_BLEND_CONST_ZERO)));
}

/* The draw's blend if judged (its first pass's) does anything */
static void dk_set_hw_blend(gs_device_dk* dev, const gs_hw_blend_state* judged, gs_hw_color_mask colormask,
	const gs_hw_blend_state* b)
{
	DkBlendState s;
	if (!dk_blend_is_effective(judged, colormask) || !b->enable)
	{
		dk_set_blend_enable(dev, false);
		return;
	}
	if (b->constant_enable && dev->bound.blend_constant != b->constant)
	{
		const float c = (float)b->constant / 128.0f;
		dev->bound.blend_constant = b->constant;
		dkCmdBufSetBlendConst(dk_draws(dev), c, c, c, c);
	}
	memset(&s, 0, sizeof(s));
	dkBlendStateSetOps(&s,
		b->op == GS_HW_BLEND_OP_SUBTRACT       ? DkBlendOp_Sub
		: b->op == GS_HW_BLEND_OP_REV_SUBTRACT ? DkBlendOp_RevSub
		                                       : DkBlendOp_Add,
		DkBlendOp_Add);
	dkBlendStateSetFactors(&s, dk_blend_factor(b->src_factor), dk_blend_factor(b->dst_factor),
		dk_blend_factor(b->src_factor_alpha), dk_blend_factor(b->dst_factor_alpha));
	dk_set_blend_state(dev, &s);
}

/* The stencil is one bit, whichever face it is */
static void dk_set_stencil(DkDepthStencilState* s, DkCompareOp compare, DkStencilOp pass)
{
	s->stencilTestEnable       = 1;
	s->stencilFrontFailOp      = DkStencilOp_Keep;
	s->stencilFrontDepthFailOp = DkStencilOp_Keep;
	s->stencilFrontPassOp      = pass;
	s->stencilFrontCompareOp   = compare;
	s->stencilBackFailOp       = DkStencilOp_Keep;
	s->stencilBackDepthFailOp  = DkStencilOp_Keep;
	s->stencilBackPassOp       = pass;
	s->stencilBackCompareOp    = compare;
}

static void dk_no_depth(DkDepthStencilState* s)
{
	memset(s, 0, sizeof(*s));
	dkDepthStencilStateDefaults(s);
	s->depthTestEnable  = 0;
	s->depthWriteEnable = 0;
	s->depthCompareOp   = DkCompareOp_Always;
}

static void dk_set_depth_state(gs_device_dk* dev, const DkDepthStencilState* s)
{
	if (dev->bound.state_valid && !memcmp(&dev->bound.depth, s, sizeof(*s)))
		return;
	dev->bound.depth = *s;
	dkCmdBufBindDepthStencilState(dk_draws(dev), s);
}

/* A draw's depth and destination alpha tests */
static void dk_set_depth_selector(gs_device_dk* dev, gs_hw_depth_selector sel)
{
	static const u8 ztst[4] = {DkCompareOp_Never, DkCompareOp_Always, DkCompareOp_Gequal, DkCompareOp_Greater};
	DkDepthStencilState s;
	dk_no_depth(&s);
	if (sel.date)
		dk_set_stencil(&s, DkCompareOp_Equal, sel.date_one ? DkStencilOp_Zero : DkStencilOp_Keep);
	if (sel.ztst != ZTST_ALWAYS || sel.zwe)
	{
		s.depthTestEnable  = 1;
		s.depthWriteEnable = sel.zwe;
		s.depthCompareOp   = (DkCompareOp)ztst[sel.ztst];
	}
	dk_set_depth_state(dev, &s);
}

/* ====================================================================
 * Targets and clears
 * ==================================================================== */

/* Whether t is to be cleared before it is used: as it was asked, or, new
 * and asked for with no care for what is in it, to zero. A target may be
 * shown or sampled past what was drawn into it. Where a driver makes each
 * image it has nothing in it; here the memory was other images'. */
static bool dk_needs_clear(gs_texture_dk* t)
{
	if (t->base.m_state == GS_TEXSTATE_INVALIDATED && t->unwritten)
	{
		t->base.m_state             = GS_TEXSTATE_CLEARED;
		t->base.m_clear_value.color = 0; /* (0.0f as a depth) */
	}
	t->unwritten = false;
	return t->base.m_state == GS_TEXSTATE_CLEARED;
}

/* rt and ds (either may be NULL) bound, the barriers they need before
 * recorded with more, and their clears done; then the scissor (all of
 * them without one) */
static void dk_set_targets(gs_device_dk* dev, gs_texture_dk* rt, gs_texture_dk* ds, const gs_recti* scissor, int more)
{
	const gs_texture* t = rt ? &rt->base : &ds->base;
	gs_recti whole;
	dev->targets_fresh = true;
	dk_barrier(dev, dk_worse(more, dk_worse(dk_before_draw(dev, rt), dk_before_draw(dev, ds))));

	if (!dev->bound.targets_valid || dev->bound.rt != rt || dev->bound.ds != ds)
	{
		DkImageView color_view, depth_view;
		const DkImageView* color = &color_view;
		if (rt)
			dkImageViewDefaults(&color_view, &rt->image);
		if (ds)
			dkImageViewDefaults(&depth_view, &ds->image);
		dkCmdBufBindRenderTargets(dk_draws(dev), &color, rt ? 1 : 0, ds ? &depth_view : NULL);
		dev->bound.rt            = rt;
		dev->bound.ds            = ds;
		dev->bound.targets_valid = true;
	}
	if (rt)
	{
		rt->use_serial = dev->serial;
		dk_mark_drawn(dev, rt);
	}
	if (ds)
	{
		ds->use_serial = dev->serial;
		dk_mark_drawn(dev, ds);
	}

	whole.x = 0;
	whole.y = 0;
	whole.z = t->m_size.x;
	whole.w = t->m_size.y;
	/* (a clear keeps to the scissor) */
	if (rt && rt->base.m_state != GS_TEXSTATE_DIRTY)
	{
		if (dk_needs_clear(rt))
		{
			const u32 c = rt->base.m_clear_value.color;
			float unorm[4];
			int i;
			for (i = 0; i < 4; i++)
				unorm[i] = (float)((c >> (i * 8)) & 0xFFu) * (1.0f / 255.0f);
			dk_set_scissor(dev, &whole);
			dkCmdBufClearColor(dk_draws(dev), 0, DkColorMask_RGBA, unorm);
			dev->targets_fresh = false;
		}
		rt->base.m_state = GS_TEXSTATE_DIRTY;
	}
	if (ds && ds->base.m_state != GS_TEXSTATE_DIRTY)
	{
		if (dk_needs_clear(ds))
		{
			dk_set_scissor(dev, &whole);
			dkCmdBufClearDepthStencil(dk_draws(dev), true, ds->base.m_clear_value.depth, 0, 0);
			dev->targets_fresh = false;
		}
		ds->base.m_state = GS_TEXSTATE_DIRTY;
	}

	dk_set_viewport(dev, whole.z, whole.w);
	dk_set_scissor(dev, scissor ? scissor : &whole);
}

void gs_dk_commit_clear(gs_device_dk* dev, gs_texture_dk* t)
{
	if (t->base.m_state != GS_TEXSTATE_DIRTY && t->base.m_type != GS_TEXTYPE_TEXTURE && dk_needs_clear(t))
	{
		const bool depth = t->base.m_type == GS_TEXTYPE_DEPTH_STENCIL;
		dk_set_targets(dev, depth ? NULL : t, depth ? t : NULL, NULL, DK_WAIT_NONE);
	}
	t->base.m_state = GS_TEXSTATE_DIRTY;
}

/* t read by the draws recorded from now on (its barrier recorded) */
static void dk_mark_read(gs_device_dk* dev, gs_texture_dk* t)
{
	t->use_serial = dev->serial;
	t->read_epoch = dev->epoch;
	t->read_whole = dev->copy_epoch;
}

/* ====================================================================
 * The utility passes
 * ==================================================================== */

/* A pass's constants, as its uniforms lie in cb_util (dk_glsl.h) */
typedef struct gs_dk_clut_constants
{
	u32 offset[3];
	float scale;
	float sample_at;
	u32 pad[3];
} gs_dk_clut_constants;

typedef struct gs_dk_index_constants
{
	u32 sbw, dbw;
	float scale;
	u32 page_offset;
} gs_dk_index_constants;

typedef struct gs_dk_downsample_constants
{
	s32 clamp_min[2];
	s32 factor;
	float weight;
} gs_dk_downsample_constants;

typedef struct gs_dk_pass
{
	u32 ps;
	u32 color_mask;
	bool blend;
	bool linear;
	const void* constants;
	u32 constants_size;
} gs_dk_pass;

static const gs_rectf s_dk_no_rect = {0.0f, 0.0f, 0.0f, 0.0f};

/* The quad of dst in a target of w by h, sampling src. Rows go down the
 * target as its memory does: row 0, at the bottom of clip space, is a
 * texture's first on both consoles (dk_set_up_queue). */
static void dk_quad(gs_dk_vertex_pt1 v[4], const gs_rectf* src, const gs_rectf* dst, float w, float h)
{
	const float left   = dst->x * 2 / w - 1.0f;
	const float right  = dst->z * 2 / w - 1.0f;
	const float top    = -1.0f + dst->y * 2 / h;
	const float bottom = -1.0f + dst->w * 2 / h;
	int i;
	memset(v, 0, 4 * sizeof(*v));
	for (i = 0; i < 4; i++)
	{
		v[i].p[0] = (i & 1) ? right : left;
		v[i].p[1] = (i & 2) ? bottom : top;
		v[i].t[0] = (i & 1) ? src->z : src->x;
		v[i].t[1] = (i & 2) ? src->w : src->y;
	}
}

/* sTex drawn over dRect of dTex by a pass */
static void dk_stretch(gs_device_dk* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, const gs_dk_pass* pass)
{
	const bool depth = dTex->m_type == GS_TEXTYPE_DEPTH_STENCIL;
	gs_texture_dk* s = DKT(sTex);
	DkDepthStencilState ds;
	u32 first;
	u8* vertices;

	if (!dk_make_sure(dev, 4 * DK_VERTEX_SIZE, 0, pass->constants_size ? dk_uniform_size(pass->constants_size) : 0))
		return;
	gs_dk_commit_clear(dev, s);
	dk_set_targets(dev, depth ? NULL : DKT(dTex), depth ? DKT(dTex) : NULL, NULL, dk_before_read(dev, s));
	dk_mark_read(dev, s);

	dk_set_shaders(dev, GS_DK_VS_CONVERT, pass->ps);
	dk_no_depth(&ds);
	if (depth)
	{
		ds.depthTestEnable  = 1;
		ds.depthWriteEnable = 1;
	}
	dk_set_depth_state(dev, &ds);
	if (pass->blend)
		dk_set_blend_over(dev);
	else
		dk_set_blend_enable(dev, false);
	dk_set_color_mask(dev, pass->color_mask);
	dk_set_texture(dev, 0, s, pass->linear ? 4 : 0);
	if (pass->constants_size)
		dk_bind_constants(dev, DkStage_Fragment, GS_DK_UTIL_CB, pass->constants, pass->constants_size);

	vertices = gs_dk_stream_reserve(&dev->vertex_stream, 4 * DK_VERTEX_SIZE, DK_VERTEX_SIZE);
	dk_quad((gs_dk_vertex_pt1*)vertices, sRect, dRect, (float)dTex->m_size.x, (float)dTex->m_size.y);
	first = gs_dk_stream_commit(&dev->vertex_stream, 4 * DK_VERTEX_SIZE) / DK_VERTEX_SIZE;
	dkCmdBufDraw(dk_draws(dev), DkPrimitive_TriangleStrip, 4, 1, first, 0);
}

static void dk_convert(gs_device_dk* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, u32 ps, bool linear, const void* constants, u32 constants_size)
{
	gs_dk_pass pass;
	pass.ps             = ps;
	pass.color_mask     = 0xF;
	pass.blend          = false;
	pass.linear         = linear;
	pass.constants      = constants;
	pass.constants_size = constants_size;
	dk_stretch(dev, sTex, sRect, dTex, dRect, &pass);
}

static void dk_dev_stretch_rect(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, int shader, bool linear)
{
	gs_dk_pass pass;
	pass.ps             = GS_DK_PS_CONVERT + (u32)shader;
	pass.color_mask     = gs_shader_convert_write_mask(shader) & 0xF;
	pass.blend          = false;
	pass.linear         = linear;
	pass.constants      = NULL;
	pass.constants_size = 0;
	dk_stretch(DKD(d), sTex, sRect, dTex, dRect, &pass);
}

static void dk_dev_stretch_rect_mask(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, bool red, bool green, bool blue, bool alpha, int shader)
{
	gs_dk_pass pass;
	pass.ps             = GS_DK_PS_CONVERT + (u32)shader;
	pass.color_mask     = (red ? 1u : 0u) | (green ? 2u : 0u) | (blue ? 4u : 0u) | (alpha ? 8u : 0u);
	pass.blend          = false;
	pass.linear         = false;
	pass.constants      = NULL;
	pass.constants_size = 0;
	dk_stretch(DKD(d), sTex, sRect, dTex, dRect, &pass);
}

static void dk_dev_update_clut_texture(gs_device* d, gs_texture* sTex, float sScale, float sSample, u32 offsetX,
	u32 offsetY, gs_texture* dTex, u32 dOffset, u32 dSize)
{
	gs_dk_clut_constants cb;
	gs_rectf dRect;
	memset(&cb, 0, sizeof(cb));
	cb.offset[0] = offsetX;
	cb.offset[1] = offsetY;
	cb.offset[2] = dOffset;
	cb.scale     = sScale;
	cb.sample_at = sSample;
	dRect.x      = 0.0f;
	dRect.y      = 0.0f;
	dRect.z      = (float)dSize;
	dRect.w      = 1.0f;
	dk_convert(DKD(d), sTex, &s_dk_no_rect, dTex, &dRect,
		GS_DK_PS_CONVERT + (dSize == 16 ? GS_SHADER_CONVERT_CLUT_4 : GS_SHADER_CONVERT_CLUT_8), true, &cb, sizeof(cb));
}

static void dk_dev_convert_to_indexed_texture(gs_device* d, gs_texture* sTex, float sScale, u32 offsetX, u32 offsetY,
	u32 SBW, u32 SPSM, gs_texture* dTex, u32 DBW, u32 DPSM)
{
	gs_dk_index_constants cb;
	gs_rectf dRect;
	(void)SPSM;
	(void)DPSM;
	cb.sbw         = SBW;
	cb.dbw         = DBW;
	cb.scale       = sScale;
	cb.page_offset = gs_indexed_conversion_page_offset(offsetX, offsetY, SBW);
	dRect.x        = 0.0f;
	dRect.y        = 0.0f;
	dRect.z        = (float)dTex->m_size.x;
	dRect.w        = (float)dTex->m_size.y;
	dk_convert(DKD(d), sTex, &s_dk_no_rect, dTex, &dRect, GS_DK_PS_CONVERT + GS_SHADER_CONVERT_RGBA_TO_8I, false, &cb,
		sizeof(cb));
}

static void dk_dev_filtered_downsample_texture(gs_device* d, gs_texture* sTex, gs_texture* dTex, u32 factor,
	const gs_point* clamp_min, const gs_rectf* dRect)
{
	gs_dk_downsample_constants cb;
	cb.clamp_min[0] = clamp_min->x;
	cb.clamp_min[1] = clamp_min->y;
	cb.factor       = (s32)factor;
	cb.weight       = (float)(factor * factor);
	dk_convert(DKD(d), sTex, &s_dk_no_rect, dTex, dRect, GS_DK_PS_CONVERT + GS_SHADER_CONVERT_DOWNSAMPLE_COPY, false,
		&cb, sizeof(cb));
}

static void dk_dev_move_texels(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_rectf* dRect,
	const MoveTexelsConstants* cb)
{
	dk_convert(DKD(d), sTex, &s_dk_no_rect, dTex, dRect, GS_DK_PS_CONVERT + GS_SHADER_CONVERT_MOVE_TEXELS, false, cb,
		sizeof(*cb));
}

static void dk_vr_range(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_rectf* dRect,
	const gs_vr_range_constants* cb)
{
	dk_convert(DKD(d), sTex, &s_dk_no_rect, dTex, dRect, GS_DK_PS_VR, false, cb, sizeof(*cb));
}

static void dk_vr_eye(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_rectf* dRect,
	const gs_vr_eye_constants* cb)
{
	static const gs_rectf unit = {0.0f, 0.0f, 1.0f, 1.0f};
	dk_convert(DKD(d), sTex, &unit, dTex, dRect, GS_DK_PS_VR + 1, true, cb, sizeof(*cb));
}

static const struct gs_vr_ops s_dk_vr_ops = {dk_vr_range, dk_vr_eye};

/* A run of rects of one source, sampler and mask: one indexed draw, the
 * quads joined by triangles of no area */
static void dk_do_multi_stretch_rects(gs_device_dk* dev, const gs_multi_stretch_rect* rects, u32 count,
	gs_texture* dTex, int shader)
{
	const bool depth = dTex->m_type == GS_TEXTYPE_DEPTH_STENCIL;
	gs_texture_dk* s = DKT(rects[0].src);
	DkDepthStencilState ds;
	gs_dk_vertex_pt1* v;
	u16* idx;
	u32 first_vertex, first_index, indices = 0;
	u32 i;

	if (!dk_make_sure(dev, count * 4 * DK_VERTEX_SIZE, count * 6 * (u32)sizeof(u16), 0))
		return;
	gs_dk_commit_clear(dev, s);
	dk_set_targets(dev, depth ? NULL : DKT(dTex), depth ? DKT(dTex) : NULL, NULL, dk_before_read(dev, s));
	dk_mark_read(dev, s);
	dk_set_shaders(dev, GS_DK_VS_CONVERT, GS_DK_PS_CONVERT + (u32)shader);
	dk_no_depth(&ds);
	if (gs_shader_convert_has_depth_output(shader))
	{
		ds.depthTestEnable  = 1;
		ds.depthWriteEnable = 1;
	}
	dk_set_depth_state(dev, &ds);
	dk_set_blend_enable(dev, false);
	dk_set_color_mask(dev, rects[0].wmask.wrgba);
	dk_set_texture(dev, 0, s, rects[0].linear ? 4 : 0);

	v   = (gs_dk_vertex_pt1*)gs_dk_stream_reserve(&dev->vertex_stream, count * 4 * DK_VERTEX_SIZE, DK_VERTEX_SIZE);
	idx = (u16*)gs_dk_stream_reserve(&dev->index_stream, count * 6 * (u32)sizeof(u16), sizeof(u16));
	for (i = 0; i < count; i++)
	{
		const u16 at = (u16)(i * 4);
		dk_quad(v + i * 4, &rects[i].src_rect, &rects[i].dst_rect, (float)dTex->m_size.x, (float)dTex->m_size.y);
		if (i > 0)
			idx[indices++] = at;
		idx[indices++] = at;
		idx[indices++] = (u16)(at + 1);
		idx[indices++] = (u16)(at + 2);
		idx[indices++] = (u16)(at + 3);
		if (i + 1 < count)
			idx[indices++] = (u16)(at + 3);
	}
	first_vertex = gs_dk_stream_commit(&dev->vertex_stream, count * 4 * DK_VERTEX_SIZE) / DK_VERTEX_SIZE;
	first_index  = gs_dk_stream_commit(&dev->index_stream, indices * (u32)sizeof(u16)) / (u32)sizeof(u16);
	dkCmdBufDrawIndexed(dk_draws(dev), DkPrimitive_TriangleStrip, indices, 1, first_index, (int32_t)first_vertex, 0);
}

static void dk_dev_draw_multi_stretch_rects(gs_device* d, const gs_multi_stretch_rect* rects, u32 num_rects,
	gs_texture* dTex, int shader)
{
	/* (16-bit indices, four a rect) */
	const u32 most = 0x10000 / 4;
	u32 first      = 0;
	while (first < num_rects)
	{
		u32 n = 1;
		while (first + n < num_rects && n < most && rects[first + n].src == rects[first].src
			&& rects[first + n].linear == rects[first].linear
			&& rects[first + n].wmask.wrgba == rects[first].wmask.wrgba)
			n++;
		dk_do_multi_stretch_rects(DKD(d), rects + first, n, dTex, shader);
		first += n;
	}
}

static void dk_dev_copy_rect(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_recti* r, u32 destX, u32 destY)
{
	gs_device_dk* dev = DKD(d);
	DkImageView src, dst;
	DkImageRect from, to;
	if (r->z <= r->x || r->w <= r->y)
		return;
	gs_dk_commit_clear(dev, DKT(sTex));
	if (destX == 0 && destY == 0 && r->z - r->x == dTex->m_size.x && r->w - r->y == dTex->m_size.y)
		dTex->m_state = GS_TEXSTATE_DIRTY; /* all of it written over */
	else
		gs_dk_commit_clear(dev, DKT(dTex));

	dkImageViewDefaults(&src, &DKT(sTex)->image);
	dkImageViewDefaults(&dst, &DKT(dTex)->image);
	from.x      = (u32)r->x;
	from.y      = (u32)r->y;
	from.z      = 0;
	from.width  = (u32)(r->z - r->x);
	from.height = (u32)(r->w - r->y);
	from.depth  = 1;
	to          = from;
	to.x        = destX;
	to.y        = destY;
	dkCmdBufCopyImage(gs_dk_begin_copy(dev, DKT(sTex), DKT(dTex)), &src, &from, &dst, &to, 0);
}

static void dk_set_clear_color(gs_texture* t, u32 c)
{
	t->m_state             = GS_TEXSTATE_CLEARED;
	t->m_clear_value.color = c;
}

static void dk_dev_do_merge(gs_device* d, gs_texture* sTex[3], gs_rectf* sRect, gs_texture* dTex, gs_rectf* dRect,
	const GSRegPMODE* PMODE, const GSRegEXTBUF* EXTBUF, u32 c, bool linear)
{
	static const gs_rectf full_r = {0.0f, 0.0f, 1.0f, 1.0f};
	gs_device_dk* dev            = DKD(d);
	const bool feedback_write_2  = PMODE->EN2 && sTex[2] != NULL && EXTBUF->FBIN == 1;
	const bool feedback_write_1  = PMODE->EN1 && sTex[2] != NULL && EXTBUF->FBIN == 0;
	const bool feedback_write_2_but_blend_bg = feedback_write_2 && PMODE->SLBG == 1;
	s32 yuv[4];

	yuv[0] = (s32)EXTBUF->EMODA;
	yuv[1] = (s32)EXTBUF->EMODC;
	yuv[2] = yuv[3] = 0;

	/* The two circuits (sTex[0] over sTex[1]) onto the background colour,
	 * and what the feedback write takes into sTex[2] */
	dk_set_clear_color(dTex, c);

	if (sTex[1] && (PMODE->SLBG == 0 || feedback_write_2_but_blend_bg))
		dk_dev_stretch_rect(d, sTex[1], &sRect[1], dTex, PMODE->SLBG ? &dRect[2] : &dRect[1], GS_SHADER_CONVERT_COPY,
			linear);

	if (feedback_write_2)
		dk_convert(dev, dTex, &full_r, sTex[2], &dRect[2], GS_DK_PS_CONVERT + GS_SHADER_CONVERT_YUV, linear, yuv,
			sizeof(yuv));

	/* The background again, for the merge itself */
	if (feedback_write_2_but_blend_bg)
		dk_set_clear_color(dTex, c);

	if (sTex[0])
	{
		/* by a constant alpha, or twice the circuit's own */
		gs_dk_pass pass;
		float bg[4];
		int i;
		for (i = 0; i < 4; i++)
			bg[i] = (float)((c >> (i * 8)) & 0xFFu) * (1.0f / 255.0f);
		pass.ps             = GS_DK_PS_MERGE + (PMODE->MMOD == 1 ? 1 : 0);
		pass.color_mask     = 0xF;
		pass.blend          = true;
		pass.linear         = linear;
		pass.constants      = PMODE->MMOD == 1 ? bg : NULL;
		pass.constants_size = PMODE->MMOD == 1 ? sizeof(bg) : 0;
		dk_stretch(dev, sTex[0], &sRect[0], dTex, &dRect[0], &pass);
	}

	if (feedback_write_1)
		dk_convert(dev, dTex, &full_r, sTex[2], &dRect[2], GS_DK_PS_CONVERT + GS_SHADER_CONVERT_YUV, linear, yuv,
			sizeof(yuv));
}

static void dk_dev_do_interlace(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, int shader, bool linear, const gs_rectf* zrh)
{
	dk_convert(DKD(d), sTex, sRect, dTex, dRect, GS_DK_PS_INTERLACE + (u32)shader, linear, zrh, sizeof(*zrh));
}

/* ====================================================================
 * The HW draw
 * ==================================================================== */

/* The rect of r over a target of w by h, as floats: [0, 1] */
static void dk_norm_rect(gs_rectf* out, const gs_recti* r, int w, int h)
{
	out->x = (float)r->x / (float)w;
	out->y = (float)r->y / (float)h;
	out->z = (float)r->z / (float)w;
	out->w = (float)r->w / (float)h;
}

static void dk_float_rect(gs_rectf* out, const gs_recti* r)
{
	out->x = (float)r->x;
	out->y = (float)r->y;
	out->z = (float)r->z;
	out->w = (float)r->w;
}

/* The colour clip target resolved over area into rt, and done with */
static void dk_colclip_resolve(gs_device_dk* dev, gs_texture* hdr_rt, gs_texture* rt, const gs_recti* area)
{
	gs_rectf dRect, sRect;
	dk_float_rect(&dRect, area);
	dk_norm_rect(&sRect, area, rt->m_size.x, rt->m_size.y);
	dk_dev_stretch_rect(&dev->base, hdr_rt, &sRect, rt, &dRect, GS_SHADER_CONVERT_COLCLIP_RESOLVE, false);
	gs_device_recycle(&dev->base, hdr_rt);
	dev->base.m_colclip_rt = NULL;
}

/* The stencil set where the target's alpha passes, over the draw's area */
static void dk_setup_date(gs_device_dk* dev, gs_texture* rt, gs_texture* ds, const gs_recti* area,
	const gs_recti* scissor, int datm)
{
	gs_rectf src, dst;
	DkDepthStencilState s;
	u8* vertices;
	u32 first;
	if (!dk_make_sure(dev, 4 * DK_VERTEX_SIZE, 0, 0))
		return;
	gs_dk_commit_clear(dev, DKT(rt));
	dk_set_targets(dev, NULL, DKT(ds), scissor, dk_before_read(dev, DKT(rt)));
	dk_mark_read(dev, DKT(rt));
	dkCmdBufClearDepthStencil(dk_draws(dev), false, 0.0f, 0xFF, 0);

	dk_set_shaders(dev, GS_DK_VS_CONVERT, GS_DK_PS_CONVERT + (u32)gs_set_datm_shader(datm));
	dk_no_depth(&s);
	dk_set_stencil(&s, DkCompareOp_Always, DkStencilOp_Replace);
	dk_set_depth_state(dev, &s);
	dk_set_blend_enable(dev, false);
	dk_set_color_mask(dev, 0xF);
	dk_set_texture(dev, 0, DKT(rt), 0);

	dk_norm_rect(&src, area, ds->m_size.x, ds->m_size.y);
	dk_float_rect(&dst, area);
	vertices = gs_dk_stream_reserve(&dev->vertex_stream, 4 * DK_VERTEX_SIZE, DK_VERTEX_SIZE);
	dk_quad((gs_dk_vertex_pt1*)vertices, &src, &dst, (float)ds->m_size.x, (float)ds->m_size.y);
	first = gs_dk_stream_commit(&dev->vertex_stream, 4 * DK_VERTEX_SIZE) / DK_VERTEX_SIZE;
	dkCmdBufDraw(dk_draws(dev), DkPrimitive_TriangleStrip, 4, 1, first, 0);
}

/* The primitive ID test's image: every primitive let through where the
 * target's alpha passes, none where it does not */
static gs_texture* dk_init_primid(gs_device_dk* dev, gs_texture* rt, const gs_recti* area, int datm)
{
	gs_texture* tex = gs_device_create_render_target(&dev->base, rt->m_size.x, rt->m_size.y, GS_TEX_PRIMID, false);
	gs_rectf sRect, dRect;
	if (!tex)
		return NULL;
	dk_norm_rect(&sRect, area, rt->m_size.x, rt->m_size.y);
	dk_float_rect(&dRect, area);
	dk_convert(dev, rt, &sRect, tex, &dRect, GS_DK_PS_PRIMID + (u32)datm, false, NULL, 0);
	return tex;
}

/* A draw, for its parts: what they sample (the texture, the palette, the
 * target, the primitive ID test's image), read again after each barrier
 * between them and used by each submission */
typedef struct gs_dk_draw
{
	gs_texture_dk* sampled[GS_DK_TEXTURES];
	DkPrimitive prim;
	u32 first_index;
	int32_t first_vertex;
} gs_dk_draw;

/* Before a part of a draw that reads the target: what the parts before it
 * wrote made what it reads, and a full slot submitted. The first part
 * needs none where nothing was drawn since the targets were bound, which
 * waited for what drew into them before. */
static void dk_draw_barrier(gs_device_dk* dev, const gs_dk_draw* draw, gs_texture_dk* rt, gs_texture_dk* ds)
{
	const u64 serial = dev->serial;
	u32 i;
	dk_check_commands(dev);
	if (!dev->targets_fresh)
	{
		dk_barrier(dev, DK_WAIT_DRAWS);
		if (rt)
			dk_mark_drawn(dev, rt);
		if (ds)
			dk_mark_drawn(dev, ds);
		/* (read by the parts after it too) */
		for (i = 0; i < DK_COUNT(draw->sampled); i++)
			if (draw->sampled[i])
				draw->sampled[i]->read_epoch = dev->epoch;
	}
	if (serial != dev->serial)
	{
		if (rt)
			rt->use_serial = dev->serial;
		if (ds)
			ds->use_serial = dev->serial;
		for (i = 0; i < DK_COUNT(draw->sampled); i++)
			if (draw->sampled[i])
				draw->sampled[i]->use_serial = dev->serial;
	}
}

static void dk_draw_indices(gs_device_dk* dev, const gs_dk_draw* draw, u32 offset, u32 count)
{
	dkCmdBufDrawIndexed(dk_draws(dev), draw->prim, count, 1, draw->first_index + offset, draw->first_vertex, 0);
	dev->targets_fresh = false;
}

/* (gs_hw_ps_selector::IsFeedbackLoop) */
static bool dk_ps_is_feedback_loop(const gs_hw_ps_selector* ps)
{
	const u32 sw_blend_bits      = ps->blend_a | ps->blend_b | ps->blend_d;
	const bool sw_blend_needs_rt = sw_blend_bits != 0 && ((sw_blend_bits | ps->blend_c) & 1u);
	return ps->tex_is_fb || ps->fbmask || (ps->date > 0 && ps->date != 3) || sw_blend_needs_rt;
}

static void dk_send_draw(gs_device_dk* dev, const gs_hw_draw_config* config, const gs_dk_draw* draw, gs_texture_dk* rt,
	gs_texture_dk* ds, bool needs_barrier)
{
	u32 p = 0;
	if (config->drawlist)
	{
		u32 n;
		for (n = 0; n < config->drawlist_count; n++)
		{
			const u32 count = config->drawlist[n] * config->indices_per_prim;
			dk_draw_barrier(dev, draw, rt, ds);
			dk_draw_indices(dev, draw, p, count);
			p += count;
		}
		return;
	}
	if (needs_barrier && config->require_full_barrier)
	{
		for (; p < config->nindices; p += config->indices_per_prim)
		{
			dk_draw_barrier(dev, draw, rt, ds);
			dk_draw_indices(dev, draw, p, config->indices_per_prim);
		}
		return;
	}
	if (needs_barrier && config->require_one_barrier)
		dk_draw_barrier(dev, draw, rt, ds);
	dk_draw_indices(dev, draw, 0, config->nindices);
}

/* The programs of the draw's selectors, and the key they read them from
 * (room for it made sure of) */
static void dk_set_tfx(gs_device_dk* dev, gs_hw_vs_selector vs, const gs_hw_ps_selector* ps)
{
	u32 key[8];
	dk_set_shaders(dev, gs_dk_tfx_vs(vs), gs_dk_tfx_ps(ps));
	gs_dynamic_key_pack(ps, vs, key);
	if (dev->key_valid && !memcmp(key, dev->key, sizeof(key)))
		return;
	memcpy(dev->key, key, sizeof(key));
	dev->key_valid = true;
	{
		const u32 room = dk_uniform_size(sizeof(key));
		u8* p          = gs_dk_stream_reserve(&dev->uniform_stream, room, DK_UNIFORM_BUF_ALIGNMENT);
		DkGpuAddr at;
		memcpy(p, key, sizeof(key));
		at = dev->uniform_stream.gpu + gs_dk_stream_commit(&dev->uniform_stream, room);
		dkCmdBufBindUniformBuffer(dk_draws(dev), DkStage_Vertex, GS_DK_KEY_CB, at, room);
		dkCmdBufBindUniformBuffer(dk_draws(dev), DkStage_Fragment, GS_DK_KEY_CB, at, room);
	}
}

/* The draw proper, its colour clip and its test's images set up: the
 * vertices to the last pass */
static void dk_draw_config(gs_device_dk* dev, gs_hw_draw_config* config, gs_texture_dk* rt, gs_texture_dk* primid)
{
	/* (every block and key any of the passes may write) */
	const u32 uniform_room = dk_uniform_size(sizeof(gs_hw_vs_cb)) + 2 * dk_uniform_size(sizeof(gs_hw_ps_cb))
		+ 4 * dk_uniform_size(8 * sizeof(u32));
	const bool expand_buffer = config->vs.expand == GS_HW_VS_EXPAND_POINT || config->vs.expand == GS_HW_VS_EXPAND_SPRITE;
	const u32 vertex_bytes   = config->nverts * DK_VERTEX_SIZE;
	const u32 index_bytes    = expand_buffer ? 0 : config->nindices * (u32)sizeof(u16);
	gs_texture_dk* ds        = DKT(config->ds);
	gs_texture_dk* tex       = DKT(config->tex);
	gs_texture_dk* pal       = DKT(config->pal);
	const bool reads_rt      = rt && (config->require_one_barrier || config->require_full_barrier);
	gs_hw_ps_selector ps     = config->ps;
	/* The depth buffer left as it is: a draw may sample it with no wait
	 * for this one */
	const bool keeps_ds      = !config->depth.zwe && !config->depth.date_one
		&& !(config->alpha_second_pass.enable && config->alpha_second_pass.depth.zwe)
		&& config->destination_alpha != GS_HW_DATE_STENCIL_ONE;
	const u32 ds_drawn       = ds ? ds->drawn_epoch : 0;
	const u32 ds_whole       = ds ? ds->drawn_whole : 0;
	gs_dk_draw draw;
	u32 at;
	int wait;

	if (!dk_make_sure(dev, vertex_bytes, index_bytes, uniform_room))
		return;
	/* A draw of many parts may be submitted before its last, which reads
	 * the same vertices and constants */
	gs_dk_stream_hold(&dev->vertex_stream);
	gs_dk_stream_hold(&dev->index_stream);
	gs_dk_stream_hold(&dev->uniform_stream);

	memset(&draw, 0, sizeof(draw));
	draw.sampled[0] = tex;
	draw.sampled[1] = pal;
	draw.sampled[2] = reads_rt ? rt : NULL;
	draw.sampled[3] = primid;
	draw.prim       = config->topology == GS_HW_TOPOLOGY_POINT ? DkPrimitive_Points
	                : config->topology == GS_HW_TOPOLOGY_LINE  ? DkPrimitive_Lines
	                                                           : DkPrimitive_Triangles;

	memcpy(gs_dk_stream_reserve(&dev->vertex_stream, vertex_bytes, DK_VERTEX_SIZE), config->verts, vertex_bytes);
	at = gs_dk_stream_commit(&dev->vertex_stream, vertex_bytes);
	if (config->vs.expand != GS_HW_VS_EXPAND_NONE)
		/* (the shader loads them, counting from the draw's first) */
		dkCmdBufBindStorageBuffer(dk_draws(dev), DkStage_Vertex, GS_DK_VS_SSBO, dev->vertex_stream.gpu + at, vertex_bytes);
	else
		draw.first_vertex = (int32_t)(at / DK_VERTEX_SIZE);
	if (expand_buffer)
		draw.first_index = dev->index_stream.size / (u32)sizeof(u16);
	else
	{
		memcpy(gs_dk_stream_reserve(&dev->index_stream, index_bytes, sizeof(u16)), config->indices, index_bytes);
		draw.first_index = gs_dk_stream_commit(&dev->index_stream, index_bytes) / (u32)sizeof(u16);
	}

	if (!dev->vs_cb_valid || memcmp(&dev->vs_cb, &config->cb_vs, sizeof(config->cb_vs)))
	{
		memcpy(&dev->vs_cb, &config->cb_vs, sizeof(config->cb_vs));
		dev->vs_cb_valid = true;
		dk_bind_constants(dev, DkStage_Vertex, GS_DK_VS_CB, &config->cb_vs, sizeof(config->cb_vs));
	}
	if (!dev->ps_cb_valid || memcmp(&dev->ps_cb, &config->cb_ps, sizeof(config->cb_ps)))
	{
		memcpy(&dev->ps_cb, &config->cb_ps, sizeof(config->cb_ps));
		dev->ps_cb_valid = true;
		dk_bind_constants(dev, DkStage_Fragment, GS_DK_PS_CB, &config->cb_ps, sizeof(config->cb_ps));
	}

	/* What the draw samples, after what wrote it */
	wait = dk_worse(dk_before_read(dev, tex), dk_before_read(dev, pal));
	if (reads_rt)
		wait = dk_worse(wait, dk_before_read(dev, rt));

	if (config->topology == GS_HW_TOPOLOGY_LINE)
	{
		const float width = config->line_expand ? config->cb_ps.ScaleFactor.z : 1.0f;
		if (dev->bound.line_width != width)
		{
			dev->bound.line_width = width;
			dkCmdBufSetLineWidth(dk_draws(dev), width);
		}
	}

	if (primid)
	{
		/* The last primitive the test lets through, by pixel: the least of
		 * those that would turn it */
		DkBlendState least;
		gs_hw_depth_selector no_write = config->depth;
		no_write.zwe                  = 0;
		dk_set_targets(dev, primid, ds, &config->scissor, wait);
		dk_set_texture(dev, 0, tex ? tex : DKT(dev->null_texture), config->sampler.key);
		dk_set_texture(dev, 1, pal ? pal : DKT(dev->null_texture), 0);
		dk_set_texture(dev, 2, DKT(dev->null_texture), 0);
		dk_set_texture(dev, 3, DKT(dev->null_texture), 0);
		dk_set_tfx(dev, config->vs, &ps);
		dk_set_color_mask(dev, DkColorMask_R);
		memset(&least, 0, sizeof(least));
		dkBlendStateSetOps(&least, DkBlendOp_Min, DkBlendOp_Add);
		dkBlendStateSetFactors(&least, DkBlendFactor_One, DkBlendFactor_One, DkBlendFactor_One, DkBlendFactor_Zero);
		dk_set_blend_state(dev, &least);
		dk_set_depth_selector(dev, no_write);
		if (tex)
			dk_mark_read(dev, tex);
		if (pal)
			dk_mark_read(dev, pal);
		dk_draw_indices(dev, &draw, 0, config->nindices);

		ps.date                           = 3;
		config->alpha_second_pass.ps.date = 3;
		wait                              = dk_before_read(dev, primid);
	}

	dk_set_targets(dev, rt, ds, &config->scissor, wait);
	if (ds && keeps_ds && dev->targets_fresh)
	{
		ds->drawn_epoch = ds_drawn;
		ds->drawn_whole = ds_whole;
		/* (tested, which a copy into it waits for) */
		ds->read_whole = dev->copy_epoch;
	}
	if (tex)
		dk_mark_read(dev, tex);
	if (pal)
		dk_mark_read(dev, pal);
	if (reads_rt)
		dk_mark_read(dev, rt);
	if (primid)
		dk_mark_read(dev, primid);
	/* (a binding no texture is for keeps none that is gone) */
	dk_set_texture(dev, 0, tex ? tex : DKT(dev->null_texture), config->sampler.key);
	dk_set_texture(dev, 1, pal ? pal : DKT(dev->null_texture), 0);
	dk_set_texture(dev, 2, reads_rt ? rt : DKT(dev->null_texture), 0);
	dk_set_texture(dev, 3, primid ? primid : DKT(dev->null_texture), 0);

	dk_set_tfx(dev, config->vs, &ps);
	dk_set_hw_blend(dev, &config->blend, config->colormask, &config->blend);
	dk_set_color_mask(dev, config->colormask.wrgba);
	dk_set_depth_selector(dev, config->depth);
	if (config->destination_alpha == GS_HW_DATE_STENCIL_ONE)
		dkCmdBufClearDepthStencil(dk_draws(dev), false, 0.0f, 0xFF, 1);

	dk_send_draw(dev, config, &draw, rt, ds, dk_ps_is_feedback_loop(&ps));

	if (config->blend_multi_pass.enable)
	{
		dk_set_hw_blend(dev, &config->blend, config->colormask, &config->blend_multi_pass.blend);
		ps.blend_hw = config->blend_multi_pass.blend_hw;
		ps.dither   = config->blend_multi_pass.dither;
		dk_set_tfx(dev, config->vs, &ps);
		dk_send_draw(dev, config, &draw, rt, ds, dk_ps_is_feedback_loop(&ps));
	}

	if (config->alpha_second_pass.enable)
	{
		if (config->cb_ps.FogColor_AREF.w != config->alpha_second_pass.ps_aref)
		{
			config->cb_ps.FogColor_AREF.w = config->alpha_second_pass.ps_aref;
			memcpy(&dev->ps_cb, &config->cb_ps, sizeof(config->cb_ps));
			dev->ps_cb_valid = true;
			dk_bind_constants(dev, DkStage_Fragment, GS_DK_PS_CB, &config->cb_ps, sizeof(config->cb_ps));
		}
		ps = config->alpha_second_pass.ps;
		dk_set_tfx(dev, config->vs, &ps);
		dk_set_color_mask(dev, config->alpha_second_pass.colormask.wrgba);
		dk_set_hw_blend(dev, &config->blend, config->alpha_second_pass.colormask, &config->blend);
		dk_set_depth_selector(dev, config->alpha_second_pass.depth);
		dk_send_draw(dev, config, &draw, rt, ds, dk_ps_is_feedback_loop(&ps));
	}

	gs_dk_stream_release(&dev->vertex_stream);
	gs_dk_stream_release(&dev->index_stream);
	gs_dk_stream_release(&dev->uniform_stream);
}

static void dk_dev_render_hw(gs_device* d, struct GSHWDrawConfig* cfg)
{
	gs_device_dk* dev         = DKD(d);
	gs_hw_draw_config* config = (gs_hw_draw_config*)cfg;
	gs_texture* primid        = NULL;
	gs_texture* hdr_rt        = dev->base.m_colclip_rt;
	const gs_texture* sized   = config->rt ? config->rt : config->ds;
	gs_texture* rt;

	if (config->tex)
		gs_dk_commit_clear(dev, DKT(config->tex));
	if (config->pal)
		gs_dk_commit_clear(dev, DKT(config->pal));

	if (hdr_rt)
	{
		if (config->colclip_mode == GS_HW_COLCLIP_EARLY_RESOLVE)
		{
			dk_colclip_resolve(dev, hdr_rt, config->rt, &config->colclip_update_area);
			hdr_rt = NULL;
		}
		else
			config->ps.colclip_hw = 1;
	}

	if (config->ps.colclip_hw && !hdr_rt)
	{
		gs_recti area;
		gs_rectf dRect, sRect;
		config->colclip_update_area = config->drawarea;
		hdr_rt = gs_device_create_render_target(&dev->base, sized->m_size.x, sized->m_size.y, GS_TEX_COLOR_CLIP, false);
		if (!hdr_rt)
			return;
		dev->base.m_colclip_rt = hdr_rt;
		if (config->colclip_mode == GS_HW_COLCLIP_CONVERT_ONLY)
		{
			area.x = 0;
			area.y = 0;
			area.z = sized->m_size.x;
			area.w = sized->m_size.y;
		}
		else
			area = config->drawarea;
		dk_float_rect(&dRect, &area);
		dk_norm_rect(&sRect, &area, sized->m_size.x, sized->m_size.y);
		dk_dev_stretch_rect(d, config->rt, &sRect, hdr_rt, &dRect, GS_SHADER_CONVERT_COLCLIP_INIT, false);
	}
	rt = hdr_rt ? hdr_rt : config->rt;

	/* The destination alpha test's stencil or image (GS_HW_DATE_STENCIL_ONE
	 * only clears its stencil, with the target bound) */
	if (config->destination_alpha == GS_HW_DATE_PRIMID)
		primid = dk_init_primid(dev, rt, &config->drawarea, (int)config->datm);
	else if (config->destination_alpha == GS_HW_DATE_STENCIL)
		dk_setup_date(dev, rt, config->ds, &config->drawarea, &config->scissor, (int)config->datm);

	if (config->destination_alpha != GS_HW_DATE_PRIMID || primid)
		dk_draw_config(dev, config, DKT(rt), DKT(primid));

	if (primid)
		gs_device_recycle(&dev->base, primid);

	if (hdr_rt)
	{
		/* (GSVector4i::runion) */
		gs_recti* u = &config->colclip_update_area;
		u->x = u->x < config->drawarea.x ? u->x : config->drawarea.x;
		u->y = u->y < config->drawarea.y ? u->y : config->drawarea.y;
		u->z = u->z > config->drawarea.z ? u->z : config->drawarea.z;
		u->w = u->w > config->drawarea.w ? u->w : config->drawarea.w;
		if (config->colclip_mode == GS_HW_COLCLIP_RESOLVE_ONLY || config->colclip_mode == GS_HW_COLCLIP_CONVERT_AND_RESOLVE)
			dk_colclip_resolve(dev, hdr_rt, config->rt, &config->colclip_update_area);
	}

	config->colclip_mode = GS_HW_COLCLIP_NO_MODIFY;
}

/* ====================================================================
 * Presenting
 * ==================================================================== */

static int dk_dev_begin_present(gs_device* d, bool frame_skip)
{
	(void)frame_skip;
	return DKD(d)->lost ? GS_PRESENT_DEVICE_LOST : GS_PRESENT_OK;
}

static void dk_dev_present_rect(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect)
{
	gs_device_dk* dev                                    = DKD(d);
	const struct retro_hw_render_interface_deko3d* iface = dev->iface;
	const unsigned w                                     = (unsigned)sTex->m_size.x;
	const unsigned h                                     = (unsigned)sTex->m_size.y;
	struct retro_deko3d_image image;
	uint32_t index, mask, slots = 0;
	(void)dTex;
	(void)dRect;

	if (!sRect->z && !sRect->w)
	{
		/* Blanked: nothing of the core's is shown, and its images are free
		 * once the frontend is done with them */
		iface->set_image(iface->handle, NULL, NULL);
		iface->wait_sync_index(iface->handle);
		video_cb(RETRO_HW_FRAME_BUFFER_VALID, w, h, 0);
		return;
	}

	/* The frame is handed over as it is, by reference: the frontend copies
	 * it out on its own queue after our fence. An index is waited for, and
	 * then the image it was given last is ours again. */
	index = iface->get_sync_index(iface->handle);
	for (mask = iface->get_sync_index_mask(iface->handle); mask; mask >>= 1)
		slots++;
	if (slots < 1)
		slots = 1;
	if (index >= slots)
		index = 0;
	iface->wait_sync_index(iface->handle);
	dev->base.m_sync_slots = slots;
	dev->base.m_sync_waits++;

	gs_dk_commit_clear(dev, DKT(sTex));
	/* (the frontend's read is of the whole texture: after what drew it) */
	DKT(sTex)->use_serial = dev->serial;
	{
		const DkFence* fence = &dev->slots[dev->slot].fence;
		gs_dk_submit(dev); /* flushed too, before the image is given */
		memset(&image, 0, sizeof(image));
		image.image        = &DKT(sTex)->image;
		image.width        = w;
		image.height       = h;
		image.image_width  = w;
		image.image_height = h;
		iface->set_image(iface->handle, &image, fence);
	}
	dev->present_submitted = true;
	video_cb(RETRO_HW_FRAME_BUFFER_VALID, w, h, 0);

	if (gs_device_swap_present_texture(d, sTex, dev->presented[index]))
		dev->presented[index] = sTex;
}

static void dk_dev_end_present(gs_device* d)
{
	gs_device_dk* dev = DKD(d);
	if (!dev->present_submitted)
		gs_dk_submit(dev);
	dev->present_submitted = false;
}

bool gs_dk_have_library(void)
{
#define HAVE(f) && f
	return true GS_DK_LIBRARY(HAVE);
#undef HAVE
}

void gs_dk_withdraw_image(void)
{
	gs_device_dk* dev;
	if (!g_gs_device_c || g_gs_device_c->m_ops->get_render_api(g_gs_device_c) != GS_RENDER_API_DEKO3D)
		return;
	dev = gs_dk_device();
	if (!dev->iface)
		return;
	dev->iface->set_image(dev->iface->handle, NULL, NULL);
	dev->iface->wait_sync_index(dev->iface->handle);
}

/* ====================================================================
 * Creation
 * ==================================================================== */

static void dk_write_samplers(gs_device_dk* dev)
{
	u8* at = (u8*)dkMemBlockGetCpuAddr(dev->host.mem) + dev->sampler_descriptors;
	u32 key;
	for (key = 0; key < GS_DK_SAMPLER_DESCRIPTORS; key++)
	{
		gs_hw_sampler_selector sel;
		DkSamplerDescriptor descriptor;
		DkSampler s;
		bool min_linear;
		sel.key    = (u8)key;
		min_linear = sel.triln < Nearest_Mipmap_Nearest ? sel.biln != 0 : sel.triln >= Linear_Mipmap_Nearest;
		dkSamplerDefaults(&s);
		s.magFilter = sel.biln ? DkFilter_Linear : DkFilter_Nearest;
		s.minFilter = min_linear ? DkFilter_Linear : DkFilter_Nearest;
		if (sel.triln >= Nearest_Mipmap_Nearest)
			s.mipFilter = (sel.triln == Nearest_Mipmap_Linear || sel.triln == Linear_Mipmap_Linear)
				? DkMipFilter_Linear
				: DkMipFilter_Nearest;
		s.wrapMode[0] = sel.tau ? DkWrapMode_Repeat : DkWrapMode_ClampToEdge;
		s.wrapMode[1] = sel.tav ? DkWrapMode_Repeat : DkWrapMode_ClampToEdge;
		s.wrapMode[2] = DkWrapMode_ClampToEdge;
		s.lodClampMax = sel.lodclamp ? 0.25f : 1000.0f;
		if (sel.aniso && GSConfig.MaxAnisotropy > 1)
			s.maxAnisotropy = (float)GSConfig.MaxAnisotropy;
		dkSamplerDescriptorInitialize(&descriptor, &s);
		memcpy(at + key * sizeof(descriptor), &descriptor, sizeof(descriptor));
	}
}

static void dk_dev_clear_sampler_cache(gs_device* d)
{
	/* (an option changed: what is in flight keeps the old ones) */
	gs_device_dk* dev = DKD(d);
	gs_dk_wait(dev, dev->serial);
	dk_write_samplers(dev);
}

/* What the queue keeps from its first submission to its last */
static void dk_set_up_queue(gs_device_dk* dev)
{
	static const struct
	{
		u8 offset, size, type;
	} attributes[8] = {
		{0, DkVtxAttribSize_2x32, DkVtxAttribType_Float},   /* ST, or a utility vertex's position */
		{16, DkVtxAttribSize_2x32, DkVtxAttribType_Float},  /* a utility vertex's texture coordinates */
		{8, DkVtxAttribSize_4x8, DkVtxAttribType_Uscaled},  /* the colour, 0 to 255 */
		{12, DkVtxAttribSize_1x32, DkVtxAttribType_Float},  /* Q */
		{16, DkVtxAttribSize_2x16, DkVtxAttribType_Uint},   /* XY */
		{20, DkVtxAttribSize_1x32, DkVtxAttribType_Uint},   /* Z */
		{24, DkVtxAttribSize_2x16, DkVtxAttribType_Uint},   /* UV */
		{28, DkVtxAttribSize_4x8, DkVtxAttribType_Unorm}    /* the fog, or a utility vertex's colour */
	};
	const DkGpuAddr host = dkMemBlockGetGpuAddr(dev->host.mem);
	DkCmdBuf c           = dk_draws(dev);
	DkVtxAttribState attribs[8];
	DkVtxBufferState vertices;
	DkRasterizerState raster;
	DkMultisampleState samples;
	DkResHandle none[GS_DK_TEXTURES];
	u32 i;

	dkCmdBufBindImageDescriptorSet(c, host + dev->image_descriptors, GS_DK_IMAGE_DESCRIPTORS);
	dkCmdBufBindSamplerDescriptorSet(c, host + dev->sampler_descriptors, GS_DK_SAMPLER_DESCRIPTORS);

	memset(&raster, 0, sizeof(raster));
	dkRasterizerStateDefaults(&raster);
	raster.cullMode        = DkFace_None;
	raster.provokingVertex = DkProvokingVertex_Last;
	dkCmdBufBindRasterizerState(c, &raster);
	memset(&samples, 0, sizeof(samples));
	dkMultisampleStateDefaults(&samples);
	dkCmdBufBindMultisampleState(c, &samples);
	dkCmdBufSetStencil(c, DkFace_FrontAndBack, 0xFF, 1, 1);
	dkCmdBufSetPrimitiveRestart(c, false, 0);
	dkCmdBufSetLineWidth(c, 1.0f);
	dkCmdBufSetBlendConst(c, 0.0f, 0.0f, 0.0f, 0.0f);

	/* The frontend's device has its origin at the upper left: turned over,
	 * so that the bottom of clip space is a target's row 0, as the shaders
	 * have it (they are OpenGL's), and gl_FragCoord counts from there */
	{
		DkViewportSwizzle flip;
		flip.x = DkSwizzle_PositiveX;
		flip.y = DkSwizzle_NegativeY;
		flip.z = DkSwizzle_PositiveZ;
		flip.w = DkSwizzle_PositiveW;
		dkCmdBufSetViewportSwizzles(c, 0, &flip, 1);
	}

	memset(attribs, 0, sizeof(attribs));
	for (i = 0; i < 8; i++)
	{
		attribs[i].bufferId = 0;
		attribs[i].offset   = attributes[i].offset;
		attribs[i].size     = (DkVtxAttribSize)attributes[i].size;
		attribs[i].type     = (DkVtxAttribType)attributes[i].type;
	}
	dkCmdBufBindVtxAttribState(c, attribs, 8);
	vertices.stride  = DK_VERTEX_SIZE;
	vertices.divisor = 0;
	dkCmdBufBindVtxBufferState(c, &vertices, 1);
	dkCmdBufBindVtxBuffer(c, 0, dev->vertex_stream.gpu, dev->vertex_stream.size);
	dkCmdBufBindIdxBuffer(c, DkIdxFormat_Uint16, dev->index_stream.gpu);

	memset(&dev->bound, 0, sizeof(dev->bound));
	dev->bound.vs = dev->bound.ps = DK_NONE;
	dev->bound.line_width         = 1.0f;
	dev->bound.scissor.x          = -1; /* (none: the first is set) */
	for (i = 0; i < GS_DK_TEXTURES; i++)
		dev->bound.textures[i] = none[i] = dkMakeTextureHandle(0, 0);
	dkCmdBufBindTextures(c, DkStage_Fragment, 0, none, GS_DK_TEXTURES);
	dk_set_color_mask(dev, 0xF);
	dk_set_blend_enable(dev, false);
	{
		DkDepthStencilState s;
		dk_no_depth(&s);
		dk_set_depth_state(dev, &s);
	}
	dev->bound.state_valid = true;
}

static bool dk_make_shaders(gs_device_dk* dev, u32* scratch)
{
	gs_dk_bank bank;
	u32 i;
	bool ok = true;
	if (!gs_dk_bank_open(&bank))
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: the programs could not be unpacked\n");
		return false;
	}
	if (!gs_dk_block_create(&dev->code, dev->device, bank.code_size + DK_SHADER_CODE_UNUSABLE_SIZE,
			DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code))
		ok = false;
	else
	{
		memcpy(dkMemBlockGetCpuAddr(dev->code.mem), bank.code, bank.code_size);
		for (i = 0; i < GS_DK_PROGRAMS && ok; i++)
		{
			DkShaderMaker maker;
			dkShaderMakerDefaults(&maker, dev->code.mem, gs_dk_bank_code_offset(&bank, i));
			maker.control = gs_dk_bank_control(&bank, i);
			dkShaderInitialize(&dev->shaders[i], &maker);
			ok = dkShaderIsValid(&dev->shaders[i]);
		}
	}
	*scratch = bank.scratch_size;
	gs_dk_bank_close(&bank);
	if (!ok)
		log_cb(RETRO_LOG_ERROR, "deko3d: the programs could not be made\n");
	return ok;
}

/* Everything the CPU writes, in one block: command memory, descriptors,
 * the rings, the expansion's indices after the index ring's (one index
 * buffer is bound for both) */
static bool dk_make_host_memory(gs_device_dk* dev)
{
	const u32 commands   = GS_DK_SLOTS * GS_DK_SLOT_COMMANDS;
	const u32 images     = commands;
	const u32 samplers   = images + GS_DK_IMAGE_DESCRIPTORS * (u32)sizeof(DkImageDescriptor);
	const u32 uniforms   = (samplers + GS_DK_SAMPLER_DESCRIPTORS * (u32)sizeof(DkSamplerDescriptor) + 0xFFFF) & ~0xFFFFu;
	const u32 vertices   = uniforms + DK_UNIFORM_BUFFER_SIZE;
	const u32 indices    = vertices + DK_VERTEX_BUFFER_SIZE;
	const u32 expansion  = indices + DK_INDEX_BUFFER_SIZE;
	const u32 uploads    = (expansion + GS_DEVICE_EXPAND_BUFFER_SIZE + 0xFFFF) & ~0xFFFFu;
	u8* cpu;
	DkGpuAddr gpu;
	void* expand;

	if (!gs_dk_block_create(&dev->host, dev->device, uploads + DK_UPLOAD_BUFFER_SIZE, DK_HOST_MEMORY))
		return false;
	cpu                      = (u8*)dkMemBlockGetCpuAddr(dev->host.mem);
	gpu                      = dkMemBlockGetGpuAddr(dev->host.mem);
	dev->command_offset      = 0;
	dev->image_descriptors   = images;
	dev->sampler_descriptors = samplers;
	gs_dk_stream_init(&dev->uniform_stream, cpu + uniforms, gpu + uniforms, DK_UNIFORM_BUFFER_SIZE);
	gs_dk_stream_init(&dev->vertex_stream, cpu + vertices, gpu + vertices, DK_VERTEX_BUFFER_SIZE);
	gs_dk_stream_init(&dev->index_stream, cpu + indices, gpu + indices, DK_INDEX_BUFFER_SIZE);
	gs_dk_stream_init(&dev->upload_stream, cpu + uploads, gpu + uploads, DK_UPLOAD_BUFFER_SIZE);

	/* (made in cached memory: it reads back what it writes) */
	expand = malloc(GS_DEVICE_EXPAND_BUFFER_SIZE);
	if (!expand)
		return false;
	gs_device_generate_expansion_index_buffer(expand);
	memcpy(cpu + expansion, expand, GS_DEVICE_EXPAND_BUFFER_SIZE);
	free(expand);
	return true;
}

/* What images take at the scale set, which changes with a restart only:
 * how much, in blocks of what */
static u64 dk_image_heap_size(u32* block_size)
{
	const float scale = GSConfig.UpscaleMultiplier > 0.0f ? GSConfig.UpscaleMultiplier : 1.0f;
	/* the largest image is a target of 2048 rows of 2048 at that scale, or
	 * of the 16384 the GPU goes to, seldom that: a block holds a target of
	 * 1024 rows of 1024 */
	const float largest = 1024.0f * 1024.0f * 8.0f * scale * scale;
	u64 bytes           = DK_IMAGE_HEAP_BASE + (u64)((float)DK_IMAGE_HEAP_PER_GS * scale * scale);
	u32 block           = DK_IMAGE_BLOCK_SIZE;
	while ((float)block < largest && block < 512u * 1024 * 1024)
		block *= 2;
	if (bytes > DK_IMAGE_HEAP_MAX)
		bytes = DK_IMAGE_HEAP_MAX;
	*block_size = block;
	return bytes;
}

static bool dk_make_heaps(gs_device_dk* dev)
{
	u32 block, i;
	const u64 bytes = dk_image_heap_size(&block);
	if (!gs_dk_heap_create(&dev->image_heap, dev->device, bytes, block, DK_IMAGE_MEMORY, GS_DK_IMAGE_DESCRIPTORS)
		|| !gs_dk_heap_create(&dev->download_heap, dev->device, DK_DOWNLOAD_HEAP_SIZE, DK_DOWNLOAD_BLOCK_SIZE,
			DK_HOST_MEMORY, GS_DOWNLOAD_OBJECTS))
		return false;

	dev->free_descriptors = (u16*)malloc(GS_DK_IMAGE_DESCRIPTORS * sizeof(u16));
	dev->retired          = (gs_dk_retired*)malloc(GS_DK_IMAGE_DESCRIPTORS * sizeof(gs_dk_retired));
	if (!dev->free_descriptors || !dev->retired)
		return false;
	/* (0 first out: the null texture's) */
	for (i = 0; i < GS_DK_IMAGE_DESCRIPTORS; i++)
		dev->free_descriptors[i] = (u16)(GS_DK_IMAGE_DESCRIPTORS - 1 - i);
	dev->free_descriptor_count = GS_DK_IMAGE_DESCRIPTORS;
	log_cb(RETRO_LOG_INFO, "deko3d: %u MB for images, in %u blocks\n", (unsigned)(dev->image_heap.bytes_reserved >> 20),
		(unsigned)dev->image_heap.block_count);
	return true;
}

static bool dk_dev_create(gs_device* d)
{
	gs_device_dk* dev                                = DKD(d);
	struct retro_hw_render_interface_deko3d* iface   = NULL;
	gs_device_features* f                            = &dev->base.m_features;
	DkQueueMaker queue_maker;
	u32 scratch = 0;
	u32 i, k;

	if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void**)&iface) || !iface)
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: the frontend gave no interface\n");
		return false;
	}
	if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_DEKO3D
		|| iface->interface_version != RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION)
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: the frontend's interface is version %u, not %u\n",
			(unsigned)iface->interface_version, (unsigned)RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION);
		return false;
	}
	dev->iface  = iface;
	dev->device = iface->device;
	gs_device_acquire_window(d);

	if (!dk_make_shaders(dev, &scratch) || !dk_make_host_memory(dev) || !dk_make_heaps(dev))
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: the device could not be made\n");
		return false;
	}
	dk_write_samplers(dev);

	dkQueueMakerDefaults(&queue_maker, dev->device);
	/* The hierarchical depth test is off: it is kept apart from the depth
	 * buffer and has to be dropped by hand wherever the two part (memory
	 * used again, depth copied), which has never been tried on a console. */
	queue_maker.flags = DkQueueFlags_Graphics | DkQueueFlags_MediumPrio | DkQueueFlags_DisableZcull;
	queue_maker.perWarpScratchMemorySize =
		(scratch + DK_PER_WARP_SCRATCH_MEM_ALIGNMENT - 1) & ~(u32)(DK_PER_WARP_SCRATCH_MEM_ALIGNMENT - 1);
	dev->queue = dkQueueCreate(&queue_maker);
	if (!dev->queue)
	{
		log_cb(RETRO_LOG_ERROR, "deko3d: no queue\n");
		return false;
	}
	for (i = 0; i < GS_DK_SLOTS; i++)
	{
		DkCmdBufMaker maker;
		dkCmdBufMakerDefaults(&maker, dev->device);
		maker.userData        = dev;
		maker.cbAddMem        = dk_add_command_memory;
		dev->slots[i].uploads = dkCmdBufCreate(&maker);
		if (!dev->slots[i].uploads)
			return false;
		for (k = 0; k < GS_DK_DRAW_PARTS; k++)
			if (!(dev->slots[i].draws[k] = dkCmdBufCreate(&maker)))
				return false;
	}

	gs_device_features_init(f);
	f->vs_expand             = 1;
	f->primitive_id          = 1;
	/* (there is no path without barriers: the consoles all have them) */
	f->texture_barrier       = 1;
	f->texture_feedback      = 1;
	f->provoking_vertex_last = 1;
	f->point_expand          = 1;
	f->dxt_textures          = 1;
	f->bptc_textures         = 1;
	f->clip_control          = 1;
	f->stencil_buffer        = 1;
	f->test_and_sample_depth = 1;
	dev->base.m_vr_ops = &s_dk_vr_ops;

	dev->serial = 1;
	dev->slot   = 1 % GS_DK_SLOTS;
	dev->epoch  = 1;
	dev->copy_epoch = 1;
	dk_begin_slot(dev);
	dk_set_up_queue(dev);

	/* (the first image, so its descriptor is 0) */
	{
		static const u32 zero = 0;
		static const gs_texture_rect one = {0, 0, 1, 1};
		dev->null_texture = gs_texture_dk_create(GS_TEXTYPE_TEXTURE, 1, 1, 1, GS_TEX_COLOR);
		if (!dev->null_texture || !dev->null_texture->m_ops->update(dev->null_texture, &one, &zero, 4, 0))
			return false;
	}
	log_cb(RETRO_LOG_INFO, "deko3d: %u programs, none to compile\n", (unsigned)GS_DK_PROGRAMS);
	return true;
}

static void dk_dev_destroy(gs_device* d)
{
	gs_device_dk* dev = DKD(d);
	u32 i, k;
	if (dev->queue)
	{
		/* What the frontend still has of ours is taken back first */
		gs_dk_withdraw_image();
		if (dev->open)
			gs_dk_wait(dev, dev->serial);
		dkQueueWaitIdle(dev->queue);
	}
	for (i = 0; i < GS_DK_SYNC_INDICES; i++)
	{
		if (dev->presented[i])
			dev->presented[i]->m_ops->free(dev->presented[i]);
		dev->presented[i] = NULL;
	}
	gs_device_destroy_base(d);
	if (dev->null_texture)
		dev->null_texture->m_ops->free(dev->null_texture);
	dev->null_texture = NULL;

	for (i = 0; i < GS_DK_SLOTS; i++)
	{
		if (dev->slots[i].uploads)
			dkCmdBufDestroy(dev->slots[i].uploads);
		for (k = 0; k < GS_DK_DRAW_PARTS; k++)
			if (dev->slots[i].draws[k])
				dkCmdBufDestroy(dev->slots[i].draws[k]);
	}
	memset(dev->slots, 0, sizeof(dev->slots));
	if (dev->queue)
		dkQueueDestroy(dev->queue);
	dev->queue = NULL;
	gs_dk_heap_destroy(&dev->image_heap);
	gs_dk_heap_destroy(&dev->download_heap);
	gs_dk_block_destroy(&dev->host);
	gs_dk_block_destroy(&dev->code);
	free(dev->free_descriptors);
	free(dev->retired);
	dev->free_descriptors = NULL;
	dev->retired          = NULL;
	dev->iface            = NULL;
}

static void dk_dev_free(gs_device* d)
{
	gs_device_deinit(d);
	memalign_free(d);
}

static void dk_dev_api_state(gs_device* d)
{
	(void)d; /* (the queue is ours alone: the frontend changes nothing in it) */
}

static int dk_dev_get_render_api(const gs_device* d)
{
	(void)d;
	return GS_RENDER_API_DEKO3D;
}

static gs_texture* dk_dev_create_surface(gs_device* d, unsigned type, int width, int height, int levels, unsigned format)
{
	(void)d;
	return gs_texture_dk_create(type, width, height, levels, format);
}

static void* dk_dev_create_download_texture(gs_device* d, u32 width, u32 height, unsigned format)
{
	(void)d;
	return gs_download_texture_dk_create(width, height, format);
}

static const struct gs_device_ops s_dk_device_ops = {
	dk_dev_free,
	dk_dev_create,
	dk_dev_destroy,
	dk_dev_api_state,
	dk_dev_api_state,
	dk_dev_get_render_api,
	dk_dev_begin_present,
	dk_dev_end_present,
	dk_dev_create_surface,
	dk_dev_create_download_texture,
	dk_dev_do_merge,
	dk_dev_do_interlace,
	dk_dev_copy_rect,
	dk_dev_stretch_rect,
	dk_dev_stretch_rect_mask,
	dk_dev_present_rect,
	dk_dev_draw_multi_stretch_rects,
	dk_dev_update_clut_texture,
	dk_dev_convert_to_indexed_texture,
	dk_dev_filtered_downsample_texture,
	dk_dev_move_texels,
	dk_dev_render_hw,
	dk_dev_clear_sampler_cache
};

/* (gs_device_open) */
gs_device* gs_device_new_deko3d(void)
{
	gs_device_dk* dev = (gs_device_dk*)memalign_alloc(32, sizeof(gs_device_dk));
	if (!dev)
		return NULL;
	memset(dev, 0, sizeof(*dev));
	gs_device_init(&dev->base);
	dev->base.m_ops = &s_dk_device_ops;
	return &dev->base;
}
