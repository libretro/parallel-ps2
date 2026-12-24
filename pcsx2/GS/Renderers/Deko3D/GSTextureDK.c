/* SPDX-License-Identifier: LGPL-3.0+ */

#include <string.h>

#include "GSTextureDK.h"
#include "GSDeviceDK.h"
#include "../HW/GSObjectPool.h"

/* (each fits a slot of the texture object pools) */
typedef char gs_texture_dk_fits_slot[sizeof(gs_texture_dk) <= GS_TEXTURE_OBJECT_BYTES ? 1 : -1];
typedef char gs_download_texture_dk_fits_slot[sizeof(gs_download_texture_dk) <= GS_DOWNLOAD_OBJECT_BYTES ? 1 : -1];

/* Where an upload's rows start: a cache line of the CPU that writes them */
#define DK_UPLOAD_ALIGN 64u
#define DK_DOWNLOAD_ALIGN 64u

DkImageFormat gs_dk_image_format(unsigned format)
{
	static const DkImageFormat formats[GS_TEX_FORMATS] = {
		DkImageFormat_None,           /* Invalid */
		DkImageFormat_RGBA8_Unorm,    /* Color */
		DkImageFormat_RGBA16_Unorm,   /* ColorClip */
		DkImageFormat_ZF32_X24S8,     /* DepthStencil */
		DkImageFormat_R8_Unorm,       /* UNorm8 */
		DkImageFormat_R16_Uint,       /* UInt16 */
		DkImageFormat_R32_Uint,       /* UInt32 */
		DkImageFormat_R32_Float,      /* PrimID */
		DkImageFormat_RGBA_BC1,
		DkImageFormat_RGBA_BC2,
		DkImageFormat_RGBA_BC3,
		DkImageFormat_RGBA_BC7_Unorm
	};
	return formats[format < GS_TEX_FORMATS ? format : GS_TEX_INVALID];
}

static void gs_texture_dk_free(gs_texture* base)
{
	gs_dk_image_release(gs_dk_device(), (gs_texture_dk*)base);
	gs_texture_object_give(0, base);
}

static u32 dk_pitch_of(const gs_texture* t, int width)
{
	return (gs_texture_upload_pitch(t->m_format, (u32)width) + DK_UPLOAD_ALIGN - 1) & ~(DK_UPLOAD_ALIGN - 1);
}

/* The copy of an upload's rows, at offset in the ring, into r of level
 * layer */
static void dk_record_upload(gs_device_dk* dev, gs_texture_dk* t, const gs_texture_rect* r, int layer, u32 offset,
	u32 pitch)
{
	DkImageView view;
	DkImageRect rect;
	DkCopyBuf src;
	if (t->base.m_state == GS_TEXSTATE_CLEARED && r->left <= 0 && r->top <= 0 && r->right >= t->base.m_size.x
		&& r->bottom >= t->base.m_size.y)
		t->base.m_state = GS_TEXSTATE_DIRTY; /* all of it written over */
	else
		gs_dk_commit_clear(dev, t);

	dkImageViewDefaults(&view, &t->image);
	view.mipLevelOffset = (uint8_t)layer;
	rect.x              = (u32)r->left;
	rect.y              = (u32)r->top;
	rect.z              = 0;
	rect.width          = (u32)(r->right - r->left);
	rect.height         = (u32)(r->bottom - r->top);
	rect.depth          = 1;
	src.addr            = dev->upload_stream.gpu + offset;
	src.rowLength       = pitch;
	src.imageHeight     = 0;
	dkCmdBufCopyBufferToImage(gs_dk_begin_upload(dev, t), &src, &view, &rect, 0);
	t->base.m_needs_mipmaps_generated = 1;
}

static int gs_texture_dk_update(gs_texture* base, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	gs_device_dk* dev = gs_dk_device();
	gs_texture_dk* t  = (gs_texture_dk*)base;
	/* (a compressed format's rows are of blocks) */
	const u32 block   = gs_texture_block_size(base->m_format);
	const u32 to      = dk_pitch_of(base, r->right - r->left);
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
		u8* dst = gs_dk_reserve(dev, &dev->upload_stream, n * to, DK_UPLOAD_ALIGN);
		if (!dst)
			return 0;
		gs_stride_memcpy(dst, to, (const u8*)data + (size_t)done * (size_t)pitch, (size_t)pitch, bytes, n);
		part.left   = r->left;
		part.right  = r->right;
		part.top    = r->top + (int)(done * block);
		part.bottom = part.top + (int)(n * block);
		if (part.bottom > r->bottom)
			part.bottom = r->bottom;
		dk_record_upload(dev, t, &part, layer, gs_dk_stream_commit(&dev->upload_stream, n * to), to);
		done += n;
	}
	return 1;
}

/* The ring itself lent to the caller to write into, until the unmap */
static int gs_texture_dk_map(gs_texture* base, gs_texture_map* m, const gs_texture_rect* r, int layer)
{
	gs_device_dk* dev = gs_dk_device();
	gs_texture_dk* t  = (gs_texture_dk*)base;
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
	t->map_pitch = dk_pitch_of(base, r->right - r->left);
	t->map_rect  = *r;
	t->map_layer = layer;
	size         = t->map_pitch * (u32)(r->bottom - r->top);
	if (size > dev->upload_stream.size / 4)
		return 0;
	m->bits  = gs_dk_reserve(dev, &dev->upload_stream, size, DK_UPLOAD_ALIGN);
	m->pitch = (int)t->map_pitch;
	return m->bits != NULL;
}

static void gs_texture_dk_unmap(gs_texture* base)
{
	gs_device_dk* dev = gs_dk_device();
	gs_texture_dk* t  = (gs_texture_dk*)base;
	const u32 size    = t->map_pitch * (u32)(t->map_rect.bottom - t->map_rect.top);
	dk_record_upload(dev, t, &t->map_rect, t->map_layer, gs_dk_stream_commit(&dev->upload_stream, size), t->map_pitch);
}

static void gs_texture_dk_generate_mipmap(gs_texture* base)
{
	gs_device_dk* dev = gs_dk_device();
	gs_texture_dk* t  = (gs_texture_dk*)base;
	int level;
	gs_dk_commit_clear(dev, t);
	for (level = 1; level < base->m_mipmap_levels; level++)
	{
		DkImageView src, dst;
		DkImageRect from, to;
		dkImageViewDefaults(&src, &t->image);
		dkImageViewDefaults(&dst, &t->image);
		src.mipLevelOffset = (uint8_t)(level - 1);
		dst.mipLevelOffset = (uint8_t)level;
		from.x = from.y = from.z = 0;
		from.width               = (u32)(base->m_size.x >> (level - 1) > 0 ? base->m_size.x >> (level - 1) : 1);
		from.height              = (u32)(base->m_size.y >> (level - 1) > 0 ? base->m_size.y >> (level - 1) : 1);
		from.depth               = 1;
		to                       = from;
		to.width                 = from.width > 1 ? from.width >> 1 : 1;
		to.height                = from.height > 1 ? from.height >> 1 : 1;
		/* (each level waits for the one it is made from) */
		dkCmdBufBlitImage(gs_dk_begin_copy(dev, t, t), &src, &from, &dst, &to,
			DkBlitFlag_ModeBlit | DkBlitFlag_FilterLinear, 0);
	}
}

static const gs_texture_ops s_dk_texture_ops = {gs_texture_dk_free, gs_texture_dk_update, gs_texture_dk_map,
	gs_texture_dk_unmap, gs_texture_dk_generate_mipmap};

gs_texture* gs_texture_dk_create(unsigned type, int width, int height, int levels, unsigned format)
{
	/* A palette's red is its alpha too, which the shader takes an index
	 * from in a target and a palette alike */
	static const DkImageSwizzle red_alpha[4] = {DkImageSwizzle_Red, DkImageSwizzle_Green, DkImageSwizzle_Blue,
		DkImageSwizzle_Red};
	static const DkImageSwizzle plain[4]     = {DkImageSwizzle_Red, DkImageSwizzle_Green, DkImageSwizzle_Blue,
		    DkImageSwizzle_Alpha};
	gs_device_dk* dev = gs_dk_device();
	DkImageLayoutMaker maker;
	gs_texture_dk* t = (gs_texture_dk*)gs_texture_object_take(0, sizeof(*t));
	if (!t)
		return NULL;

	gs_texture_base_init(&t->base, type, format, width > 1 ? width : 1, height > 1 ? height : 1);
	t->base.m_ops           = &s_dk_texture_ops;
	t->base.m_mipmap_levels = (type == GS_TEXTYPE_TEXTURE && levels > 1) ? levels : 1;

	dkImageLayoutMakerDefaults(&maker, dev->device);
	maker.format        = gs_dk_image_format(format);
	maker.dimensions[0] = (u32)t->base.m_size.x;
	maker.dimensions[1] = (u32)t->base.m_size.y;
	maker.mipLevels     = (u32)t->base.m_mipmap_levels;
	if (type != GS_TEXTYPE_TEXTURE)
		maker.flags |= DkImageFlags_UsageRender;
	/* What the frontend copies its frame from, and the mipmaps are made
	 * with. (No compression: every target is sampled, most in the draw
	 * after the one that wrote it.) */
	if ((type != GS_TEXTYPE_TEXTURE && format == GS_TEX_COLOR) || t->base.m_mipmap_levels > 1)
		maker.flags |= DkImageFlags_Usage2DEngine;

	if (!gs_dk_image_create(dev, t, &maker, format == GS_TEX_UNORM8 ? red_alpha : plain))
	{
		gs_texture_object_give(0, t);
		return NULL;
	}
	t->unwritten = type != GS_TEXTYPE_TEXTURE;
	return &t->base;
}

/* --- read back ------------------------------------------------------------ */

static void gs_download_texture_dk_free(gs_download_texture* base)
{
	gs_download_texture_dk* t = (gs_download_texture_dk*)base;
	gs_device_dk* dev         = gs_dk_device();
	/* (seldom: the texture cache keeps the ones it has) */
	if (t->copy_serial > dev->completed)
		gs_dk_wait(dev, t->copy_serial);
	gs_dk_heap_free(&dev->download_heap, &t->mem);
	gs_texture_object_give(1, t);
}

static void gs_download_texture_dk_copy(gs_download_texture* base, const gs_texture_rect* drc, gs_texture* stex,
	const gs_texture_rect* src, u32 src_level, int use_transfer_pitch)
{
	gs_download_texture_dk* t = (gs_download_texture_dk*)base;
	gs_device_dk* dev         = gs_dk_device();
	gs_texture_dk* tex        = (gs_texture_dk*)stex;
	gs_texture_transfer xfer;
	DkImageView view;
	DkImageRect rect;
	DkCopyBuf dst;

	base->m_current_pitch = gs_texture_transfer_pitch(base->m_format,
		use_transfer_pitch ? (u32)(drc->right - drc->left) : base->m_width, DK_DOWNLOAD_ALIGN);
	xfer = gs_texture_transfer_of(base->m_format, base->m_current_pitch, (u32)drc->left, (u32)drc->top,
		(u32)(drc->right - drc->left), (u32)(drc->bottom - drc->top));

	gs_dk_commit_clear(dev, tex);
	dkImageViewDefaults(&view, &tex->image);
	view.mipLevelOffset = (uint8_t)src_level;
	rect.x              = (u32)src->left;
	rect.y              = (u32)src->top;
	rect.z              = 0;
	rect.width          = (u32)(src->right - src->left);
	rect.height         = (u32)(src->bottom - src->top);
	rect.depth          = 1;
	dst.addr            = t->gpu + xfer.offset;
	dst.rowLength       = base->m_current_pitch;
	dst.imageHeight     = 0;
	dkCmdBufCopyImageToBuffer(gs_dk_begin_copy(dev, tex, NULL), &view, &rect, &dst, 0);
	t->copy_serial      = dev->serial;
	base->m_needs_flush = 1;
}

static int gs_download_texture_dk_map(gs_download_texture* base, const gs_texture_rect* read_rc)
{
	(void)base;
	(void)read_rc;
	return 1; /* always mapped, and never cached: nothing to invalidate */
}

static void gs_download_texture_dk_unmap(gs_download_texture* base)
{
	(void)base;
}

static void gs_download_texture_dk_flush(gs_download_texture* base)
{
	gs_download_texture_dk* t = (gs_download_texture_dk*)base;
	if (!base->m_needs_flush)
		return;
	base->m_needs_flush = 0;
	gs_dk_wait(gs_dk_device(), t->copy_serial);
}

static const gs_download_texture_ops s_dk_download_ops = {gs_download_texture_dk_free, gs_download_texture_dk_copy,
	gs_download_texture_dk_map, gs_download_texture_dk_unmap, gs_download_texture_dk_flush};

gs_download_texture* gs_download_texture_dk_create(u32 width, u32 height, unsigned format)
{
	const u32 size = gs_texture_buffer_size(format, width, height, DK_DOWNLOAD_ALIGN);
	u8* cpu        = NULL;
	gs_download_texture_dk* t = (gs_download_texture_dk*)gs_texture_object_take(1, sizeof(*t));
	if (!t)
		return NULL;
	if (!gs_dk_download_alloc(gs_dk_device(), size, &t->mem, &cpu, &t->gpu))
	{
		gs_texture_object_give(1, t);
		return NULL;
	}
	gs_download_texture_base_init(&t->base, width, height, format);
	t->base.m_ops         = &s_dk_download_ops;
	t->base.m_map_pointer = cpu;
	return &t->base;
}
