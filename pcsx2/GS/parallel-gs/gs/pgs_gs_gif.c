/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The GS's register writes and GIF paths (pgs_gs.h). MSVC C89. */

#include <assert.h>
#include <string.h>

#include "pgs_gs.h"
#include "pgs_vertex_kernels.h"
#include "../../GSMipTable.h"

#ifdef ENABLE_PCSX2_PROFILER
#include "pcsx2/Profiler.h"
#else
#define PROFILE_ZONE_BEGIN(z) 0
#define PROFILE_ZONE_END(z, prev) do { (void)(prev); } while (0)
#endif

/* --- the register writes ------------------------------------------------------- */

#define PGS_GS_DIRTY_CONTEXT \
	(PGS_DIRTY_DEGENERATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT | PGS_DIRTY_FB_BIT | \
	 PGS_DIRTY_FEEDBACK_BIT | PGS_DIRTY_SCISSOR_BIT)
#define PGS_GS_DIRTY_PRIM \
	(PGS_DIRTY_FEEDBACK_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT | PGS_DIRTY_STATE_BIT)

static void pgs_gs_set_vertex_offset(pgs_gs *gs, uint32_t ctx)
{
	gs->render_pass.ofx = (int32_t)gs->registers.ctx[ctx].xyoffset.desc.OFX;
	gs->render_pass.ofy = (int32_t)gs->registers.ctx[ctx].xyoffset.desc.OFY;
}

static void a_d_PRIM(pgs_gs *gs, uint64_t payload)
{
	PRIMReg prim;
	int prim_delta;
	prim.bits = payload;
	prim_delta = gs->registers.prim.desc.PRIM != prim.desc.PRIM;

	if (gs->registers.prmodecont.desc.AC)
	{
		if (gs->registers.prim.desc.CTXT != prim.desc.CTXT)
		{
			gs->state_tracker.dirty_flags |= PGS_GS_DIRTY_CONTEXT;
			pgs_gs_set_vertex_offset(gs, prim.desc.CTXT);
		}

		pgs_gs_update_internal_register(gs, &gs->registers.prim.bits, payload, PGS_GS_DIRTY_PRIM);

		if (!gs->registers.prim.desc.TME)
			gs->state_tracker.dirty_flags &= ~PGS_DIRTY_TEX_BIT;
	}
	else
	{
		if (gs->registers.prim.desc.PRIM != prim.desc.PRIM && prim.desc.AA1)
			gs->state_tracker.dirty_flags |= PGS_DIRTY_PRIM_TEMPLATE_BIT;
		gs->registers.prim.desc.PRIM = prim.desc.PRIM;
	}

	/* A PRIM change: the optimized handler is either none anyway, or the
	 * A+D one, which does not read PRIM. Which path runs is not known
	 * here, so nothing clever. */
	if (prim_delta)
		pgs_gs_update_draw_handler(gs);

	pgs_gs_reset_vertex_queue(gs);
}

static void a_d_RGBAQ(pgs_gs *gs, uint64_t payload)
{
	gs->registers.rgbaq.bits = payload;
}

/* (Ridge Racer V) */
static void a_d_RGBAQUndocumented(pgs_gs *gs, uint64_t payload)
{
	a_d_RGBAQ(gs, payload);
}

static void a_d_ST(pgs_gs *gs, uint64_t payload)
{
	gs->registers.st.bits = payload;
}

static void a_d_UV(pgs_gs *gs, uint64_t payload)
{
	gs->registers.uv.bits = payload;
}

static void a_d_XYZF2(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_vertex_kick_xyzf(gs, (uint32_t)payload, (uint32_t)(payload >> 32), 0, 0);
	pgs_gs_drawing_kick(gs, 0);
}

static void a_d_XYZ2(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_vertex_kick_xyz(gs, (uint32_t)payload, (uint32_t)(payload >> 32));
	pgs_gs_drawing_kick(gs, 0);
}

static void a_d_XYZF3(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_vertex_kick_xyzf(gs, (uint32_t)payload, (uint32_t)(payload >> 32), 0, 0);
	pgs_gs_drawing_kick(gs, 1);
}

static void a_d_XYZ3(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_vertex_kick_xyz(gs, (uint32_t)payload, (uint32_t)(payload >> 32));
	pgs_gs_drawing_kick(gs, 1);
}

/* MIPTBP1 loaded by a TEX0 write with MTBA set, as GSState does
 * (GSMipTable.h) */
static void pgs_gs_handle_miptbl_gen(pgs_gs *gs, uint32_t ctx_index)
{
	ContextState *ctx = &gs->registers.ctx[ctx_index];
	if (!ctx->tex1.desc.MTBA)
		return;
	if (gs_mip_table_from_tex0(ctx->tex0.bits, gs_mip_table_bpp((uint32_t)ctx->tex0.desc.PSM),
	                           &ctx->miptbl_1_3.bits))
		gs->state_tracker.dirty_flags |= PGS_DIRTY_TEX_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT;
}

static void pgs_gs_write_tex0(pgs_gs *gs, uint32_t ctx, uint64_t payload)
{
	pgs_gs_update_internal_register(gs, &gs->registers.ctx[ctx].tex0.bits, payload,
	                                PGS_DIRTY_FEEDBACK_BIT | PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT |
	                                PGS_DIRTY_TEX_BIT);
	pgs_gs_handle_clut_upload(gs, ctx);
	pgs_page_tracker_flush_if_memory_pressure(&gs->tracker);
	pgs_gs_handle_miptbl_gen(gs, ctx);
}

static void a_d_TEX0_1(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_write_tex0(gs, 0, payload);
}

static void a_d_TEX0_2(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_write_tex0(gs, 1, payload);
}

/* TEX2: TEX0 with the fields it does not carry kept */
static void pgs_gs_write_tex2(pgs_gs *gs, uint32_t ctx, uint64_t payload)
{
	const TEX0Bits *preserve = &gs->registers.ctx[ctx].tex0.desc;
	TEX0Reg tex0;
	tex0.bits = payload;
	tex0.desc.TBP0 = preserve->TBP0;
	tex0.desc.TBW = preserve->TBW;
	tex0.desc.TW = preserve->TW;
	tex0.desc.TH = preserve->TH;
	tex0.desc.TCC = preserve->TCC;
	tex0.desc.TFX = preserve->TFX;
	pgs_gs_write_tex0(gs, ctx, tex0.bits);
}

static void a_d_TEX2_1(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_write_tex2(gs, 0, payload);
}

static void a_d_TEX2_2(pgs_gs *gs, uint64_t payload)
{
	pgs_gs_write_tex2(gs, 1, payload);
}

#define PGS_GS_CONTEXT_REGISTER(name, field, flags) \
	static void a_d_##name##_1(pgs_gs *gs, uint64_t payload) \
	{ \
		pgs_gs_update_internal_register(gs, &gs->registers.ctx[0].field.bits, payload, flags); \
	} \
	static void a_d_##name##_2(pgs_gs *gs, uint64_t payload) \
	{ \
		pgs_gs_update_internal_register(gs, &gs->registers.ctx[1].field.bits, payload, flags); \
	}

#define PGS_GS_REGISTER(name, field, flags) \
	static void a_d_##name(pgs_gs *gs, uint64_t payload) \
	{ \
		pgs_gs_update_internal_register(gs, &gs->registers.field.bits, payload, flags); \
	}

PGS_GS_CONTEXT_REGISTER(CLAMP, clamp, PGS_DIRTY_FEEDBACK_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT)
PGS_GS_CONTEXT_REGISTER(TEX1, tex1, PGS_DIRTY_FEEDBACK_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT)
PGS_GS_CONTEXT_REGISTER(MIPTBP1, miptbl_1_3, PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT)
PGS_GS_CONTEXT_REGISTER(MIPTBP2, miptbl_4_6, PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT)
PGS_GS_CONTEXT_REGISTER(SCISSOR, scissor, PGS_DIRTY_SCISSOR_BIT | PGS_DIRTY_DEGENERATE_BIT)
PGS_GS_CONTEXT_REGISTER(ALPHA, alpha, PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_DEGENERATE_BIT)
PGS_GS_CONTEXT_REGISTER(TEST, test, PGS_DIRTY_DEGENERATE_BIT | PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT)
PGS_GS_CONTEXT_REGISTER(FBA, fba, PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT)
PGS_GS_CONTEXT_REGISTER(FRAME, frame,
                        PGS_DIRTY_DEGENERATE_BIT | PGS_DIRTY_FEEDBACK_BIT | PGS_DIRTY_TEX_BIT | PGS_DIRTY_FB_BIT |
                        PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_SCISSOR_BIT)
PGS_GS_CONTEXT_REGISTER(ZBUF, zbuf,
                        PGS_DIRTY_FEEDBACK_BIT | PGS_DIRTY_DEGENERATE_BIT | PGS_DIRTY_TEX_BIT | PGS_DIRTY_FB_BIT |
                        PGS_DIRTY_PRIM_TEMPLATE_BIT)
PGS_GS_REGISTER(SCANMSK, scanmsk, PGS_DIRTY_PRIM_TEMPLATE_BIT)
PGS_GS_REGISTER(TEXA, texa, PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT)
PGS_GS_REGISTER(DIMX, dimx, PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT)
PGS_GS_REGISTER(DTHE, dthe, PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT)
PGS_GS_REGISTER(COLCLAMP, colclamp, PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT)
PGS_GS_REGISTER(PABE, pabe, PGS_DIRTY_STATE_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT)

static void a_d_FOG(pgs_gs *gs, uint64_t payload)
{
	gs->registers.fog.bits = payload;
}

static void a_d_XYOFFSET_1(pgs_gs *gs, uint64_t payload)
{
	gs->registers.ctx[0].xyoffset.bits = payload;
	if (gs->registers.prim.desc.CTXT == 0)
		pgs_gs_set_vertex_offset(gs, 0);
}

static void a_d_XYOFFSET_2(pgs_gs *gs, uint64_t payload)
{
	gs->registers.ctx[1].xyoffset.bits = payload;
	if (gs->registers.prim.desc.CTXT == 1)
		pgs_gs_set_vertex_offset(gs, 1);
}

static void a_d_PRMODECONT(pgs_gs *gs, uint64_t payload)
{
	gs->registers.prmodecont.bits = payload;
}

static void a_d_PRMODE(pgs_gs *gs, uint64_t payload)
{
	PRIMReg prim;
	if (gs->registers.prmodecont.desc.AC)
		return;

	prim.bits = payload;
	prim.desc.PRIM = gs->registers.prim.desc.PRIM;

	if (gs->registers.prim.desc.CTXT != prim.desc.CTXT)
	{
		gs->state_tracker.dirty_flags |= PGS_GS_DIRTY_CONTEXT;
		pgs_gs_set_vertex_offset(gs, prim.desc.CTXT);
	}

	pgs_gs_update_internal_register(gs, &gs->registers.prim.bits, prim.bits, PGS_GS_DIRTY_PRIM);

	if (!gs->registers.prim.desc.TME)
		gs->state_tracker.dirty_flags &= ~PGS_DIRTY_TEX_BIT;
}

static void a_d_TEXCLUT(pgs_gs *gs, uint64_t payload)
{
	gs->registers.texclut.bits = payload;
}

static void a_d_FOGCOL(pgs_gs *gs, uint64_t payload)
{
	gs->registers.fogcol.bits = payload;
	/* (the cached primitive record carries the fog colour) */
	gs->state_tracker.dirty_flags |= PGS_DIRTY_PRIM_TEMPLATE_BIT;
}

static void a_d_TEXFLUSH(pgs_gs *gs, uint64_t payload)
{
	/* TEXFLUSH is not relied on fully, but our own tracking; it is a
	 * useful heuristic in some edge cases, for textures held during a
	 * pass. A game that never uses it should probably ignore potential
	 * feedback hazards, which are very unlikely real. Newly seen textures
	 * ignore it, as games get it wrong regularly; the counter is not moved
	 * yet, until it is known to target a real cached texture rather than
	 * the new one most likely. */
	(void)payload;
	gs->state_tracker.texflush_counter_pending = 1;
}

static void a_d_BITBLTBUF(pgs_gs *gs, uint64_t payload)
{
	gs->registers.bitbltbuf.bits = payload;
}

static void a_d_TRXPOS(pgs_gs *gs, uint64_t payload)
{
	gs->registers.trxpos.bits = payload;
}

static void a_d_TRXREG(pgs_gs *gs, uint64_t payload)
{
	gs->registers.trxreg.bits = payload;
}

static void a_d_TRXDIR(pgs_gs *gs, uint64_t payload)
{
	gs->registers.trxdir.bits = payload;
	pgs_gs_init_transfer(gs);
}

static void pgs_gs_check_pending_transfer(pgs_gs *gs)
{
	if (gs->transfer_state.host_to_local_active &&
	    pgs_gs_transfer_payload_qwords(gs) >= gs->transfer_state.required_qwords)
		pgs_gs_flush_pending_transfer(gs, 0);
}

/* Normally written by a GIF tag and IMAGE, which spams HWREG with data,
 * but nothing stops an application writing it on its own. */
static void a_d_HWREG(pgs_gs *gs, uint64_t payload)
{
	if (gs->transfer_state.host_to_local_active)
	{
		pgs_gs_transfer_append(gs, &payload, 1);
		/* flushed once enough is in */
		pgs_gs_check_pending_transfer(gs);
	}
}

static void pgs_gs_hwreg_multi(pgs_gs *gs, const uint64_t *payload, size_t count)
{
	pgs_gs_transfer *t = &gs->transfer_state;
	if (!t->host_to_local_active)
		return;
	/* The whole transfer in this packet: flushed from it as it lies. */
	if (pgs_gs_transfer_payload_qwords(gs) == 0 && count >= t->required_qwords)
	{
		t->direct = payload;
		t->direct_qwords = count;
		pgs_gs_flush_pending_transfer(gs, 0);
		t->direct = NULL;
		t->direct_qwords = 0;
		return;
	}
	pgs_gs_transfer_append(gs, payload, count);
	/* flushed once enough is in */
	pgs_gs_check_pending_transfer(gs);
}

/* SIGNAL, FINISH and LABEL: nothing in the core listens for them (the GS
 * side of the core handles CSR), so the writes have no effect here. */
static void a_d_SIGNAL(pgs_gs *gs, uint64_t payload)
{
	(void)gs;
	(void)payload;
}

static void a_d_FINISH(pgs_gs *gs, uint64_t payload)
{
	(void)gs;
	(void)payload;
}

static void a_d_LABEL(pgs_gs *gs, uint64_t payload)
{
	(void)gs;
	(void)payload;
}

static void pgs_gs_reglist_nop(pgs_gs *gs, uint64_t payload)
{
	(void)gs;
	(void)payload;
}

void pgs_gs_write_register(pgs_gs *gs, RegisterAddr addr, uint64_t payload)
{
	gs->ad_handlers[(uint32_t)addr & 127u](gs, payload);
}

/* --- the packed registers ------------------------------------------------------------ */

static void pgs_gs_packed_nop(pgs_gs *gs, const void *words)
{
	(void)gs;
	(void)words;
}

static PGS_KICK_INLINE void pgs_gs_packed_RGBAQ(pgs_gs *gs, const void *words)
{
	const PackedRGBAQBits *rgba = (const PackedRGBAQBits *)words;
	gs->registers.rgbaq.desc.R = rgba->R;
	gs->registers.rgbaq.desc.G = rgba->G;
	gs->registers.rgbaq.desc.B = rgba->B;
	gs->registers.rgbaq.desc.A = rgba->A;
	gs->registers.rgbaq.desc.Q = gs->registers.internal_q;
}

static PGS_KICK_INLINE void pgs_gs_packed_ST(pgs_gs *gs, const void *words)
{
	const PackedSTBits *st = (const PackedSTBits *)words;
	gs->registers.st.desc.S = st->S;
	gs->registers.st.desc.T = st->T;
	gs->registers.internal_q = st->Q;
}

static PGS_KICK_INLINE void pgs_gs_packed_UV(pgs_gs *gs, const void *words)
{
	const PackedUVBits *uv = (const PackedUVBits *)words;
	gs->registers.uv.desc.U = uv->U;
	gs->registers.uv.desc.V = uv->V;
}

static void pgs_gs_packed_FOG(pgs_gs *gs, const void *words)
{
	const PackedFOGBits *fog = (const PackedFOGBits *)words;
	gs->registers.fog.desc.FOG = fog->F;
}

static void pgs_gs_packed_RGBAQ_handler(pgs_gs *gs, const void *words)
{
	pgs_gs_packed_RGBAQ(gs, words);
}

static void pgs_gs_packed_ST_handler(pgs_gs *gs, const void *words)
{
	pgs_gs_packed_ST(gs, words);
}

static void pgs_gs_packed_UV_handler(pgs_gs *gs, const void *words)
{
	pgs_gs_packed_UV(gs, words);
}

/* A packed XYZF or XYZ: the vertex kicked, its drawing kick's ADC */
static PGS_KICK_INLINE int pgs_gs_packed_vertex(pgs_gs *gs, const void *words, int fog)
{
	if (fog)
	{
		const PackedXYZFBits *xyzf = (const PackedXYZFBits *)words;
		XYZFReg bits;
		uint32_t raw_z;
		bits.bits = 0;
		bits.desc.X = xyzf->X;
		bits.desc.Y = xyzf->Y;
		bits.desc.Z = xyzf->Z;
		bits.desc.F = xyzf->F;
		memcpy(&raw_z, (const uint8_t *)words + 8, sizeof(raw_z));
		pgs_gs_vertex_kick_xyzf(gs, bits.words[0], bits.words[1], raw_z, 1);
		return xyzf->ADC;
	}
	else
	{
		const PackedXYZBits *xyz = (const PackedXYZBits *)words;
		XYZReg bits;
		bits.bits = 0;
		bits.desc.X = xyz->X;
		bits.desc.Y = xyz->Y;
		bits.desc.Z = xyz->Z;
		pgs_gs_vertex_kick_xyz(gs, bits.words[0], bits.words[1]);
		return xyz->ADC;
	}
}

static void pgs_gs_packed_XYZF2(pgs_gs *gs, const void *words)
{
	pgs_gs_drawing_kick(gs, pgs_gs_packed_vertex(gs, words, 1));
}

static void pgs_gs_packed_XYZ2(pgs_gs *gs, const void *words)
{
	pgs_gs_drawing_kick(gs, pgs_gs_packed_vertex(gs, words, 0));
}

static void pgs_gs_packed_XYZF3(pgs_gs *gs, const void *words)
{
	(void)pgs_gs_packed_vertex(gs, words, 1);
	pgs_gs_drawing_kick(gs, 1);
}

static void pgs_gs_packed_XYZ3(pgs_gs *gs, const void *words)
{
	(void)pgs_gs_packed_vertex(gs, words, 0);
	pgs_gs_drawing_kick(gs, 1);
}

#define PGS_GS_PACKED_A_D(name) \
	static void pgs_gs_packed_##name(pgs_gs *gs, const void *words) \
	{ \
		a_d_##name(gs, *(const uint64_t *)words); \
	}
PGS_GS_PACKED_A_D(PRIM)
PGS_GS_PACKED_A_D(TEX0_1)
PGS_GS_PACKED_A_D(TEX0_2)
PGS_GS_PACKED_A_D(CLAMP_1)
PGS_GS_PACKED_A_D(CLAMP_2)

/* --- the loops of a GIF tag that come up again and again --------------------- */

/* (the idea is GSdx's, but obvious from a few dumps) */

/* A vertex with its PRIM known: the kick straight to its shape's */
static PGS_KICK_INLINE void pgs_gs_kick_prim(pgs_gs *gs, int adc, uint32_t prim)
{
	switch (prim)
	{
	case PGS_PRIMTYPE_POINT:
		pgs_gs_drawing_kick_point(gs, adc);
		break;
	case PGS_PRIMTYPE_LINE_LIST:
		pgs_gs_drawing_kick_line_list(gs, adc);
		break;
	case PGS_PRIMTYPE_LINE_STRIP:
		pgs_gs_drawing_kick_line_strip(gs, adc);
		break;
	case PGS_PRIMTYPE_TRIANGLE_LIST:
		pgs_gs_drawing_kick_triangle_list(gs, adc);
		break;
	case PGS_PRIMTYPE_TRIANGLE_STRIP:
		pgs_gs_drawing_kick_triangle_strip(gs, adc);
		break;
	case PGS_PRIMTYPE_TRIANGLE_FAN:
		pgs_gs_drawing_kick_triangle_fan(gs, adc);
		break;
	case PGS_PRIMTYPE_SPRITE:
		pgs_gs_drawing_kick_sprite(gs, adc);
		break;
	default:
		break;
	}
	pgs_gs_post_draw_kick_handler(gs);
}

static PGS_KICK_INLINE void pgs_gs_packed_xyz_prim(pgs_gs *gs, const void *words, int fog, uint32_t prim)
{
	pgs_gs_kick_prim(gs, pgs_gs_packed_vertex(gs, words, fog), prim);
}

static PGS_KICK_INLINE void pgs_gs_loop_stq_rgba_xyz(pgs_gs *gs, const void *words_, uint32_t num_vertices,
	int fog, uint32_t prim)
{
	const uint8_t *words = (const uint8_t *)words_;
	uint32_t i;
	for (i = 0; i < num_vertices; i++, words += 48)
	{
		pgs_gs_packed_ST(gs, words + 0);
		pgs_gs_packed_RGBAQ(gs, words + 16);
		pgs_gs_packed_xyz_prim(gs, words + 32, fog, prim);
	}
}

static PGS_KICK_INLINE void pgs_gs_loop_uv_rgba_xyz(pgs_gs *gs, const void *words_, uint32_t num_vertices,
	int fog, uint32_t prim)
{
	const uint8_t *words = (const uint8_t *)words_;
	uint32_t i;
	for (i = 0; i < num_vertices; i++, words += 48)
	{
		pgs_gs_packed_UV(gs, words + 0);
		pgs_gs_packed_RGBAQ(gs, words + 16);
		pgs_gs_packed_xyz_prim(gs, words + 32, fog, prim);
	}
}

static PGS_KICK_INLINE void pgs_gs_loop_st_xyz_st_rgba_xyz_sprite(pgs_gs *gs, const void *words_,
	uint32_t num_sprites, int fog)
{
	const uint8_t *words = (const uint8_t *)words_;
	uint32_t i;
	for (i = 0; i < num_sprites; i++, words += 80)
	{
		pgs_gs_packed_ST(gs, words + 0);
		pgs_gs_packed_xyz_prim(gs, words + 16, fog, PGS_PRIMTYPE_SPRITE);
		pgs_gs_packed_ST(gs, words + 32);
		pgs_gs_packed_RGBAQ(gs, words + 48);
		pgs_gs_packed_xyz_prim(gs, words + 64, fog, PGS_PRIMTYPE_SPRITE);
	}
}

static PGS_KICK_INLINE void pgs_gs_loop_ad_only(pgs_gs *gs, const void *words, uint32_t num_loops, uint32_t count)
{
	const PackedADReg *ad = (const PackedADReg *)words;
	uint32_t i, j;
	for (i = 0; i < num_loops; i++)
		for (j = 0; j < count; j++, ad++)
			pgs_gs_write_register(gs, (RegisterAddr)ad->desc.ADDR, ad->desc.data);
}

#define PGS_GS_LOOP_STQ(fog, prim, factor) \
	static void pgs_gs_loop_stq_##fog##_##prim##_##factor(pgs_gs *gs, const void *words, uint32_t loops) \
	{ \
		pgs_gs_loop_stq_rgba_xyz(gs, words, loops * (factor), fog, prim); \
	}
#define PGS_GS_LOOP_UV(fog, prim) \
	static void pgs_gs_loop_uv_##fog##_##prim(pgs_gs *gs, const void *words, uint32_t loops) \
	{ \
		pgs_gs_loop_uv_rgba_xyz(gs, words, loops, fog, prim); \
	}
#define PGS_GS_LOOP_STQ_ALL(fog) \
	PGS_GS_LOOP_STQ(fog, 0, 1) PGS_GS_LOOP_STQ(fog, 1, 1) PGS_GS_LOOP_STQ(fog, 2, 1) PGS_GS_LOOP_STQ(fog, 3, 1) \
	PGS_GS_LOOP_STQ(fog, 4, 1) PGS_GS_LOOP_STQ(fog, 5, 1) PGS_GS_LOOP_STQ(fog, 6, 1) PGS_GS_LOOP_STQ(fog, 7, 1)
#define PGS_GS_LOOP_UV_ALL(fog) \
	PGS_GS_LOOP_UV(fog, 0) PGS_GS_LOOP_UV(fog, 1) PGS_GS_LOOP_UV(fog, 2) PGS_GS_LOOP_UV(fog, 3) \
	PGS_GS_LOOP_UV(fog, 4) PGS_GS_LOOP_UV(fog, 5) PGS_GS_LOOP_UV(fog, 6) PGS_GS_LOOP_UV(fog, 7)

PGS_GS_LOOP_STQ_ALL(0)
PGS_GS_LOOP_STQ_ALL(1)
PGS_GS_LOOP_UV_ALL(0)
PGS_GS_LOOP_UV_ALL(1)
PGS_GS_LOOP_STQ(0, 1, 2)
PGS_GS_LOOP_STQ(1, 1, 2)
PGS_GS_LOOP_STQ(0, 3, 3)
PGS_GS_LOOP_STQ(1, 3, 3)

static void pgs_gs_loop_sprite_1(pgs_gs *gs, const void *words, uint32_t loops)
{
	pgs_gs_loop_st_xyz_st_rgba_xyz_sprite(gs, words, loops, 1);
}

static void pgs_gs_loop_sprite_0(pgs_gs *gs, const void *words, uint32_t loops)
{
	pgs_gs_loop_st_xyz_st_rgba_xyz_sprite(gs, words, loops, 0);
}

#define PGS_GS_LOOP_AD(count) \
	static void pgs_gs_loop_ad_##count(pgs_gs *gs, const void *words, uint32_t loops) \
	{ \
		pgs_gs_loop_ad_only(gs, words, loops, count); \
	}
PGS_GS_LOOP_AD(1) PGS_GS_LOOP_AD(2) PGS_GS_LOOP_AD(3) PGS_GS_LOOP_AD(4) PGS_GS_LOOP_AD(5) PGS_GS_LOOP_AD(6)
PGS_GS_LOOP_AD(7) PGS_GS_LOOP_AD(8) PGS_GS_LOOP_AD(9) PGS_GS_LOOP_AD(10) PGS_GS_LOOP_AD(11) PGS_GS_LOOP_AD(12)
PGS_GS_LOOP_AD(13) PGS_GS_LOOP_AD(14) PGS_GS_LOOP_AD(15) PGS_GS_LOOP_AD(16)

/* Indexed by PGS_GIF_HANDLER_* (pgs_util.c), which says which loops they fit. */
static const pgs_gs_loop_handler pgs_gs_loop_handlers[] = {
	NULL,
	pgs_gs_loop_stq_0_0_1, pgs_gs_loop_stq_0_1_1, pgs_gs_loop_stq_0_2_1, pgs_gs_loop_stq_0_3_1,
	pgs_gs_loop_stq_0_4_1, pgs_gs_loop_stq_0_5_1, pgs_gs_loop_stq_0_6_1, pgs_gs_loop_stq_0_7_1,
	pgs_gs_loop_stq_1_0_1, pgs_gs_loop_stq_1_1_1, pgs_gs_loop_stq_1_2_1, pgs_gs_loop_stq_1_3_1,
	pgs_gs_loop_stq_1_4_1, pgs_gs_loop_stq_1_5_1, pgs_gs_loop_stq_1_6_1, pgs_gs_loop_stq_1_7_1,
	pgs_gs_loop_uv_0_0, pgs_gs_loop_uv_0_1, pgs_gs_loop_uv_0_2, pgs_gs_loop_uv_0_3,
	pgs_gs_loop_uv_0_4, pgs_gs_loop_uv_0_5, pgs_gs_loop_uv_0_6, pgs_gs_loop_uv_0_7,
	pgs_gs_loop_uv_1_0, pgs_gs_loop_uv_1_1, pgs_gs_loop_uv_1_2, pgs_gs_loop_uv_1_3,
	pgs_gs_loop_uv_1_4, pgs_gs_loop_uv_1_5, pgs_gs_loop_uv_1_6, pgs_gs_loop_uv_1_7,
	pgs_gs_loop_sprite_1,
	pgs_gs_loop_sprite_0,
	pgs_gs_loop_stq_0_1_2,
	pgs_gs_loop_stq_1_1_2,
	pgs_gs_loop_stq_0_3_3,
	pgs_gs_loop_stq_1_3_3,
	pgs_gs_loop_ad_16, pgs_gs_loop_ad_1, pgs_gs_loop_ad_2, pgs_gs_loop_ad_3, pgs_gs_loop_ad_4,
	pgs_gs_loop_ad_5, pgs_gs_loop_ad_6, pgs_gs_loop_ad_7, pgs_gs_loop_ad_8, pgs_gs_loop_ad_9,
	pgs_gs_loop_ad_10, pgs_gs_loop_ad_11, pgs_gs_loop_ad_12, pgs_gs_loop_ad_13, pgs_gs_loop_ad_14,
	pgs_gs_loop_ad_15
};
typedef char pgs_gs_loop_handlers_count[sizeof(pgs_gs_loop_handlers) / sizeof(pgs_gs_loop_handlers[0]) ==
                                        PGS_GIF_HANDLER_COUNT ? 1 : -1];

void pgs_gs_update_optimized_gif_handler(pgs_gs *gs, uint32_t path)
{
	const GIFTagBits *tag = &gs->paths[path].tag;
	unsigned handler = pgs_gif_packed_handler((uint32_t)tag->FLG, (uint32_t)tag->NLOOP, (uint32_t)tag->NREG,
	                                          tag->REGS, (uint32_t)gs->registers.prim.desc.PRIM);
	/* (the loops that kick a shape straight pass the upscaler's handler by) */
	if (gs->upscaler && handler < PGS_GIF_HANDLER_AD_ONLY)
		handler = 0;
	gs->optimized_draw_handler[path] = pgs_gs_loop_handlers[handler];
}

void pgs_gs_setup_handlers(pgs_gs *gs)
{
	unsigned i;
	for (i = 0; i < 128; i++)
		gs->ad_handlers[i] = pgs_gs_reglist_nop;
	for (i = 0; i < 16; i++)
	{
		gs->reglist_handlers[i] = pgs_gs_reglist_nop;
		gs->packed_handlers[i] = pgs_gs_packed_nop;
	}

	gs->draw_handler = pgs_gs_drawing_kick_invalid;

#define DECL_REG(reg, addr) gs->ad_handlers[addr] = a_d_##reg;
#include "gs_register_addr.h"
#undef DECL_REG

	gs->reglist_handlers[PGS_GIFADDR_PRIM] = a_d_PRIM;
	gs->reglist_handlers[PGS_GIFADDR_RGBAQ] = a_d_RGBAQ;
	gs->reglist_handlers[PGS_GIFADDR_ST] = a_d_ST;
	gs->reglist_handlers[PGS_GIFADDR_UV] = a_d_UV;
	gs->reglist_handlers[PGS_GIFADDR_XYZF2] = a_d_XYZF2;
	gs->reglist_handlers[PGS_GIFADDR_XYZ2] = a_d_XYZ2;
	gs->reglist_handlers[PGS_GIFADDR_TEX0_1] = a_d_TEX0_1;
	gs->reglist_handlers[PGS_GIFADDR_TEX0_2] = a_d_TEX0_2;
	gs->reglist_handlers[PGS_GIFADDR_CLAMP_1] = a_d_CLAMP_1;
	gs->reglist_handlers[PGS_GIFADDR_CLAMP_2] = a_d_CLAMP_2;
	gs->reglist_handlers[PGS_GIFADDR_FOG] = a_d_FOG;
	gs->reglist_handlers[PGS_GIFADDR_XYZF3] = a_d_XYZF3;
	gs->reglist_handlers[PGS_GIFADDR_XYZ3] = a_d_XYZ3;

	gs->packed_handlers[PGS_GIFADDR_PRIM] = pgs_gs_packed_PRIM;
	gs->packed_handlers[PGS_GIFADDR_RGBAQ] = pgs_gs_packed_RGBAQ_handler;
	gs->packed_handlers[PGS_GIFADDR_ST] = pgs_gs_packed_ST_handler;
	gs->packed_handlers[PGS_GIFADDR_UV] = pgs_gs_packed_UV_handler;
	gs->packed_handlers[PGS_GIFADDR_TEX0_1] = pgs_gs_packed_TEX0_1;
	gs->packed_handlers[PGS_GIFADDR_TEX0_2] = pgs_gs_packed_TEX0_2;
	gs->packed_handlers[PGS_GIFADDR_CLAMP_1] = pgs_gs_packed_CLAMP_1;
	gs->packed_handlers[PGS_GIFADDR_CLAMP_2] = pgs_gs_packed_CLAMP_2;
	gs->packed_handlers[PGS_GIFADDR_FOG] = pgs_gs_packed_FOG;
	gs->packed_handlers[PGS_GIFADDR_XYZF2] = pgs_gs_packed_XYZF2;
	gs->packed_handlers[PGS_GIFADDR_XYZ2] = pgs_gs_packed_XYZ2;
	gs->packed_handlers[PGS_GIFADDR_XYZF3] = pgs_gs_packed_XYZF3;
	gs->packed_handlers[PGS_GIFADDR_XYZ3] = pgs_gs_packed_XYZ3;
}

/* --- the GIF paths ----------------------------------------------------------------------- */

void pgs_gs_gif_transfer(pgs_gs *gs, uint32_t path_index, const void *data, size_t size)
{
	const GIFTagBits *qwords = (const GIFTagBits *)data;
	const uint64_t *word64 = (const uint64_t *)data;
	GIFPath *path;
	uint32_t nreg;
	size_t i;

	/* (in units of 128 bits) */
	assert(path_index < 4);
	assert(size % 16 == 0);
	size /= 16;
	path = &gs->paths[path_index];

	if (size == 0)
		return;

	nreg = path->tag.NREG == 0 ? 16 : path->tag.NREG;

	for (i = 0; i < size;)
	{
		const int needs_gif_tag = path->loop == path->tag.NLOOP;
		if (needs_gif_tag)
		{
			path->tag = qwords[i];
			/* PRIM set */
			if (path->tag.FLG == PGS_GIFTAG_PACKED && path->tag.PRE != 0 && path->tag.NLOOP)
				a_d_PRIM(gs, path->tag.PRIM);

			pgs_gs_update_optimized_gif_handler(gs, path_index);

			path->loop = 0;
			path->reg = 0;
			i++;
			nreg = path->tag.NREG == 0 ? 16 : path->tag.NREG;

			if (path->tag.NLOOP)
				gs->registers.internal_q = 1.0f;
		}
		else if (path->reg == 0 && gs->optimized_draw_handler[path_index])
		{
			uint32_t nloops_to_run = (uint32_t)(size / nreg);
			if (nloops_to_run > path->tag.NLOOP - path->loop)
				nloops_to_run = path->tag.NLOOP - path->loop;
			{
				const int zone = PROFILE_ZONE_BEGIN(ZONE_GS_DRAWKICK);
				gs->optimized_draw_handler[path_index](gs, &qwords[i], nloops_to_run);
				PROFILE_ZONE_END(ZONE_GS_DRAWKICK, zone);
			}
			i += nloops_to_run * nreg;
			path->loop += nloops_to_run;
		}
		else if (path->tag.FLG == PGS_GIFTAG_PACKED)
		{
			const uint32_t addr = (uint32_t)(path->tag.REGS >> (4 * path->reg)) & 0xf;
			path->reg++;

			if (addr == PGS_GIFADDR_A_D)
			{
				const int zone = PROFILE_ZONE_BEGIN(ZONE_GS_REGWRITE);
				const PackedADReg *ad = (const PackedADReg *)&qwords[i];
				pgs_gs_write_register(gs, (RegisterAddr)ad->desc.ADDR, ad->desc.data);
				PROFILE_ZONE_END(ZONE_GS_REGWRITE, zone);
			}
			else
				gs->packed_handlers[addr](gs, &qwords[i]);

			i++;

			if (path->reg == nreg)
			{
				path->loop++;
				path->reg = 0;
			}
		}
		else if (path->tag.FLG == PGS_GIFTAG_REGLIST)
		{
			/* ceil(NLOOP * NREG / 2) 128-bit words: loops pack tightly
			 * when NREG is odd. */
			uint32_t j;
			for (j = 0; j < 2; j++)
			{
				const uint32_t addr = (uint32_t)(path->tag.REGS >> (4 * path->reg)) & 0xf;
				path->reg++;
				gs->reglist_handlers[addr](gs, word64[2 * i + j]);

				if (path->reg == nreg)
				{
					path->loop++;
					path->reg = 0;
					if (path->loop == path->tag.NLOOP)
						break;
				}
			}
			i++;
		}
		else
		{
			/* IMAGE: HWREG spammed */
			size_t num_loops = size - i;
			if (num_loops > (size_t)(path->tag.NLOOP - path->loop))
				num_loops = path->tag.NLOOP - path->loop;
			pgs_gs_hwreg_multi(gs, word64 + 2 * i, num_loops * 2);
			i += num_loops;
			path->loop += (uint32_t)num_loops;
		}
	}
}
