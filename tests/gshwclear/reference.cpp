/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWClear.c (and gs_hw_replace_vertices_with_sprite
 * in GSRendererHWVertex.c) replace, as GSRendererHW.cpp had it, kept as
 * it was: the bodies are the class's, made free functions of the C state,
 * their members its fields; the texture cache's lookups and invalidate are
 * the ones the C calls (driver.c's stand-ins). Cut from GSRendererHW.cpp
 * at b4f8907d3 (DetectDoubleHalfClear at 7b90eb3a7, TryGSMemClear and
 * ClearGSLocalMemory at e441a4770). */
#include <stdlib.h>
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCInvalidate.h"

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

extern "C" void ref_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm);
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

/* (the texture cache, as the C calls it; main.c's stand-ins) */
static gs_tc_target* ref_exact(u32 bp, u32 bw, int type, u32 end_bp)
{
	return gs_tc_get_exact_target(&g_tc->dst[type], bp, bw, end_bp);
}
static gs_tc_target* ref_shared_bits_t(u32 bp, u32 psm)
{
	return gs_tc_target_with_shared_bits(g_tc->lists, bp, psm);
}
static void ref_invalidate(int type, u32 bp)
{
	gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), type, bp, PSMCT32, 0, false, nullptr);
}
static bool ref_has_valid_alpha(const gs_tc_target* t) { return (t->m_valid_alpha_low | t->m_valid_alpha_high); }
static GSVector4i ref_unscaled_rect(const gs_tc_target* t) { return GSVector4i::loadh(t->m_unscaled_size); }
/* (this one reads only the environment's PRIM) */
#undef PRIM
#define m_env (r->gs.m_env)
#define m_state_flush_reason (r->gs.m_state_flush_reason)
#define m_primitive_covers_without_gaps (r->gs.m_primitive_covers_without_gaps)

extern "C" bool ref_detect_double_half_clear(gs_renderer_hw* r, bool& no_rt, bool& no_ds)
{
	if (m_mem.m_vm_bytes == 2u * VM_SIZE &&
		gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) >= 512u)
		return false;

	if (m_cached_ctx.TEST.ZTST != ZTST_ALWAYS || m_cached_ctx.ZBUF.ZMSK)
		return false;

	// Block when any bits are masked. Too many false positives if we don't.
	// Siren does a C32+Z24 clear with A masked, GTA:LCS does C32+Z24 but doesn't set FBMSK, leaving half
	// of the alpha channel untouched (no effect because it uses Z24 elsewhere).
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	const GSLocalMemory::psm_t& zbuf_psm = GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM];
	if (((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) != 0 && (m_cached_ctx.FRAME.FBMSK & zbuf_psm.fmsk) != 0))
	{
		if ((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) == (0xFF000000 & frame_psm.fmsk))
		{
			// Alpha is masked, if the alpha is black anyways, and Z is writing to alpha, then just allow it. Tony Hawk Pro Skater 4 doesn't use the alpha channel but does this messy double clear.
			if (frame_psm.trbpp == 32 && zbuf_psm.trbpp == 32 && m_vt.m_max.c.a == 0 && m_vt.m_max.p.z < 0x1000000)
			{
				gs_tc_target* frame = ref_exact(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, GS_TC_RENDER_TARGET, gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes));

				if (frame && frame->m_alpha_max > 0)
					return false;
			}
			else
				return false;
		}
		else
			return false;
	}

	// Z and color must be constant and the same and both are enabled.
	if (m_vt.m_eq.rgba != 0xFFFF || !m_vt.m_eq.z || (no_ds != no_rt))
		return false;

	const u32 write_color = gs_hw_constant_clear_color(r);
	const u32 write_depth = gs_hw_constant_clear_depth(r);
	if (write_color != write_depth)
		return false;

	// Frame and depth pointer can be inverted
	const bool clear_depth = (gs_frame_page_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) > gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes));
	const u32 base = clear_depth ? gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) : m_cached_ctx.FRAME.FBP;
	const u32 half = clear_depth ? m_cached_ctx.FRAME.FBP : gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes);
	const bool enough_bits = (frame_psm.trbpp == zbuf_psm.trbpp);

	// Size of the current draw
	const u32 w_pages = (m_r.z + (frame_psm.pgs.x - 1)) / frame_psm.pgs.x;
	const u32 h_pages = (m_r.w + (frame_psm.pgs.y - 1)) / frame_psm.pgs.y;
	const u32 written_pages = w_pages * h_pages;

	// If both buffers are side by side we can expect a fast clear in on-going
	if (half > (base + written_pages) || half <= base)
		return false;

	// CoD: World at War draws a shadow map with RGB masked at the same page as the depth buffer, which is
	// double-half cleared. For testing, ignore any targets that don't have the bits we're drawing to.
	const bool req_valid_alpha = ((frame_psm.fmsk & zbuf_psm.fmsk) & 0xFF000000u) != 0;
	gs_tc_target* half_point = ref_exact(half << 5, m_cached_ctx.FRAME.FBW, clear_depth ? GS_TC_RENDER_TARGET : GS_TC_DEPTH_STENCIL, half << 5);
	half_point = (half_point && half_point->m_valid_rgb && ref_has_valid_alpha(half_point) == req_valid_alpha) ? half_point : nullptr;
	if (half_point && half_point->m_age <= 1)
		return false;

	// Don't allow double half clear to go through when the number of bits written through FRAME and Z are different.
	// GTA: LCS does this setup, along with a few other games. Thankfully if it's a zero clear, we'll clear both
	// separately, and the end result is the same because it gets invalidated. That's better than falsely detecting
	// double half clears, and ending up with 1024 high render targets which really shouldn't be.
	if ((!enough_bits && frame_psm.fmt != zbuf_psm.fmt && m_cached_ctx.FRAME.FBMSK != ((zbuf_psm.fmt == 1) ? 0xFF000000u : 0)) ||
		!GSUtil::HasCompatibleBits(m_cached_ctx.FRAME.PSM & ~0x30, m_cached_ctx.ZBUF.PSM & ~0x30)) // Bit depth is not the same (i.e. 32bit + 16bit).
	{
		// Spiderman: Web of Shadows clears its depth buffer with 32-bit FRAME and 24-bit Z. So the upper 8 bits of half
		// the depth buffer are not cleared, yay. We can't turn this into a 32-bit clear, because then it'll zero out
		// those bits, which other games need (e.g. Jak 2). We can't do a 24-bit clear, because something might rely
		// on half those bits actually getting zeroed. So, instead, we toss the depth buffer, and let the mem clear
		// path write out FRAME and Z separately, with their associated masks. Limit it to black to avoid false positives.
		if (write_color == 0)
		{
			const gs_tc_target* base_tgt = ref_exact(base * GS_BLOCKS_PER_PAGE,
				m_cached_ctx.FRAME.FBW, clear_depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET,
				m_mem.GetEndBlockAddressForMemory(half * GS_BLOCKS_PER_PAGE, m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r));
			if (base_tgt)
			{
				ref_invalidate(GS_TC_RENDER_TARGET, base * GS_BLOCKS_PER_PAGE);
				ref_invalidate(GS_TC_RENDER_TARGET, half * GS_BLOCKS_PER_PAGE);
				ref_invalidate(GS_TC_DEPTH_STENCIL, base * GS_BLOCKS_PER_PAGE);
				ref_invalidate(GS_TC_DEPTH_STENCIL, half * GS_BLOCKS_PER_PAGE);
			}
		}

		return false;
	}

	// Shortcut, if it's clearing Z then the clut overlap is not reading Z.
	if (m_state_flush_reason == GS_FLUSH_CLUTCHANGE && clear_depth)
		return false;

	const int next_ctx = (m_state_flush_reason == GS_FLUSH_CONTEXTCHANGE) ? m_env.PRIM.CTXT : (1 - m_env.PRIM.CTXT);

	// This is likely a full screen, can only really tell if this frame is used in the next draw, and we need to check if the height fills the next scissor.
	if (m_env.CTXT[next_ctx].FRAME.FBP == m_cached_ctx.FRAME.FBP && m_env.CTXT[next_ctx].FRAME.FBW == m_cached_ctx.FRAME.FBW && m_r.width() == static_cast<int>(m_cached_ctx.FRAME.FBW * 64) && m_r.height() >= static_cast<int>(m_env.CTXT[next_ctx].SCISSOR.SCAY1 + 1))
		return false;

	// Try peeking ahead to confirm whether this is a "normal" clear, where the two buffers just happen to be
	// bang up next to each other, or a double half clear. The two are really difficult to differentiate.
	// Have to check both contexts, because God of War 2 likes to do this in-between setting TRXDIR, which
	// causes a flush, and we don't have the next context backed up index set.
	bool horizontal = false;
	const bool possible_next_clear = !m_env.PRIM.TME && !(m_env.SCANMSK.MSK & 2) && !m_env.CTXT[next_ctx].TEST.ATE && !m_env.CTXT[next_ctx].TEST.DATE &&
		(!m_env.CTXT[next_ctx].TEST.ZTE || m_env.CTXT[next_ctx].TEST.ZTST == ZTST_ALWAYS);

	const bool next_draw_match = m_env.CTXT[next_ctx].FRAME.FBP == m_cached_ctx.FRAME.FBP && gs_zbuf_page_for_memory(&m_env.CTXT[next_ctx].ZBUF, m_mem.m_vm_bytes) == gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes);

	// Match either because we got here early or the information is the same on the next draw and the next draw is not a clear.
	// Likely a misdetection.
	if (next_draw_match && !possible_next_clear)
		return false;

	{
		// Check for a target matching the starting point. It might be in Z or FRAME...
		gs_tc_target* tgt = ref_shared_bits_t(
			base * GS_BLOCKS_PER_PAGE, clear_depth ? m_cached_ctx.ZBUF.PSM : m_cached_ctx.FRAME.PSM);
		tgt = (tgt && tgt->m_valid_rgb && ref_has_valid_alpha(tgt) == req_valid_alpha) ? tgt : nullptr;
		if (!tgt)
		{
			tgt = ref_shared_bits_t(
				base * GS_BLOCKS_PER_PAGE, clear_depth ? m_cached_ctx.FRAME.PSM : m_cached_ctx.ZBUF.PSM);
			tgt = (tgt && tgt->m_valid_rgb && ref_has_valid_alpha(tgt) == req_valid_alpha) ? tgt : nullptr;
		}

		u32 end_block = ((half + written_pages) * GS_BLOCKS_PER_PAGE) - 1;

		if (tgt && tgt->m_age <= 1)
		{
			// Games generally write full pages when doing half clears, so if the half of the buffer doesn't match, we need to round it up to the page edge.
			// Dropship does this with half buffers of 128 high (32 * 4) when the final buffer is only actually 224 high (112 is half, centre of a page).
			GSVector4i target_rect = ref_unscaled_rect(tgt);
			if ((target_rect.w / 2) & (frame_psm.pgs.y - 1))
			{
				target_rect.w = ((target_rect.w / 2) + (frame_psm.pgs.y - 1)) & ~(frame_psm.pgs.y - 1);
				target_rect.w *= 2;
			}
			// If the full size is an odd width and it's trying to do half (in the case of FF7 DoC it goes from 7 to 4), we need to recalculate our end check.
			if ((m_cached_ctx.FRAME.FBW * 2) == (tgt->m_TEX0.TBW + 1))
				end_block = m_mem.GetUnwrappedEndBlockAddressForMemory(tgt->m_base_block, tgt->m_TEX0.TBW + 1, tgt->m_TEX0.PSM, target_rect);
			else
				end_block = m_mem.GetUnwrappedEndBlockAddressForMemory(tgt->m_base_block, (m_cached_ctx.FRAME.FBW == (tgt->m_TEX0.TBW / 2)) ? tgt->m_TEX0.TBW : m_cached_ctx.FRAME.FBW, tgt->m_TEX0.PSM, target_rect);

			// Siren double half clears horizontally with half FBW instead of vertically.
			// We could use the FBW here, but using the rectangle seems a bit safer, because changing FBW
			// from one RT to another isn't uncommon.
			const GSVector4 vr = GSVector4(m_r.rintersect(tgt->m_valid)) / GSVector4(tgt->m_valid);
			horizontal = (vr.z < vr.w);
		}
		else if (((m_env.CTXT[next_ctx].FRAME.FBW + 1) & ~1) == m_cached_ctx.FRAME.FBW * 2)
			horizontal = true;

		// Are we clearing over the middle of this target?
		if ((((half + written_pages) * GS_BLOCKS_PER_PAGE) - 1) > end_block)
			return false;
	}

	// Double the clear rect.
	if (horizontal)
	{
		const int width = m_r.width();
		m_r.z = (w_pages * frame_psm.pgs.x);
		m_r.z += m_r.x + width;

		const u32 new_w_pages = (m_r.z + 63) / 64;
		if (new_w_pages > m_cached_ctx.FRAME.FBW)
			m_cached_ctx.FRAME.FBW *= 2;
	}
	else
	{
		const int height = m_r.height();
		// FBW is a raw register field and zero is legal; the rest of this
		// file reads it through the same clamp.
		m_r.w = ((half - base) / pcsx2_max_i(m_cached_ctx.FRAME.FBW, 1U)) * frame_psm.pgs.y;
		m_r.w += m_r.y + height;
	}
	ref_replace_vertices_with_sprite_any(r, m_r, GSVector2i(1, 1));

	// Prevent wasting time looking up and creating the target which is getting blown away.
	if (frame_psm.trbpp >= zbuf_psm.trbpp)
	{
		ref_set_new_frame(r, base * GS_BLOCKS_PER_PAGE, m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM);
		m_cached_ctx.ZBUF.ZMSK = true;
		no_rt = false;
		no_ds = true;
	}
	else
	{
		ref_set_new_zbuf(r, base * GS_BLOCKS_PER_PAGE, m_cached_ctx.ZBUF.PSM);
		m_cached_ctx.FRAME.FBMSK = 0xFFFFFFFF;
		no_rt = true;
		no_ds = false;
	}

	// Remove any targets at the half-buffer point, they're getting overwritten.
	ref_invalidate(GS_TC_RENDER_TARGET, half * GS_BLOCKS_PER_PAGE);
	ref_invalidate(GS_TC_DEPTH_STENCIL, half * GS_BLOCKS_PER_PAGE);
	return true;
}

/* --- the GS memory clear --- */
static void ref_invalidate_video_mem(const GSOffset& off, const GSVector4i& rc, bool target)
{
	gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), off.bp(), off.bw(), off.psm(), rc.v, target, nullptr, 0);
}
static void ref_invalidate_contained(u32 start_bp, u32 end_bp, u32 write_psm)
{
	gs_tc_invalidate_contained_targets(gs_tc_drop_env_of(g_tc), start_bp, end_bp, write_psm);
}
typedef gs_upload_queue GSUploadQueue;

/* (a zero-initialised queue: the C++ left the bits of BITBLTBUF it did
 * not set as whatever was on the stack, which nothing read) */
extern "C" void ref_clear_gs_local_memory(gs_renderer_hw* r, const GSOffset& off, const GSVector4i& rc_, u32 vert_color)
{
	const u32 psm = (off.psm() == PSMCT32 && m_cached_ctx.FRAME.FBMSK == 0xFF000000u) ? static_cast<u32>(PSMCT24) : off.psm();
	const int format = GSLocalMemory::m_psm[psm].fmt;

	const int left = rc_.left;
	const int right = rc_.right;
	const int bottom = rc_.bottom;
	int top = rc_.top;

	// Process the page aligned region first, then fall back to anything which is not.
	// Since pages are linear in memory, we can do it basically with a vector memset.
	// If the draw area is greater than the FBW.. I don't want to deal with that here..

	const u32 fbw = m_cached_ctx.FRAME.FBW;
	const u32 pages_wide = rc_.z / 64u;
	const GSVector2i& pgs = GSLocalMemory::m_psm[psm].pgs;
	if (left == 0 && top == 0 && (right & (pgs.x - 1)) == 0 && pages_wide <= fbw)
	{
		const u32 pixels_per_page = pgs.x * pgs.y;
		const int page_aligned_bottom = (bottom & ~(pgs.y - 1));

		if (format == GSLocalMemory::PSM_FMT_32)
		{
			const GSVector4i vcolor = GSVector4i(vert_color);
			const u32 iterations_per_page = (pages_wide * pixels_per_page) / 4;
			for (u32 current_page = off.bp() >> 5; top < page_aligned_bottom; top += pgs.y, current_page += fbw)
			{
				current_page &= (GS_MAX_PAGES - 1);
				GSVector4i* ptr = reinterpret_cast<GSVector4i*>(m_mem.vm8() + current_page * GS_PAGE_SIZE);
				GSVector4i* const ptr_end = ptr + iterations_per_page;
				while (ptr != ptr_end)
					*(ptr++) = vcolor;
			}
		}
		else if (format == GSLocalMemory::PSM_FMT_24)
		{
			const GSVector4i mask = GSVector4i::xff000000();
			const GSVector4i vcolor = GSVector4i(vert_color & 0x00ffffffu);
			const u32 iterations_per_page = (pages_wide * pixels_per_page) / 4;
			for (u32 current_page = off.bp() >> 5; top < page_aligned_bottom; top += pgs.y, current_page += fbw)
			{
				current_page &= (GS_MAX_PAGES - 1);
				GSVector4i* ptr = reinterpret_cast<GSVector4i*>(m_mem.vm8() + current_page * GS_PAGE_SIZE);
				GSVector4i* const ptr_end = ptr + iterations_per_page;
				while (ptr != ptr_end)
				{
					*ptr = (*ptr & mask) | vcolor;
					ptr++;
				}
			}
		}
		else if (format == GSLocalMemory::PSM_FMT_16)
		{
			const u16 converted_color = ((vert_color >> 16) & 0x8000) | ((vert_color >> 9) & 0x7C00) |
										((vert_color >> 6) & 0x7E0) | ((vert_color >> 3) & 0x1F);
			const GSVector4i vcolor = GSVector4i::broadcast16(converted_color);
			const u32 iterations_per_page = (pages_wide * pixels_per_page) / 8;
			for (u32 current_page = off.bp() >> 5; top < page_aligned_bottom; top += pgs.y, current_page += fbw)
			{
				current_page &= (GS_MAX_PAGES - 1);
				GSVector4i* ptr = reinterpret_cast<GSVector4i*>(m_mem.vm8() + current_page * GS_PAGE_SIZE);
				GSVector4i* const ptr_end = ptr + iterations_per_page;
				while (ptr != ptr_end)
					*(ptr++) = vcolor;
			}
		}
	}

	if (format == GSLocalMemory::PSM_FMT_32)
	{
		// Based on WritePixel32
		u32* vm = m_mem.vm32();
		for (int y = top; y < bottom; y++)
		{
			GSOffset::PAHelper pa = off.assertSizesMatch(GSLocalMemory::swizzle32).paMulti(0, y);

			for (int x = left; x < right; x++)
				vm[pa.value(x)] = vert_color;
		}
	}
	else if (format == GSLocalMemory::PSM_FMT_24)
	{
		// Based on WritePixel24
		u32* vm = m_mem.vm32();
		const u32 write_color = vert_color & 0xffffffu;
		for (int y = top; y < bottom; y++)
		{
			GSOffset::PAHelper pa = off.assertSizesMatch(GSLocalMemory::swizzle32).paMulti(0, y);

			for (int x = left; x < right; x++)
				vm[pa.value(x)] = (vm[pa.value(x)] & 0xff000000u) | write_color;
		}
	}
	else if (format == GSLocalMemory::PSM_FMT_16)
	{
		const u16 converted_color = ((vert_color >> 16) & 0x8000) | ((vert_color >> 9) & 0x7C00) | ((vert_color >> 6) & 0x7E0) | ((vert_color >> 3) & 0x1F);

		// Based on WritePixel16
		u16* vm = m_mem.vm16();
		for (int y = top; y < bottom; y++)
		{
			GSOffset::PAHelper pa = off.assertSizesMatch(GSLocalMemory::swizzle16).paMulti(0, y);

			for (int x = left; x < right; x++)
				vm[pa.value(x)] = converted_color;
		}
	}
}

extern "C" bool ref_try_gs_mem_clear(gs_renderer_hw* r, bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp,
	bool no_ds, bool preserve_z, bool invalidate_z, u32 ds_end_bp)
{
	if (m_mem.m_vm_bytes == 2u * VM_SIZE &&
		gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) >= 512u)
		return false;

	if (m_primitive_covers_without_gaps == GS_GAPS_FOUND)
		return false;

	// Limit the hack to a single full buffer clear. Some games might use severals column to clear a screen
	// but hopefully it will be enough.
	if (m_r.width() < ((static_cast<int>(m_cached_ctx.FRAME.FBW) - 1) * 64))
		return false;

	if (!no_rt && !preserve_rt)
	{
		ref_clear_gs_local_memory(r, m_context->offset.fb, m_r, gs_hw_constant_clear_color(r));

		if (invalidate_rt)
		{
			ref_invalidate_video_mem(m_context->offset.fb, m_r, false);
			ref_invalidate_contained(
				m_mem.GetStartBlockAddressForMemory(
					gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r),
				rt_end_bp, m_cached_ctx.FRAME.PSM);

			GSUploadQueue clear_queue = {};
			clear_queue.draw = gs_state_n;
			clear_queue.rect = m_r;
			clear_queue.blit.DBP = gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes);
			clear_queue.blit.DBW = m_cached_ctx.FRAME.FBW;
			clear_queue.blit.DPSM = m_cached_ctx.FRAME.PSM;
			clear_queue.zero_clear = true;
			gs_state_push_draw_transfer(&r->gs, &clear_queue);
		}
	}

	if (!no_ds && !preserve_z)
	{
		ref_clear_gs_local_memory(r, m_context->offset.zb, m_r, m_vertex.buff[1].XYZ.Z);

		if (invalidate_z)
		{
			ref_invalidate_video_mem(m_context->offset.zb, m_r, false);
			ref_invalidate_contained(
				m_mem.GetStartBlockAddressForMemory(
					gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, m_r),
				ds_end_bp, m_cached_ctx.ZBUF.PSM);
		}
	}

	return ((invalidate_rt || no_rt) && (invalidate_z || no_ds));
}
