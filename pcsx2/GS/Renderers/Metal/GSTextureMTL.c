/* SPDX-License-Identifier: LGPL-3.0+ */

#include <string.h>

#include "GSTextureMTL.h"
#include "GSDeviceMTL.h"
#include "../HW/GSObjectPool.h"

/* (each fits a slot of the texture object pools) */
typedef char gs_texture_mtl_fits_slot[sizeof(gs_texture_mtl) <= GS_TEXTURE_OBJECT_BYTES ? 1 : -1];
typedef char gs_download_texture_mtl_fits_slot[sizeof(gs_download_texture_mtl) <= GS_DOWNLOAD_OBJECT_BYTES ? 1 : -1];

/* Where an upload's rows start: a cache line of the CPU that writes them,
 * and a multiple of what any format's copy asks for */
#define MTL_UPLOAD_ALIGN 64u
#define MTL_DOWNLOAD_ALIGN 64u

static gs_mtl_uint texture_format(unsigned format)
{
	static const u16 formats[GS_TEX_FORMATS] = {
		0,                    /* Invalid */
		MTL_FORMAT_RGBA8,     /* Color */
		MTL_FORMAT_RGBA16,    /* ColorClip */
		MTL_FORMAT_DEPTH32S8, /* DepthStencil */
		MTL_FORMAT_R8,        /* UNorm8 (whose alpha is its red to the
		                         shader: GS_MTL_KEY_SRC_RED) */
		MTL_FORMAT_R16UI,     /* UInt16 */
		MTL_FORMAT_R32UI,     /* UInt32 */
		0,                    /* PrimID: this device has none */
		MTL_FORMAT_BC1,
		MTL_FORMAT_BC2,
		MTL_FORMAT_BC3,
		MTL_FORMAT_BC7
	};
	return formats[format < GS_TEX_FORMATS ? format : GS_TEX_INVALID];
}

static void gs_texture_mtl_free(gs_texture* base)
{
	gs_texture_mtl* t = (gs_texture_mtl*)base;
	gs_mtl_forget(gs_mtl_device(), t);
	gs_mtl_release(&t->tex);
	gs_texture_object_give(0, base);
}

static u32 upload_pitch(const gs_texture* t, int width)
{
	return (gs_texture_upload_pitch(t->m_format, (u32)width) + MTL_UPLOAD_ALIGN - 1) & ~(MTL_UPLOAD_ALIGN - 1);
}

/* The copy of an upload's rows, at offset in the ring, into r of level
 * layer */
static void record_upload(gs_device_mtl* dev, gs_texture_mtl* t, const gs_texture_rect* r, int layer, u32 offset,
	u32 pitch)
{
	const u32 block = gs_texture_block_size(t->base.m_format);
	gs_mtl_size size;
	gs_mtl_origin at;
	if (t->base.m_state != GS_TEXSTATE_DIRTY && layer == 0 && r->left <= 0 && r->top <= 0
		&& r->right >= t->base.m_size.x && r->bottom >= t->base.m_size.y)
		t->base.m_state = GS_TEXSTATE_DIRTY; /* all of it written over */
	else
		gs_mtl_commit_clear(dev, t);

	size.width  = (gs_mtl_uint)(r->right - r->left);
	size.height = (gs_mtl_uint)(r->bottom - r->top);
	size.depth  = 1;
	at.x        = (gs_mtl_uint)r->left;
	at.y        = (gs_mtl_uint)r->top;
	at.z        = 0;
	((void (*)(id, SEL, id, gs_mtl_uint, gs_mtl_uint, gs_mtl_uint, gs_mtl_size, id, gs_mtl_uint, gs_mtl_uint,
		gs_mtl_origin))GS_MTL_MESSAGE)(gs_mtl_begin_upload(dev, t),
		GS_MTL_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
			"toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
		(id)dev->upload_stream.buffer, offset, pitch, (gs_mtl_uint)pitch * ((size.height + block - 1) / block), size,
		t->tex, 0, (gs_mtl_uint)layer, at);
	t->base.m_needs_mipmaps_generated = 1;
}

static int gs_texture_mtl_update(gs_texture* base, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	gs_device_mtl* dev = gs_mtl_device();
	gs_texture_mtl* t  = (gs_texture_mtl*)base;
	/* (a compressed format's rows are of blocks) */
	const u32 block   = gs_texture_block_size(base->m_format);
	const u32 to      = upload_pitch(base, r->right - r->left);
	const u32 bytes   = gs_texture_upload_pitch(base->m_format, (u32)(r->right - r->left));
	const u32 rows    = ((u32)(r->bottom - r->top) + block - 1) / block;
	/* As much at once as leaves the ring to other uploads: a texture larger
	 * than that goes in parts */
	const u32 at_once = dev->upload_stream.size / 4 / to;
	u32 done          = 0;

	if (layer >= base->m_mipmap_levels)
		return 1;
	if (!rows || r->right <= r->left)
		return 1;
	if (!at_once)
		return 0;
	while (done < rows)
	{
		const u32 n = rows - done < at_once ? rows - done : at_once;
		gs_texture_rect part;
		u8* dst = gs_mtl_reserve(dev, &dev->upload_stream, n * to, MTL_UPLOAD_ALIGN);
		if (!dst)
			return 0;
		gs_stride_memcpy(dst, to, (const u8*)data + (size_t)done * (size_t)pitch, (size_t)pitch, bytes, n);
		part.left   = r->left;
		part.right  = r->right;
		part.top    = r->top + (int)(done * block);
		part.bottom = part.top + (int)(n * block);
		if (part.bottom > r->bottom)
			part.bottom = r->bottom;
		record_upload(dev, t, &part, layer, gs_mtl_stream_commit(&dev->upload_stream, n * to), to);
		done += n;
	}
	return 1;
}

/* The ring itself lent to the caller to write into, until the unmap */
static int gs_texture_mtl_map(gs_texture* base, gs_texture_map* m, const gs_texture_rect* r, int layer)
{
	gs_device_mtl* dev = gs_mtl_device();
	gs_texture_mtl* t  = (gs_texture_mtl*)base;
	gs_texture_rect full;
	u32 size;

	if (layer >= base->m_mipmap_levels || gs_texture_is_compressed(base->m_format))
		return 0;
	if (base->m_type != GS_TEXTYPE_TEXTURE && base->m_type != GS_TEXTYPE_RENDER_TARGET)
		return 0;
	if (!r)
	{
		full.left   = 0;
		full.top    = 0;
		full.right  = base->m_size.x;
		full.bottom = base->m_size.y;
		r           = &full;
	}
	t->map_pitch = upload_pitch(base, r->right - r->left);
	t->map_rect  = *r;
	t->map_layer = layer;
	size         = t->map_pitch * (u32)(r->bottom - r->top);
	if (size > dev->upload_stream.size / 4)
		return 0;
	m->bits  = gs_mtl_reserve(dev, &dev->upload_stream, size, MTL_UPLOAD_ALIGN);
	m->pitch = (int)t->map_pitch;
	return m->bits != NULL;
}

static void gs_texture_mtl_unmap(gs_texture* base)
{
	gs_device_mtl* dev = gs_mtl_device();
	gs_texture_mtl* t  = (gs_texture_mtl*)base;
	const u32 size     = t->map_pitch * (u32)(t->map_rect.bottom - t->map_rect.top);
	record_upload(dev, t, &t->map_rect, t->map_layer, gs_mtl_stream_commit(&dev->upload_stream, size), t->map_pitch);
}

static void gs_texture_mtl_generate_mipmap(gs_texture* base)
{
	gs_device_mtl* dev = gs_mtl_device();
	gs_texture_mtl* t  = (gs_texture_mtl*)base;
	if (base->m_mipmap_levels < 2)
		return;
	gs_mtl_commit_clear(dev, t);
	/* (after its uploads, wherever those went) */
	gs_mtl_set_id(gs_mtl_begin_upload(dev, t), "generateMipmapsForTexture:", t->tex);
}

static const gs_texture_ops s_mtl_texture_ops = {gs_texture_mtl_free, gs_texture_mtl_update, gs_texture_mtl_map,
	gs_texture_mtl_unmap, gs_texture_mtl_generate_mipmap};

gs_texture* gs_texture_mtl_create(unsigned type, int width, int height, int levels, unsigned format)
{
	gs_device_mtl* dev = gs_mtl_device();
	const gs_mtl_uint pixels = texture_format(format);
	gs_texture_mtl* t;
	id desc;
	if (!pixels)
		return NULL;
	t = (gs_texture_mtl*)gs_texture_object_take(0, sizeof(*t));
	if (!t)
		return NULL;

	gs_texture_base_init(&t->base, type, format, width > 1 ? width : 1, height > 1 ? height : 1);
	t->base.m_ops           = &s_mtl_texture_ops;
	t->base.m_mipmap_levels = (type == GS_TEXTYPE_TEXTURE && levels > 1) ? levels : 1;
	t->tex                  = NULL;
	t->use_serial           = 0;

	desc = gs_mtl_new("MTLTextureDescriptor");
	gs_mtl_set(desc, "setPixelFormat:", pixels);
	gs_mtl_set(desc, "setWidth:", (gs_mtl_uint)t->base.m_size.x);
	gs_mtl_set(desc, "setHeight:", (gs_mtl_uint)t->base.m_size.y);
	gs_mtl_set(desc, "setMipmapLevelCount:", (gs_mtl_uint)t->base.m_mipmap_levels);
	gs_mtl_set(desc, "setStorageMode:", MTL_STORAGE_PRIVATE);
	/* (mipmaps are drawn, by some GPUs) */
	gs_mtl_set(desc, "setUsage:", MTL_USAGE_SHADER_READ
		| (type != GS_TEXTYPE_TEXTURE || t->base.m_mipmap_levels > 1 ? MTL_USAGE_TARGET : 0));
	t->tex = gs_mtl_send_id(dev->device, "newTextureWithDescriptor:", desc);
	gs_mtl_release(&desc);
	if (!t->tex)
	{
		gs_texture_object_give(0, t);
		return NULL;
	}
	return &t->base;
}

/* --- read back ------------------------------------------------------------ */

static void gs_download_texture_mtl_free(gs_download_texture* base)
{
	gs_download_texture_mtl* t = (gs_download_texture_mtl*)base;
	gs_mtl_release(&t->buffer);
	gs_texture_object_give(1, t);
}

static void gs_download_texture_mtl_copy(gs_download_texture* base, const gs_texture_rect* drc, gs_texture* stex,
	const gs_texture_rect* src, u32 src_level, int use_transfer_pitch)
{
	gs_download_texture_mtl* t = (gs_download_texture_mtl*)base;
	gs_device_mtl* dev         = gs_mtl_device();
	gs_texture_mtl* tex        = (gs_texture_mtl*)stex;
	gs_texture_transfer xfer;
	gs_mtl_size size;
	gs_mtl_origin from;

	base->m_current_pitch = gs_texture_transfer_pitch(base->m_format,
		use_transfer_pitch ? (u32)(drc->right - drc->left) : base->m_width, MTL_DOWNLOAD_ALIGN);
	xfer = gs_texture_transfer_of(base->m_format, base->m_current_pitch, (u32)drc->left, (u32)drc->top,
		(u32)(drc->right - drc->left), (u32)(drc->bottom - drc->top));

	gs_mtl_commit_clear(dev, tex);
	from.x      = (gs_mtl_uint)src->left;
	from.y      = (gs_mtl_uint)src->top;
	from.z      = 0;
	size.width  = (gs_mtl_uint)(src->right - src->left);
	size.height = (gs_mtl_uint)(src->bottom - src->top);
	size.depth  = 1;
	((void (*)(id, SEL, id, gs_mtl_uint, gs_mtl_uint, gs_mtl_origin, gs_mtl_size, id, gs_mtl_uint, gs_mtl_uint,
		gs_mtl_uint))GS_MTL_MESSAGE)(gs_mtl_begin_copy(dev, tex, NULL),
		GS_MTL_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
			"toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
		tex->tex, 0, src_level, from, size, t->buffer, xfer.offset, base->m_current_pitch,
		(gs_mtl_uint)base->m_current_pitch * size.height);
	t->copy_serial      = dev->serial;
	base->m_needs_flush = 1;
}

static int gs_download_texture_mtl_map(gs_download_texture* base, const gs_texture_rect* read_rc)
{
	(void)base;
	(void)read_rc;
	return 1; /* always mapped: shared memory */
}

static void gs_download_texture_mtl_unmap(gs_download_texture* base)
{
	(void)base;
}

static void gs_download_texture_mtl_flush(gs_download_texture* base)
{
	gs_download_texture_mtl* t = (gs_download_texture_mtl*)base;
	if (!base->m_needs_flush)
		return;
	base->m_needs_flush = 0;
	gs_mtl_finish(gs_mtl_device(), t->copy_serial);
}

static const gs_download_texture_ops s_mtl_download_ops = {gs_download_texture_mtl_free, gs_download_texture_mtl_copy,
	gs_download_texture_mtl_map, gs_download_texture_mtl_unmap, gs_download_texture_mtl_flush};

gs_download_texture* gs_download_texture_mtl_create(u32 width, u32 height, unsigned format)
{
	const u32 size = gs_texture_buffer_size(format, width, height, MTL_DOWNLOAD_ALIGN);
	gs_device_mtl* dev = gs_mtl_device();
	gs_download_texture_mtl* t = (gs_download_texture_mtl*)gs_texture_object_take(1, sizeof(*t));
	if (!t)
		return NULL;
	t->buffer = ((id (*)(id, SEL, gs_mtl_uint, gs_mtl_uint))GS_MTL_MESSAGE)(dev->device,
		GS_MTL_SEL("newBufferWithLength:options:"), size, MTL_RESOURCE_STORAGE(MTL_STORAGE_SHARED));
	if (!t->buffer)
	{
		gs_texture_object_give(1, t);
		return NULL;
	}
	t->copy_serial = 0;
	gs_download_texture_base_init(&t->base, width, height, format);
	t->base.m_ops         = &s_mtl_download_ops;
	t->base.m_map_pointer = (const u8*)gs_mtl_send(t->buffer, "contents");
	return &t->base;
}
