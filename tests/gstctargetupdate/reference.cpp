/* SPDX-License-Identifier: LGPL-3.0+ */
/* The target update as the texture cache had it in C++, kept as it was
 * but for the names the test gives what it reaches. */
#include "reference.h"

void RefTarget::Update(bool cannot_scale)
{
	m_age = 0;

	// FIXME: the union of the rects may also update wrong parts of the render target (but a lot faster :)
	// GH: it must be doable
	// 1/ rescale the new t to the good size
	// 2/ copy each rectangle (rescale the rectangle) (use CopyRect or multiple vertex)
	// Alternate
	// 1/ uses multiple vertex rectangle

	if (m_dirty.empty())
		return;

	// No handling please
	if (m_type == GS_TC_DEPTH_STENCIL && g_ref_no_depth)
	{
		// do the most likely thing a direct write would do, clear it
		m_dirty.clear();
		return;
	}

	const GSVector4i total_rect = m_dirty.GetTotalRect(m_TEX0, m_unscaled_size);
	if (total_rect.rempty())
	{
		m_dirty.clear();
		return;
	}

	/* The dirty area loads from local memory: parked targets' pixels
	 * there go to it first. */
	RefFlushParked(m_TEX0.TBP0, UnwrappedEndBlock());

	const GSVector4i t_offset(total_rect.xyxy());
	const GSVector4i t_size(total_rect - t_offset);
	const GSVector4 t_sizef(t_size.zwzw());

	/* (drawn GS_TC_SCRATCH_DIRTY at a time, once all are read) */
	GSDevice::MultiStretchRect* drects = static_cast<GSDevice::MultiStretchRect*>(
		gs_scratch_at(&s_scratch_dirty, sizeof(GSDevice::MultiStretchRect) * GS_TC_SCRATCH_DIRTY));
	if (!drects)
		return;

	// This'll leave undefined data in pixels that we're not reading from... shouldn't hurt anything.
	GSTexture* const t = g_ref_device->CreateTexture(t_size.z, t_size.w, 1, GSTexture::Format::Color);
	if (!t)
		return;

	/* Rects apart from one another go up one by one when that is fewer
	 * bytes than the rect around them all. */
	u64 dirty_bytes = 0;
	for (size_t i = 0; i < m_dirty.size(); i++)
	{
		if (m_dirty.GetDirtyRect(i, m_TEX0, total_rect, false).rempty())
			continue;
		const GSVector4i read_r = m_dirty.GetDirtyRect(i, m_TEX0, total_rect, true);
		dirty_bytes += (u64)read_r.width() * (u64)read_r.height();
	}
	const bool per_rect = g_ref_partial && dirty_bytes < (u64)t_size.z * (u64)t_size.w;

	GSTexture::GSMap m;
	const bool mapped = !per_rect && t->Map(m);

	GIFRegTEXA TEXA = {};
	TEXA.AEM = 0;
	TEXA.TA0 = 0;
	TEXA.TA1 = 0x80;

	// Bilinear filtering this is probably not a good thing, at least in native, but upscaling Nearest can be gross and messy.
	// It's needed for depth, though.. filtering depth doesn't make much sense, but SMT3 needs it..
	const bool upscaled = (m_scale != 1.0f);

	u32 ndrects = 0;

	const GSOffset off(RefGetOffset(m_TEX0.TBP0, m_TEX0.TBW, m_TEX0.PSM));
	const u32 bpp = GSLocalMemory::m_psm[m_TEX0.PSM].bpp;

	GSAlphaMinMax alpha_minmax = {255, 0};
	bool transferring_alpha = false;

	for (size_t i = 0; i < m_dirty.size(); i++)
	{
		// Don't align the area we write to the target to the block size. If the format matches, the writes don't need
		// to be block aligned. We still read the whole thing in, because that's the granularity that ReadTexture
		// operates at, but discard those pixels when updating the framebuffer. Onimusha 2 does this dance where it
		// uploads the left 4 pixels to the middle of the image, then moves it to the left, and because we process
		// the move in hardware, local memory never gets updated, and thus is stale.
		const GSVector4i update_r = m_dirty.GetDirtyRect(i, m_TEX0, total_rect, false);
		if (update_r.rempty())
			continue;

		transferring_alpha |= m_dirty[i].rgba.c.a;

		const GSVector4i read_r = m_dirty.GetDirtyRect(i, m_TEX0, total_rect, true);
		const GSVector4i t_r(read_r - t_offset);
		GSTexture::GSMap rm;
		const bool rect_mapped = per_rect && t->Map(rm, &t_r);
		if (rect_mapped || mapped)
		{
			if ((m_TEX0.PSM & 0xf) != PSMCT24 && m_dirty[i].rgba.c.a && bpp >= 16)
			{
				/* The alpha range from local memory, so the rect is
				 * expanded once, into the mapped texture. */
				GSAlphaMinMax new_alpha_minmax;
				if (!(g_ref_partial
						&& read_r.eq(read_r.ralign<Align_Outside>(GSLocalMemory::m_psm[m_TEX0.PSM].bs))
						&& RefAlphaMinMax(&off, &read_r, m_TEX0.PSM, &TEXA,
							&new_alpha_minmax.min, &new_alpha_minmax.max)))
				{
					const int pitch = VectorAlign(read_r.width() * sizeof(u32));
					RefReadTexture(off, read_r, g_ref_scratch, pitch, TEXA);
					new_alpha_minmax = GSGetRGBA8AlphaMinMax(g_ref_scratch, read_r.width(), read_r.height(), pitch);
				}
				alpha_minmax.min = pcsx2_min_i(alpha_minmax.min, new_alpha_minmax.min);
				alpha_minmax.max = pcsx2_max_i(alpha_minmax.max, new_alpha_minmax.max);
			}

			if (rect_mapped)
			{
				RefReadTexture(off, read_r, rm.bits, rm.pitch, TEXA);
				t->Unmap();
			}
			else
				RefReadTexture(
					off, read_r, m.bits + t_r.y * static_cast<u32>(m.pitch) + (t_r.x * sizeof(u32)), m.pitch, TEXA);
		}
		else
		{
			const int pitch = VectorAlign(read_r.width() * sizeof(u32));
			RefReadTexture(off, read_r, g_ref_scratch, pitch, TEXA);

			if ((m_TEX0.PSM & 0xf) != PSMCT24 && m_dirty[i].rgba.c.a && bpp >= 16)
			{
				GSAlphaMinMax new_alpha_minmax = GSGetRGBA8AlphaMinMax(g_ref_scratch, read_r.width(), read_r.height(), pitch);
				alpha_minmax.min = pcsx2_min_i(alpha_minmax.min, new_alpha_minmax.min);
				alpha_minmax.max = pcsx2_max_i(alpha_minmax.max, new_alpha_minmax.max);
			}

			t->Update(t_r, g_ref_scratch, pitch);
		}
		ndrects++;
	}

	if (mapped)
		t->Unmap();

	if (ndrects > 0)
	{
		if (m_type == GS_TC_RENDER_TARGET && transferring_alpha && bpp >= 16)
		{
			if (alpha_minmax.max > 128 || (m_TEX0.PSM & 0xf) == PSMCT24)
				UnscaleRTAlpha();
			else if (!cannot_scale && total_rect.eq(m_valid))
				m_rt_alpha_scale = true;
		}

		ShaderConvert depth_shader = upscaled ? ShaderConvert::RGBA8_TO_FLOAT32_BILN : ShaderConvert::RGBA8_TO_FLOAT32;
		if (m_type == GS_TC_DEPTH_STENCIL && GSLocalMemory::m_psm[m_TEX0.PSM].trbpp != 32)
		{
			switch (GSLocalMemory::m_psm[m_TEX0.PSM].trbpp)
			{
				case 24:
					depth_shader = upscaled ? ShaderConvert::RGBA8_TO_FLOAT24_BILN : ShaderConvert::RGBA8_TO_FLOAT24;
					break;
				case 16:
					depth_shader = upscaled ? ShaderConvert::RGB5A1_TO_FLOAT16_BILN : ShaderConvert::RGB5A1_TO_FLOAT16;
					break;
				default:
					break;
			}
		}

		const ShaderConvert rt_shader = m_rt_alpha_scale ? ShaderConvert::RTA_CORRECTION : ShaderConvert::COPY;
		// No need to sort here, it's all the one texture.
		const ShaderConvert shader = (m_type == GS_TC_RENDER_TARGET) ? rt_shader : depth_shader;

		ndrects = 0;
		for (size_t i = 0; i < m_dirty.size(); i++)
		{
			const GSVector4i update_r = m_dirty.GetDirtyRect(i, m_TEX0, total_rect, false);
			if (update_r.rempty())
				continue;
			GSDevice::MultiStretchRect& drect = drects[ndrects++];
			drect.src = t;
			drect.src_rect = GSVector4(update_r - t_offset) / t_sizef;
			drect.dst_rect = GSVector4(update_r) * GSVector4(m_scale);
			/* Local memory's pixel, a block of the scale's fragments: what the GS
			 * has, for a palette or anything else read pixel for pixel. */
			drect.linear = false;

			// Copy the new GS memory content into the destination texture.
			if (m_type == GS_TC_RENDER_TARGET)
				drect.wmask = static_cast<u8>(m_dirty[i].rgba._u32);
			else if (m_type == GS_TC_DEPTH_STENCIL)
				drect.wmask = 0xF;
			if (ndrects == GS_TC_SCRATCH_DIRTY)
			{
				g_ref_device->DrawMultiStretchRects(drects, ndrects, m_texture, shader);
				ndrects = 0;
			}
		}
		if (ndrects)
			g_ref_device->DrawMultiStretchRects(drects, ndrects, m_texture, shader);
	}

	if (transferring_alpha && bpp >= 16)
	{
		if (m_dirty.size() != 1 || !total_rect.eq(m_valid))
		{
			m_alpha_min = pcsx2_min_i(static_cast<int>(alpha_minmax.min), m_alpha_min);
			m_alpha_max = pcsx2_max_i(static_cast<int>(alpha_minmax.max), m_alpha_max);
		}
		else
		{
			m_alpha_min = alpha_minmax.min;
			m_alpha_max = alpha_minmax.max;
		}

		m_alpha_range |= alpha_minmax.min != alpha_minmax.max;
	}
	g_ref_device->Recycle(t);
	m_dirty.clear();
}

void RefTarget::UpdateIfDirtyIntersects(const GSVector4i& rc)
{
	m_age = 0;

	for (auto& dirty : m_dirty)
	{
		const GSVector4i dirty_rc(dirty.GetDirtyRect(m_TEX0, false));
		if (dirty_rc.rintersect(rc).rempty())
			continue;

		// strictly speaking, we only need to update the area outside of the move.
		// but, to keep things simple, just update the whole thing
		Update();
		break;
	}
}
