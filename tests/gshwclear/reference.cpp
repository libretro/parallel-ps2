/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWClear.c (and gs_hw_replace_vertices_with_sprite
 * in GSRendererHWVertex.c) replace, as GSRendererHW.cpp had it, kept as
 * it was: the bodies are the class's, made free functions of the C state,
 * their members its fields; the texture cache's lookup is the one the C
 * calls (main.c's stand-in). Cut from GSRendererHW.cpp
 * at b4f8907d3. */
#include <stdlib.h>
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCCache.h"

static const gs_tc_target* ref_shared_bits(u32 bp, u32 psm)
{
	return gs_tc_target_with_shared_bits(g_tc->lists, bp, psm);
}

extern "C" void ref_replace_vertices_with_sprite_uv(gs_renderer_hw* r, const GSVector4i& unscaled_rect, const GSVector4i& unscaled_uv_rect,
	const GSVector2i& unscaled_size, const GSVector4i& scissor);
extern "C" void ref_replace_vertices_with_sprite(gs_renderer_hw* r, const GSVector4i& unscaled_rect, const GSVector2i& unscaled_size);
/* (the class's two overloads) */
static inline void ref_replace_vertices_with_sprite_any(gs_renderer_hw* r, const GSVector4i& a, const GSVector4i& b,
	const GSVector2i& c, const GSVector4i& d)
{
	ref_replace_vertices_with_sprite_uv(r, a, b, c, d);
}
static inline void ref_replace_vertices_with_sprite_any(gs_renderer_hw* r, const GSVector4i& a, const GSVector2i& c)
{
	ref_replace_vertices_with_sprite(r, a, c);
}

#define m_vertex (r->gs.m_vertex)
#define m_index (r->gs.m_index)
#define PRIM (r->gs.PRIM)
#define m_vt (r->gs.m_vt)
#define m_r (r->gs.m_r)
#define m_context (r->gs.m_context)
#define m_drawlist (r->gs.m_drawlist)
#define m_prim_overlap (r->gs.m_prim_overlap)
#define m_mem (r->gs.m_mem)
#define m_cached_ctx (r->hw.m_cached_ctx)

extern "C" void ref_replace_vertices_with_sprite_uv(gs_renderer_hw* r, const GSVector4i& unscaled_rect, const GSVector4i& unscaled_uv_rect,
	const GSVector2i& unscaled_size, const GSVector4i& scissor)
{
	const GSVector4i fpr = unscaled_rect.sll32<4>();
	const GSVector4i fpuv = unscaled_uv_rect.sll32<4>();
	GSVertex* v = m_vertex.buff;

	v[0].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + fpr.x);
	v[0].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + fpr.y);
	v[0].XYZ.Z = v[1].XYZ.Z;
	v[0].RGBAQ = v[1].RGBAQ;
	v[0].FOG = v[1].FOG;

	v[1].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + fpr.z);
	v[1].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + fpr.w);

	if (PRIM->FST)
	{
		v[0].U = fpuv.x;
		v[0].V = fpuv.y;
		v[1].U = fpuv.z;
		v[1].V = fpuv.w;
	}
	else
	{
		const GSVector4 st = GSVector4(unscaled_uv_rect) / GSVector4(GSVector4i(unscaled_size).xyxy());
		GSVector4::storel(&v[0].ST.S, st);
		GSVector4::storeh(&v[1].ST.S, st);
	}

	// Fix up vertex trace.
	m_vt.m_min.p.x = unscaled_rect.x;
	m_vt.m_min.p.y = unscaled_rect.y;
	m_vt.m_min.p.z = v[0].XYZ.Z;
	m_vt.m_max.p.x = unscaled_rect.z;
	m_vt.m_max.p.y = unscaled_rect.w;
	m_vt.m_max.p.z = v[0].XYZ.Z;
	m_vt.m_min.t.x = unscaled_uv_rect.x;
	m_vt.m_min.t.y = unscaled_uv_rect.y;
	m_vt.m_max.t.x = unscaled_uv_rect.z;
	m_vt.m_max.t.y = unscaled_uv_rect.w;
	m_vt.m_min.c = GSVector4i(v[0].RGBAQ.U32[0]).u8to32();
	m_vt.m_max.c = m_vt.m_min.c;
	m_vt.m_eq.rgba = 0xFFFF;
	m_vt.m_eq.z = true;
	m_vt.m_eq.f = true;

	m_vertex.head = m_vertex.tail = m_vertex.next = 2;
	m_index.tail = 2;

	m_r = unscaled_rect;
	m_context->scissor.in = scissor;
	m_vt.m_primclass = GS_SPRITE_CLASS;

	m_drawlist.count = 0;
	m_prim_overlap = GS_OVERLAP_NO;
}

extern "C" void ref_replace_vertices_with_sprite(gs_renderer_hw* r, const GSVector4i& unscaled_rect, const GSVector2i& unscaled_size)
{
	ref_replace_vertices_with_sprite_any(r, unscaled_rect, unscaled_rect, unscaled_size, unscaled_rect);
}

extern "C" void ref_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm)
{
	gs_frame_set_page_for_memory(&m_cached_ctx.FRAME, bp >> 5, m_mem.m_vm_bytes);
	m_cached_ctx.FRAME.FBW = bw;
	m_cached_ctx.FRAME.PSM = psm;
	m_context->offset.fb = m_mem.GetOffset(bp, bw, psm);
}

extern "C" void ref_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm)
{
	gs_zbuf_set_page_for_memory(&m_cached_ctx.ZBUF, bp >> 5, m_mem.m_vm_bytes);
	m_cached_ctx.ZBUF.PSM = psm;
	m_context->offset.zb = m_mem.GetOffset(bp, m_cached_ctx.FRAME.FBW, psm);
}

extern "C" bool ref_detect_striped_double_clear(gs_renderer_hw* r, bool& no_rt, bool& no_ds)
{
	if (m_mem.m_vm_bytes == 2u * VM_SIZE &&
		gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) >= 512u)
		return false;

	const bool single_page_offset =
		abs(static_cast<int>(m_cached_ctx.FRAME.FBP) - static_cast<int>(gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes))) == 1;
	/* The colour and the Z write the same bits of a word: the same format,
	 * or a 32-bit colour with its alpha masked under a 24-bit Z, both of
	 * which write the low three bytes and leave the fourth as it was. */
	const u32 frame_bits = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk & ~m_cached_ctx.FRAME.FBMSK;
	const bool same_format = (m_cached_ctx.FRAME.PSM & 0xF) == (m_cached_ctx.ZBUF.PSM & 0xF);
	const bool same_bits = same_format ||
		((m_cached_ctx.ZBUF.PSM & 0xF) == PSMCT24 && frame_bits == 0x00FFFFFFu);
	const u32 value_mask = same_format ? 0xFFFFFFFFu : 0x00FFFFFFu;
	const bool z_is_frame = (m_cached_ctx.FRAME.FBP == gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) ||
								(m_cached_ctx.FRAME.FBW > 1 && single_page_offset)) && // GT4O Public Beta
							!m_cached_ctx.ZBUF.ZMSK &&
							(m_cached_ctx.FRAME.PSM & 0x30) != (m_cached_ctx.ZBUF.PSM & 0x30) &&
							same_bits && m_vt.m_eq.z == 1 &&
							(m_vertex.buff[1].XYZ.Z & value_mask) == (m_vertex.buff[1].RGBAQ.U32[0] & value_mask);

	// Z and color must be constant and the same and must be drawing strips.
	if (!z_is_frame || m_vt.m_eq.rgba != 0xFFFF)
		return false;

	const GSVector2i page_size = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;
	const int strip_size = ((single_page_offset) ? page_size.x : (page_size.x / 2));

	// Find the biggest gap out of all the verts, most of the time games are nice and do strips,
	// however Lord of the Rings - The Third Age draws the strips 8x8 per sprite, until it makes up 32x8, then does the next 32x8 below.
	// I know, unneccesary, but that's what they did. But this loop should calculate the largest gap, then we can confirm it.
	// LOTR has 4096 verts, so this isn't going to be super fast on that game, most games will be just 16 verts so they should be ok,
	// and I could cheat and stop when we get a size that matches, but that might be a lucky misdetection, I don't wanna risk it.
	int vertex_offset = 0;
	int last_vertex = m_vertex.buff[0].XYZ.X;

	for (u32 i = 1; i < m_vertex.tail; i++)
	{
		vertex_offset = pcsx2_max_i(static_cast<int>((m_vertex.buff[i].XYZ.X - last_vertex) >> 4), vertex_offset);
		last_vertex = m_vertex.buff[i].XYZ.X;

		// Found a gap which is much bigger, no point continuing to scan.
		if (vertex_offset > strip_size)
			break;
	}

	const bool is_strips = vertex_offset == strip_size;

	if (!is_strips)
		return false;

	// Half a page extra width is written through Z.
	// When the FRAME is lower or the same and including offset matches the frame width, it will be set back 64/32 pixels.
	// When the FRAME is higher, that means ZBUF is ahead behind 1 page, so the beginning will be 1 page in
	if (m_cached_ctx.FRAME.FBP < gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) || m_r.x == 0)
		m_r.z += vertex_offset;
	else
		m_r.x -= vertex_offset;

	// And replace the vertex with a fullscreen quad.
	ref_replace_vertices_with_sprite_any(r, m_r, GSVector2i(1, 1));

	// Remove Z, we'll write it through colour.
	m_cached_ctx.ZBUF.ZMSK = true;
	no_rt = false;
	no_ds = true;
	return true;
}

extern "C" bool ref_detect_redundant_buffer_clear(gs_renderer_hw* r, bool& no_rt, bool& no_ds, u32 fm_mask)
{
	// This function handles the case where the game points FRAME and ZBP at the same page, and both FRAME and Z
	// write the same bits. A few games do this, including Flatout 2, DMC3, Ratchet & Clank, Gundam, and Superman.
	if (gs_frame_page_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) != gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) || m_cached_ctx.ZBUF.ZMSK)
		return false;

	// Frame and Z aren't writing any overlapping bits.
	// We can't check for exactly the same bitmask, because some games do C32 FRAME with Z24, and no FBMSK.
	if (((~m_cached_ctx.FRAME.FBMSK & fm_mask) & GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmsk) == 0)
		return false;

	// Make sure the width is page aligned, so we don't break powerdrome-style clears where Z writes the right side of the page.
	// We can't check page alignment on the size entirely, because Ratchet does 256x127 clears...
	// Test cases: Devil May Cry 3, Tom & Jerry.
	if ((m_r.x & 63) != 0 || (m_r.z & 63) != 0)
		return false;

	// Compute how many bits are actually written through FRAME. Normally we'd use popcnt, but we still have to
	// support SSE4.1. If we somehow don't have a contiguous FBMSK, we're in trouble anyway...
	const u32 frame_bits_written = 32 - count_leading_zero(~m_cached_ctx.FRAME.FBMSK & fm_mask);

	// Keep Z if we have a target at this location already, or if Z is writing more bits than FRAME.
	const u32 z_bits_written = GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].trbpp;
	const gs_tc_target* ztgt = ref_shared_bits(gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.ZBUF.PSM);
	const bool keep_z = (ztgt && ztgt->m_valid_rgb && z_bits_written >= frame_bits_written) || (z_bits_written > frame_bits_written);
	if (keep_z)
	{
		m_cached_ctx.FRAME.FBMSK = 0xFFFFFFFFu;
		no_rt = true;
		no_ds = false;
	}
	else
	{
		m_cached_ctx.ZBUF.ZMSK = true;
		no_ds = true;
		no_rt = false;
	}

	return true;
}
