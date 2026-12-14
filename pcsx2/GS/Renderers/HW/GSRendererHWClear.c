/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The hardware renderer's clear detection, as it was in C++
 * (GSRendererHW::SetNewFRAME, SetNewZBUF, DetectStripedDoubleClear,
 * DetectRedundantBufferClear): games clearing colour and depth with one
 * draw, the depth written through the frame or the frame through the
 * depth, made one clear of the one buffer that is kept.
 * tests/gshwclear holds each to that C++ on random draws. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include <stdlib.h>
#include <string.h>

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "../../GSLocalMemory.h"
#include "../../gs_rect.h"

extern gs_lm_psm gs_lm_psm_table[64];
#define HWC_PSM(psm) (&gs_lm_psm_table[(psm)].attr)
/* (the draw's rect, as the other C views it) */
#define HWC_R(r) ((gs_recti*)&(r)->gs.m_r)

void gs_hw_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm)
{
	GIFRegFRAME* f = &r->hw.m_cached_ctx.FRAME;
	gs_frame_set_page_for_memory(f, bp >> 5, GS_STATE_LM(&r->gs)->m_vm_bytes);
	f->FBW = bw;
	f->PSM = psm;
	r->gs.m_context->offset.fb = gs_offset_make(&HWC_PSM(psm)->info, bp, bw, psm);
}

void gs_hw_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm)
{
	GIFRegZBUF* z = &r->hw.m_cached_ctx.ZBUF;
	gs_zbuf_set_page_for_memory(z, bp >> 5, GS_STATE_LM(&r->gs)->m_vm_bytes);
	z->PSM = psm;
	r->gs.m_context->offset.zb = gs_offset_make(&HWC_PSM(psm)->info, bp, r->hw.m_cached_ctx.FRAME.FBW, psm);
}

bool gs_hw_detect_striped_double_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds)
{
	gs_hw_cached_ctx* c    = &r->hw.m_cached_ctx;
	const struct gs_state* s = &r->gs;
	const u32 vm           = GS_STATE_LM(&r->gs)->m_vm_bytes;
	const u32 zbp          = gs_zbuf_page_for_memory(&c->ZBUF, vm);
	gs_recti* rr           = HWC_R(r);
	bool single_page_offset, same_format, same_bits, z_is_frame;
	u32 frame_bits, value_mask, i;
	int strip_size, vertex_offset, last_vertex;
	gs_point one;

	if (vm == 2u * VM_SIZE && zbp >= 512u)
		return false;

	single_page_offset = abs((int)c->FRAME.FBP - (int)zbp) == 1;
	/* The colour and the Z write the same bits of a word: the same
	 * format, or a 32-bit colour with its alpha masked under a 24-bit Z,
	 * both of which write the low three bytes and leave the fourth. */
	frame_bits  = HWC_PSM(c->FRAME.PSM)->fmsk & ~c->FRAME.FBMSK;
	same_format = (c->FRAME.PSM & 0xF) == (c->ZBUF.PSM & 0xF);
	same_bits   = same_format || ((c->ZBUF.PSM & 0xF) == PSMCT24 && frame_bits == 0x00FFFFFFu);
	value_mask  = same_format ? 0xFFFFFFFFu : 0x00FFFFFFu;
	z_is_frame  = (c->FRAME.FBP == zbp || (c->FRAME.FBW > 1 && single_page_offset)) /* GT4O Public Beta */
		&& !c->ZBUF.ZMSK
		&& (c->FRAME.PSM & 0x30) != (c->ZBUF.PSM & 0x30)
		&& same_bits && (s->m_vt.m_eq.value & GS_VT_EQ_Z)
		&& (s->m_vertex.buff[1].f.XYZ.Z & value_mask) == (s->m_vertex.buff[1].w[2] & value_mask);

	/* Z and colour constant and the same, drawn in strips */
	if (!z_is_frame || (s->m_vt.m_eq.value & GS_VT_EQ_RGBA) != 0xFFFFu)
		return false;

	strip_size = single_page_offset ? HWC_PSM(c->FRAME.PSM)->pgs.x : (HWC_PSM(c->FRAME.PSM)->pgs.x / 2);

	/* The biggest step between vertices: most games draw plain strips,
	 * Lord of the Rings - The Third Age draws them 8x8 a sprite up to
	 * 32x8, then the next 32x8 below; the step that matches confirms. */
	vertex_offset = 0;
	last_vertex   = s->m_vertex.buff[0].f.XYZ.X;
	for (i = 1; i < s->m_vertex.tail; i++)
	{
		vertex_offset = pcsx2_max_i((int)((s->m_vertex.buff[i].f.XYZ.X - last_vertex) >> 4), vertex_offset);
		last_vertex   = s->m_vertex.buff[i].f.XYZ.X;
		/* a much bigger gap: not strips */
		if (vertex_offset > strip_size)
			break;
	}
	if (vertex_offset != strip_size)
		return false;

	/* Half a page more width is written through Z: back by it when the
	 * frame is at or below the Z (and not at the left edge), else on */
	if (c->FRAME.FBP < zbp || rr->x == 0)
		rr->z += vertex_offset;
	else
		rr->x -= vertex_offset;

	/* one sprite over the whole of it */
	one.x = 1;
	one.y = 1;
	gs_hw_replace_vertices_with_sprite(r, rr, &one);

	/* Z dropped: written through the colour */
	c->ZBUF.ZMSK = 1;
	*no_rt       = false;
	*no_ds       = true;
	return true;
}

bool gs_hw_detect_redundant_buffer_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds, u32 fm_mask)
{
	/* FRAME and ZBUF at the same page, both writing the same bits: Flatout
	 * 2, DMC3, Ratchet & Clank, Gundam, Superman */
	gs_hw_cached_ctx* c = &r->hw.m_cached_ctx;
	const u32 vm        = GS_STATE_LM(&r->gs)->m_vm_bytes;
	const gs_recti* rr  = HWC_R(r);
	u32 frame_bits_written, z_bits_written;
	const gs_tc_target* ztgt;
	bool keep_z;

	if (gs_frame_page_for_memory(&c->FRAME, vm) != gs_zbuf_page_for_memory(&c->ZBUF, vm) || c->ZBUF.ZMSK)
		return false;

	/* The frame and Z write no bits in common (some games draw a C32
	 * FRAME with Z24 and no FBMSK, so not the same mask exactly) */
	if (((~c->FRAME.FBMSK & fm_mask) & HWC_PSM(c->ZBUF.PSM)->fmsk) == 0)
		return false;

	/* Page-aligned width, or powerdrome-style clears, Z writing the right
	 * of a page, break; not the size, Ratchet clears 256x127 (Devil May
	 * Cry 3, Tom & Jerry) */
	if ((rr->x & 63) != 0 || (rr->z & 63) != 0)
		return false;

	/* The bits written through FRAME (FBMSK contiguous) */
	frame_bits_written = 32 - count_leading_zero((s32)(~c->FRAME.FBMSK & fm_mask));

	/* Z kept when a target there has it already, or it writes more bits */
	z_bits_written = HWC_PSM(c->ZBUF.PSM)->trbpp;
	ztgt           = gs_tc_target_with_shared_bits(g_tc->lists, gs_zbuf_block_for_memory(&c->ZBUF, vm), c->ZBUF.PSM);
	keep_z         = (ztgt && ztgt->m_valid_rgb && z_bits_written >= frame_bits_written) || (z_bits_written > frame_bits_written);
	if (keep_z)
	{
		c->FRAME.FBMSK = 0xFFFFFFFFu;
		*no_rt         = true;
		*no_ds         = false;
	}
	else
	{
		c->ZBUF.ZMSK = 1;
		*no_ds       = true;
		*no_rt       = false;
	}
	return true;
}
