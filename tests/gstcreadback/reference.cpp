/* SPDX-License-Identifier: LGPL-3.0+ */
/* Readbacks as the texture cache had them in C++, kept as they were but
 * for the names the test gives its types and what they reach. */
#include "reference.h"

bool RefTC::PrepareDownloadTexture(u32 width, u32 height, GSTexture::Format format, GSDownloadTexture** tex, u32 extent_w, u32 extent_h)
{
	GSDownloadTexture* ctex = *tex;
	/* (one change from the C++ as it was: a texture of another format is
	 * made again, as GSTCReadback.c does; as it was, a 32-bit read out of
	 * a batch texture made 16-bit read past its end) */
	if (ctex && ctex->m_format != format)
		ctex = nullptr;
	if (ctex && ctex->GetWidth() >= width && ctex->GetHeight() >= height)
		return true;

	/* Grown, it takes the whole of what is being read from, so the reads
	 * of that surface that follow fit: a strip across and then one down
	 * made three textures on the way to the size of both. */
	u32 new_width  = width > extent_w ? width : extent_w;
	u32 new_height = height > extent_h ? height : extent_h;
	if (ctex)
	{
		if (ctex->GetWidth() > new_width)
			new_width = ctex->GetWidth();
		if (ctex->GetHeight() > new_height)
			new_height = ctex->GetHeight();
	}
	gs_download_texture_free(*tex);
	*tex = g_ref_device->CreateDownloadTexture(new_width, new_height, format);
	if (!*tex)
	{
		log_cb(RETRO_LOG_INFO, "Failed to create %ux%u download texture\n", new_width, new_height);
		return false;
	}

	return true;
}

/* A readback of whole 32-bit words, or of 16-bit pixels, row after row
 * with no gap, is written as the GIF writes a host to local transfer: a
 * block at a time where it covers whole blocks. Only where no two pixels
 * of the rect share an address, so the order of the writes cannot show. */
static __noinline bool readback_store_image(GSLocalMemory* mem, const u8* src, u32 pitch, const GSVector4i* r,
	u32 bp, u32 bw, u32 psm, u32 write_mask)
{
	const GSLocalMemory::psm_t* p = &GSLocalMemory::m_psm[psm];
	const u32 w = static_cast<u32>(r->width());
	const u32 h = static_cast<u32>(r->height());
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
	if ((p->bpp == 32 && write_mask != 0xFFFFFFFFu) || pitch != w * (p->bpp >> 3) ||
		bw == 0 || r->z > static_cast<int>(bw * 64) || r->z > 2048 || r->w > 2048 ||
		bp + ((static_cast<u32>(r->w - 1) / static_cast<u32>(p->pgs.y)) * bw +
			static_cast<u32>(r->z - 1) / 64 + 1) * 32 > GS_MAX_BLOCKS)
		return false;

	blit.U64 = 0;
	blit.DBP = bp;
	blit.DBW = bw;
	blit.DPSM = wpsm;
	pos.U64 = 0;
	pos.DSAX = r->x;
	pos.DSAY = r->y;
	reg.U64 = 0;
	reg.RRW = w;
	reg.RRH = h;
	tx = r->x;
	ty = r->y;
	GSLocalMemory::m_psm[wpsm].wi(*mem, tx, ty, src, static_cast<int>(pitch * h), blit, pos, reg);
	return true;
}

bool RefTC::Read(RefTarget* t, const GSVector4i& r)
{
	PendingRead p;
	return ReadQueue(t, r, nullptr, nullptr, &p) && ReadStore(p);
}

bool RefTC::ReadBatchQueue(ReadBatch* b, RefTarget* t, const GSVector4i& r, u32 channels)
{
	if (b->count == READ_BATCH_MAX)
		ReadBatchStore(b);
	if (!ReadQueue(t, r, &m_read_batch_download[b->count], &b->shared_used, &b->pending[b->count], channels))
		return false;
	b->target[b->count]       = t;
	b->drawn_before[b->count] = t->m_drawn_since_read;
	b->count++;
	return true;
}

void RefTC::ReadBatchStore(ReadBatch* b)
{
	u32 i;
	for (i = 0; i < b->count; i++)
	{
		RefTarget* t = b->target[i];
		if (ReadStore(b->pending[i]))
			continue;
		/* Not in local memory after all: drawn again until read. */
		if (t->m_drawn_since_read.rempty())
			t->m_drawn_since_read = b->drawn_before[i];
		else if (!b->drawn_before[i].rempty())
			t->m_drawn_since_read = t->m_drawn_since_read.runion(b->drawn_before[i]);
	}
	b->count       = 0;
	b->shared_used = 0;
}

bool RefTC::ReadQueue(RefTarget* t, const GSVector4i& r, GSDownloadTexture** own, u32* shared_used, PendingRead* out, u32 channels)
{
	u32 shared_bit;

	/* A target with no texture has nothing to read back. That used to be
	 * impossible - every path that makes one checks the allocation and
	 * gives up - and now it is not, because the heap has a ceiling and
	 * refuses past it, so a target can outlive the allocation that
	 * failed. ReadbackAll walks every target at reset and this one
	 * dereferenced it for GetSize. */
	if (!t->m_texture)
		return false;

	if (r.width() == 0 || r.height() == 0)
		return false;

	/* Local memory has newer pixels where a transfer wrote since: those
	 * channels of them are not the target's to write. */
	{
		size_t i;
		for (i = 0; i < t->m_dirty.size(); i++)
		{
			const GSDirtyRect& dr = t->m_dirty[i];
			if ((dr.rgba._u32 & channels) && !dr.GetDirtyRect(t->m_TEX0, false).rintersect(r).rempty())
				return false;
		}
	}

	const GIFRegTEX0& TEX0 = t->m_TEX0;
	const bool is_depth = (t->m_type == GS_TC_DEPTH_STENCIL);

	GSTexture::Format fmt;
	ShaderConvert ps_shader;
	GSDownloadTexture** dltex;
	switch (TEX0.PSM)
	{
		case PSMCT32:
		case PSMCT24:
		{
			// If we're downloading a depth buffer that's been reinterpreted as a color
			// format, convert it to integer. The format/swizzle is likely wrong, but it's
			// better than writing back FP values to local memory.
			if (is_depth)
			{
				fmt = GSTexture::Format::UInt32;
				ps_shader = ShaderConvert::FLOAT32_TO_32_BITS;
				dltex = &m_uint32_download_texture;
			}
			else
			{
				fmt = GSTexture::Format::Color;
				if (t->m_rt_alpha_scale)
					ps_shader = ShaderConvert::RTA_DECORRECTION;
				else
					ps_shader = ShaderConvert::COPY;

				dltex = &m_color_download_texture;
			}
		}
		break;

		case PSMCT16:
		case PSMCT16S:
		{
			fmt = GSTexture::Format::UInt16;
			ps_shader = is_depth ? ShaderConvert::FLOAT32_TO_16_BITS : ShaderConvert::RGBA8_TO_16_BITS;
			dltex = &m_uint16_download_texture;
		}
		break;

		case PSMZ32:
		case PSMZ24:
		{
			fmt = GSTexture::Format::UInt32;
			ps_shader = ShaderConvert::FLOAT32_TO_32_BITS;
			dltex = &m_uint32_download_texture;
		}
		break;

		case PSMZ16:
		case PSMZ16S:
		{
			fmt = GSTexture::Format::UInt16;
			ps_shader = ShaderConvert::FLOAT32_TO_16_BITS;
			dltex = &m_uint16_download_texture;
		}
		break;

		default:
			return false;
	}

	shared_bit = (dltex == &m_color_download_texture) ? 1u : (dltex == &m_uint16_download_texture) ? 2u : 4u;
	if (own && shared_used)
	{
		if (*shared_used & shared_bit)
			dltex = own;
		else
			*shared_used |= shared_bit;
	}

	/* Only the bytes the target's format has, and has drawn, are written:
	 * a 24-bit target leaves the alpha byte to whoever holds it. */
	channels &= gs_util_channel_mask(TEX0.PSM);
	const u32 write_mask = ((t->m_valid_rgb ? 0x00FFFFFFu : 0) | (t->m_valid_alpha_low ? 0x0F000000u : 0) | (t->m_valid_alpha_high ? 0xF0000000u : 0)) &
		(((channels & 1) ? 0x000000FFu : 0) | ((channels & 2) ? 0x0000FF00u : 0) | ((channels & 4) ? 0x00FF0000u : 0) | ((channels & 8) ? 0xFF000000u : 0));
	if (write_mask == 0)
		return false;

	// Clamp the read to the target's allocated area. An out-of-range source box in
	// CopyFromTexture is undefined behavior at the API level (D3D11 documents it as
	// undefined, in Vulkan it is invalid usage) and can surface as a driver-side GPU
	// fault. Guest data past the texture has no defined content to read anyway; the
	// unclamped remainder keeps whatever local memory already holds.
	const GSVector4i tr = r.rintersect(GSVector4i(0, 0, t->m_unscaled_size.x, t->m_unscaled_size.y));
	if (tr.rempty())
		return false;

	/* Each native pixel read at its sample among its fragments
	 * (NativeSample): the copy below reads the middle of each pixel's
	 * block, so the block is moved to put the sample there; a linear
	 * fetch where the sample lies between two fragments. */
	const float sample = gs_tc_native_sample(t, g_ref_hpo);
	const GSVector4 src((GSVector4(tr) * GSVector4(t->m_scale) + GSVector4(sample - t->m_scale * 0.5f)) /
		GSVector4(t->m_texture->GetSize()).xyxy());
	const GSVector4i drc(0, 0, tr.width(), tr.height());
	const bool direct_read = t->m_type == GS_TC_RENDER_TARGET && t->m_scale == 1.0f && ps_shader == ShaderConvert::COPY;

	/* The textures this cache keeps take the target's size when they
	 * grow; a batch's own go with the batch and take the read's. */
	const bool kept = dltex == &m_color_download_texture || dltex == &m_uint16_download_texture
		|| dltex == &m_uint32_download_texture
		|| (dltex >= &m_read_batch_download[0] && dltex < &m_read_batch_download[READ_BATCH_MAX]);
	const u32 extent_w = kept ? static_cast<u32>(pcsx2_max_i(t->m_unscaled_size.x, 0)) : 0;
	const u32 extent_h = kept ? static_cast<u32>(pcsx2_max_i(t->m_unscaled_size.y, 0)) : 0;
	if (!PrepareDownloadTexture(drc.z, drc.w, fmt, dltex, extent_w, extent_h))
		return false;

	if (direct_read)
	{
		(*dltex)->CopyFromTexture(drc, t->m_texture, tr, 0, true);
	}
	else
	{
		GSTexture* tmp = g_ref_device->CreateRenderTarget(drc.z, drc.w, fmt, false);
		if (tmp)
		{
			g_ref_device->StretchRect(t->m_texture, src, tmp, GSVector4(drc), ps_shader, t->m_type == GS_TC_RENDER_TARGET && sample != 0.5f);
			(*dltex)->CopyFromTexture(drc, tmp, drc, 0, true);
			g_ref_device->Recycle(tmp);
		}
		else
			return false;
	}

	out->dl         = (*dltex);
	out->TEX0       = TEX0;
	out->tr         = tr;
	out->drc        = drc;
	out->write_mask = write_mask;
	out->last_draw  = t->m_last_draw;
	return true;
}

/* The channels a read's write mask touches: a 16-bit read, whose mask
 * is the whole word, all of them. */
u32 read_channels(u32 write_mask)
{
	return ((write_mask & 0x000000FFu) ? 1u : 0u) | ((write_mask & 0x0000FF00u) ? 2u : 0u) |
		((write_mask & 0x00FF0000u) ? 4u : 0u) | ((write_mask & 0xFF000000u) ? 8u : 0u);
}

bool RefTC::ReadStore(const PendingRead& p)
{
	GSDownloadTexture* const dl = p.dl;
	const GIFRegTEX0& TEX0 = p.TEX0;
	const GSVector4i& tr = p.tr;
	const u32 write_mask = p.write_mask;

	dl->Flush();
	if (!dl->Map(p.drc))
		return false;

	// Why does WritePixelNN() not take a const pointer?
	const GSOffset off = RefMem().GetOffset(TEX0.TBP0, TEX0.TBW, TEX0.PSM);
	u8* bits = const_cast<u8*>(dl->GetMapPointer());
	const u32 pitch = dl->GetMapPitch();

	if (g_ref_partial && readback_store_image(&RefMem(), bits, pitch, &tr, TEX0.TBP0, TEX0.TBW, TEX0.PSM, write_mask))
	{
		dl->Unmap();
		StampPageReadDraws(TEX0, tr, p.last_draw, read_channels(write_mask));
		return true;
	}

	switch (TEX0.PSM)
	{
		case PSMCT32:
		case PSMZ32:
		case PSMCT24:
		case PSMZ24:
			RefMem().WritePixel32(bits, pitch, off, tr, write_mask);
			break;
		case PSMCT16:
		case PSMCT16S:
		case PSMZ16:
		case PSMZ16S:
			RefMem().WritePixel16(bits, pitch, off, tr);
			break;

		default:
			log_cb(RETRO_LOG_ERROR, "Unknown PSM %u on Read\n", TEX0.PSM);
			dl->Unmap();
			return false;
	}

	dl->Unmap();
	StampPageReadDraws(TEX0, tr, p.last_draw, read_channels(write_mask));
	return true;
}

void RefTC::ClearPageReadDraws()
{
	u32 i;
	for (i = 0; i < 4 * GS_MAX_PAGES; i++)
		m_page_read_draw[i >> 9][i & (GS_MAX_PAGES - 1)] = -1;
}

/* A savestate replaced the pages set in changed: with the cache emptied
 * for the load, every target over them starts from local memory. */
void RefTC::MemRestored(const u32* changed)
{
	u32 i;
	for (i = 0; i < GS_MAX_PAGES / 32; i++)
		m_restored_pages[i] |= changed[i];
}

/* The targets go without a readback, local memory about to be replaced:
 * over their pages it is what a target starts from, the state's page or
 * the one it matched. */
void RefTC::TargetsRestored()
{
	int type;
	for (type = 0; type < 2; type++)
	{
		FastListIterator<RefTarget*> it = m_dst[type].begin();
		const FastListIterator<RefTarget*> end = m_dst[type].end();
		for (; it != end; ++it)
		{
			const RefTarget* t = *it;
			const GSVector2i pgs = GSLocalMemory::m_psm[t->m_TEX0.PSM].pgs;
			const u32 tbw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
			const GSVector4i r = t->m_valid;
			int px, py;
			for (py = r.y / pgs.y; py < (r.w + pgs.y - 1) / pgs.y; py++)
			{
				for (px = r.x / pgs.x; px < (r.z + pgs.x - 1) / pgs.x; px++)
				{
					const u32 page = ((t->m_TEX0.TBP0 >> 5) + (u32)py * tbw + (u32)px) & (GS_MAX_PAGES - 1);
					m_restored_pages[page >> 5] |= 1u << (page & 31);
				}
			}
		}
	}
}

/* Whether any page of r at bp holds restored memory no target has taken;
 * the pages are the target's from here. */
bool RefTC::TakeRestoredPages(u32 bp, u32 bw, u32 psm, const GSVector4i& r)
{
	const GSVector2i pgs = GSLocalMemory::m_psm[psm].pgs;
	const u32 tbw = pcsx2_max_u(bw, 1u);
	bool any = false;
	u32 page;
	int px, py;

	if (r.rempty())
		return false;
	for (py = r.y / pgs.y; py < (r.w + pgs.y - 1) / pgs.y; py++)
	{
		for (px = r.x / pgs.x; px < (r.z + pgs.x - 1) / pgs.x; px++)
		{
			page = ((bp >> 5) + (u32)py * tbw + (u32)px) & (GS_MAX_PAGES - 1);
			if (m_restored_pages[page >> 5] & (1u << (page & 31)))
			{
				m_restored_pages[page >> 5] &= ~(1u << (page & 31));
				any = true;
			}
		}
	}
	return any;
}

/* Every page r touches, a page read in part included: an older target
 * then keeps the rest of that page to itself rather than write over the
 * part that is newer. */
void RefTC::StampPageReadDraws(const GIFRegTEX0& TEX0, const GSVector4i& r, int draw, u32 channels)
{
	const GSVector2i pgs = GSLocalMemory::m_psm[TEX0.PSM].pgs;
	const u32 tbw = pcsx2_max_u(TEX0.TBW, 1u);
	u32 page;
	u32 c;
	int px, py;

	if (r.rempty())
		return;
	for (py = r.y / pgs.y; py < (r.w + pgs.y - 1) / pgs.y; py++)
	{
		for (px = r.x / pgs.x; px < (r.z + pgs.x - 1) / pgs.x; px++)
		{
			page = ((TEX0.TBP0 >> 5) + (u32)py * tbw + (u32)px) & (GS_MAX_PAGES - 1);
			for (c = 0; c < 4; c++)
				if ((channels & (1u << c)) && m_page_read_draw[c][page] < draw)
					m_page_read_draw[c][page] = draw;
		}
	}
}

void RefTC::Read(RefSource* t, const GSVector4i& r)
{
	if (!t->m_texture)
		return;

	// Same clamp as the Target variant: keep the source box inside the texture.
	const GSVector4i tr = r.rintersect(GSVector4i(0, 0, t->m_texture->GetWidth(), t->m_texture->GetHeight()));
	if (tr.rempty())
		return;

	const GSVector4i drc(0, 0, tr.width(), tr.height());

	if (!PrepareDownloadTexture(drc.z, drc.w, GSTexture::Format::Color, &m_color_download_texture))
		return;

	m_color_download_texture->CopyFromTexture(drc, t->m_texture, tr, 0, true);
	m_color_download_texture->Flush();

	if (m_color_download_texture->Map(drc))
	{
		const GSOffset off = RefMem().GetOffset(t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM);
		RefMem().WritePixel32(
			const_cast<u8*>(m_color_download_texture->GetMapPointer()), m_color_download_texture->GetMapPitch(), off, tr);
		m_color_download_texture->Unmap();
	}
}
