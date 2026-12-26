/* SPDX-License-Identifier: LGPL-3.0+ */

#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include <libretro.h>
#include <libretro_metal.h>
#include <memalign.h>

#include "GSDeviceMTL.h"
#include "GSMetalBank.h"
#include "Config.h"
#include "GS/GSEntry.h"
#include "GS/GSBackend.h"
#include "GS/GSLibretroHooks.h"
#include "GS/Renderers/Common/GSDynamicKey.h"
#include "GS/Renderers/HW/GSObjectPool.h"

/* The rings. The largest draw is a fraction of one; the GPU holds what
 * the submissions in flight wrote. (GS_MTL_SMALL is tests/mtlrender's: all
 * of it so small that the device is always waiting for some.) */
#ifndef GS_MTL_SMALL
#define MTL_VERTEX_BUFFER_SIZE (32u * 1024 * 1024)
#define MTL_INDEX_BUFFER_SIZE  (16u * 1024 * 1024)
#define MTL_UPLOAD_BUFFER_SIZE (64u * 1024 * 1024)
#else
#define MTL_VERTEX_BUFFER_SIZE (2560u * 1024)
#define MTL_INDEX_BUFFER_SIZE  (1024u * 1024)
#define MTL_UPLOAD_BUFFER_SIZE (4096u * 1024)
#endif

/* (a multiple of what any GPU wants a constant buffer's offset to be) */
#define MTL_VERTEX_ALIGN 256u
#define MTL_INDEX_ALIGN  16u
#define MTL_VERTEX_SIZE  32u

/* What tests ask for (LRPS2_TEST_METAL) */
enum
{
	MTL_TEST_NONE = 0,
	MTL_TEST_COVER, /* every draw with the cover's pipeline */
	MTL_TEST_SYNC   /* every draw with its own, made as it is first drawn */
};

/* The stencil of a pass, whose bit is the destination alpha test's */
enum
{
	MTL_NO_STENCIL = 0,
	MTL_STENCIL_CLEAR_0, /* cleared; it and the next are kept for the pass after */
	MTL_STENCIL_CLEAR_1,
	MTL_STENCIL_LOAD
};

/* The utility passes' depth states, after gs_hw_depth_selector's 32 */
#define MTL_DEPTH_WRITE   32
#define MTL_DEPTH_STENCIL 33
#define MTL_DEPTH_NONE    ZTST_ALWAYS

#define MTLD(d) ((gs_device_mtl*)(d))
#define MTLT(t) ((gs_texture_mtl*)(t))

/* The vertex of the utility passes, a gs_vertex's size (mtl_glsl.h) */
typedef struct gs_mtl_vertex_pt1
{
	float p[4];
	float t[4];
} gs_mtl_vertex_pt1;
typedef char gs_mtl_vertex_pt1_size[(sizeof(gs_mtl_vertex_pt1) == MTL_VERTEX_SIZE) ? 1 : -1];

/* What a draw sends, looked up once: the runtime's table of names has a
 * lock */
static struct
{
	SEL set_pipeline, set_depth, set_scissor, set_vertex_buffer, set_vertex_offset, set_vertex_bytes, set_fragment_bytes,
		set_fragment_texture, set_fragment_sampler, set_blend_color, set_stencil_ref, draw_indexed, texture_barrier;
} s_sel;

gs_mtl_message_t gs_mtl_message = (gs_mtl_message_t)objc_msgSend;

gs_device_mtl* gs_mtl_device(void)
{
	return MTLD(g_gs_device_c);
}

/* ====================================================================
 * Submissions
 * ==================================================================== */

static id new_command_buffer(gs_device_mtl* dev)
{
	id pool   = gs_mtl_pool_new();
	id buffer = gs_mtl_send(gs_mtl_send(dev->queue, "commandBuffer"), "retain");
	gs_mtl_pool_drain(pool);
	return buffer;
}

static id draws_buffer(gs_device_mtl* dev)
{
	gs_mtl_slot* slot = &dev->slots[dev->slot];
	if (!slot->draws)
		slot->draws = new_command_buffer(dev);
	return slot->draws;
}

static void end_encoder(id* encoder)
{
	if (*encoder)
	{
		gs_mtl_send(*encoder, "endEncoding");
		gs_mtl_release(encoder);
	}
}

/* The pass or the copies being recorded, ended */
static void end_encoding(gs_device_mtl* dev)
{
	end_encoder(&dev->pass);
	end_encoder(&dev->blit);
	dev->pass_rt = NULL;
	dev->pass_ds = NULL;
}

/* What the GPU has finished, asked oldest first, and the rings given back
 * what it read */
static void retire(gs_device_mtl* dev)
{
	while (dev->completed + 1 < dev->serial)
	{
		gs_mtl_slot* slot = &dev->slots[(dev->completed + 1) % GS_MTL_SLOTS];
		if (slot->draws)
		{
			const gs_mtl_uint status = gs_mtl_get_uint(slot->draws, "status");
			if (status < MTL_STATUS_COMPLETED)
				break;
			if (status == MTL_STATUS_ERROR && !dev->lost)
			{
				/* (what it drew is not there: gone on from, and the present
				 * reopens the device) */
				id pool = gs_mtl_pool_new();
				log_cb(RETRO_LOG_ERROR, "Metal: a command buffer failed: %s\n",
					gs_mtl_error_text(gs_mtl_send(slot->draws, "error")));
				gs_mtl_pool_drain(pool);
				dev->lost = true;
			}
			gs_mtl_release(&slot->draws);
		}
		dev->completed++;
	}
	gs_mtl_stream_retire(&dev->vertex_stream, dev->completed);
	gs_mtl_stream_retire(&dev->index_stream, dev->completed);
	gs_mtl_stream_retire(&dev->upload_stream, dev->completed);
}

/* Until submission serial has completed */
static void wait_for(gs_device_mtl* dev, u64 serial)
{
	retire(dev);
	while (dev->completed < serial)
	{
		gs_mtl_send(dev->slots[(dev->completed + 1) % GS_MTL_SLOTS].draws, "waitUntilCompleted");
		retire(dev);
	}
}

void gs_mtl_submit(gs_device_mtl* dev)
{
	gs_mtl_slot* slot = &dev->slots[dev->slot];
	end_encoding(dev);
	end_encoder(&dev->upload_blit);
	if (slot->uploads)
	{
		gs_mtl_send(slot->uploads, "commit");
		gs_mtl_release(&slot->uploads);
	}
	/* (the queue runs them in this order, and the frontend's after) */
	gs_mtl_send(draws_buffer(dev), "commit");
	dev->submissions++;

	gs_mtl_stream_submit(&dev->vertex_stream, dev->serial);
	gs_mtl_stream_submit(&dev->index_stream, dev->serial);
	gs_mtl_stream_submit(&dev->upload_stream, dev->serial);

	/* The next slot, once the GPU is done with what it held */
	dev->serial++;
	dev->slot = (u32)(dev->serial % GS_MTL_SLOTS);
	retire(dev);
	if (dev->serial > GS_MTL_SLOTS && dev->completed < dev->serial - GS_MTL_SLOTS)
	{
		dev->waits++;
		wait_for(dev, dev->serial - GS_MTL_SLOTS);
	}
}

void gs_mtl_finish(gs_device_mtl* dev, u64 serial)
{
	if (serial >= dev->serial)
		gs_mtl_submit(dev);
	wait_for(dev, serial);
}

u8* gs_mtl_reserve(gs_device_mtl* dev, gs_mtl_stream* s, u32 size, u32 align)
{
	u8* p;
	if (size > s->size)
	{
		log_cb(RETRO_LOG_ERROR, "Metal: %u bytes do not fit a ring of %u\n", (unsigned)size, (unsigned)s->size);
		return NULL;
	}
	p = gs_mtl_stream_reserve(s, size, align);
	if (p)
		return p;
	retire(dev);
	p = gs_mtl_stream_reserve(s, size, align);
	if (p)
		return p;
	/* The whole ring is what the GPU has yet to read: given room by the
	 * oldest submission that has some of it, or by this one */
	gs_mtl_submit(dev);
	dev->waits++;
	while (!(p = gs_mtl_stream_reserve(s, size, align)) && s->mark_count)
		wait_for(dev, s->marks[s->mark_first].serial);
	return p;
}

/* Room for a pass that writes vertices and indices: after this, reserving
 * that much of each neither fails nor submits */
static bool make_sure(gs_device_mtl* dev, u32 vertex_bytes, u32 index_bytes)
{
	for (;;)
	{
		const u64 serial = dev->serial;
		if (!gs_mtl_reserve(dev, &dev->vertex_stream, vertex_bytes, MTL_VERTEX_ALIGN)
			|| (index_bytes && !gs_mtl_reserve(dev, &dev->index_stream, index_bytes, MTL_INDEX_ALIGN)))
			return false;
		/* (the second may have submitted, after the first was sure) */
		if (serial == dev->serial)
			return true;
	}
}

/* ====================================================================
 * Passes and copies
 * ==================================================================== */

static id new_blit(id buffer)
{
	id pool = gs_mtl_pool_new();
	id blit = gs_mtl_send(gs_mtl_send(buffer, "blitCommandEncoder"), "retain");
	gs_mtl_pool_drain(pool);
	return blit;
}

static id draws_blit(gs_device_mtl* dev)
{
	if (!dev->blit)
	{
		end_encoding(dev);
		dev->blit = new_blit(draws_buffer(dev));
	}
	return dev->blit;
}

id gs_mtl_begin_upload(gs_device_mtl* dev, gs_texture_mtl* t)
{
	gs_mtl_slot* slot = &dev->slots[dev->slot];
	if (t->use_serial == dev->serial)
		return draws_blit(dev);
	/* ahead of the submission's draws, none of which uses it so far */
	if (!slot->uploads)
		slot->uploads = new_command_buffer(dev);
	if (!dev->upload_blit)
		dev->upload_blit = new_blit(slot->uploads);
	return dev->upload_blit;
}

id gs_mtl_begin_copy(gs_device_mtl* dev, gs_texture_mtl* src, gs_texture_mtl* dst)
{
	src->use_serial = dev->serial;
	if (dst)
		dst->use_serial = dev->serial;
	return draws_blit(dev);
}

void gs_mtl_forget(gs_device_mtl* dev, gs_texture_mtl* t)
{
	/* (its address may be another's next) */
	if (dev->pass_rt == t || dev->pass_ds == t)
		end_encoding(dev);
}

/* How a target's content comes into a pass, which has it from then on */
static gs_mtl_uint take_load(gs_texture_mtl* t)
{
	gs_mtl_uint load = MTL_LOAD_LOAD;
	if (t->base.m_state == GS_TEXSTATE_CLEARED)
		load = MTL_LOAD_CLEAR;
	else if (t->base.m_state == GS_TEXSTATE_INVALIDATED)
	{
		/* Nobody cares for what is in it, but it may be shown or sampled
		 * past what is drawn into it. Not to care leaves a tile GPU's
		 * tiles with whatever was in them; zero costs it the same. */
		load                        = MTL_LOAD_CLEAR;
		t->base.m_clear_value.color = 0; /* (0.0f as a depth) */
	}
	t->base.m_state = GS_TEXSTATE_DIRTY;
	return load;
}

static void begin_pass(gs_device_mtl* dev, gs_texture_mtl* rt, gs_texture_mtl* ds, int stencil)
{
	const gs_texture* size = rt ? &rt->base : &ds->base;
	gs_mtl_viewport viewport;
	id pool, desc;

	end_encoding(dev);
	pool = gs_mtl_pool_new();
	desc = gs_mtl_send((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor");
	if (rt)
	{
		id color             = gs_mtl_send_uint(gs_mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
		const gs_mtl_uint load = take_load(rt);
		gs_mtl_set_id(color, "setTexture:", rt->tex);
		gs_mtl_set(color, "setLoadAction:", load);
		gs_mtl_set(color, "setStoreAction:", MTL_STORE_STORE);
		if (load == MTL_LOAD_CLEAR)
		{
			const u32 c = rt->base.m_clear_value.color;
			gs_mtl_color clear;
			clear.red   = (double)(c & 0xFFu) / 255.0;
			clear.green = (double)((c >> 8) & 0xFFu) / 255.0;
			clear.blue  = (double)((c >> 16) & 0xFFu) / 255.0;
			clear.alpha = (double)(c >> 24) / 255.0;
			((void (*)(id, SEL, gs_mtl_color))GS_MTL_MESSAGE)(color, GS_MTL_SEL("setClearColor:"), clear);
		}
		rt->use_serial = dev->serial;
	}
	if (ds)
	{
		id depth             = gs_mtl_send(desc, "depthAttachment");
		id bits              = gs_mtl_send(desc, "stencilAttachment");
		const gs_mtl_uint load = take_load(ds);
		gs_mtl_set_id(depth, "setTexture:", ds->tex);
		gs_mtl_set(depth, "setLoadAction:", load);
		gs_mtl_set(depth, "setStoreAction:", MTL_STORE_STORE);
		if (load == MTL_LOAD_CLEAR)
			gs_mtl_set_double(depth, "setClearDepth:", (double)ds->base.m_clear_value.depth);
		/* the stencil is a test's, for a pass or two */
		gs_mtl_set_id(bits, "setTexture:", ds->tex);
		gs_mtl_set(bits, "setLoadAction:", stencil == MTL_NO_STENCIL ? MTL_LOAD_DONT_CARE
			: stencil == MTL_STENCIL_LOAD ? MTL_LOAD_LOAD : MTL_LOAD_CLEAR);
		gs_mtl_set(bits, "setStoreAction:", stencil == MTL_NO_STENCIL ? MTL_STORE_DONT_CARE : MTL_STORE_STORE);
		((void (*)(id, SEL, unsigned))GS_MTL_MESSAGE)(bits, GS_MTL_SEL("setClearStencil:"),
			stencil == MTL_STENCIL_CLEAR_1 ? 1u : 0u);
		ds->use_serial = dev->serial;
	}
	dev->pass = gs_mtl_send(gs_mtl_send_id(draws_buffer(dev), "renderCommandEncoderWithDescriptor:", desc), "retain");
	gs_mtl_pool_drain(pool);
	dev->pass_rt      = rt;
	dev->pass_ds      = ds;
	dev->pass_stencil = stencil != MTL_NO_STENCIL;
	dev->passes++;

	memset(&dev->bound, 0, sizeof(dev->bound));
	/* (rows go down a target as its memory does: gen_air.py turns clip
	 * space over) */
	viewport.x      = 0.0;
	viewport.y      = 0.0;
	viewport.width  = (double)size->m_size.x;
	viewport.height = (double)size->m_size.y;
	viewport.znear  = 0.0;
	viewport.zfar   = 1.0;
	((void (*)(id, SEL, gs_mtl_viewport))GS_MTL_MESSAGE)(dev->pass, GS_MTL_SEL("setViewport:"), viewport);
}

/* A pass on rt and ds (either may be NULL): the one that is open if it will
 * do. loose: one with a depth buffer as well will, which the draw then
 * leaves alone. */
static void set_targets(gs_device_mtl* dev, gs_texture_mtl* rt, gs_texture_mtl* ds, int stencil, bool loose)
{
	if (dev->pass && dev->pass_rt == rt && (dev->pass_ds == ds || (loose && rt && !ds)) && stencil == MTL_NO_STENCIL
		&& (!rt || rt->base.m_state == GS_TEXSTATE_DIRTY) && (!ds || ds->base.m_state == GS_TEXSTATE_DIRTY))
		return;
	begin_pass(dev, rt, ds, stencil);
}

/* t sampled by what comes next: not what the open pass draws into, unless
 * that is the point */
static void before_read(gs_device_mtl* dev, gs_texture_mtl* t)
{
	gs_mtl_commit_clear(dev, t);
	if (dev->pass_rt == t || dev->pass_ds == t)
		end_encoding(dev);
	t->use_serial = dev->serial;
}

void gs_mtl_commit_clear(gs_device_mtl* dev, gs_texture_mtl* t)
{
	if (t->base.m_state == GS_TEXSTATE_DIRTY)
		return;
	if (t->base.m_type != GS_TEXTYPE_TEXTURE)
	{
		const bool depth = t->base.m_type == GS_TEXTYPE_DEPTH_STENCIL;
		begin_pass(dev, depth ? NULL : t, depth ? t : NULL, MTL_NO_STENCIL);
	}
	t->base.m_state = GS_TEXSTATE_DIRTY;
}

/* ====================================================================
 * What an encoder has set
 * ==================================================================== */

static void set_pipeline(gs_device_mtl* dev, id pipeline)
{
	if (dev->bound.pipeline == pipeline)
		return;
	dev->bound.pipeline = pipeline;
	((void (*)(id, SEL, id))GS_MTL_MESSAGE)(dev->pass, s_sel.set_pipeline, pipeline);
}

static void set_depth_state(gs_device_mtl* dev, u32 which)
{
	/* (the default of an encoder is no test and no write) */
	id state = dev->depth_states[which];
	if (!dev->pass_ds || dev->bound.depth == state)
		return;
	dev->bound.depth = state;
	((void (*)(id, SEL, id))GS_MTL_MESSAGE)(dev->pass, s_sel.set_depth, state);
	if (!dev->bound.stencil_ref_set)
	{
		dev->bound.stencil_ref_set = true;
		((void (*)(id, SEL, unsigned))GS_MTL_MESSAGE)(dev->pass, s_sel.set_stencil_ref, 1u);
	}
}

/* r of a target of w by h, or all of it; false if that is nothing */
static bool set_scissor(gs_device_mtl* dev, const gs_recti* r, int w, int h)
{
	gs_recti c;
	gs_mtl_rect m;
	c.x = r && r->x > 0 ? r->x : 0;
	c.y = r && r->y > 0 ? r->y : 0;
	c.z = r && r->z < w ? r->z : w;
	c.w = r && r->w < h ? r->w : h;
	if (c.z <= c.x || c.w <= c.y)
		return false;
	if (!memcmp(&dev->bound.scissor, &c, sizeof(c)))
		return true;
	dev->bound.scissor = c;
	m.x      = (gs_mtl_uint)c.x;
	m.y      = (gs_mtl_uint)c.y;
	m.width  = (gs_mtl_uint)(c.z - c.x);
	m.height = (gs_mtl_uint)(c.w - c.y);
	((void (*)(id, SEL, gs_mtl_rect))GS_MTL_MESSAGE)(dev->pass, s_sel.set_scissor, m);
	return true;
}

static void set_vertices(gs_device_mtl* dev, u32 offset)
{
	if (!dev->bound.vertices_set)
	{
		dev->bound.vertices_set = true;
		((void (*)(id, SEL, id, gs_mtl_uint, gs_mtl_uint))GS_MTL_MESSAGE)(dev->pass, s_sel.set_vertex_buffer,
			(id)dev->vertex_stream.buffer, offset, GS_MTL_VS_VERTICES);
	}
	else if (dev->bound.vertex_offset != offset)
		((void (*)(id, SEL, gs_mtl_uint, gs_mtl_uint))GS_MTL_MESSAGE)(dev->pass, s_sel.set_vertex_offset, offset,
			GS_MTL_VS_VERTICES);
	dev->bound.vertex_offset = offset;
}

static void set_texture(gs_device_mtl* dev, u32 i, const gs_texture_mtl* t)
{
	id tex = t ? t->tex : MTLT(dev->null_texture)->tex;
	if (dev->bound.textures[i] == tex)
		return;
	dev->bound.textures[i] = tex;
	((void (*)(id, SEL, id, gs_mtl_uint))GS_MTL_MESSAGE)(dev->pass, s_sel.set_fragment_texture, tex, i);
}

static void set_sampler(gs_device_mtl* dev, u32 key)
{
	id sampler = dev->samplers[key];
	if (dev->bound.sampler == sampler)
		return;
	dev->bound.sampler = sampler;
	((void (*)(id, SEL, id, gs_mtl_uint))GS_MTL_MESSAGE)(dev->pass, s_sel.set_fragment_sampler, sampler, 0);
}

/* Constants go into the command buffer itself: they are small */
static void set_constants(gs_device_mtl* dev, SEL stage, const void* data, u32 size, u32 index)
{
	((void (*)(id, SEL, const void*, gs_mtl_uint, gs_mtl_uint))GS_MTL_MESSAGE)(dev->pass, stage, data, size, index);
}

/* ====================================================================
 * The utility passes
 * ==================================================================== */

/* A pass's constants, as its uniforms lie in cb_util (dk_glsl.h) */
typedef struct gs_mtl_clut_constants
{
	u32 offset[3];
	float scale;
	float sample_at;
	u32 pad[3];
} gs_mtl_clut_constants;

typedef struct gs_mtl_index_constants
{
	u32 sbw, dbw;
	float scale;
	u32 page_offset;
} gs_mtl_index_constants;

typedef struct gs_mtl_downsample_constants
{
	s32 clamp_min[2];
	s32 factor;
	float weight;
} gs_mtl_downsample_constants;

typedef struct gs_mtl_pass
{
	u32 ps;
	u32 color_mask;
	bool blend;
	bool linear;
	const void* constants;
	u32 constants_size;
} gs_mtl_pass;

static const gs_rectf s_mtl_no_rect = {0.0f, 0.0f, 0.0f, 0.0f};

static u32 target_format(const gs_texture_mtl* t)
{
	switch (t ? t->base.m_format : GS_TEX_INVALID)
	{
		case GS_TEX_COLOR:
			return GS_MTL_TARGET_RGBA8;
		case GS_TEX_COLOR_CLIP:
			return GS_MTL_TARGET_RGBA16;
		case GS_TEX_UNORM8:
			return GS_MTL_TARGET_R8;
		case GS_TEX_UINT16:
			return GS_MTL_TARGET_R16UI;
		case GS_TEX_UINT32:
			return GS_MTL_TARGET_R32UI;
		default:
			break;
	}
	return GS_MTL_TARGET_NONE;
}

/* The pipeline state of a utility pass; NULL (logged) if there is none */
static id utility_pipeline(gs_device_mtl* dev, u32 ps, const gs_texture_mtl* rt, bool depth, u32 mask, bool blend)
{
	gs_mtl_pipeline_key k;
	/* (all of them are in the cover) */
	gs_mtl_pipeline_key_make_bits(&k, ps, target_format(rt), depth, mask, blend ? GS_MTL_BLEND_OVER : 0);
	return gs_mtl_pipelines_make(&dev->pipelines, &k);
}

/* The quad of dst in a target of w by h, sampling src: row 0, at the bottom
 * of the shaders' clip space, is a texture's first */
static void make_quad(gs_mtl_vertex_pt1 v[4], const gs_rectf* src, const gs_rectf* dst, float w, float h)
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

/* count quads of four vertices, the ring's at offset, drawn: the fixed
 * indices make two triangles of each */
static void draw_quads(gs_device_mtl* dev, u32 offset, u32 count)
{
	set_vertices(dev, offset);
	((void (*)(id, SEL, gs_mtl_uint, gs_mtl_uint, gs_mtl_uint, id, gs_mtl_uint))GS_MTL_MESSAGE)(dev->pass,
		s_sel.draw_indexed, MTL_PRIMITIVE_TRIANGLE, count * 6, MTL_INDEX_UINT16, dev->expand_indices, 0);
	dev->draws++;
}

/* sTex drawn over dRect of dTex by a pass */
static void stretch(gs_device_mtl* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex, const gs_rectf* dRect,
	const gs_mtl_pass* pass)
{
	const bool depth   = dTex->m_type == GS_TEXTYPE_DEPTH_STENCIL;
	gs_texture_mtl* d  = MTLT(dTex);
	id pipeline        = utility_pipeline(dev, pass->ps, depth ? NULL : d, depth, pass->color_mask, pass->blend);
	u8* vertices;

	if (!pipeline || !make_sure(dev, 4 * MTL_VERTEX_SIZE, 0))
		return;
	before_read(dev, MTLT(sTex));
	set_targets(dev, depth ? NULL : d, depth ? d : NULL, MTL_NO_STENCIL, false);
	if (!set_scissor(dev, NULL, dTex->m_size.x, dTex->m_size.y))
		return;
	set_pipeline(dev, pipeline);
	set_depth_state(dev, MTL_DEPTH_WRITE);
	set_texture(dev, 0, MTLT(sTex));
	set_sampler(dev, pass->linear ? 4 : 0);
	if (pass->constants_size)
		set_constants(dev, s_sel.set_fragment_bytes, pass->constants, pass->constants_size, GS_MTL_PS_UTIL);

	vertices = gs_mtl_stream_reserve(&dev->vertex_stream, 4 * MTL_VERTEX_SIZE, MTL_VERTEX_ALIGN);
	make_quad((gs_mtl_vertex_pt1*)vertices, sRect, dRect, (float)dTex->m_size.x, (float)dTex->m_size.y);
	draw_quads(dev, gs_mtl_stream_commit(&dev->vertex_stream, 4 * MTL_VERTEX_SIZE), 1);
}

static void convert(gs_device_mtl* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex, const gs_rectf* dRect,
	u32 ps, bool linear, const void* constants, u32 constants_size)
{
	gs_mtl_pass pass;
	pass.ps             = ps;
	pass.color_mask     = 0xF;
	pass.blend          = false;
	pass.linear         = linear;
	pass.constants      = constants;
	pass.constants_size = constants_size;
	stretch(dev, sTex, sRect, dTex, dRect, &pass);
}

static void mtl_dev_stretch_rect(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, int shader, bool linear)
{
	gs_mtl_pass pass;
	pass.ps             = GS_MTL_PS_CONVERT + (u32)shader;
	pass.color_mask     = gs_shader_convert_write_mask(shader) & 0xF;
	pass.blend          = false;
	pass.linear         = linear;
	pass.constants      = NULL;
	pass.constants_size = 0;
	stretch(MTLD(d), sTex, sRect, dTex, dRect, &pass);
}

static void mtl_dev_stretch_rect_mask(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, bool red, bool green, bool blue, bool alpha, int shader)
{
	gs_mtl_pass pass;
	pass.ps             = GS_MTL_PS_CONVERT + (u32)shader;
	pass.color_mask     = (red ? 1u : 0u) | (green ? 2u : 0u) | (blue ? 4u : 0u) | (alpha ? 8u : 0u);
	pass.blend          = false;
	pass.linear         = false;
	pass.constants      = NULL;
	pass.constants_size = 0;
	stretch(MTLD(d), sTex, sRect, dTex, dRect, &pass);
}

static void mtl_dev_update_clut_texture(gs_device* d, gs_texture* sTex, float sScale, float sSample, u32 offsetX,
	u32 offsetY, gs_texture* dTex, u32 dOffset, u32 dSize)
{
	gs_mtl_clut_constants cb;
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
	convert(MTLD(d), sTex, &s_mtl_no_rect, dTex, &dRect,
		GS_MTL_PS_CONVERT + (dSize == 16 ? GS_SHADER_CONVERT_CLUT_4 : GS_SHADER_CONVERT_CLUT_8), true, &cb, sizeof(cb));
}

static void mtl_dev_convert_to_indexed_texture(gs_device* d, gs_texture* sTex, float sScale, u32 offsetX, u32 offsetY,
	u32 SBW, u32 SPSM, gs_texture* dTex, u32 DBW, u32 DPSM)
{
	gs_mtl_index_constants cb;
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
	convert(MTLD(d), sTex, &s_mtl_no_rect, dTex, &dRect, GS_MTL_PS_CONVERT + GS_SHADER_CONVERT_RGBA_TO_8I, false, &cb,
		sizeof(cb));
}

static void mtl_dev_filtered_downsample_texture(gs_device* d, gs_texture* sTex, gs_texture* dTex, u32 factor,
	const gs_point* clamp_min, const gs_rectf* dRect)
{
	gs_mtl_downsample_constants cb;
	cb.clamp_min[0] = clamp_min->x;
	cb.clamp_min[1] = clamp_min->y;
	cb.factor       = (s32)factor;
	cb.weight       = (float)(factor * factor);
	convert(MTLD(d), sTex, &s_mtl_no_rect, dTex, dRect, GS_MTL_PS_CONVERT + GS_SHADER_CONVERT_DOWNSAMPLE_COPY, false,
		&cb, sizeof(cb));
}

static void mtl_dev_move_texels(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_rectf* dRect,
	const MoveTexelsConstants* cb)
{
	convert(MTLD(d), sTex, &s_mtl_no_rect, dTex, dRect, GS_MTL_PS_CONVERT + GS_SHADER_CONVERT_MOVE_TEXELS, false, cb,
		sizeof(*cb));
}

static void mtl_vr_range(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_rectf* dRect,
	const gs_vr_range_constants* cb)
{
	convert(MTLD(d), sTex, &s_mtl_no_rect, dTex, dRect, GS_MTL_PS_VR, false, cb, sizeof(*cb));
}

static void mtl_vr_eye(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_rectf* dRect,
	const gs_vr_eye_constants* cb)
{
	static const gs_rectf unit = {0.0f, 0.0f, 1.0f, 1.0f};
	convert(MTLD(d), sTex, &unit, dTex, dRect, GS_MTL_PS_VR + 1, true, cb, sizeof(*cb));
}

static const struct gs_vr_ops s_mtl_vr_ops = {mtl_vr_range, mtl_vr_eye};

/* A run of rects of one source, sampler and mask: one draw */
static void multi_stretch(gs_device_mtl* dev, const gs_multi_stretch_rect* rects, u32 count, gs_texture* dTex, int shader)
{
	const bool depth  = dTex->m_type == GS_TEXTYPE_DEPTH_STENCIL;
	gs_texture_mtl* d = MTLT(dTex);
	id pipeline       = utility_pipeline(dev, GS_MTL_PS_CONVERT + (u32)shader, depth ? NULL : d, depth, rects[0].wmask.wrgba,
		false);
	gs_mtl_vertex_pt1* v;
	u32 i;

	if (!pipeline || !make_sure(dev, count * 4 * MTL_VERTEX_SIZE, 0))
		return;
	before_read(dev, MTLT(rects[0].src));
	set_targets(dev, depth ? NULL : d, depth ? d : NULL, MTL_NO_STENCIL, false);
	if (!set_scissor(dev, NULL, dTex->m_size.x, dTex->m_size.y))
		return;
	set_pipeline(dev, pipeline);
	set_depth_state(dev, MTL_DEPTH_WRITE);
	set_texture(dev, 0, MTLT(rects[0].src));
	set_sampler(dev, rects[0].linear ? 4 : 0);

	v = (gs_mtl_vertex_pt1*)gs_mtl_stream_reserve(&dev->vertex_stream, count * 4 * MTL_VERTEX_SIZE, MTL_VERTEX_ALIGN);
	for (i = 0; i < count; i++)
		make_quad(v + i * 4, &rects[i].src_rect, &rects[i].dst_rect, (float)dTex->m_size.x, (float)dTex->m_size.y);
	draw_quads(dev, gs_mtl_stream_commit(&dev->vertex_stream, count * 4 * MTL_VERTEX_SIZE), count);
}

static void mtl_dev_draw_multi_stretch_rects(gs_device* d, const gs_multi_stretch_rect* rects, u32 num_rects,
	gs_texture* dTex, int shader)
{
	/* (as many quads as the fixed indices make) */
	const u32 most = GS_DEVICE_EXPAND_BUFFER_SIZE / (6 * (u32)sizeof(u16));
	u32 first      = 0;
	while (first < num_rects)
	{
		u32 n = 1;
		while (first + n < num_rects && n < most && rects[first + n].src == rects[first].src
			&& rects[first + n].linear == rects[first].linear
			&& rects[first + n].wmask.wrgba == rects[first].wmask.wrgba)
			n++;
		multi_stretch(MTLD(d), rects + first, n, dTex, shader);
		first += n;
	}
}

static void copy_texture(gs_device_mtl* dev, gs_texture_mtl* s, gs_texture_mtl* t, const gs_recti* r, u32 x, u32 y)
{
	gs_mtl_size size;
	gs_mtl_origin from, to;
	from.x      = (gs_mtl_uint)r->x;
	from.y      = (gs_mtl_uint)r->y;
	from.z      = 0;
	size.width  = (gs_mtl_uint)(r->z - r->x);
	size.height = (gs_mtl_uint)(r->w - r->y);
	size.depth  = 1;
	to.x        = x;
	to.y        = y;
	to.z        = 0;
	((void (*)(id, SEL, id, gs_mtl_uint, gs_mtl_uint, gs_mtl_origin, gs_mtl_size, id, gs_mtl_uint, gs_mtl_uint,
		gs_mtl_origin))GS_MTL_MESSAGE)(gs_mtl_begin_copy(dev, s, t),
		GS_MTL_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
			"toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
		s->tex, 0, 0, from, size, t->tex, 0, 0, to);
}

static void mtl_dev_copy_rect(gs_device* d, gs_texture* sTex, gs_texture* dTex, const gs_recti* r, u32 destX, u32 destY)
{
	gs_device_mtl* dev = MTLD(d);
	if (r->z <= r->x || r->w <= r->y)
		return;
	gs_mtl_commit_clear(dev, MTLT(sTex));
	if (destX == 0 && destY == 0 && r->z - r->x == dTex->m_size.x && r->w - r->y == dTex->m_size.y)
		dTex->m_state = GS_TEXSTATE_DIRTY; /* all of it written over */
	else
		gs_mtl_commit_clear(dev, MTLT(dTex));
	copy_texture(dev, MTLT(sTex), MTLT(dTex), r, destX, destY);
}

static void set_clear_color(gs_texture* t, u32 c)
{
	t->m_state             = GS_TEXSTATE_CLEARED;
	t->m_clear_value.color = c;
}

static void mtl_dev_do_merge(gs_device* d, gs_texture* sTex[3], gs_rectf* sRect, gs_texture* dTex, gs_rectf* dRect,
	const GSRegPMODE* PMODE, const GSRegEXTBUF* EXTBUF, u32 c, bool linear)
{
	static const gs_rectf full_r = {0.0f, 0.0f, 1.0f, 1.0f};
	gs_device_mtl* dev           = MTLD(d);
	const bool feedback_write_2  = PMODE->EN2 && sTex[2] != NULL && EXTBUF->FBIN == 1;
	const bool feedback_write_1  = PMODE->EN1 && sTex[2] != NULL && EXTBUF->FBIN == 0;
	const bool feedback_write_2_but_blend_bg = feedback_write_2 && PMODE->SLBG == 1;
	s32 yuv[4];

	yuv[0] = (s32)EXTBUF->EMODA;
	yuv[1] = (s32)EXTBUF->EMODC;
	yuv[2] = yuv[3] = 0;

	/* The two circuits (sTex[0] over sTex[1]) onto the background colour,
	 * and what the feedback write takes into sTex[2] */
	set_clear_color(dTex, c);

	if (sTex[1] && (PMODE->SLBG == 0 || feedback_write_2_but_blend_bg))
		mtl_dev_stretch_rect(d, sTex[1], &sRect[1], dTex, PMODE->SLBG ? &dRect[2] : &dRect[1], GS_SHADER_CONVERT_COPY,
			linear);

	if (feedback_write_2)
		convert(dev, dTex, &full_r, sTex[2], &dRect[2], GS_MTL_PS_CONVERT + GS_SHADER_CONVERT_YUV, linear, yuv,
			sizeof(yuv));

	/* The background again, for the merge itself */
	if (feedback_write_2_but_blend_bg)
		set_clear_color(dTex, c);

	if (sTex[0])
	{
		/* by a constant alpha, or twice the circuit's own */
		gs_mtl_pass pass;
		float bg[4];
		int i;
		for (i = 0; i < 4; i++)
			bg[i] = (float)((c >> (i * 8)) & 0xFFu) * (1.0f / 255.0f);
		pass.ps             = GS_MTL_PS_MERGE + (PMODE->MMOD == 1 ? 1 : 0);
		pass.color_mask     = 0xF;
		pass.blend          = true;
		pass.linear         = linear;
		pass.constants      = PMODE->MMOD == 1 ? bg : NULL;
		pass.constants_size = PMODE->MMOD == 1 ? sizeof(bg) : 0;
		stretch(dev, sTex[0], &sRect[0], dTex, &dRect[0], &pass);
	}

	if (feedback_write_1)
		convert(dev, dTex, &full_r, sTex[2], &dRect[2], GS_MTL_PS_CONVERT + GS_SHADER_CONVERT_YUV, linear, yuv,
			sizeof(yuv));
}

static void mtl_dev_do_interlace(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, int shader, bool linear, const gs_rectf* zrh)
{
	convert(MTLD(d), sTex, sRect, dTex, dRect, GS_MTL_PS_INTERLACE + (u32)shader, linear, zrh, sizeof(*zrh));
}

/* ====================================================================
 * The HW draw
 * ==================================================================== */

/* The rect of r over a target of w by h, as floats: [0, 1] */
static void norm_rect(gs_rectf* out, const gs_recti* r, int w, int h)
{
	out->x = (float)r->x / (float)w;
	out->y = (float)r->y / (float)h;
	out->z = (float)r->z / (float)w;
	out->w = (float)r->w / (float)h;
}

static void float_rect(gs_rectf* out, const gs_recti* r)
{
	out->x = (float)r->x;
	out->y = (float)r->y;
	out->z = (float)r->z;
	out->w = (float)r->w;
}

/* The colour clip target resolved over area into rt, and done with */
static void colclip_resolve(gs_device_mtl* dev, gs_texture* hdr_rt, gs_texture* rt, const gs_recti* area)
{
	gs_rectf dRect, sRect;
	float_rect(&dRect, area);
	norm_rect(&sRect, area, rt->m_size.x, rt->m_size.y);
	mtl_dev_stretch_rect(&dev->base, hdr_rt, &sRect, rt, &dRect, GS_SHADER_CONVERT_COLCLIP_RESOLVE, false);
	gs_device_recycle(&dev->base, hdr_rt);
	dev->base.m_colclip_rt = NULL;
}

/* The stencil set where the target's alpha passes, over the draw's area */
static void setup_date(gs_device_mtl* dev, gs_texture* rt, gs_texture* ds, const gs_recti* area, const gs_recti* scissor,
	int datm)
{
	id pipeline = utility_pipeline(dev, GS_MTL_PS_CONVERT + (u32)gs_set_datm_shader(datm), NULL, true, 0, false);
	gs_rectf src, dst;
	u8* vertices;
	if (!pipeline || !make_sure(dev, 4 * MTL_VERTEX_SIZE, 0))
		return;
	before_read(dev, MTLT(rt));
	set_targets(dev, NULL, MTLT(ds), MTL_STENCIL_CLEAR_0, false);
	if (!set_scissor(dev, scissor, ds->m_size.x, ds->m_size.y))
		return;
	set_pipeline(dev, pipeline);
	set_depth_state(dev, MTL_DEPTH_STENCIL);
	set_texture(dev, 0, MTLT(rt));
	set_sampler(dev, 0);

	norm_rect(&src, area, ds->m_size.x, ds->m_size.y);
	float_rect(&dst, area);
	vertices = gs_mtl_stream_reserve(&dev->vertex_stream, 4 * MTL_VERTEX_SIZE, MTL_VERTEX_ALIGN);
	make_quad((gs_mtl_vertex_pt1*)vertices, &src, &dst, (float)ds->m_size.x, (float)ds->m_size.y);
	draw_quads(dev, gs_mtl_stream_commit(&dev->vertex_stream, 4 * MTL_VERTEX_SIZE), 1);
}

/* A draw, for its passes: where its vertices and indices are, and what it
 * samples */
typedef struct gs_mtl_draw
{
	const gs_hw_draw_config* config;
	gs_texture_mtl *rt, *ds, *tex, *pal;
	id indices;
	u32 index_offset;
	u32 vertex_offset;
	gs_mtl_uint primitive;
	int stencil;    /* of the first pass: MTL_*STENCIL* */
	u32 depth_state;
	gs_hw_ps_selector ps;
	u32 mask;
	const gs_hw_blend_state* blend;
} gs_mtl_draw;

/* Everything a draw into rt sets but its target's texture, the encoder on
 * its targets */
static void set_draw_state(gs_device_mtl* dev, const gs_mtl_draw* draw, id pipeline)
{
	const gs_hw_draw_config* config = draw->config;
	const gs_hw_blend_state* b      = draw->blend;
	u32 key[8];

	set_pipeline(dev, pipeline);
	set_depth_state(dev, draw->ds ? draw->depth_state : MTL_DEPTH_NONE);
	set_vertices(dev, draw->vertex_offset);
	if (!dev->bound.vs_cb_valid || memcmp(&dev->vs_cb, &config->cb_vs, sizeof(config->cb_vs)))
	{
		memcpy(&dev->vs_cb, &config->cb_vs, sizeof(config->cb_vs));
		dev->bound.vs_cb_valid = true;
		set_constants(dev, s_sel.set_vertex_bytes, &dev->vs_cb, sizeof(dev->vs_cb), GS_MTL_VS_CB);
	}
	if (!dev->bound.ps_cb_valid || memcmp(&dev->ps_cb, &config->cb_ps, sizeof(config->cb_ps)))
	{
		memcpy(&dev->ps_cb, &config->cb_ps, sizeof(config->cb_ps));
		dev->bound.ps_cb_valid = true;
		set_constants(dev, s_sel.set_fragment_bytes, &dev->ps_cb, sizeof(dev->ps_cb), GS_MTL_PS_CB);
	}
	gs_dynamic_key_pack(&draw->ps, config->vs, key);
	key[4] |= (u32)config->vs.expand << 2;
	key[5] = draw->tex && draw->tex->base.m_format == GS_TEX_UNORM8 ? GS_MTL_KEY_SRC_RED : 0;
	if (draw->primitive == MTL_PRIMITIVE_LINE)
		key[5] |= GS_MTL_KEY_LINES;
	if (!dev->bound.key_valid || memcmp(key, dev->key, sizeof(key)))
	{
		memcpy(dev->key, key, sizeof(key));
		dev->bound.key_valid = true;
		set_constants(dev, s_sel.set_vertex_bytes, key, sizeof(key), GS_MTL_KEY_CB);
		set_constants(dev, s_sel.set_fragment_bytes, key, sizeof(key), GS_MTL_KEY_CB);
	}
	set_texture(dev, 0, draw->tex);
	set_sampler(dev, config->sampler.key);
	set_texture(dev, 1, draw->pal);
	if (b->enable && b->constant_enable && (!dev->bound.blend_constant_set || dev->bound.blend_constant != b->constant))
	{
		const float c = (float)b->constant / 128.0f;
		dev->bound.blend_constant     = b->constant;
		dev->bound.blend_constant_set = true;
		((void (*)(id, SEL, float, float, float, float))GS_MTL_MESSAGE)(dev->pass, s_sel.set_blend_color, c, c, c, c);
	}
}

static void draw_range(gs_device_mtl* dev, const gs_mtl_draw* draw, u32 first, u32 count)
{
	((void (*)(id, SEL, gs_mtl_uint, gs_mtl_uint, gs_mtl_uint, id, gs_mtl_uint))GS_MTL_MESSAGE)(dev->pass,
		s_sel.draw_indexed, draw->primitive, count, MTL_INDEX_UINT16, draw->indices,
		draw->index_offset + first * (u32)sizeof(u16));
	dev->draws++;
}

/* The draw's own pipeline state, or the cover's while it is not there.
 * *copied: the cover draws more channels than the draw does. */
static id draw_pipeline(gs_device_mtl* dev, const gs_mtl_draw* draw, bool depth, bool* copied)
{
	const u32 ps = gs_mtl_tfx_ps(&draw->ps, dev->read);
	gs_mtl_pipeline_key own, cover;
	id state;
	*copied = false;
	gs_mtl_pipeline_key_make(&own, ps, target_format(draw->rt), depth, draw->mask, draw->blend);
	/* (a function that reads the attachment has no second colour: it has
	 * done with the alpha what the blend would by it) */
	if (dev->read == GS_MTL_READ_FETCH && own.blend && gs_mtl_ps_reads_target(&draw->ps)
		&& GS_MTL_BLEND_SRC_A(own.blend) == GS_HW_BLEND_SRC1_ALPHA)
		gs_mtl_pipeline_key_make_bits(&own, ps, own.target, depth, own.mask,
			(own.blend & ~0x0FF00000u) | (GS_HW_BLEND_CONST_ONE << 20) | (GS_HW_BLEND_CONST_ZERO << 24));
	if (dev->test_mode == MTL_TEST_SYNC)
		return gs_mtl_pipelines_make(&dev->pipelines, &own);
	cover = own;
	*copied = gs_mtl_pipeline_key_covered(&cover);
	if (memcmp(&own, &cover, sizeof(own)))
	{
		state = dev->test_mode == MTL_TEST_COVER ? NULL : gs_mtl_pipelines_find(&dev->pipelines, &own);
		if (state)
		{
			*copied = false;
			return state;
		}
		dev->draws_covered++;
	}
	return gs_mtl_pipelines_make(&dev->pipelines, &cover);
}

/* The next part of a draw is count indices from first on: a primitive,
 * a run of them, or all */
static u32 next_part(const gs_hw_draw_config* config, bool split, u32* n, u32 first)
{
	if (split && config->drawlist)
		return *n < config->drawlist_count ? config->drawlist[(*n)++] * config->indices_per_prim : 0;
	if (split && config->require_full_barrier)
		return first < config->nindices ? config->indices_per_prim : 0;
	return first < config->nindices ? config->nindices - first : 0;
}

/* A blend of the cover's that writes channels the draw does not: each part
 * drawn into a copy of the target, the channels it does write put back */
static void draw_through_copy(gs_device_mtl* dev, const gs_mtl_draw* draw, id pipeline, bool reads, bool split)
{
	const gs_hw_draw_config* config = draw->config;
	gs_texture* rt                  = &draw->rt->base;
	gs_texture* copy = gs_device_create_render_target(&dev->base, rt->m_size.x, rt->m_size.y, rt->m_format, false);
	gs_mtl_draw to   = *draw;
	gs_recti area    = config->drawarea;
	gs_rectf dst, src;
	u32 first = 0, n = 0, count;
	if (!copy)
		return;
	area.x = area.x > 0 ? area.x : 0;
	area.y = area.y > 0 ? area.y : 0;
	area.z = area.z < rt->m_size.x ? area.z : rt->m_size.x;
	area.w = area.w < rt->m_size.y ? area.w : rt->m_size.y;
	if (area.z > area.x && area.w > area.y)
	{
		float_rect(&dst, &area);
		norm_rect(&src, &area, rt->m_size.x, rt->m_size.y);
		to.rt = MTLT(copy);
		while ((count = next_part(config, split, &n, first)) != 0)
		{
			mtl_dev_copy_rect(&dev->base, rt, copy, &area, (u32)area.x, (u32)area.y);
			set_targets(dev, MTLT(copy), draw->ds, draw->stencil == MTL_NO_STENCIL ? MTL_NO_STENCIL : MTL_STENCIL_LOAD, false);
			if (!set_scissor(dev, &config->scissor, rt->m_size.x, rt->m_size.y))
				break;
			set_draw_state(dev, &to, pipeline);
			set_texture(dev, 2, reads ? draw->rt : NULL);
			draw_range(dev, &to, first, count);
			mtl_dev_stretch_rect_mask(&dev->base, copy, &src, rt, &dst, (draw->mask & 1) != 0, (draw->mask & 2) != 0,
				(draw->mask & 4) != 0, (draw->mask & 8) != 0, GS_SHADER_CONVERT_COPY);
			first += count;
		}
	}
	gs_device_recycle(&dev->base, copy);
	dev->draws_copied++;
}

/* One pass of a draw: all of it, or part by part with what each reads of
 * the target made what those before it wrote */
static void send_draw(gs_device_mtl* dev, gs_mtl_draw* draw, gs_texture_mtl* read_from, bool self, bool split)
{
	const gs_hw_draw_config* config = draw->config;
	const gs_texture* size          = draw->rt ? &draw->rt->base : &draw->ds->base;
	u32 first = 0, n = 0, count;
	bool copied;
	id pipeline;

	set_targets(dev, draw->rt, draw->ds, draw->stencil, true);
	pipeline = draw_pipeline(dev, draw, dev->pass_ds != NULL, &copied);
	if (copied && pipeline)
	{
		if (dev->pass_ds && !draw->ds)
			pipeline = draw_pipeline(dev, draw, false, &copied);
		draw_through_copy(dev, draw, pipeline, read_from != NULL, split);
		draw->stencil = MTL_NO_STENCIL;
		return;
	}
	draw->stencil = MTL_NO_STENCIL;
	if (!pipeline || !set_scissor(dev, &config->scissor, size->m_size.x, size->m_size.y))
		return;
	set_draw_state(dev, draw, pipeline);
	set_texture(dev, 2, read_from);
	while ((count = next_part(config, split, &n, first)) != 0)
	{
		if (self)
			((void (*)(id, SEL))GS_MTL_MESSAGE)(dev->pass, s_sel.texture_barrier);
		draw_range(dev, draw, first, count);
		first += count;
	}
}

/* What of a pass the blend unit cannot do, the shader does */
static void settle_blend(const gs_device_mtl* dev, gs_hw_draw_config* config, gs_mtl_draw* draw)
{
	static const gs_hw_blend_state none = {{{0}}};
	if (dev->read != GS_MTL_READ_FETCH || !gs_mtl_blend_in_shader(&draw->ps, draw->blend))
		return;
	if (draw->blend->constant_enable)
		config->cb_ps.TA_MaxDepth_Af.w = (float)draw->blend->constant / 128.0f;
	draw->blend = &none;
}

static void draw_config(gs_device_mtl* dev, gs_hw_draw_config* config, gs_texture_mtl* rt, gs_texture_mtl* copy)
{
	const bool expand_buffer = config->vs.expand == GS_HW_VS_EXPAND_POINT || config->vs.expand == GS_HW_VS_EXPAND_SPRITE;
	const u32 vertex_bytes   = config->nverts * MTL_VERTEX_SIZE;
	const u32 index_bytes    = expand_buffer ? 0 : config->nindices * (u32)sizeof(u16);
	gs_texture_mtl* tex      = MTLT(config->tex);
	const bool tex_is_rt     = tex && tex == rt;
	/* (what a draw reads of its target as a texture) */
	const bool reads         = rt && dev->read == GS_MTL_READ_TEXTURE
		&& (config->require_one_barrier || config->require_full_barrier);
	const bool self          = dev->barriers && (reads || tex_is_rt);
	gs_texture_mtl* read_from = !reads ? NULL : dev->barriers ? rt : copy;
	gs_mtl_draw draw;

	if (!make_sure(dev, vertex_bytes + MTL_VERTEX_SIZE, index_bytes))
		return;

	memset(&draw, 0, sizeof(draw));
	draw.config    = config;
	draw.rt        = rt;
	draw.ds        = MTLT(config->ds);
	draw.tex       = tex_is_rt && !dev->barriers ? copy : tex;
	draw.pal       = MTLT(config->pal);
	draw.primitive = config->topology == GS_HW_TOPOLOGY_POINT ? MTL_PRIMITIVE_POINT
	               : config->topology == GS_HW_TOPOLOGY_LINE  ? MTL_PRIMITIVE_LINE
	                                                          : MTL_PRIMITIVE_TRIANGLE;
	draw.stencil   = config->destination_alpha == GS_HW_DATE_STENCIL ? MTL_STENCIL_LOAD
	               : config->destination_alpha != GS_HW_DATE_STENCIL_ONE ? MTL_NO_STENCIL
	               : dev->base.m_features.texture_barrier ? MTL_STENCIL_CLEAR_1 : MTL_STENCIL_LOAD;
	draw.ps          = config->ps;
	draw.mask        = config->colormask.wrgba;
	draw.blend       = &config->blend;
	draw.depth_state = config->depth.key & 31u;

	/* (one more, for the last vertex of lines to look past itself) */
	memcpy(gs_mtl_stream_reserve(&dev->vertex_stream, vertex_bytes + MTL_VERTEX_SIZE, MTL_VERTEX_ALIGN), config->verts,
		vertex_bytes);
	draw.vertex_offset = gs_mtl_stream_commit(&dev->vertex_stream, vertex_bytes);
	if (expand_buffer)
		draw.indices = dev->expand_indices;
	else
	{
		u16* to = (u16*)gs_mtl_stream_reserve(&dev->index_stream, index_bytes, MTL_INDEX_ALIGN);
		if (draw.primitive == MTL_PRIMITIVE_LINE)
		{
			/* the ends in the GS's order again (GS_MTL_KEY_LINES) */
			u32 i;
			for (i = 0; i + 1 < config->nindices; i += 2)
			{
				to[i]     = config->indices[i + 1];
				to[i + 1] = config->indices[i];
			}
		}
		else
			memcpy(to, config->indices, index_bytes);
		draw.indices      = (id)dev->index_stream.buffer;
		draw.index_offset = gs_mtl_stream_commit(&dev->index_stream, index_bytes);
	}

	if (draw.tex && draw.tex != rt)
		before_read(dev, draw.tex);
	if (draw.pal)
		before_read(dev, draw.pal);
	if (read_from && read_from != rt)
		before_read(dev, read_from);

	settle_blend(dev, config, &draw);
	send_draw(dev, &draw, read_from, self, dev->barriers);

	if (config->blend_multi_pass.enable)
	{
		draw.ps.blend_hw = config->blend_multi_pass.blend_hw;
		draw.ps.dither   = config->blend_multi_pass.dither;
		draw.blend       = &config->blend_multi_pass.blend;
		settle_blend(dev, config, &draw);
		send_draw(dev, &draw, read_from, self, dev->barriers);
	}

	if (config->alpha_second_pass.enable)
	{
		config->cb_ps.FogColor_AREF.w = config->alpha_second_pass.ps_aref;
		draw.ps          = config->alpha_second_pass.ps;
		draw.mask        = config->alpha_second_pass.colormask.wrgba;
		draw.blend       = &config->blend;
		draw.depth_state = config->alpha_second_pass.depth.key & 31u;
		settle_blend(dev, config, &draw);
		send_draw(dev, &draw, read_from, self, dev->barriers);
	}
}

/* A copy of the part of rt a draw changes, for the draw to read */
static gs_texture* clone_target(gs_device_mtl* dev, gs_texture* rt, const gs_recti* drawarea)
{
	gs_texture* copy = gs_device_create_texture(&dev->base, rt->m_size.x, rt->m_size.y, 1, rt->m_format, true);
	gs_recti r       = *drawarea;
	if (!copy)
		return NULL;
	r.x = r.x > 0 ? r.x : 0;
	r.y = r.y > 0 ? r.y : 0;
	r.z = r.z < rt->m_size.x ? r.z : rt->m_size.x;
	r.w = r.w < rt->m_size.y ? r.w : rt->m_size.y;
	mtl_dev_copy_rect(&dev->base, rt, copy, &r, (u32)r.x, (u32)r.y);
	return copy;
}

static void mtl_dev_render_hw(gs_device* d, struct GSHWDrawConfig* cfg)
{
	gs_device_mtl* dev        = MTLD(d);
	gs_hw_draw_config* config = (gs_hw_draw_config*)cfg;
	gs_texture* hdr_rt        = dev->base.m_colclip_rt;
	const gs_texture* sized   = config->rt ? config->rt : config->ds;
	gs_texture* copy          = NULL;
	gs_texture* rt;

	if (hdr_rt)
	{
		if (config->colclip_mode == GS_HW_COLCLIP_EARLY_RESOLVE)
		{
			colclip_resolve(dev, hdr_rt, config->rt, &config->colclip_update_area);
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
		float_rect(&dRect, &area);
		norm_rect(&sRect, &area, sized->m_size.x, sized->m_size.y);
		mtl_dev_stretch_rect(d, config->rt, &sRect, hdr_rt, &dRect, GS_SHADER_CONVERT_COLCLIP_INIT, false);
	}
	rt = hdr_rt ? hdr_rt : config->rt;

	/* (used as "bind rt" where there is no texture barrier, only where an
	 * effect reads it) */
	if (rt && dev->read == GS_MTL_READ_TEXTURE && !dev->barriers
		&& (config->require_one_barrier || config->require_full_barrier || (config->tex && config->tex == config->rt)))
		copy = clone_target(dev, rt, &config->drawarea);

	/* The destination alpha test's stencil. (Where the shader can test
	 * what is there, GS_HW_DATE_STENCIL_ONE only has it cleared, as its
	 * pass begins, for the first pixel to take.) */
	if (config->destination_alpha == GS_HW_DATE_STENCIL
		|| (config->destination_alpha == GS_HW_DATE_STENCIL_ONE && !dev->base.m_features.texture_barrier))
		setup_date(dev, rt, config->ds, &config->drawarea, &config->scissor, (int)config->datm);

	draw_config(dev, config, MTLT(rt), MTLT(copy));

	if (copy)
		gs_device_recycle(&dev->base, copy);

	if (hdr_rt)
	{
		/* (GSVector4i::runion) */
		gs_recti* u = &config->colclip_update_area;
		u->x = u->x < config->drawarea.x ? u->x : config->drawarea.x;
		u->y = u->y < config->drawarea.y ? u->y : config->drawarea.y;
		u->z = u->z > config->drawarea.z ? u->z : config->drawarea.z;
		u->w = u->w > config->drawarea.w ? u->w : config->drawarea.w;
		if (config->colclip_mode == GS_HW_COLCLIP_RESOLVE_ONLY || config->colclip_mode == GS_HW_COLCLIP_CONVERT_AND_RESOLVE)
			colclip_resolve(dev, hdr_rt, config->rt, &config->colclip_update_area);
	}

	config->colclip_mode = GS_HW_COLCLIP_NO_MODIFY;
}

/* ====================================================================
 * Presenting
 * ==================================================================== */

static int mtl_dev_begin_present(gs_device* d, bool frame_skip)
{
	(void)frame_skip;
	return MTLD(d)->lost ? GS_PRESENT_DEVICE_LOST : GS_PRESENT_OK;
}

static void mtl_dev_present_rect(gs_device* d, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect)
{
	gs_device_mtl* dev                                  = MTLD(d);
	const struct retro_hw_render_interface_metal* iface = dev->iface;
	const unsigned w                                    = (unsigned)sTex->m_size.x;
	const unsigned h                                    = (unsigned)sTex->m_size.y;
	unsigned index, mask, slots = 0;
	(void)dTex;
	(void)dRect;

	if (!sRect->z && !sRect->w)
	{
		/* Blanked: nothing of the core's is shown */
		iface->set_texture(iface->handle, NULL);
		video_cb(RETRO_HW_FRAME_BUFFER_VALID, w, h, 0);
		return;
	}

	/* The frame is handed over as it is, by reference: the frontend draws
	 * it from the texture itself, on the queue it was drawn on. Once the
	 * index comes round again, the texture it was given last is ours. */
	index = iface->get_sync_index(iface->handle);
	for (mask = iface->get_sync_index_mask(iface->handle); mask; mask >>= 1)
		slots++;
	if (slots < 1)
		slots = 1;
	if (index >= GS_MTL_SYNC_INDICES)
		index = 0;
	iface->wait_sync_index(iface->handle);
	dev->base.m_sync_slots = slots;
	dev->base.m_sync_waits++;

	gs_mtl_commit_clear(dev, MTLT(sTex));
	gs_mtl_submit(dev);
	dev->present_submitted = true;
	iface->set_texture(iface->handle, (void*)MTLT(sTex)->tex);
	video_cb(RETRO_HW_FRAME_BUFFER_VALID, w, h, 0);

	if (gs_device_swap_present_texture(d, sTex, dev->presented[index]))
		dev->presented[index] = sTex;
}

static void mtl_dev_end_present(gs_device* d)
{
	gs_device_mtl* dev = MTLD(d);
	if (!dev->present_submitted)
		gs_mtl_submit(dev);
	dev->present_submitted = false;
}

void gs_mtl_withdraw_texture(void)
{
	gs_device_mtl* dev;
	if (!g_gs_device_c || g_gs_device_c->m_ops->get_render_api(g_gs_device_c) != GS_RENDER_API_METAL)
		return;
	dev = gs_mtl_device();
	if (dev->iface)
		dev->iface->set_texture(dev->iface->handle, NULL);
}

/* ====================================================================
 * Creation
 * ==================================================================== */

static void make_samplers(gs_device_mtl* dev)
{
	u32 key;
	for (key = 0; key < 256; key++)
	{
		gs_hw_sampler_selector sel;
		bool min_linear;
		id desc = gs_mtl_new("MTLSamplerDescriptor");
		sel.key    = (u8)key;
		min_linear = sel.triln < Nearest_Mipmap_Nearest ? sel.biln != 0 : sel.triln >= Linear_Mipmap_Nearest;
		gs_mtl_set(desc, "setMagFilter:", sel.biln ? 1 : 0);
		gs_mtl_set(desc, "setMinFilter:", min_linear ? 1 : 0);
		if (sel.triln >= Nearest_Mipmap_Nearest)
			gs_mtl_set(desc, "setMipFilter:",
				(sel.triln == Nearest_Mipmap_Linear || sel.triln == Linear_Mipmap_Linear) ? 2 : 1);
		gs_mtl_set(desc, "setSAddressMode:", sel.tau ? 2 : 0);
		gs_mtl_set(desc, "setTAddressMode:", sel.tav ? 2 : 0);
		if (sel.lodclamp)
			gs_mtl_set_float(desc, "setLodMaxClamp:", 0.25f);
		if (sel.aniso && GSConfig.MaxAnisotropy > 1)
			gs_mtl_set(desc, "setMaxAnisotropy:", (gs_mtl_uint)(GSConfig.MaxAnisotropy > 16 ? 16 : GSConfig.MaxAnisotropy));
		dev->samplers[key] = gs_mtl_send_id(dev->device, "newSamplerStateWithDescriptor:", desc);
		gs_mtl_release(&desc);
	}
}

static void free_samplers(gs_device_mtl* dev)
{
	u32 key;
	for (key = 0; key < 256; key++)
		gs_mtl_release(&dev->samplers[key]);
}

static void mtl_dev_clear_sampler_cache(gs_device* d)
{
	/* (an option changed: what was recorded keeps the ones it has) */
	gs_device_mtl* dev = MTLD(d);
	free_samplers(dev);
	make_samplers(dev);
	dev->bound.sampler = NULL;
}

static id new_depth_state(gs_device_mtl* dev, u32 compare, bool write, bool stencil, u32 stencil_compare, u32 pass)
{
	id state, desc = gs_mtl_new("MTLDepthStencilDescriptor");
	gs_mtl_set(desc, "setDepthCompareFunction:", compare);
	gs_mtl_set_bool(desc, "setDepthWriteEnabled:", write);
	if (stencil)
	{
		/* one bit, whichever face it is */
		id bits = gs_mtl_new("MTLStencilDescriptor");
		gs_mtl_set(bits, "setStencilCompareFunction:", stencil_compare);
		gs_mtl_set(bits, "setDepthStencilPassOperation:", pass);
		gs_mtl_set_id(desc, "setFrontFaceStencil:", bits);
		gs_mtl_set_id(desc, "setBackFaceStencil:", bits);
		gs_mtl_release(&bits);
	}
	state = gs_mtl_send_id(dev->device, "newDepthStencilStateWithDescriptor:", desc);
	gs_mtl_release(&desc);
	return state;
}

static void make_depth_states(gs_device_mtl* dev)
{
	static const u8 ztst[4] = {MTL_COMPARE_NEVER, MTL_COMPARE_ALWAYS, MTL_COMPARE_GEQUAL, MTL_COMPARE_GREATER};
	u32 i;
	for (i = 0; i < 32; i++)
	{
		gs_hw_depth_selector sel;
		sel.key = (u8)i;
		dev->depth_states[i] = new_depth_state(dev, ztst[sel.ztst], sel.zwe != 0, sel.date != 0, MTL_COMPARE_EQUAL,
			sel.date_one ? MTL_STENCIL_ZERO : MTL_STENCIL_KEEP);
	}
	dev->depth_states[MTL_DEPTH_WRITE]   = new_depth_state(dev, MTL_COMPARE_ALWAYS, true, false, 0, 0);
	dev->depth_states[MTL_DEPTH_STENCIL] = new_depth_state(dev, MTL_COMPARE_ALWAYS, false, true, MTL_COMPARE_ALWAYS,
		MTL_STENCIL_REPLACE);
}

static id new_buffer(gs_device_mtl* dev, u32 size)
{
	return ((id (*)(id, SEL, gs_mtl_uint, gs_mtl_uint))GS_MTL_MESSAGE)(dev->device,
		GS_MTL_SEL("newBufferWithLength:options:"), size, MTL_RESOURCE_STORAGE(MTL_STORAGE_SHARED));
}

static bool make_ring(gs_device_mtl* dev, gs_mtl_stream* s, u32 size)
{
	id buffer = new_buffer(dev, size);
	if (!buffer)
		return false;
	gs_mtl_stream_init(s, buffer, gs_mtl_send(buffer, "contents"), size);
	return true;
}

static bool make_buffers(gs_device_mtl* dev)
{
	if (!make_ring(dev, &dev->vertex_stream, MTL_VERTEX_BUFFER_SIZE)
		|| !make_ring(dev, &dev->index_stream, MTL_INDEX_BUFFER_SIZE)
		|| !make_ring(dev, &dev->upload_stream, MTL_UPLOAD_BUFFER_SIZE))
		return false;
	dev->expand_indices = new_buffer(dev, GS_DEVICE_EXPAND_BUFFER_SIZE);
	if (!dev->expand_indices)
		return false;
	gs_device_generate_expansion_index_buffer(gs_mtl_send(dev->expand_indices, "contents"));
	return true;
}

/* The functions that are missing, from one of the two libraries (the one
 * with everything but the second colour has all that can be). Quiet about
 * the other: it can be done without. */
static bool load_functions(gs_device_mtl* dev, bool two_colours)
{
	size_t size  = 0;
	u8* bytes    = gs_mtl_bank_open(two_colours, &size);
	id error     = NULL;
	id pool, data, library;
	u32 i;
	bool ok = true;
	if (!bytes)
	{
		log_cb(RETRO_LOG_ERROR, "Metal: the functions could not be unpacked\n");
		return false;
	}
	pool    = gs_mtl_pool_new();
	data    = dispatch_data_create(bytes, size, NULL, NULL);
	library = ((id (*)(id, SEL, id, id*))GS_MTL_MESSAGE)(dev->device, GS_MTL_SEL("newLibraryWithData:error:"), data,
		&error);
	gs_mtl_release(&data);
	free(bytes);
	if (!library)
	{
		log_cb(two_colours ? RETRO_LOG_WARN : RETRO_LOG_ERROR, "Metal: no library%s: %s\n",
			two_colours ? " of the functions with two colours" : "", gs_mtl_error_text(error));
		gs_mtl_pool_drain(pool);
		return false;
	}
	for (i = 0; i < GS_MTL_PROGRAMS && ok; i++)
	{
		const u32 one = gs_mtl_one_colour_of(i);
		char name[8];
		if (dev->functions[i] || (two_colours && one == i))
			continue;
		gs_mtl_bank_name(two_colours ? i : one, name);
		dev->functions[i] = gs_mtl_send_id(library, "newFunctionWithName:", gs_mtl_string(name));
		if (!dev->functions[i])
		{
			log_cb(RETRO_LOG_ERROR, "Metal: no function %s in the library\n", name);
			ok = false;
		}
	}
	gs_mtl_release(&library);
	gs_mtl_pool_drain(pool);
	return ok;
}

/* The functions with one colour in the place of those with two */
static bool take_one_colour(gs_device_mtl* dev)
{
	u32 i;
	dev->two_colours = false;
	for (i = 0; i < GS_MTL_PROGRAMS; i++)
		if (gs_mtl_one_colour_of(i) != i)
			gs_mtl_release(&dev->functions[i]);
	log_cb(RETRO_LOG_WARN, "Metal: no second colour to blend by here: the shader blends\n");
	return load_functions(dev, false);
}

static bool make_functions(gs_device_mtl* dev, const char* test)
{
	dev->two_colours = !(test && strstr(test, "one")) && load_functions(dev, true);
	return dev->two_colours ? load_functions(dev, false) : take_one_colour(dev);
}

/* Whether the device is one of Apple's GPUs, which draw in tiles and have
 * the colour attachment for a fragment to read */
static bool is_apple_gpu(gs_device_mtl* dev)
{
	if (gs_mtl_responds(dev->device, "supportsFamily:"))
		return ((BOOL (*)(id, SEL, long))GS_MTL_MESSAGE)(dev->device, GS_MTL_SEL("supportsFamily:"), MTL_FAMILY_APPLE1)
			!= 0;
#if defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
	return true;
#else
	return false;
#endif
}

/* The colour attachment read by a fragment, tried: a small target cleared
 * to a colour, and drawn over twice in one draw with a function that makes
 * each channel the next one's and a step more. What comes of that is right
 * only if every fragment read what the one before it at its place wrote.
 * (The AIR for it is made without a system to try it on at hand; one that
 * does not take it, or gets it wrong, is drawn on as others are.) */
static bool test_fetch(gs_device_mtl* dev)
{
	static const gs_rectf whole = {0.0f, 0.0f, 8.0f, 8.0f};
	static const u8 colour[4]   = {16, 64, 128, 208};
	gs_mtl_pipelines tried;
	gs_mtl_pipeline_key key, failed;
	gs_texture* t    = NULL;
	gs_download_texture* read;
	gs_mtl_vertex_pt1* v;
	bool ok = false;
	u32 x, y, i;

	gs_mtl_pipeline_key_make_bits(&key, GS_MTL_PS_FETCH, GS_MTL_TARGET_RGBA8, false, 15, 0);
	if (!gs_mtl_pipelines_create(&tried, dev->device, dev->functions, &key, 1, &failed))
	{
		gs_mtl_pipelines_destroy(&tried);
		return false;
	}
	t    = gs_texture_mtl_create(GS_TEXTYPE_RENDER_TARGET, 8, 8, 1, GS_TEX_COLOR);
	read = gs_download_texture_mtl_create(8, 8, GS_TEX_COLOR);
	if (t && read && make_sure(dev, 8 * MTL_VERTEX_SIZE, 0))
	{
		static const gs_texture_rect all = {0, 0, 8, 8};
		set_clear_color(t, (u32)colour[0] | ((u32)colour[1] << 8) | ((u32)colour[2] << 16) | ((u32)colour[3] << 24));
		set_targets(dev, MTLT(t), NULL, MTL_NO_STENCIL, false);
		set_scissor(dev, NULL, 8, 8);
		set_pipeline(dev, gs_mtl_pipelines_make(&tried, &key));
		v = (gs_mtl_vertex_pt1*)gs_mtl_stream_reserve(&dev->vertex_stream, 8 * MTL_VERTEX_SIZE, MTL_VERTEX_ALIGN);
		make_quad(v, &whole, &whole, 8.0f, 8.0f);
		make_quad(v + 4, &whole, &whole, 8.0f, 8.0f);
		draw_quads(dev, gs_mtl_stream_commit(&dev->vertex_stream, 8 * MTL_VERTEX_SIZE), 2);
		read->m_ops->copy_from_texture(read, &all, t, &all, 0, 0);
		read->m_ops->flush(read);
		ok = !dev->lost;
		for (y = 0; y < 8 && ok; y++)
			for (x = 0; x < 8 && ok; x++)
				for (i = 0; i < 4; i++)
					if (read->m_map_pointer[y * read->m_current_pitch + x * 4 + i] != (u8)(colour[(i + 2) & 3] + 16))
						ok = false;
		dev->lost = false;
	}
	if (read)
		read->m_ops->free(read);
	if (t)
		t->m_ops->free(t);
	gs_mtl_pipelines_destroy(&tried);
	return ok;
}

/* How a draw reads its target (GSDeviceMTL.h) */
static void choose_read(gs_device_mtl* dev, const char* test)
{
	const bool apple = is_apple_gpu(dev);
	dev->read        = GS_MTL_READ_TEXTURE;
	dev->barriers    = false;
	if (test && strstr(test, "copy"))
		return;
	if (apple)
	{
		if (test && strstr(test, "nofetch"))
			return;
		if (GSConfig.DisableFramebufferFetch)
			return;
		if (test_fetch(dev))
			dev->read = GS_MTL_READ_FETCH;
		else
			log_cb(RETRO_LOG_WARN, "Metal: this GPU's colour attachment could not be read by a fragment\n");
		return;
	}
	{
		/* (an encoder is asked: it is a method of some systems' and some
		 * drivers') */
		gs_texture* t = gs_texture_mtl_create(GS_TEXTYPE_RENDER_TARGET, 8, 8, 1, GS_TEX_COLOR);
		if (!t)
			return;
		set_targets(dev, MTLT(t), NULL, MTL_NO_STENCIL, false);
		dev->barriers = gs_mtl_responds(dev->pass, "textureBarrier");
		t->m_ops->free(t);
		gs_mtl_finish(dev, dev->serial);
	}
}

static bool make_pipelines(gs_device_mtl* dev)
{
	gs_mtl_pipeline_key failed;
	gs_mtl_pipeline_key* keys = (gs_mtl_pipeline_key*)malloc(GS_MTL_MAX_COVER * sizeof(*keys));
	/* (the software renderer shows its picture with the utility passes) */
	const bool tfx = GSIsHardwareRenderer();
	u32 count;
	bool ok = false;
	if (!keys)
		return false;
	count = gs_mtl_cover(tfx, dev->read, dev->two_colours, keys, GS_MTL_MAX_COVER);
	dev->pipelines_made = true;
	if (count)
		ok = gs_mtl_pipelines_create(&dev->pipelines, dev->device, dev->functions, keys, count, &failed);
	free(keys);
	return ok;
}

static void look_up_selectors(void)
{
	s_sel.set_pipeline         = GS_MTL_SEL("setRenderPipelineState:");
	s_sel.set_depth            = GS_MTL_SEL("setDepthStencilState:");
	s_sel.set_scissor          = GS_MTL_SEL("setScissorRect:");
	s_sel.set_vertex_buffer    = GS_MTL_SEL("setVertexBuffer:offset:atIndex:");
	s_sel.set_vertex_offset    = GS_MTL_SEL("setVertexBufferOffset:atIndex:");
	s_sel.set_vertex_bytes     = GS_MTL_SEL("setVertexBytes:length:atIndex:");
	s_sel.set_fragment_bytes   = GS_MTL_SEL("setFragmentBytes:length:atIndex:");
	s_sel.set_fragment_texture = GS_MTL_SEL("setFragmentTexture:atIndex:");
	s_sel.set_fragment_sampler = GS_MTL_SEL("setFragmentSamplerState:atIndex:");
	s_sel.set_blend_color      = GS_MTL_SEL("setBlendColorRed:green:blue:alpha:");
	s_sel.set_stencil_ref      = GS_MTL_SEL("setStencilReferenceValue:");
	s_sel.draw_indexed         = GS_MTL_SEL("drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:");
	s_sel.texture_barrier      = GS_MTL_SEL("textureBarrier");
}

static bool mtl_dev_create(gs_device* d)
{
	gs_device_mtl* dev                             = MTLD(d);
	struct retro_hw_render_interface_metal* iface  = NULL;
	gs_device_features* f                          = &dev->base.m_features;
	const char* test                               = getenv("LRPS2_TEST_METAL");
	bool bc;

	if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void**)&iface) || !iface)
	{
		log_cb(RETRO_LOG_ERROR, "Metal: the frontend gave no interface\n");
		return false;
	}
	if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_METAL
		|| iface->interface_version != RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
	{
		log_cb(RETRO_LOG_ERROR, "Metal: the frontend's interface is version %u, not %u\n",
			(unsigned)iface->interface_version, (unsigned)RETRO_HW_RENDER_INTERFACE_METAL_VERSION);
		return false;
	}
	dev->iface  = iface;
	dev->device = (id)iface->device;
	dev->queue  = (id)iface->command_queue;
	gs_device_acquire_window(d);
	look_up_selectors();
	dev->test_mode = test && strstr(test, "cover") ? MTL_TEST_COVER : test && strstr(test, "sync") ? MTL_TEST_SYNC
	                                                                                       : MTL_TEST_NONE;
	dev->serial = 1;
	dev->slot   = 1 % GS_MTL_SLOTS;

	if (!make_functions(dev, test) || !make_buffers(dev))
	{
		log_cb(RETRO_LOG_ERROR, "Metal: the device could not be made\n");
		return false;
	}
	make_samplers(dev);
	make_depth_states(dev);
	/* (what the software renderer shows reads no target) */
	if (GSIsHardwareRenderer())
		choose_read(dev, test);
	else
		dev->read = GS_MTL_READ_TEXTURE;
	if (!make_pipelines(dev))
	{
		/* (a driver may take the functions with two colours, and then not
		 * blend by them) */
		bool made = false;
		if (dev->two_colours)
		{
			gs_mtl_pipelines_destroy(&dev->pipelines);
			dev->pipelines_made = false;
			made = take_one_colour(dev) && make_pipelines(dev);
		}
		if (!made)
		{
			log_cb(RETRO_LOG_ERROR, "Metal: the pipeline states could not be made\n");
			return false;
		}
	}

	/* (macOS has these formats on every GPU, and says so from 11 on; iOS
	 * has them on some from 16.4 on) */
#if defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
	bc = false;
#else
	bc = true;
#endif
	if (gs_mtl_responds(dev->device, "supportsBCTextureCompression"))
		bc = gs_mtl_get_bool(dev->device, "supportsBCTextureCompression");

	gs_device_features_init(f);
	/* (Metal has no geometry functions, no wide lines, and shades flat by a
	 * primitive's first vertex: points and lines are expanded in the vertex
	 * function) */
	f->vs_expand             = !GSConfig.DisableVertexShaderExpand;
	f->dual_source_blend     = dev->two_colours;
	f->framebuffer_fetch     = dev->read == GS_MTL_READ_FETCH;
	f->texture_barrier       = f->framebuffer_fetch || dev->barriers;
	f->texture_feedback      = dev->barriers;
	/* (another texture than one the submission has used, for an upload to
	 * stop no pass) */
	f->prefer_new_textures   = 1;
	f->dxt_textures          = bc;
	f->bptc_textures         = bc;
	f->clip_control          = 1;
	f->stencil_buffer        = 1;
	dev->base.m_vr_ops = &s_mtl_vr_ops;

	{
		static const u32 zero = 0;
		static const gs_texture_rect one = {0, 0, 1, 1};
		dev->null_texture = gs_texture_mtl_create(GS_TEXTYPE_TEXTURE, 1, 1, 1, GS_TEX_COLOR);
		if (!dev->null_texture || !dev->null_texture->m_ops->update(dev->null_texture, &one, &zero, 4, 0))
			return false;
	}
	log_cb(RETRO_LOG_INFO, "Metal: %u pipeline states made on %u threads; a draw reads its target %s\n",
		(unsigned)dev->pipelines.cover, (unsigned)dev->pipelines.thread_count,
		dev->barriers ? "as a texture, behind barriers"
		: dev->read == GS_MTL_READ_FETCH ? "as the colour attachment" : "from a copy");
	return true;
}

static void mtl_dev_destroy(gs_device* d)
{
	gs_device_mtl* dev = MTLD(d);
	u32 i;
	if (dev->iface)
	{
		/* What the frontend still has of ours is taken back first */
		dev->iface->set_texture(dev->iface->handle, NULL);
		if (dev->vertex_stream.buffer)
			gs_mtl_finish(dev, dev->serial);
		log_cb(RETRO_LOG_INFO, "Metal: %u submissions, %u waits, %u passes, %u draws, %u of them with the cover's pipeline"
			" (%u through a copy); %u pipeline states made at a draw\n", (unsigned)dev->submissions, (unsigned)dev->waits,
			(unsigned)dev->passes, (unsigned)dev->draws, (unsigned)dev->draws_covered, (unsigned)dev->draws_copied,
			(unsigned)dev->pipelines.made_drawing);
	}
	for (i = 0; i < GS_MTL_SYNC_INDICES; i++)
	{
		if (dev->presented[i])
			dev->presented[i]->m_ops->free(dev->presented[i]);
		dev->presented[i] = NULL;
	}
	gs_device_destroy_base(d);
	if (dev->null_texture)
		dev->null_texture->m_ops->free(dev->null_texture);
	dev->null_texture = NULL;

	end_encoding(dev);
	end_encoder(&dev->upload_blit);
	for (i = 0; i < GS_MTL_SLOTS; i++)
	{
		gs_mtl_release(&dev->slots[i].uploads);
		gs_mtl_release(&dev->slots[i].draws);
	}
	if (dev->pipelines_made)
		gs_mtl_pipelines_destroy(&dev->pipelines);
	dev->pipelines_made = false;
	free_samplers(dev);
	for (i = 0; i < GS_MTL_DEPTH_STATES; i++)
		gs_mtl_release(&dev->depth_states[i]);
	for (i = 0; i < GS_MTL_PROGRAMS; i++)
		gs_mtl_release(&dev->functions[i]);
	{
		id buffer = (id)dev->vertex_stream.buffer;
		gs_mtl_release(&buffer);
		buffer = (id)dev->index_stream.buffer;
		gs_mtl_release(&buffer);
		buffer = (id)dev->upload_stream.buffer;
		gs_mtl_release(&buffer);
	}
	gs_mtl_release(&dev->expand_indices);
	memset(&dev->vertex_stream, 0, sizeof(dev->vertex_stream));
	memset(&dev->index_stream, 0, sizeof(dev->index_stream));
	memset(&dev->upload_stream, 0, sizeof(dev->upload_stream));
	dev->iface = NULL;
}

static void mtl_dev_free(gs_device* d)
{
	gs_device_deinit(d);
	memalign_free(d);
}

static void mtl_dev_api_state(gs_device* d)
{
	(void)d; /* (an encoder's state is its own: the frontend changes none) */
}

static int mtl_dev_get_render_api(const gs_device* d)
{
	(void)d;
	return GS_RENDER_API_METAL;
}

static gs_texture* mtl_dev_create_surface(gs_device* d, unsigned type, int width, int height, int levels, unsigned format)
{
	(void)d;
	return gs_texture_mtl_create(type, width, height, levels, format);
}

static void* mtl_dev_create_download_texture(gs_device* d, u32 width, u32 height, unsigned format)
{
	(void)d;
	return gs_download_texture_mtl_create(width, height, format);
}

static const struct gs_device_ops s_mtl_device_ops = {
	mtl_dev_free,
	mtl_dev_create,
	mtl_dev_destroy,
	mtl_dev_api_state,
	mtl_dev_api_state,
	mtl_dev_get_render_api,
	mtl_dev_begin_present,
	mtl_dev_end_present,
	mtl_dev_create_surface,
	mtl_dev_create_download_texture,
	mtl_dev_do_merge,
	mtl_dev_do_interlace,
	mtl_dev_copy_rect,
	mtl_dev_stretch_rect,
	mtl_dev_stretch_rect_mask,
	mtl_dev_present_rect,
	mtl_dev_draw_multi_stretch_rects,
	mtl_dev_update_clut_texture,
	mtl_dev_convert_to_indexed_texture,
	mtl_dev_filtered_downsample_texture,
	mtl_dev_move_texels,
	mtl_dev_render_hw,
	mtl_dev_clear_sampler_cache
};

/* (gs_device_open) */
gs_device* gs_device_new_metal(void)
{
	gs_device_mtl* dev = (gs_device_mtl*)memalign_alloc(32, sizeof(gs_device_mtl));
	if (!dev)
		return NULL;
	memset(dev, 0, sizeof(*dev));
	gs_device_init(&dev->base);
	dev->base.m_ops = &s_mtl_device_ops;
	return &dev->base;
}
