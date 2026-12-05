/* SPDX-License-Identifier: LGPL-3.0+ */
/* The target reshaping as the texture cache had it in C++, kept as it was
 * but for the names the test gives its types. */
#include "reference.h"

void RefTC::ResizeTarget(RefTarget* t, GSVector4i rect, u32 tbp, u32 psm, u32 tbw)
{
	// Valid area isn't the whole texture anyway, no point in expanding.
	if (t->m_valid.z < t->m_unscaled_size.x || t->m_valid.w < t->m_unscaled_size.y)
		return;

	const GSVector2i size_delta = {pcsx2_max_i(0, (rect.z - t->m_valid.z)), pcsx2_max_i(0, (rect.w - t->m_valid.w))};
	// If it's 1 row, it's probably the texture bounds accounting for bilinear, ignore it.
	if (size_delta.x > 1 || size_delta.y > 1)
	{
		RGBAMask rgba;
		rgba._u32 = gs_util_channel_mask(t->m_TEX0.PSM);
		// Dirty the expanded areas.
		AddDirtyRectTarget(t, GSVector4i(t->m_valid.x, t->m_valid.w, t->m_valid.z + pcsx2_max_i(0, size_delta.x), t->m_valid.w + pcsx2_max_i(0, size_delta.y)), t->m_TEX0.PSM, t->m_TEX0.TBW, rgba);
		AddDirtyRectTarget(t, GSVector4i(t->m_valid.z, t->m_valid.y, t->m_valid.z + pcsx2_max_i(0, size_delta.x), t->m_valid.w), t->m_TEX0.PSM, t->m_TEX0.TBW, rgba);
		const GSVector4i valid_rect = {t->m_valid.x, t->m_valid.y, t->m_valid.z + pcsx2_max_i(0, size_delta.x), t->m_valid.w + pcsx2_max_i(0, size_delta.y)};
		// Resizes of edges due to bilinear filtering and tex is rt could cause bad valid rects.
		t->UpdateValidity(valid_rect, size_delta.x > 2 || size_delta.y > 2);
		GetTargetSize(tbp, tbw, psm, valid_rect.z, valid_rect.w);
		const int new_w = pcsx2_max_i(t->m_unscaled_size.x, valid_rect.z);
		const int new_h = pcsx2_max_i(t->m_unscaled_size.y, valid_rect.w);
		t->ResizeTexture(new_w, new_h);
	}
}

/* The pages of t that the new target dst takes, copied into dst page for
 * page: the two are laid out at different widths, or t spans part of a
 * row of dst, so each page of t goes to where dst's width puts it, as
 * local memory would have it. Pages past dst's texture are left to t.
 * Unless the draw keeps what is under it, a page the draw covers is not
 * copied: the draw writes it. 32-bit colour targets at one scale only. */
bool RefTC::CopyTargetPagesInto(RefTarget* t, RefTarget* dst, const GSVector4i& draw_rect, bool keep_under_draw)
{
	const GSVector2i pgs = RefLM::m_psm[t->m_TEX0.PSM].pgs;
	const u32 src_tbw = pcsx2_max_u(t->m_TEX0.TBW, 1u);
	const u32 dst_tbw = pcsx2_max_u(dst->m_TEX0.TBW, 1u);
	const float scale = t->m_scale;
	const bool whole = t->m_valid_rgb && (t->m_valid_alpha_high || t->m_valid_alpha_low);
	GSVector4i taken = GSVector4i::zero();
	u32 rows;
	u32 pages;
	u32 rel0;
	u32 p;
	int pass;

	if (!t->m_texture || !dst->m_texture || t->m_scale != dst->m_scale || t->m_TEX0.PSM != dst->m_TEX0.PSM ||
		RefLM::m_psm[t->m_TEX0.PSM].bpp != 32 || t->m_texture->IsDepthStencil() ||
		t->m_TEX0.TBP0 < dst->m_TEX0.TBP0 || ((t->m_TEX0.TBP0 - dst->m_TEX0.TBP0) & (GS_BLOCKS_PER_PAGE - 1)))
		return false;

	/* A channel t holds that dst has not drawn: dst's other pages take
	 * local memory's, as a target preloaded has them, and the channel is
	 * dst's from here, so a read of it finds t's pages in dst. */
	if (((t->m_valid_alpha_low || t->m_valid_alpha_high) && !(dst->m_valid_alpha_low || dst->m_valid_alpha_high)) ||
		(t->m_valid_rgb && !dst->m_valid_rgb))
	{
		RGBAMask rgba;
		rgba._u32 = ((t->m_valid_rgb && !dst->m_valid_rgb) ? 0x7u : 0u) |
			(((t->m_valid_alpha_low || t->m_valid_alpha_high) && !(dst->m_valid_alpha_low || dst->m_valid_alpha_high)) ? 0x8u : 0u);
		AddDirtyRectTarget(dst, dst->m_valid, dst->m_TEX0.PSM, dst->m_TEX0.TBW, rgba);
		if (rgba._u32 & 0x7u)
			dst->m_valid_rgb = true;
		if (rgba._u32 & 0x8u)
		{
			dst->m_valid_alpha_low = true;
			dst->m_valid_alpha_high = true;
		}
	}
	rows = (u32)((t->m_unscaled_size.y + pgs.y - 1) / pgs.y);
	pages = rows * src_tbw;
	rel0 = (t->m_TEX0.TBP0 - dst->m_TEX0.TBP0) >> 5;
	/* The first pass finds the pages dst takes; the second copies them,
	 * once dst is valid over them: a page past what dst drew is dst's
	 * from here, read back with it, so what dst's validity grows over
	 * besides is local memory's first. */
	for (pass = 0; pass < 2; pass++)
	{
		if (pass == 1)
		{
			if (!taken.rempty() && !dst->m_valid.rintersect(taken).eq(taken))
			{
				const GSVector4i old_valid = dst->m_valid;
				RGBAMask rgba;
				rgba._u32 = 0xF;
				dst->UpdateValidity(taken);
				if (dst->m_valid.z > old_valid.z)
					AddDirtyRectTarget(dst, GSVector4i(old_valid.z, dst->m_valid.y, dst->m_valid.z, dst->m_valid.w), dst->m_TEX0.PSM, dst->m_TEX0.TBW, rgba);
				if (dst->m_valid.w > old_valid.w)
					AddDirtyRectTarget(dst, GSVector4i(dst->m_valid.x, old_valid.w, old_valid.z, dst->m_valid.w), dst->m_TEX0.PSM, dst->m_TEX0.TBW, rgba);
			}
			/* Read back with what dst drew: local memory gets them from
			 * dst, as t's they are no longer. */
			if (!taken.rempty())
				dst->UpdateDrawn(taken, true);
			t->Update();
			dst->Update();
			/* The alpha dst may hold spans t's too: a blend by the alpha
			 * of a page copied in is not skipped for dst's alone being
			 * flat. */
			if (t->m_valid_alpha_low || t->m_valid_alpha_high)
			{
				dst->m_alpha_min = pcsx2_min_i(dst->m_alpha_min, t->m_alpha_min);
				dst->m_alpha_max = pcsx2_max_i(dst->m_alpha_max, t->m_alpha_max);
				dst->m_alpha_range |= t->m_alpha_range;
			}
			/* Both keep their alpha as the GS does, or the copy would carry
			 * one target's scaling into the other; as the GS does rather
			 * than scaled, which an alpha past 0x80 cannot be. */
			if (t->m_rt_alpha_scale)
				t->UnscaleRTAlpha();
			if (dst->m_rt_alpha_scale)
				dst->UnscaleRTAlpha();
		}
		for (p = 0; p < pages; p++)
		{
			const GSVector4i src_rect = GSVector4i((int)(p % src_tbw) * pgs.x, (int)(p / src_tbw) * pgs.y, 0, 0);
			GSVector4i sr = GSVector4i(src_rect.x, src_rect.y, src_rect.x + pgs.x, src_rect.y + pgs.y).rintersect(t->m_valid);
			GSVector4i dr;
			const int sx = src_rect.x;
			const int sy = src_rect.y;
			const int dx = (int)((rel0 + p) % dst_tbw) * pgs.x;
			const int dy = (int)((rel0 + p) / dst_tbw) * pgs.y;

			if (sr.rempty() || sy >= t->m_unscaled_size.y || dx >= dst->m_unscaled_size.x || dy >= dst->m_unscaled_size.y)
				continue;
			dr = GSVector4i(dx + (sr.x - sx), dy + (sr.y - sy), dx + (sr.z - sx), dy + (sr.w - sy));
			dr = dr.rintersect(GSVector4i(0, 0, dst->m_unscaled_size.x, dst->m_unscaled_size.y));
			if (dr.rempty() || (!keep_under_draw && !dr.rintersect(draw_rect).rempty()))
				continue;
			if (pass == 0)
			{
				taken = taken.rempty() ? dr : taken.runion(dr);
				continue;
			}
			sr = GSVector4i(sr.x, sr.y, sr.x + dr.width(), sr.y + dr.height());
			if (whole)
			{
				g_ref_device->CopyRect(t->m_texture, dst->m_texture,
					GSVector4i(GSVector4(sr) * GSVector4(scale)), (u32)((float)dr.x * scale), (u32)((float)dr.y * scale));
			}
			else
			{
				g_ref_device->StretchRect(t->m_texture, GSVector4(sr) / GSVector4(t->m_texture->GetSize()).xyxy(),
					dst->m_texture, GSVector4(dr) * GSVector4(scale),
					t->m_valid_rgb, t->m_valid_rgb, t->m_valid_rgb, t->m_valid_alpha_high || t->m_valid_alpha_low);
			}
		}
	}
	return true;
}

/* A 32-bit colour target taken at another buffer width than the one it
 * is laid out at: its pages moved to where the new width puts them, as
 * local memory holds them, so what a draw at one width left in a page is
 * what a draw at the other finds there, as far down as max_height; pages
 * past it are left to local memory. Page-aligned targets only. */
bool RefTC::RelayoutTargetWidth(RefTarget* t, u32 new_tbw, int max_height, GSTexture* from, ShaderConvert shader)
{
	const GSVector2i pgs = RefLM::m_psm[t->m_TEX0.PSM].pgs;
	const u32 old_tbw = t->m_TEX0.TBW;
	const float scale = t->m_scale;
	GSVector2i new_unscaled;
	GSVector2i new_scaled;
	GSTexture* tex;
	u32 rows_old;
	u32 pages;
	u32 rows_new;
	u32 p;
	u32 run;
	u32 sx;
	u32 sy;
	u32 dx;
	u32 dy;

	if (old_tbw == new_tbw || old_tbw == 0 || new_tbw == 0 || !t->m_texture || t->m_texture->IsDepthStencil() ||
		RefLM::m_psm[t->m_TEX0.PSM].bpp != 32 || (t->m_TEX0.TBP0 & (GS_BLOCKS_PER_PAGE - 1)))
		return false;

	t->Update();
	rows_old = (u32)((t->m_unscaled_size.y + pgs.y - 1) / pgs.y);
	pages = rows_old * old_tbw;
	rows_new = (pages + new_tbw - 1) / new_tbw;
	if (max_height > 0 && rows_new > (u32)((max_height + pgs.y - 1) / pgs.y))
	{
		rows_new = (u32)((max_height + pgs.y - 1) / pgs.y);
		pages = rows_new * new_tbw;
	}
	new_unscaled = GSVector2i((int)(new_tbw * (u32)pgs.x), (int)(rows_new * (u32)pgs.y));
	new_scaled = ScaleRenderTargetSize(new_unscaled, scale);
	tex = g_ref_device->CreateRenderTarget(new_scaled.x, new_scaled.y, t->m_texture->GetFormat(), false);
	if (!tex)
		return false;

	if (!from && t->m_texture->GetState() == GSTexture::State::Cleared)
		g_ref_device->ClearRenderTarget(tex, t->m_texture->GetClearColor());
	else if (from || t->m_texture->GetState() == GSTexture::State::Dirty)
	{
		/* Pages next to each other at both widths go in one copy; from
		 * another texture in the old layout (a depth buffer's, say), each
		 * run is converted by the shader on its way. */
		const GSVector4 from_size = from ? GSVector4(from->GetSize()).xyxy() : GSVector4(1.0f);
		for (p = 0; p < pages; p += run)
		{
			GSVector4i sr;
			sx = (p % old_tbw) * (u32)pgs.x;
			sy = (p / old_tbw) * (u32)pgs.y;
			dx = (p % new_tbw) * (u32)pgs.x;
			dy = (p / new_tbw) * (u32)pgs.y;
			run = 1;
			while (p + run < pages && (p + run) % old_tbw != 0 && (p + run) % new_tbw != 0)
				run++;
			if ((int)sy >= t->m_unscaled_size.y || (from && (float)(sy + (u32)pgs.y) * scale > from_size.y))
				continue;
			sr = GSVector4i(GSVector4(GSVector4i((int)sx, (int)sy, (int)(sx + run * (u32)pgs.x), (int)(sy + (u32)pgs.y))) * GSVector4(scale));
			if (from)
				g_ref_device->StretchRect(from, GSVector4(sr) / from_size, tex,
					GSVector4(sr - sr.xyxy()) + GSVector4(GSVector4i((int)dx, (int)dy, (int)dx, (int)dy)) * GSVector4(scale), shader, false);
			else
				g_ref_device->CopyRect(t->m_texture, tex, sr, (u32)((float)dx * scale), (u32)((float)dy * scale));
		}
	}
	else
		g_ref_device->InvalidateRenderTarget(tex);

	m_target_memory_usage = (m_target_memory_usage - t->m_texture->GetMemUsage()) + tex->GetMemUsage();
	g_ref_device->Recycle(t->m_texture);
	t->m_texture = tex;
	t->m_TEX0.TBW = new_tbw;
	t->m_unscaled_size = new_unscaled;
	t->m_valid = GSVector4i::loadh(new_unscaled);
	t->UpdateValidity(t->m_valid, true);
	t->m_drawn_since_read = t->m_valid;
	GetTargetSize(t->m_TEX0.TBP0, new_tbw, t->m_TEX0.PSM, new_unscaled.x, new_unscaled.y);
	return true;
}

bool RefTC::WidenTarget(RefTarget* t, int new_width)
{
	const int old_width = t->m_unscaled_size.x;
	const int height = t->m_unscaled_size.y;
	const int max_width = (int)(pcsx2_max_u(t->m_TEX0.TBW, 1u) * (u32)RefLM::m_psm[t->m_TEX0.PSM].pgs.x);
	RGBAMask rgba;

	if (new_width <= old_width)
		return true;
	if (new_width > max_width || !t->m_texture)
		return false;
	/* (sources made from it share the texture the resize recycles) */
	InvalidateSourcesFromTarget(t);
	if (!t->ResizeTexture(new_width, height))
		return false;

	rgba._u32 = gs_util_channel_mask(t->m_TEX0.PSM);
	AddDirtyRectTarget(t, GSVector4i(old_width, 0, new_width, height), t->m_TEX0.PSM, t->m_TEX0.TBW, rgba);
	t->UpdateValidity(GSVector4i(old_width, 0, new_width, height));
	GetTargetSize(t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, new_width, height);
	return true;
}

/* The rect's pages, moved from where an old buffer width put them to where
 * a new one does: the box around them. */
/* A target's pages keep their addresses when the game draws it with another
 * buffer width: each moves to where that width puts it, so the target stays
 * the memory it stands for, and what is written into it at either width
 * lands on the same pages. */
bool RefTC::RelayoutTarget(RefTarget* t, u32 tbw, bool keep_none, const GSVector4i& draw_rect)
{
	const GSVector2i pgs = RefLM::m_psm[t->m_TEX0.PSM].pgs;
	const int old_tbw = pcsx2_max_i(1, (int)t->m_TEX0.TBW);
	const int new_tbw = pcsx2_max_i(1, (int)tbw);
	const int rows = (t->m_unscaled_size.y + pgs.y - 1) / pgs.y;
	int pages, new_rows, n;
	GSVector2i new_unscaled, new_size, old_size;
	GSTexture* tex;
	size_t i;

	if (old_tbw == new_tbw)
		return true;
	/* The pages the target stands for: up to its last block, within its
	 * rows and its width (a texture fitted wider than its width holds
	 * nothing the width can address beyond it); the box around them at the
	 * new width can take in more, which would grow it at every change of
	 * width otherwise. */
	pages = (int)((t->UnwrappedEndBlock() - t->m_TEX0.TBP0) >> 5) + 1;
	if (pages > old_tbw * rows)
		pages = old_tbw * rows;
	if (pages < 1)
		pages = 1;
	new_rows = (pages + new_tbw - 1) / new_tbw;
	new_unscaled.x = new_tbw * pgs.x;
	new_unscaled.y = new_rows * pgs.y;
	new_size = ScaleRenderTargetSize(new_unscaled, t->m_scale);
	if (new_size.x > 16384 || new_size.y > 16384)
		return false;

	tex = (t->m_type == GS_TC_DEPTH_STENCIL) ?
		g_ref_device->CreateDepthStencil(new_size.x, new_size.y, t->m_texture->GetFormat(), true) :
		g_ref_device->CreateRenderTarget(new_size.x, new_size.y, t->m_texture->GetFormat(), true);
	if (!tex)
		return false;

	old_size = t->m_texture->GetSize();
	/* A cleared target is the clear everywhere, so its pages need no move;
	 * nor do they when the draw that wants the width keeps nothing of
	 * them and covers every page at it. */
	if (keep_none && draw_rect.x <= 0 && draw_rect.y <= 0 && draw_rect.z >= new_unscaled.x && draw_rect.w >= new_unscaled.y)
		g_ref_device->InvalidateRenderTarget(tex);
	else if (t->m_texture->GetState() == GSTexture::State::Cleared)
	{
		if (t->m_type == GS_TC_DEPTH_STENCIL)
			g_ref_device->ClearDepth(tex, t->m_texture->GetClearDepth());
		else
			g_ref_device->ClearRenderTarget(tex, t->m_texture->GetClearColor());
	}
	else if (t->m_texture->GetState() == GSTexture::State::Dirty)
	{
		for (n = 0; n < pages; n++)
		{
			GSVector4i sr, dr;
			sr.x = (int)(((n % old_tbw) * pgs.x) * t->m_scale);
			sr.y = (int)(((n / old_tbw) * pgs.y) * t->m_scale);
			sr.z = pcsx2_min_i((int)(sr.x + pgs.x * t->m_scale), old_size.x);
			sr.w = pcsx2_min_i((int)(sr.y + pgs.y * t->m_scale), old_size.y);
			if (sr.z <= sr.x || sr.w <= sr.y)
				continue;
			dr.x = (int)(((n % new_tbw) * pgs.x) * t->m_scale);
			dr.y = (int)(((n / new_tbw) * pgs.y) * t->m_scale);
			dr.z = dr.x + (sr.z - sr.x);
			dr.w = dr.y + (sr.w - sr.y);
			if (t->m_type == GS_TC_DEPTH_STENCIL)
				g_ref_device->StretchRect(t->m_texture, GSVector4(sr) / GSVector4(old_size).xyxy(), tex, GSVector4(dr), ShaderConvert::DEPTH_COPY, false);
			else
				g_ref_device->CopyRect(t->m_texture, tex, sr, dr.x, dr.y);
		}
	}

	{
		const GSVector4i in_layout(0, 0, old_tbw * pgs.x, rows * pgs.y);
		t->m_valid = RelayoutRect(t->m_valid.rintersect(in_layout), pgs, old_tbw, new_tbw);
		t->m_drawn_since_read = RelayoutRect(t->m_drawn_since_read.rintersect(in_layout), pgs, old_tbw, new_tbw);
	}
	for (i = 0; i < t->m_dirty.size(); i++)
	{
		GSDirtyRect* d = &t->m_dirty[i];
		d->r = RelayoutRect(d->GetDirtyRect(t->m_TEX0, false).rintersect(GSVector4i(0, 0, old_tbw * pgs.x, rows * pgs.y)), pgs, old_tbw, new_tbw);
		d->psm = t->m_TEX0.PSM;
		d->bw = tbw;
	}

	InvalidateSourcesFromTarget(t);
	m_target_memory_usage = (m_target_memory_usage - t->m_texture->GetMemUsage()) + tex->GetMemUsage();
	g_ref_device->Recycle(t->m_texture);
	t->m_texture = tex;
	t->m_unscaled_size = new_unscaled;
	t->m_TEX0.TBW = tbw;
	return true;
}

bool RefTarget::ResizeTexture(int new_unscaled_width, int new_unscaled_height, bool recycle_old)
{
	if (m_unscaled_size.x == new_unscaled_width && m_unscaled_size.y == new_unscaled_height)
		return true;

	const GSVector2i size = m_texture->GetSize();
	const GSVector2i new_unscaled_size = GSVector2i(new_unscaled_width, new_unscaled_height);
	const GSVector2i new_size = RefTC::ScaleRenderTargetSize(new_unscaled_size, m_scale);
	const bool clear = (new_size.x > size.x || new_size.y > size.y);

	GSTexture* tex = m_texture->IsDepthStencil() ?
						 g_ref_device->CreateDepthStencil(new_size.x, new_size.y, m_texture->GetFormat(), clear) :
						 g_ref_device->CreateRenderTarget(new_size.x, new_size.y, m_texture->GetFormat(), clear);
	if (!tex)
		return false;

	// Only need to copy if it's been written to.
	if (m_texture->GetState() == GSTexture::State::Dirty)
	{
		const GSVector4i rc = GSVector4i::loadh(size._min(new_size));
		if (tex->IsDepthStencil())
		{
			// Can't do partial copies in DirectX for depth textures, and it's probably not ideal in other
			// APIs either. So use a fullscreen quad setting depth instead.
			g_ref_device->StretchRect(m_texture, tex, GSVector4(rc), ShaderConvert::DEPTH_COPY, false);
		}
		else
		{
			// Fast memcpy()-like path for color targets.
			g_ref_device->CopyRect(m_texture, tex, rc, 0, 0);
		}
	}
	else if (m_texture->GetState() == GSTexture::State::Cleared)
	{
		// Otherwise just pass the clear through.
		if (tex->GetType() != GSTexture::Type::DepthStencil)
			g_ref_device->ClearRenderTarget(tex, m_texture->GetClearColor());
		else
			g_ref_device->ClearDepth(tex, m_texture->GetClearDepth());
	}
	else
	{
		g_ref_device->InvalidateRenderTarget(tex);
	}

	g_ref_tc->m_target_memory_usage = (g_ref_tc->m_target_memory_usage - m_texture->GetMemUsage()) + tex->GetMemUsage();

	if (recycle_old)
		g_ref_device->Recycle(m_texture);
	else
		gs_texture_free(m_texture);

	m_texture = tex;
	m_unscaled_size = new_unscaled_size;

	return true;
}
