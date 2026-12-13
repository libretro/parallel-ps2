/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2022 PCSX2 Dev Team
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

/* The hardware renderer's draw in hand on the CPU, through the software
 * rasterizer: built once per tier (GS_SW), the tier the CPU takes picked
 * by gs_renderer_hw_populate_functions (GSRendererHWCPU.c). */

#include <string.h>

#include "GSRendererHWState.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../gs_vector.h"
#include "../SW/GSRasterizer.h"
#include "../SW/GSTextureCacheSW.h"

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

/* (the vertex trace's equal flags, as the C++ union names them) */
#define VT_EQ_Q(vt) (((vt)->m_eq.value >> 22) & 1)
#define VT_LINEAR(vt) (((vt)->m_filter.value >> 3) & 1)

/* A vector of x in each lane, eight on the AVX2 tier: the scanline
 * environment's fields */
#if _M_SSE >= 0x501
#define SL_SET_I(v)   _mm256_set1_epi32(v)
#define SL_SET_F(f)   _mm256_set1_ps(f)
#define SL_WIDEN(v)   _mm256_broadcastsi128_si256(v)
#else
#define SL_SET_I(v)   gs_v4i_set32(v)
#define SL_SET_F(f)   gs_v4i_fset(f)
#define SL_WIDEN(v)   (v)
#endif

static GS_VEC_INLINE gs_vec4i vt_bits(gs_vt_vec4f v)
{
	gs_vec4i r;
	memcpy(&r, &v, sizeof(r));
	return r;
}

static GS_VEC_INLINE void vt_floats(gs_vt_vec4f v, float f[4])
{
	memcpy(f, &v, 16);
}

static GS_VEC_INLINE gs_vt_vec4f vt_from_floats(const float f[4])
{
	gs_vt_vec4f v;
	memcpy(&v, f, 16);
	return v;
}

/* GSVector4::floor and ceil */
static GS_VEC_INLINE gs_vec4i v_ffloor(gs_vec4i v)
{
#if defined(GS_VEC_X86)
	return _mm_castps_si128(_mm_round_ps(_mm_castsi128_ps(v), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC));
#else
	return vreinterpretq_s32_f32(vrndmq_f32(vreinterpretq_f32_s32(v)));
#endif
}

static GS_VEC_INLINE gs_vec4i v_fceil(gs_vec4i v)
{
#if defined(GS_VEC_X86)
	return _mm_castps_si128(_mm_round_ps(_mm_castsi128_ps(v), _MM_FROUND_TO_POS_INF | _MM_FROUND_NO_EXC));
#else
	return vreinterpretq_s32_f32(vrndpq_f32(vreinterpretq_f32_s32(v)));
#endif
}

/* GSState::ExpandDIMX */
static void expand_dimx(gs_vec4i* dimx, GIFRegDIMX DIMX)
{
	dimx[1] = gs_v4i_set16(DIMX.DM00, 0, DIMX.DM01, 0, DIMX.DM02, 0, DIMX.DM03, 0);
	dimx[0] = GS_V4I_SHUFFLE16LH(dimx[1], 0xa0);
	dimx[3] = gs_v4i_set16(DIMX.DM10, 0, DIMX.DM11, 0, DIMX.DM12, 0, DIMX.DM13, 0);
	dimx[2] = GS_V4I_SHUFFLE16LH(dimx[3], 0xa0);
	dimx[5] = gs_v4i_set16(DIMX.DM20, 0, DIMX.DM21, 0, DIMX.DM22, 0, DIMX.DM23, 0);
	dimx[4] = GS_V4I_SHUFFLE16LH(dimx[5], 0xa0);
	dimx[7] = gs_v4i_set16(DIMX.DM30, 0, DIMX.DM31, 0, DIMX.DM32, 0, DIMX.DM33, 0);
	dimx[6] = GS_V4I_SHUFFLE16LH(dimx[7], 0xa0);
}

static bool mipmap_active(const struct gs_state* s)
{
	const gs_draw_query q = gs_state_draw_query(s);
	return s->m_mipmap && gs_draw_is_mipmap_draw(&q);
}

static void texture_coverage(const struct gs_state* s, GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, int r[4])
{
	const gs_draw_query q = gs_state_draw_query(s);
	const gs_tex_minmax m = gs_draw_texture_min_max(&q, TEX0, CLAMP, linear, true);
	r[0] = m.coverage.x;
	r[1] = m.coverage.y;
	r[2] = m.coverage.z;
	r[3] = m.coverage.w;
}

/* A level's texture, made with the renderer, made this one; NULL when it
 * could not be made */
static gs_sw_texture* level_texture(gs_renderer_hw* r, int i, u32 tw0, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	gs_sw_texture* t = r->hw.m_sw_texture[i];
	if (t)
		gs_sw_texture_reset(t, tw0, TEX0, TEXA);
	return t;
}

void GS_SW(gs_renderer_hw_sw_rasterizer_make)(gs_renderer_hw* r)
{
#ifndef ARCH_ARM64
	r->hw.m_low_bank_sprites_ready = false;
	r->hw.m_sw_rasterizer = GS_SW(gs_rasterizer_list_create)(0, NULL);
	r->hw.m_sw_rasterizer_destroy = GS_SW(gs_rasterizer_list_destroy);
	if (GS_STATE_LM(&r->gs)->m_vm_bytes == 2u * VM_SIZE && r->hw.m_sw_rasterizer)
	{
		gs_rasterizer_data data;
		gs_draw_scanline* ds = &r->hw.m_sw_rasterizer->ds;
		unsigned flags;
		bool ready = true;
		memset(&data, 0, sizeof(data));
		/* Complete cover of the bounded path: no texture, alpha/depth
		 * tests, blending or masks. Generate before the first frame,
		 * including both horizontal-alignment variants. */
		data.global.sel.zpsm = 3;
		data.global.sel.atst = ATST_ALWAYS;
		data.global.sel.tfx = TFX_NONE;
		data.global.sel.ababcd = 0xff;
		data.global.sel.prim = GS_SPRITE_CLASS;
		data.global.sel.fwrite = 1;
		for (flags = 0; flags < 16; flags++)
		{
			data.global.sel.colclamp = flags & 1u;
			data.global.sel.fba = (flags >> 1) & 1u;
			data.global.sel.dthe = (flags >> 2) & 1u;
			data.global.sel.notest = (flags >> 3) & 1u;
			if (!GS_SW(gs_draw_scanline_setup_draw)(ds, &data))
				ready = false;
		}
#ifdef GS_DS_JIT
		ds->made_ahead = ds->sp_map.made + ds->ds_map.made;
#endif
		/* An exhausted boot-time code reserve keeps the GPU fallback. */
		r->hw.m_low_bank_sprites_ready = ready;
	}
#else
	/* (the CPU-side draw is not there on arm64) */
	(void)r;
#endif
}

/* The texture coordinate limits of one axis into the selector's wrap
 * fields (the lanes the scanline code reads) */
typedef struct hw_tlimits
{
	union gs_v4i_view min, max, minmax, mask;
} hw_tlimits;

/* (no draws overlap: one copy of the dither matrix does) */
static gs_vec4i s_dimx_storage[8];
static GIFRegDIMX s_last_dimx;

bool GS_SW(gs_renderer_hw_sw_prim_render)(gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer)
{
	struct gs_state* s = &r->gs;
	const gs_hw_cached_ctx* cc = &r->hw.m_cached_ctx;
	struct gs_vertex_trace* vt = &s->m_vt;
	const GIFRegPRIM* PRIM = s->PRIM;
	gs_drawing_context* context = s->m_context;
	const GSDrawingEnvironment* env = s->m_draw_env;
	const GS_PRIM_CLASS primclass = vt->m_primclass;
	const u32 fm_mask = gs_psm[context->FRAME.PSM].fmsk;
	gs_rasterizer_data data;
	GSScanlineGlobalData* gd = &data.global;
	GSVertexSW* const sw_vertices = r->hw.m_sw_vertex_buffer;
	gs_vec4i scissor, bbox;
	u32 fm, zm;
	bool fwrite, ftest, zwrite, ztest;

	if (GS_STATE_LM(s)->m_vm_bytes == 2u * VM_SIZE && !gs_renderer_hw_is_low_bank_sprite_data(r))
		return false;

	memset(&data, 0, sizeof(data));
	/* (without the vertices made with the renderer there is no drawing) */
	if (((s->m_vertex.next + 1) & ~1u) > r->hw.m_sw_vertex_capacity)
		return false;

	/* Drawn from and into local memory: parked targets' pixels there go
	 * to it first. */
	{
		const gs_recti* rr = (const gs_recti*)&s->m_r;
		const u32 fbp = (u32)cc->FRAME.FBP << 5;
		const u32 zbp = gs_zbuf_block_for_memory(&cc->ZBUF, GS_STATE_LM(s)->m_vm_bytes);
		union gs_v4i_view low_bank_rect;
		if (GS_STATE_LM(s)->m_vm_bytes == 2u * VM_SIZE)
		{
			/* The early dispatch has not updated m_r yet. Use this draw's
			 * bounds when resolving any parked lower-bank target. */
			low_bank_rect.v = gs_v4i_rintersect(gs_v4i_cvtt_i32(gs_v4i_upl64v(
				v_ffloor(vt_bits(vt->m_min.p)), v_fceil(vt_bits(vt->m_max.p)))), context->scissor.in);
			rr = (const gs_recti*)&low_bank_rect.v;
		}

		gs_tc_flush_parked(fbp, gs_psm_end_block_unwrapped(fbp, cc->FRAME.FBW, cc->FRAME.PSM, rr->z, rr->w));
		if (GS_STATE_LM(s)->m_vm_bytes != 2u * VM_SIZE && (!cc->ZBUF.ZMSK || cc->TEST.ZTE))
			gs_tc_flush_parked(zbp, gs_psm_end_block_unwrapped(zbp, cc->FRAME.FBW, cc->ZBUF.PSM, rr->z, rr->w));
		if (PRIM->TME)
			gs_tc_flush_parked(cc->TEX0.TBP0, gs_psm_end_block_unwrapped(cc->TEX0.TBP0, cc->TEX0.TBW, cc->TEX0.PSM,
				1 << cc->TEX0.TW, 1 << cc->TEX0.TH));
	}

	data.primclass = vt->m_primclass;
	data.buff = NULL;
	data.vertex = sw_vertices;
	data.vertex_count = (int)s->m_vertex.next;
	data.index = s->m_index.buff;
	data.index_count = (int)s->m_index.tail;
	data.scanmsk_value = env->SCANMSK.MSK;

#ifndef ARCH_ARM64
	/* The vertices for the CPU-side draw, which arm64 does without.
	 * Skip per pixel division if q is constant; the division by 1 is a
	 * nop, so GS_SPRITE_CLASS must be processed when !m_eq.q (with both,
	 * the first part of the 'OR' decides). */
	{
		float tmin[4];
		u32 q_div;

		vt_floats(vt->m_min.t, tmin);
		q_div = !mipmap_active(s) && ((VT_EQ_Q(vt) && tmin[2] != 1.0f) || (!VT_EQ_Q(vt) && vt->m_primclass == GS_SPRITE_CLASS));
		gs_raster_convert_vertices(gs_ctx_regs(context), data.vertex, s->m_vertex.buff, s->m_vertex.next,
			vt->m_primclass, PRIM->TME, PRIM->FST, (int)q_div);
	}
#endif

	scissor = context->scissor.in;
	bbox = gs_v4i_rintersect(gs_v4i_cvtt_i32(gs_v4i_upl64v(v_ffloor(vt_bits(vt->m_min.p)), v_fceil(vt_bits(vt->m_max.p)))),
		scissor);

	/* Points and lines may have zero area bbox (single line: 0, 0 - 256, 0) */
	if (vt->m_primclass == GS_POINT_CLASS || vt->m_primclass == GS_LINE_CLASS)
	{
		union gs_v4i_view b;
		b.v = bbox;
		if (b.rect.left == b.rect.right)
			b.rect.right++;
		if (b.rect.top == b.rect.bottom)
			b.rect.bottom++;
		bbox = b.v;
	}

	data.scissor = scissor;
	data.bbox = bbox;

	gd->vm = s->m_mem.lm.m_vm8;

	gd->fbo = context->offset.fb;
	gd->zbo = context->offset.zb;
	/* (the pool was full: this draws here and now, nothing else reads it) */
	if (unlikely(!context->offset.fzb4))
		gs_state_refetch_pixel_offsets(s);
	gd->fzbr = (const gs_point*)context->offset.fzb4->row;
	gd->fzbc = (const gs_point*)context->offset.fzb4->col;
	gd->fbase = context->offset.fzbase[0];
	gd->zbase = context->offset.fzbase[1];

	gd->sel.key = 0;

	gd->sel.fpsm = 3;
	gd->sel.zpsm = 3;
	gd->sel.atst = ATST_ALWAYS;
	gd->sel.tfx = TFX_NONE;
	gd->sel.ababcd = 0xff;
	gd->sel.prim = primclass;

	fm = context->FRAME.FBMSK;
	zm = context->ZBUF.ZMSK || context->TEST.ZTE == 0 ? 0xffffffff : 0;

	/* When the format is 24bit (Z or C), DATE ceases to function. It was
	 * believed that in 24bit mode all pixels pass because alpha doesn't
	 * exist; testing on a PS2 shows nothing passes, the draw is ignored. */
	if ((context->FRAME.PSM & 0xF) == PSMCT24 && context->TEST.DATE)
		return false;

	if (context->TEST.ZTE && context->TEST.ZTST == ZTST_NEVER)
	{
		fm = 0xffffffff;
		zm = 0xffffffff;
	}

	if (PRIM->TME)
	{
		if (gs_psm[context->TEX0.PSM].pal > 0)
			gs_clut_read32_gpu(&s->m_mem.m_clut.m_c, &context->TEX0, &env->TEXA);
	}

	if (context->TEST.ATE)
	{
		const gs_draw_query q = gs_state_draw_query(s);
		if (!gs_draw_try_alpha_test(&q, &fm, &zm))
		{
			gd->sel.atst = context->TEST.ATST;
			gd->sel.afail = (context->TEST.AFAIL == AFAIL_RGB_ONLY && (context->FRAME.PSM & 0xF) != 0)
				? (u32)AFAIL_FB_ONLY : context->TEST.AFAIL;

			gd->aref = gs_v4i_set32((int)context->TEST.AREF);

			switch (gd->sel.atst)
			{
				case ATST_LESS:
					gd->sel.atst = ATST_LEQUAL;
					gd->aref = gs_v4i_sub32(gd->aref, gs_v4i_set32(1));
					break;
				case ATST_GREATER:
					gd->sel.atst = ATST_GEQUAL;
					gd->aref = gs_v4i_add32(gd->aref, gs_v4i_set32(1));
					break;
			}
		}
	}

	fwrite = (fm & fm_mask) != fm_mask;
	ftest = gd->sel.atst != ATST_ALWAYS || (context->TEST.DATE && context->FRAME.PSM != PSMCT24);

	zwrite = zm != 0xffffffff;
	ztest = context->TEST.ZTE && context->TEST.ZTST > ZTST_ALWAYS;
	if (!fwrite && !zwrite)
		return false;

	gd->sel.fwrite = fwrite;
	gd->sel.ftest = ftest;

	if (fwrite || ftest)
	{
		u32 masked_fm;

		gd->sel.fpsm = gs_psm[context->FRAME.PSM].fmt;

		if ((primclass == GS_LINE_CLASS || primclass == GS_TRIANGLE_CLASS) && (vt->m_eq.value & GS_VT_EQ_RGBA) != 0xffff)
			gd->sel.iip = PRIM->IIP;

		if (PRIM->TME)
		{
			bool mipmap;
			float tmin[4], tmax[4], st[4];
			GIFRegTEX0 TEX0;
			gs_sw_texture* t;
			int rc[4];
			u16 tw, th;
			hw_tlimits tl;

			gd->sel.tfx = context->TEX0.TFX;
			gd->sel.tcc = context->TEX0.TCC;
			gd->sel.fst = PRIM->FST;
			gd->sel.ltf = VT_LINEAR(vt);

			if (gs_psm[context->TEX0.PSM].pal > 0)
			{
				gd->sel.tlu = 1;

				gd->clut = s->m_mem.m_clut.m_c.buff32;
			}

			gd->sel.wms = context->CLAMP.WMS;
			gd->sel.wmt = context->CLAMP.WMT;

			/* modulate does not do anything when vertex color is 0x80 */
			if (gd->sel.tfx == TFX_MODULATE && gd->sel.tcc && (vt->m_eq.value & GS_VT_EQ_RGBA) == 0xffff
				&& gs_v4i_eq(vt->m_min.c, gs_v4i_set32(128)))
				gd->sel.tfx = TFX_DECAL;

			{
				const gs_draw_query q = gs_state_draw_query(s);
				s->m_primitive_covers_without_gaps = gs_draw_covers_without_gaps(&q);
			}

			mipmap = mipmap_active(s);

			vt_floats(vt->m_min.t, tmin);
			vt_floats(vt->m_max.t, tmax);
			st[0] = tmin[0];
			st[1] = tmin[1];
			st[2] = tmax[0];
			st[3] = tmax[1];
			TEX0 = gs_ctx_size_fixed_tex0(&context->TEX0, &context->CLAMP, st, VT_LINEAR(vt), mipmap);

			texture_coverage(s, TEX0, context->CLAMP, gd->sel.ltf, rc);

			t = level_texture(r, 0, 0, &TEX0, &env->TEXA);
			if (!t)
				return false;

			gs_sw_texture_update(t, rc[0], rc[1], rc[2], rc[3]);
			gd->tex[0] = t->m_buff;

			gd->sel.tw = t->m_tw - 3;

			if (mipmap)
			{
				GIFRegCLAMP MIP_CLAMP;
				int mxl, k, i, j;

				/* TEX1.MMIN
				 * 000 p
				 * 001 l
				 * 010 p round
				 * 011 p tri
				 * 100 l round
				 * 101 l tri */

				if (vt->m_lod.x > 0)
					gd->sel.ltf = context->TEX1.MMIN >> 2;

				gd->sel.mmin = (context->TEX1.MMIN & 1) + 1; /* 1: round, 2: tri */
				gd->sel.lcm = context->TEX1.LCM;

				mxl = pcsx2_min_i((int)context->TEX1.MXL, 6) << 16;
				k = context->TEX1.K * (1 << 12); /* (K is signed: a multiply, not a shift) */

				if ((int)vt->m_lod.x >= (int)context->TEX1.MXL)
				{
					k = (int)vt->m_lod.x * (1 << 16); /* set lod to max level */

					gd->sel.lcm = 1;  /* lod is constant */
					gd->sel.mmin = 1; /* tri-linear is meaningless */
				}

				if (gd->sel.mmin == 2)
					mxl--; /* don't sample beyond the last level (TODO: add a dummy level instead?) */

				if (gd->sel.fst)
					gd->sel.lcm = 1;

				if (gd->sel.lcm)
				{
					int lod = pcsx2_max_i(pcsx2_min_i(k, mxl), 0);
					gs_vec4i f;

					if (gd->sel.mmin == 1)
						lod = (lod + 0x8000) & 0xffff0000; /* rounding */

					gd->lod.i = SL_SET_I(lod >> 16);
					f = gs_v4i_set32(lod & 0xffff);
					f = GS_V4I_SHUFFLE32(GS_V4I_SHUFFLE16L(f, 0x00), 0xa0); /* xxxxl().xxzz() */
					gd->lod.f = SL_WIDEN(f);

					/* TODO: lot to optimize when lod is constant */
				}
				else
				{
					const float lod_l = (float)(-(0x10000 << context->TEX1.L));
					gd->mxl = SL_SET_F((float)mxl);
					gd->l = SL_SET_F(lod_l);
					gd->lod_c3 = SL_SET_F(lod_l * GS_SCANLINE_LOD_P2);
					gd->lod_c2 = SL_SET_F(lod_l * (GS_SCANLINE_LOD_P1 - GS_SCANLINE_LOD_P2));
					gd->lod_c1 = SL_SET_F(lod_l * (GS_SCANLINE_LOD_P0 - GS_SCANLINE_LOD_P1));
					gd->lod_c0 = SL_SET_F((float)k - lod_l * GS_SCANLINE_LOD_P0);
				}

				MIP_CLAMP = context->CLAMP;

				for (i = 1, j = pcsx2_min_i((int)context->TEX1.MXL, 6); i <= j; i++)
				{
					/* As in the software renderer: each level halves the
					 * base as it was sized. */
					const gs_draw_query q = gs_state_draw_query(s);
					GIFRegTEX0 MIP_TEX0 = gs_draw_tex0_layer(&q, (u32)i);
					float mn[4], mx[4];
					int c;

					MIP_TEX0.TW = TEX0.TW > (u32)i ? TEX0.TW - i : 0;
					MIP_TEX0.TH = TEX0.TH > (u32)i ? TEX0.TH - i : 0;

					MIP_CLAMP.MINU >>= 1;
					MIP_CLAMP.MINV >>= 1;
					MIP_CLAMP.MAXU >>= 1;
					MIP_CLAMP.MAXV >>= 1;

					vt_floats(vt->m_min.t, mn);
					vt_floats(vt->m_max.t, mx);
					for (c = 0; c < 4; c++)
					{
						mn[c] *= 0.5f;
						mx[c] *= 0.5f;
					}
					vt->m_min.t = vt_from_floats(mn);
					vt->m_max.t = vt_from_floats(mx);

					t = level_texture(r, i, gd->sel.tw + 3, &MIP_TEX0, &env->TEXA);
					if (!t)
						return false;

					texture_coverage(s, MIP_TEX0, MIP_CLAMP, gd->sel.ltf, rc);
					gs_sw_texture_update(t, rc[0], rc[1], rc[2], rc[3]);
					gd->tex[i] = t->m_buff;
				}

				vt->m_min.t = vt_from_floats(tmin);
				vt->m_max.t = vt_from_floats(tmax);
			}
			else
			{
				/* skip per pixel division if q is constant. Sprite uses flat
				 * q, so it's always constant by primitive.
				 * Note: the 'q' division was done in gs_raster_convert_vertices */
				gd->sel.fst |= (VT_EQ_Q(vt) || primclass == GS_SPRITE_CLASS);

				if (gd->sel.ltf && gd->sel.fst)
				{
					/* if q is constant we can do the half pel shift for bilinear sampling on the vertices
					 *
					 * TODO: but not when mipmapping is used!!! */

					GSVertexSW* RESTRICT v = data.vertex;
					int i, j;

					for (i = 0, j = data.vertex_count; i < j; i++)
					{
						v[i].t.F32[0] = v[i].t.F32[0] - (float)0x8000;
						v[i].t.F32[1] = v[i].t.F32[1] - (float)0x8000;
					}
				}
			}

			tw = (u16)(1u << TEX0.TW);
			th = (u16)(1u << TEX0.TH);

			if (tw > 1024)
				tw = 1;
			if (th > 1024)
				th = 1;

			tl.min.v = gd->t.min;
			tl.max.v = gd->t.max;
			tl.minmax.v = gd->t.minmax;
			tl.mask.v = gd->t.mask;

			switch (context->CLAMP.WMS)
			{
				case CLAMP_REPEAT:
					tl.min.u16[0] = tl.minmax.u16[0] = tw - 1;
					tl.max.u16[0] = tl.minmax.u16[2] = 0;
					tl.mask.u32[0] = 0xffffffff;
					break;
				case CLAMP_CLAMP:
					tl.min.u16[0] = tl.minmax.u16[0] = 0;
					tl.max.u16[0] = tl.minmax.u16[2] = tw - 1;
					tl.mask.u32[0] = 0;
					break;
				case CLAMP_REGION_CLAMP:
					/* REGION_CLAMP ignores the actual texture size */
					tl.min.u16[0] = tl.minmax.u16[0] = (u16)context->CLAMP.MINU;
					tl.max.u16[0] = tl.minmax.u16[2] = (u16)context->CLAMP.MAXU;
					tl.mask.u32[0] = 0;
					break;
				case CLAMP_REGION_REPEAT:
				default:
					/* MINU is restricted to MINU or texture size, whichever is smaller, MAXU is an offset in the texture. */
					tl.min.u16[0] = tl.minmax.u16[0] = (u16)(context->CLAMP.MINU & (tw - 1));
					tl.max.u16[0] = tl.minmax.u16[2] = (u16)context->CLAMP.MAXU;
					tl.mask.u32[0] = 0xffffffff;
					break;
			}

			switch (context->CLAMP.WMT)
			{
				case CLAMP_REPEAT:
					tl.min.u16[4] = tl.minmax.u16[1] = th - 1;
					tl.max.u16[4] = tl.minmax.u16[3] = 0;
					tl.mask.u32[2] = 0xffffffff;
					break;
				case CLAMP_CLAMP:
					tl.min.u16[4] = tl.minmax.u16[1] = 0;
					tl.max.u16[4] = tl.minmax.u16[3] = th - 1;
					tl.mask.u32[2] = 0;
					break;
				case CLAMP_REGION_CLAMP:
					/* REGION_CLAMP ignores the actual texture size; ffx anima summon scene, when the anchor
					 * appears (th = 256, maxv > 256) */
					tl.min.u16[4] = tl.minmax.u16[1] = (u16)context->CLAMP.MINV;
					tl.max.u16[4] = tl.minmax.u16[3] = (u16)context->CLAMP.MAXV;
					tl.mask.u32[2] = 0;
					break;
				case CLAMP_REGION_REPEAT:
				default:
					/* MINV is restricted to MINV or texture size, whichever is smaller, MAXV is an offset in the
					 * texture; skygunner main menu water texture 64x64, MINV = 127 */
					tl.min.u16[4] = tl.minmax.u16[1] = (u16)(context->CLAMP.MINV & (th - 1));
					tl.max.u16[4] = tl.minmax.u16[3] = (u16)context->CLAMP.MAXV;
					tl.mask.u32[2] = 0xffffffff;
					break;
			}

			gd->t.min = GS_V4I_SHUFFLE16LH(tl.min.v, 0x00); /* xxxxlh */
			gd->t.max = GS_V4I_SHUFFLE16LH(tl.max.v, 0x00);
			gd->t.minmax = tl.minmax.v;
			gd->t.mask = GS_V4I_SHUFFLE32(tl.mask.v, 0xa0); /* xxzz */
			gd->t.invmask = gs_v4i_xor(gd->t.mask, gs_v4i_ones());
		}

		if (PRIM->FGE)
		{
			gd->sel.fge = 1;

#if _M_SSE >= 0x501
			gd->frb = env->FOGCOL.U32[0] & 0x00ff00ff;
			gd->fga = (env->FOGCOL.U32[0] >> 8) & 0x00ff00ff;
#else
			gd->frb = gs_v4i_set32((int)(env->FOGCOL.U32[0] & 0x00ff00ff));
			gd->fga = gs_v4i_set32((int)((env->FOGCOL.U32[0] >> 8) & 0x00ff00ff));
#endif
		}

		if (context->FRAME.PSM != PSMCT24)
		{
			gd->sel.date = context->TEST.DATE;
			gd->sel.datm = context->TEST.DATM;
		}

		{
			const gs_draw_query q = gs_state_draw_query(s);
			if (!gs_draw_is_opaque(&q))
			{
				gd->sel.abe = PRIM->ABE;
				gd->sel.ababcd = context->ALPHA.U32[0];

				if (env->PABE.PABE)
					gd->sel.pabe = 1;

				if (PRIM->AA1 && (primclass == GS_LINE_CLASS || primclass == GS_TRIANGLE_CLASS))
					gd->sel.aa1 = 1;

				gd->afix = GS_V4I_SHUFFLE16LH(gs_v4i_set32((int)context->ALPHA.FIX << 7), 0xa0);
			}
		}

		masked_fm = fm & fm_mask;
		if (gd->sel.date
		 || gd->sel.aba == 1 || gd->sel.abb == 1 || gd->sel.abc == 1 || gd->sel.abd == 1
		 || (gd->sel.atst != ATST_ALWAYS && gd->sel.afail == AFAIL_RGB_ONLY)
		 || (gd->sel.fpsm == 0 && masked_fm != 0 && masked_fm != fm_mask)
		 || (gd->sel.fpsm == 1 && masked_fm != 0 && masked_fm != fm_mask)
		 || (gd->sel.fpsm == 2 && masked_fm != 0 && masked_fm != fm_mask))
		{
			gd->sel.rfb = 1;
		}

		gd->sel.colclamp = env->COLCLAMP.CLAMP;
		gd->sel.fba = context->FBA.FBA;

		if (env->DTHE.DTHE)
		{
			gd->sel.dthe = 1;
			gd->dimx = s_dimx_storage;
			if (s_last_dimx.U64 != env->DIMX.U64)
			{
				s_last_dimx = env->DIMX;
				expand_dimx(s_dimx_storage, env->DIMX);
			}
		}
	}

	gd->sel.zwrite = zwrite;
	gd->sel.ztest = ztest;

	if (zwrite || ztest)
	{
		const u32 z_max = 0xffffffff >> (gs_psm[context->ZBUF.PSM].fmt * 8);
		/* (the trace's max Z, converted as the host converts: see the
		 * note in GSRendererSW.c on why that differs by host on purpose) */
		const u32 zmax = (u32)GS_V4I_EXTRACT32(gs_v4i_cvtt_i32(vt_bits(vt->m_max.p)), 2);

		gd->sel.zpsm = gs_psm[context->ZBUF.PSM].fmt;
		gd->sel.ztst = ztest ? context->TEST.ZTST : (int)ZTST_ALWAYS;
		gd->sel.zequal = !!(vt->m_eq.value & GS_VT_EQ_Z);
		gd->sel.zoverflow = zmax == 0x80000000U;
		gd->sel.zclamp = zmax > z_max;
	}

	{
		u32 gfm = fm, gzm = zm;

		if (gd->sel.fpsm == 1)
		{
			gfm |= 0xff000000;
		}
		else if (gd->sel.fpsm == 2)
		{
			const u32 rb = gfm & 0x00f800f8;
			const u32 ga = gfm & 0x8000f800;

			gfm = (ga >> 16) | (rb >> 9) | (ga >> 6) | (rb >> 3) | 0xffff0000;
		}

		if (gd->sel.zpsm == 1)
			gzm |= 0xff000000;
		else if (gd->sel.zpsm == 2)
			gzm |= 0xffff0000;

#if _M_SSE >= 0x501
		gd->fm = gfm;
		gd->zm = gzm;
#else
		gd->fm = gs_v4i_set32((int)gfm);
		gd->zm = gs_v4i_set32((int)gzm);
#endif
	}

	/* TODO: check scissor horizontally only */
	if (gd->sel.prim == GS_SPRITE_CLASS && !gd->sel.ftest && !gd->sel.ztest &&
		gs_v4i_eq(data.bbox, gs_v4i_rintersect(data.bbox, data.scissor)))
	{
		const u32 ofx = context->XYOFFSET.OFX;
		u32 i;

		gd->sel.notest = 1;

		for (i = 0; i < s->m_vertex.tail; i++)
		{
#if _M_SSE >= 0x501
			if (((((u32)s->m_vertex.buff[i].f.XYZ.X - ofx) + 15) >> 4) & 7) /* aligned to 8 */
#else
			if (((((u32)s->m_vertex.buff[i].f.XYZ.X - ofx) + 15) >> 4) & 3) /* aligned to 4 */
#endif
			{
				gd->sel.notest = 0;

				break;
			}
		}
	}

#ifndef ARCH_ARM64
	/* (the software rasterizer is not in the hardware renderer on arm64:
	 * the CPU-side draw is not there) */
	if (r->hw.m_sw_rasterizer)
		GS_SW(gs_rasterizer_list_draw)(r->hw.m_sw_rasterizer, &data);
#endif

	if (invalidate_tc)
	{
		int rc[4];
		memcpy(rc, &bbox, sizeof(rc));
		gs_tc_invalidate_video_mem(&context->offset.fb, rc);
	}

	/* Jak draws on the CPU then into the same target, which needs the
	 * draw uploaded. */
	if (add_ee_transfer)
	{
		gs_upload_queue uq;
		memset(&uq, 0, sizeof(uq));
		uq.blit.U64 = 0;
		uq.blit.DBP = (u32)cc->FRAME.FBP << 5;
		uq.blit.DBW = cc->FRAME.FBW;
		uq.blit.DPSM = cc->FRAME.PSM;
		uq.draw = gs_state_n;
		uq.rect = bbox;
		uq.zero_clear = false;
		gs_state_push_draw_transfer(s, &uq);
	}

	return true;
}
