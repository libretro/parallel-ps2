/* See GSTCReadback.h. C89. */
#include <string.h>

#include "GSTCReadback.h"
#include "GSTCPaletteSource.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

#include <libretro.h>

extern retro_log_printf_t log_cb;
extern gs_lm_psm gs_lm_psm_table[64];

static int tc_min(int a, int b) { return a < b ? a : b; }
static int tc_max(int a, int b) { return a > b ? a : b; }
static void tc_get(int out[4], gs_vec4i v) { gs_v4i_storeu(out, v); }
static bool tc_rempty(const int r[4]) { return !(r[0] < r[2] && r[1] < r[3]); }
/* GSVector4i::rintersect: each edge clamped into b */
static void tc_isect(int out[4], const int a[4], const int b[4])
{
	out[0] = tc_min(tc_max(a[0], b[0]), b[2]);
	out[1] = tc_min(tc_max(a[1], b[1]), b[3]);
	out[2] = tc_min(tc_max(a[2], b[0]), b[2]);
	out[3] = tc_min(tc_max(a[3], b[1]), b[3]);
}
static gs_texture_rect tc_rect(const int r[4])
{
	gs_texture_rect o;
	o.left = r[0];
	o.top = r[1];
	o.right = r[2];
	o.bottom = r[3];
	return o;
}
/* a * b rounded on its own, as the vector code has it, never fused into
 * an add that follows */
static float tc_mul(float a, float b)
{
	volatile float r = a * b;
	return r;
}

void gs_tc_readback_init(gs_tc_readback* rb)
{
	memset(rb, 0, sizeof(*rb));
	gs_tc_page_reads_clear(rb);
}

static void tc_free(struct gs_download_texture** t)
{
	if (*t)
		(*t)->m_ops->free(*t);
	*t = NULL;
}

void gs_tc_readback_release(gs_tc_readback* rb)
{
	u32 i;
	tc_free(&rb->dl_color);
	tc_free(&rb->dl_u16);
	tc_free(&rb->dl_u32);
	for (i = 0; i < GS_TC_READ_BATCH_MAX; i++)
		tc_free(&rb->batch[i]);
}

bool gs_tc_prepare_download(struct gs_download_texture** tex, u32 w, u32 h, unsigned format, u32 extent_w, u32 extent_h)
{
	struct gs_download_texture* const c = *tex;
	u32 nw, nh;

	/* (of the format too: a batch's own texture is read through one
	 * format in a batch and another in the next, and a 16-bit one
	 * holds half of what a 32-bit read writes out of it) */
	if (c && c->m_format == format && c->m_width >= w && c->m_height >= h)
		return true;
	/* Grown, it takes the whole of what is being read from, so the reads
	 * of that surface that follow fit: a strip across and then one down
	 * made three textures on the way to the size of both. */
	nw = w > extent_w ? w : extent_w;
	nh = h > extent_h ? h : extent_h;
	if (c && c->m_format == format)
	{
		if (c->m_width > nw)
			nw = c->m_width;
		if (c->m_height > nh)
			nh = c->m_height;
	}
	tc_free(tex);
	*tex = (struct gs_download_texture*)g_gs_device_c->m_ops->create_download_texture(g_gs_device_c, nw, nh, format);
	if (!*tex)
	{
		if (log_cb)
			log_cb(RETRO_LOG_INFO, "Failed to create %ux%u download texture\n", nw, nh);
		return false;
	}
	return true;
}

bool gs_tc_read_queue(gs_tc_readback* rb, gs_tc_target* t, const int r[4], struct gs_download_texture** own, u32* shared_used,
	gs_tc_pending_read* out, u32 channels)
{
	const GIFRegTEX0 TEX0 = t->m_TEX0;
	const bool is_depth = t->m_type == GS_TC_DEPTH_STENCIL;
	gs_texture* const tex = (gs_texture*)t->m_texture;
	struct gs_download_texture** dltex;
	unsigned fmt;
	int shader, tr[4], drc[4], size[4];
	u32 shared_bit, write_mask, ew, eh;
	float sample;
	bool direct, kept;
	gs_texture_rect dr, sr;
	size_t i;

	/* (one with no texture has nothing to read back: a heap past its
	 * ceiling refuses a texture, and the target outlives the refusal) */
	if (!tex || r[2] - r[0] == 0 || r[3] - r[1] == 0)
		return false;
	/* Local memory has newer pixels where a transfer wrote since: those
	 * channels of them are not the target's to write. */
	for (i = 0; i < t->m_dirty.count; i++)
	{
		int d[4];
		tc_get(d, gs_dirty_rect_get(&t->m_dirty.items[i], TEX0.PSM, 0));
		if ((t->m_dirty.items[i].rgba._u32 & channels) && tc_max(d[0], r[0]) < tc_min(d[2], r[2])
			&& tc_max(d[1], r[1]) < tc_min(d[3], r[3]))
			return false;
	}

	switch (TEX0.PSM)
	{
		case PSMCT32:
		case PSMCT24:
			/* A depth buffer taken as colour goes as integers: its swizzle
			 * likely wrong, but no floats in local memory. */
			if (is_depth)
			{
				fmt = GS_TEX_UINT32;
				shader = GS_SHADER_CONVERT_FLOAT32_TO_32_BITS;
				dltex = &rb->dl_u32;
			}
			else
			{
				fmt = GS_TEX_COLOR;
				shader = t->m_rt_alpha_scale ? GS_SHADER_CONVERT_RTA_DECORRECTION : GS_SHADER_CONVERT_COPY;
				dltex = &rb->dl_color;
			}
			break;
		case PSMCT16:
		case PSMCT16S:
			fmt = GS_TEX_UINT16;
			shader = is_depth ? GS_SHADER_CONVERT_FLOAT32_TO_16_BITS : GS_SHADER_CONVERT_RGBA8_TO_16_BITS;
			dltex = &rb->dl_u16;
			break;
		case PSMZ32:
		case PSMZ24:
			fmt = GS_TEX_UINT32;
			shader = GS_SHADER_CONVERT_FLOAT32_TO_32_BITS;
			dltex = &rb->dl_u32;
			break;
		case PSMZ16:
		case PSMZ16S:
			fmt = GS_TEX_UINT16;
			shader = GS_SHADER_CONVERT_FLOAT32_TO_16_BITS;
			dltex = &rb->dl_u16;
			break;
		default:
			return false;
	}

	shared_bit = dltex == &rb->dl_color ? 1u : dltex == &rb->dl_u16 ? 2u : 4u;
	if (own && shared_used)
	{
		if (*shared_used & shared_bit)
			dltex = own;
		else
			*shared_used |= shared_bit;
	}

	/* Only the bytes the target's format has, and has drawn: a 24-bit
	 * target leaves the alpha byte to whoever holds it. */
	channels &= gs_util_channel_mask(TEX0.PSM);
	write_mask = ((t->m_valid_rgb ? 0x00FFFFFFu : 0) | (t->m_valid_alpha_low ? 0x0F000000u : 0)
		| (t->m_valid_alpha_high ? 0xF0000000u : 0))
		& (((channels & 1) ? 0x000000FFu : 0) | ((channels & 2) ? 0x0000FF00u : 0) | ((channels & 4) ? 0x00FF0000u : 0)
			| ((channels & 8) ? 0xFF000000u : 0));
	if (write_mask == 0)
		return false;

	/* Clamped to the target: a source box past the texture is undefined
	 * (D3D11) or invalid (Vulkan) and can fault the GPU; past it local
	 * memory keeps what it holds. */
	size[0] = size[1] = 0;
	size[2] = t->m_unscaled_size.x;
	size[3] = t->m_unscaled_size.y;
	tc_isect(tr, r, size);
	if (tc_rempty(tr))
		return false;

	/* Each native pixel read at its sample among its fragments: the copy
	 * reads the middle of each pixel's block, so the block is moved to put
	 * the sample there; a linear fetch where it lies between two. */
	sample = gs_tc_native_sample(t, rb->half_pixel_offset);
	drc[0] = drc[1] = 0;
	drc[2] = tr[2] - tr[0];
	drc[3] = tr[3] - tr[1];
	direct = t->m_type == GS_TC_RENDER_TARGET && t->m_scale == 1.0f && shader == GS_SHADER_CONVERT_COPY;

	/* The kept textures take the target's size when they grow; a batch's
	 * own too; one of the caller's the read's. */
	kept = dltex == &rb->dl_color || dltex == &rb->dl_u16 || dltex == &rb->dl_u32
		|| (dltex >= &rb->batch[0] && dltex < &rb->batch[GS_TC_READ_BATCH_MAX]);
	ew = kept ? (u32)tc_max(t->m_unscaled_size.x, 0) : 0;
	eh = kept ? (u32)tc_max(t->m_unscaled_size.y, 0) : 0;
	if (!gs_tc_prepare_download(dltex, (u32)drc[2], (u32)drc[3], fmt, ew, eh))
		return false;

	dr = tc_rect(drc);
	if (direct)
	{
		sr = tc_rect(tr);
		(*dltex)->m_ops->copy_from_texture(*dltex, &dr, tex, &sr, 0, 1);
	}
	else
	{
		gs_texture* const tmp = gs_device_create_render_target(g_gs_device_c, drc[2], drc[3], fmt, false);
		const float off = sample - tc_mul(t->m_scale, 0.5f);
		gs_rectf s, d;
		if (!tmp)
			return false;
		s.x = (tc_mul((float)tr[0], t->m_scale) + off) / (float)tex->m_size.x;
		s.y = (tc_mul((float)tr[1], t->m_scale) + off) / (float)tex->m_size.y;
		s.z = (tc_mul((float)tr[2], t->m_scale) + off) / (float)tex->m_size.x;
		s.w = (tc_mul((float)tr[3], t->m_scale) + off) / (float)tex->m_size.y;
		d.x = (float)drc[0];
		d.y = (float)drc[1];
		d.z = (float)drc[2];
		d.w = (float)drc[3];
		g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, tex, &s, tmp, &d, shader,
			t->m_type == GS_TC_RENDER_TARGET && sample != 0.5f);
		(*dltex)->m_ops->copy_from_texture(*dltex, &dr, tmp, &dr, 0, 1);
		gs_device_recycle(g_gs_device_c, tmp);
	}

	out->dl = *dltex;
	out->TEX0 = TEX0;
	out->base_block = t->m_base_block;
	memcpy(out->tr, tr, sizeof(tr));
	memcpy(out->drc, drc, sizeof(drc));
	out->write_mask = write_mask;
	out->last_draw = t->m_last_draw;
	return true;
}

/* A readback of whole 32-bit words, or of 16-bit pixels, row after row
 * with no gap, written as the GIF writes a host to local transfer: a
 * block at a time where it covers whole blocks. Only where no two pixels
 * of the rect share an address, so the order of the writes cannot show. */
static bool tc_store_image(gs_local_memory* mem, const u8* src, u32 pitch, const int r[4], u32 bp, u32 bw, u32 psm, u32 write_mask)
{
	const gs_psm_attr* const p = &gs_lm_psm_table[psm].attr;
	const u32 w = (u32)(r[2] - r[0]);
	const u32 h = (u32)(r[3] - r[1]);
	u32 wpsm;
	GIFRegBITBLTBUF blit;
	GIFRegTRXPOS pos;
	GIFRegTRXREG reg;
	int tx, ty;

	switch (psm)
	{
		case PSMCT32:
		case PSMCT24:
			wpsm = PSMCT32;
			break;
		case PSMZ32:
		case PSMZ24:
			wpsm = PSMZ32;
			break;
		case PSMCT16:
		case PSMCT16S:
		case PSMZ16:
		case PSMZ16S:
			wpsm = psm;
			break;
		default:
			return false;
	}
	if ((p->bpp == 32 && write_mask != 0xFFFFFFFFu) || pitch != w * (p->bpp >> 3) || bw == 0 || r[2] > (int)(bw * 64)
		|| r[2] > 2048 || r[3] > 2048
		|| bp + (((u32)(r[3] - 1) / (u32)p->pgs.y) * bw + (u32)(r[2] - 1) / 64 + 1) * 32 > GS_MAX_BLOCKS)
		return false;

	blit.U64 = 0;
	blit.DBP = bp;
	blit.DBW = bw;
	blit.DPSM = wpsm;
	pos.U64 = 0;
	pos.DSAX = r[0];
	pos.DSAY = r[1];
	reg.U64 = 0;
	reg.RRW = w;
	reg.RRH = h;
	tx = r[0];
	ty = r[1];
	gs_lm_psm_table[wpsm].wi(mem, &tx, &ty, src, (int)(pitch * h), &blit, &pos, &reg);
	return true;
}

/* The channels a write mask touches: a 16-bit read's, the whole word, all */
static u32 tc_read_channels(u32 m)
{
	return ((m & 0x000000FFu) ? 1u : 0u) | ((m & 0x0000FF00u) ? 2u : 0u) | ((m & 0x00FF0000u) ? 4u : 0u)
		| ((m & 0xFF000000u) ? 8u : 0u);
}

/* Expanded backing always uses the explicit row mask, including builds
 * without repeated virtual mappings. The transfer fast path remains four-MiB. */
static bool tc_store_expanded(gs_tc_readback* rb, const gs_tc_pending_read* p, const u8* bits, u32 pitch)
{
	const GIFRegTEX0 TEX0 = p->TEX0;
	const int* const tr = p->tr;
	gs_offset off;
	int x, y;
	if (TEX0.PSM != PSMCT32 && TEX0.PSM != PSMCT24 && TEX0.PSM != PSMZ32 && TEX0.PSM != PSMZ24 &&
		TEX0.PSM != PSMCT16 && TEX0.PSM != PSMCT16S && TEX0.PSM != PSMZ16 && TEX0.PSM != PSMZ16S)
		return false;
	off = gs_offset_make(&gs_lm_psm_table[TEX0.PSM].attr.info, p->base_block, TEX0.TBW, TEX0.PSM);
	if (TEX0.PSM == PSMCT32 || TEX0.PSM == PSMZ32 || TEX0.PSM == PSMCT24 || TEX0.PSM == PSMZ24)
	{
		u32* const vm = GS_LM_VM32(rb->mem);
		for (y = tr[1]; y < tr[3]; y++)
		{
			const u32* const src = (const u32*)(bits + (size_t)(y - tr[1]) * pitch);
			gs_pa_memory_helper pa;
			if (!gs_pa_init_for_memory(&pa, &off, 0, y, rb->mem->m_vm_bytes))
				return false;
			for (x = tr[0]; x < tr[2]; x++)
			{
				u32* const dst = &vm[gs_pa_value_for_memory(&pa, x)];
				*dst = (*dst & ~p->write_mask) | (src[x - tr[0]] & p->write_mask);
			}
		}
	}
	else if (TEX0.PSM == PSMCT16 || TEX0.PSM == PSMCT16S || TEX0.PSM == PSMZ16 || TEX0.PSM == PSMZ16S)
	{
		u16* const vm = GS_LM_VM16(rb->mem);
		for (y = tr[1]; y < tr[3]; y++)
		{
			const u16* const src = (const u16*)(bits + (size_t)(y - tr[1]) * pitch);
			gs_pa_memory_helper pa;
			if (!gs_pa_init_for_memory(&pa, &off, 0, y, rb->mem->m_vm_bytes))
				return false;
			for (x = tr[0]; x < tr[2]; x++)
				vm[gs_pa_value_for_memory(&pa, x)] = src[x - tr[0]];
		}
	}
	else
		return false;
	return true;
}

bool gs_tc_read_store(gs_tc_readback* rb, const gs_tc_pending_read* p)
{
	struct gs_download_texture* const dl = p->dl;
	const GIFRegTEX0 TEX0 = p->TEX0;
	const int* const tr = p->tr;
	gs_texture_rect rc;
	gs_offset off;
	u8* bits;
	u32 pitch;
	int x, y;

	if (rb->mem->m_vm_bytes == 2u * VM_SIZE &&
		!gs_tc_surface_address_valid(&TEX0, p->base_block, rb->mem->m_vm_bytes))
		return false;
	dl->m_ops->flush(dl);
	rc = tc_rect(p->drc);
	if (!dl->m_ops->map(dl, &rc))
		return false;
	bits = (u8*)dl->m_map_pointer;
	pitch = dl->m_current_pitch;

	if (rb->mem->m_vm_bytes == 2u * VM_SIZE)
	{
		const bool ok = tc_store_expanded(rb, p, bits, pitch);
		dl->m_ops->unmap(dl);
		if (ok)
			gs_tc_page_reads_stamp_at(rb, &TEX0, p->base_block, tr, p->last_draw, tc_read_channels(p->write_mask));
		return ok;
	}
	off = gs_offset_make(&gs_lm_psm_table[TEX0.PSM].attr.info, TEX0.TBP0, TEX0.TBW, TEX0.PSM);
	if (!(rb->partial && tc_store_image(rb->mem, bits, pitch, tr, TEX0.TBP0, TEX0.TBW, TEX0.PSM, p->write_mask)))
		switch (TEX0.PSM)
		{
			case PSMCT32:
			case PSMZ32:
			case PSMCT24:
			case PSMZ24:
			{
				u32* const vm = GS_LM_VM32(rb->mem);
				for (y = tr[1]; y < tr[3]; y++)
				{
					const u32* const src = (const u32*)(bits + (size_t)(y - tr[1]) * pitch) - tr[0];
					gs_pa_helper pa;
					gs_pa_init(&pa, &off, 0, y);
					for (x = tr[0]; x < tr[2]; x++)
					{
						u32* const dst = &vm[gs_pa_value(&pa, x)];
						*dst = (*dst & ~p->write_mask) | (src[x] & p->write_mask);
					}
				}
				break;
			}
			case PSMCT16:
			case PSMCT16S:
			case PSMZ16:
			case PSMZ16S:
			{
				u16* const vm = GS_LM_VM16(rb->mem);
				for (y = tr[1]; y < tr[3]; y++)
				{
					const u16* const src = (const u16*)(bits + (size_t)(y - tr[1]) * pitch) - tr[0];
					gs_pa_helper pa;
					gs_pa_init(&pa, &off, 0, y);
					for (x = tr[0]; x < tr[2]; x++)
						vm[gs_pa_value(&pa, x)] = src[x];
				}
				break;
			}
			default:
				if (log_cb)
					log_cb(RETRO_LOG_ERROR, "Unknown PSM %u on Read\n", (unsigned)TEX0.PSM);
				dl->m_ops->unmap(dl);
				return false;
		}
	dl->m_ops->unmap(dl);
	gs_tc_page_reads_stamp(rb, &TEX0, tr, p->last_draw, tc_read_channels(p->write_mask));
	return true;
}

bool gs_tc_read(gs_tc_readback* rb, gs_tc_target* t, const int r[4])
{
	gs_tc_pending_read p;
	return gs_tc_read_queue(rb, t, r, NULL, NULL, &p, 0xf) && gs_tc_read_store(rb, &p);
}

void gs_tc_read_source(gs_tc_readback* rb, gs_tc_source* s, const int r[4])
{
	gs_texture* const tex = (gs_texture*)s->m_texture;
	int size[4], tr[4], drc[4], x, y;
	gs_texture_rect dr, sr;
	struct gs_download_texture* dl;

	if (!tex)
		return;
	/* (kept inside the texture, as a target's is) */
	size[0] = size[1] = 0;
	size[2] = tex->m_size.x;
	size[3] = tex->m_size.y;
	tc_isect(tr, r, size);
	if (tc_rempty(tr))
		return;
	drc[0] = drc[1] = 0;
	drc[2] = tr[2] - tr[0];
	drc[3] = tr[3] - tr[1];
	if (!gs_tc_prepare_download(&rb->dl_color, (u32)drc[2], (u32)drc[3], GS_TEX_COLOR, 0, 0))
		return;
	dl = rb->dl_color;
	dr = tc_rect(drc);
	sr = tc_rect(tr);
	dl->m_ops->copy_from_texture(dl, &dr, tex, &sr, 0, 1);
	dl->m_ops->flush(dl);
	if (dl->m_ops->map(dl, &dr))
	{
		const gs_offset off = gs_offset_make(&gs_lm_psm_table[s->m_TEX0.PSM].attr.info, s->m_base_block, s->m_TEX0.TBW, s->m_TEX0.PSM);
		u32* const vm = GS_LM_VM32(rb->mem);
		for (y = tr[1]; y < tr[3]; y++)
		{
			const u32* const src = (const u32*)(dl->m_map_pointer + (size_t)(y - tr[1]) * dl->m_current_pitch) - tr[0];
			gs_pa_helper pa;
			gs_pa_init(&pa, &off, 0, y);
			for (x = tr[0]; x < tr[2]; x++)
				vm[gs_pa_value(&pa, x)] = src[x];
		}
		dl->m_ops->unmap(dl);
	}
}

bool gs_tc_read_batch_queue(gs_tc_readback* rb, gs_tc_read_batch* b, gs_tc_target* t, const int r[4], u32 channels)
{
	if (b->count == GS_TC_READ_BATCH_MAX)
		gs_tc_read_batch_store(rb, b);
	if (!gs_tc_read_queue(rb, t, r, &rb->batch[b->count], &b->shared_used, &b->pending[b->count], channels))
		return false;
	b->target[b->count] = t;
	tc_get(b->drawn_before[b->count], t->m_drawn_since_read);
	b->count++;
	return true;
}

void gs_tc_read_batch_store(gs_tc_readback* rb, gs_tc_read_batch* b)
{
	u32 i;
	for (i = 0; i < b->count; i++)
	{
		gs_tc_target* const t = b->target[i];
		const int* const before = b->drawn_before[i];
		int d[4];
		if (gs_tc_read_store(rb, &b->pending[i]))
			continue;
		/* Not in local memory after all: drawn again until read. */
		tc_get(d, t->m_drawn_since_read);
		if (tc_rempty(d))
			t->m_drawn_since_read = gs_v4i_set4(before[0], before[1], before[2], before[3]);
		else if (!tc_rempty(before))
			t->m_drawn_since_read = gs_v4i_set4(tc_min(d[0], before[0]), tc_min(d[1], before[1]), tc_max(d[2], before[2]),
				tc_max(d[3], before[3]));
	}
	b->count = 0;
	b->shared_used = 0;
}

void gs_tc_page_reads_clear(gs_tc_readback* rb)
{
	u32 i;
	for (i = 0; i < 4 * GS_MAX_PAGES; i++)
		{
		rb->page_read_draw[i >> 9][i & (GS_MAX_PAGES - 1)] = -1;
		rb->upper_page_read_draw[i >> 9][i & (GS_MAX_PAGES - 1)] = -1;
	}
}

/* Every page r touches, one read in part included: an older target then
 * keeps the rest of it to itself rather than write over the newer part. */
void gs_tc_page_reads_stamp(gs_tc_readback* rb, const GIFRegTEX0* TEX0, const int r[4], int draw, u32 channels)
{
	gs_tc_page_reads_stamp_at(rb, TEX0, TEX0->TBP0, r, draw, channels);
}

void gs_tc_page_reads_stamp_at(gs_tc_readback* rb, const GIFRegTEX0* TEX0, u32 bp, const int r[4], int draw, u32 channels)
{
	const gs_int2 pgs = gs_psm[TEX0->PSM].pgs;
	const u32 tbw = TEX0->TBW > 1u ? (u32)TEX0->TBW : 1u;
	int px, py;
	u32 c;

	if (tc_rempty(r))
		return;
	for (py = r[1] / pgs.y; py < (r[3] + pgs.y - 1) / pgs.y; py++)
		for (px = r[0] / pgs.x; px < (r[2] + pgs.x - 1) / pgs.x; px++)
		{
			const u32 mask = rb->mem && rb->mem->m_vm_bytes == 2u * VM_SIZE ? 1023u : 511u;
			const u32 page = ((bp >> 5) + (u32)py * tbw + (u32)px) & mask;
			int (*const stamps)[GS_MAX_PAGES] = (page & 512u) ? rb->upper_page_read_draw : rb->page_read_draw;
			const u32 index = page & 511u;
			for (c = 0; c < 4; c++)
				if ((channels & (1u << c)) && stamps[c][index] < draw)
					stamps[c][index] = draw;
		}
}

void gs_tc_pages_restored(gs_tc_readback* rb, const u32* changed)
{
	u32 i;
	for (i = 0; i < GS_MAX_PAGES / 32; i++)
		rb->restored[i] |= changed[i];
	if (rb->mem && rb->mem->m_vm_bytes == 2u * VM_SIZE)
		for (i = 0; i < GS_MAX_PAGES / 32; i++)
			rb->upper_restored[i] |= changed[GS_MAX_PAGES / 32 + i];
}

/* The targets go without a readback, local memory about to be replaced:
 * over their pages it is what a target starts from. */
void gs_tc_pages_restored_targets(gs_tc_readback* rb, gs_fast_list* const lists[2])
{
	const u32 mask = rb->mem && rb->mem->m_vm_bytes == 2u * VM_SIZE ? 1023u : 511u;
	int type, px, py;
	u16 i;
	for (type = 0; type < 2; type++)
		for (i = gs_fast_list_first(lists[type]); i; i = gs_fast_list_next(lists[type], i))
		{
			const gs_tc_target* const t = *(gs_tc_target**)gs_fast_list_data(lists[type], i);
			const gs_int2 pgs = gs_psm[t->m_TEX0.PSM].pgs;
			const u32 tbw = t->m_TEX0.TBW > 1u ? (u32)t->m_TEX0.TBW : 1u;
			int v[4];
			tc_get(v, t->m_valid);
			for (py = v[1] / pgs.y; py < (v[3] + pgs.y - 1) / pgs.y; py++)
				for (px = v[0] / pgs.x; px < (v[2] + pgs.x - 1) / pgs.x; px++)
				{
					const u32 page = ((t->m_base_block >> 5) + (u32)py * tbw + (u32)px) & mask;
					u32* const restored = (page & 512u) ? rb->upper_restored : rb->restored;
					restored[(page & 511u) >> 5] |= 1u << (page & 31);
				}
		}
}

bool gs_tc_take_restored_pages(gs_tc_readback* rb, u32 bp, u32 bw, u32 psm, const int r[4])
{
	const u32 mask = rb->mem && rb->mem->m_vm_bytes == 2u * VM_SIZE ? 1023u : 511u;
	const gs_int2 pgs = gs_psm[psm].pgs;
	const u32 tbw = bw > 1u ? bw : 1u;
	bool any = false;
	int px, py;

	if (tc_rempty(r))
		return false;
	for (py = r[1] / pgs.y; py < (r[3] + pgs.y - 1) / pgs.y; py++)
		for (px = r[0] / pgs.x; px < (r[2] + pgs.x - 1) / pgs.x; px++)
		{
			const u32 page = ((bp >> 5) + (u32)py * tbw + (u32)px) & mask;
			u32* const restored = (page & 512u) ? rb->upper_restored : rb->restored;
			const u32 word = (page & 511u) >> 5;
			if (restored[word] & (1u << (page & 31)))
			{
				restored[word] &= ~(1u << (page & 31));
				any = true;
			}
		}
	return any;
}
