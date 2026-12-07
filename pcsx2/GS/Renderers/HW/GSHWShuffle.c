/* See GSHWShuffle.h. C89. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "GSHWShuffle.h"
#include "../../GSDrawQuery.h"
#include "../../GSLocalMemory.h"
#include "../../GSPsm.h"
#include "../../gs_rect.h"
#include "../../gs_vector.h"

/* A vector's lanes (the core builds without strict aliasing) */
#define V4I(v) ((const gs_recti*)&(v))
#define V4F(v) ((const gs_rectf*)&(v))

#define CTX(r) ((r)->gs.m_context)
#define CC(r) ((r)->hw.m_cached_ctx)
#define VT(r) ((r)->gs.m_vt)
#define VTX(r, i) ((r)->gs.m_vertex.buff[i].f)
#define FILTER_LINEAR(r) ((VT(r).m_filter.value >> 2) & 1)

/* (sums and differences wrap, as the vectors' lanes do) */
static int wsub(int a, int b)
{
	return (int)((unsigned)a - (unsigned)b);
}
static int wadd(int a, int b)
{
	return (int)((unsigned)a + (unsigned)b);
}
static int wabs(int a)
{
	return a < 0 ? (int)(0u - (unsigned)a) : a;
}
static int imin(int a, int b)
{
	return a < b ? a : b;
}
static int imax(int a, int b)
{
	return a > b ? a : b;
}

/* Four floats to integers, truncated, as the CPU's vector conversion does */
static void trunc4(float x, float y, float z, float w, int out[4])
{
	float f[4];
	gs_vec4i v;
	f[0] = x;
	f[1] = y;
	f[2] = z;
	f[3] = w;
	v = gs_v4i_cvtt_i32(gs_v4i_loadu(f));
	gs_v4i_storeu(out, v);
}

/* a clamped into b, edge by edge (an a outside b collapses onto its
 * nearest edge) */
static void rintersect(const int a[4], const int b[4], int out[4])
{
	const int x = imin(imax(a[0], b[0]), b[2]), y = imin(imax(a[1], b[1]), b[3]);
	const int z = imin(imax(a[2], b[0]), b[2]), w = imin(imax(a[3], b[1]), b[3]);
	out[0] = x;
	out[1] = y;
	out[2] = z;
	out[3] = w;
}

static bool rempty(const int a[4])
{
	return !(a[0] < a[2] && a[1] < a[3]);
}

static bool req(const int a[4], const int b[4])
{
	return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

static void scissor_in(const gs_renderer_hw* r, int out[4])
{
	const gs_recti* s = V4I(CTX(r)->scissor.in);
	out[0] = s->x;
	out[1] = s->y;
	out[2] = s->z;
	out[3] = s->w;
}

/* The draw's positions' bounds, the far edges a half pixel on */
static void pos_rect(const gs_renderer_hw* r, int out[4])
{
	const gs_rectf* mn = V4F(VT(r).m_min.p);
	const gs_rectf* mx = V4F(VT(r).m_max.p);
	trunc4(mn->x, mn->y, mx->x + 0.5f, mx->y + 0.5f, out);
}

static bool is_opaque(const gs_renderer_hw* r)
{
	const gs_draw_query q = gs_state_draw_query(&r->gs);
	return gs_draw_is_opaque(&q);
}

/* x != 0 with every bit below its highest set */
static bool lower_ones(u32 x)
{
	return x != 0 && (x & (x + 1)) == 0;
}

/* The context the next draw is drawn with */
static const gs_drawing_context* next_ctx(const gs_renderer_hw* r)
{
	const int n = (r->gs.m_state_flush_reason == GS_FLUSH_CONTEXTCHANGE) ? (int)r->gs.m_env.PRIM.CTXT : r->gs.m_backed_up_ctx;
	return &r->gs.m_env.CTXT[n];
}

/* --- the next draw ------------------------------------------------------ */

bool gs_hw_next_draw_matches_shuffle(const gs_renderer_hw* r)
{
	/* (Twinsanity changes ZBUF here despite it not mattering) */
	const gs_drawing_context* c = CTX(r);
	const gs_drawing_context* n = next_ctx(r);
	return ((c->TEX0.U64 ^ n->TEX0.U64) & ~(u64)0x3FFF) == 0 && c->TEX1.U64 == n->TEX1.U64 && c->CLAMP.U64 == n->CLAMP.U64 &&
		c->TEST.U64 == n->TEST.U64 && ((c->FRAME.U64 ^ n->FRAME.U64) & ~(u64)0x1FF) == 0 && c->ZBUF.ZMSK == n->ZBUF.ZMSK;
}

bool gs_hw_is_page_copy(const gs_renderer_hw* r)
{
	const gs_drawing_context* n;
	if (!r->gs.PRIM->TME)
		return false;
	n = next_ctx(r);
	if (n->TEX0.TBP0 != (CC(r).TEX0.TBP0 + 0x20))
		return false;
	if (n->FRAME.FBP != (CC(r).FRAME.FBP + 0x1))
		return false;
	return gs_hw_next_draw_matches_shuffle(r);
}

bool gs_hw_next_draw_col_clip(const gs_renderer_hw* r)
{
	const gs_drawing_context* n = next_ctx(r);
	/* (without a context change the next draw is not set up yet) */
	return !(r->gs.m_state_flush_reason != GS_FLUSH_CONTEXTCHANGE || r->gs.m_env.COLCLAMP.CLAMP != 0 || r->gs.m_env.PRIM.ABE == 0 ||
		(CTX(r)->FRAME.U64 ^ n->FRAME.U64) != 0 || (r->gs.m_env.PRIM.TME && n->TEX0.TBP0 == ((u32)CTX(r)->FRAME.FBP << 5)));
}

/* --- the draw ----------------------------------------------------------- */

bool gs_hw_is_single_page_draw(const gs_renderer_hw* r)
{
	const gs_int2 pgs = gs_psm[CC(r).FRAME.PSM].pgs;
	const gs_recti* m = V4I(r->gs.m_r);
	return wsub(m->z, m->x) <= pgs.x && wsub(m->w, m->y) <= pgs.y;
}

/* (a sprite's first two vertices' size, in pixels) */
static void sprite_size(const gs_renderer_hw* r, int* w, int* h)
{
	*w = abs((int)VTX(r, 1).XYZ.X - (int)VTX(r, 0).XYZ.X) >> 4;
	*h = abs((int)VTX(r, 1).XYZ.Y - (int)VTX(r, 0).XYZ.Y) >> 4;
}

bool gs_hw_is_possible_channel_shuffle(const gs_renderer_hw* r)
{
	const gs_rectf* mn = V4F(VT(r).m_min.p);
	const gs_rectf* mx = V4F(VT(r).m_max.p);
	int mask, rc[4];
	if (!r->gs.PRIM->TME || CC(r).TEX0.PSM != PSMT8 || VT(r).m_primclass != GS_SPRITE_CLASS)
		return false;

	mask = ((mx->x - mn->x) <= 64.0f ? 1 : 0) | ((mx->y - mn->y) <= 64.0f ? 2 : 0);
	if (mask == 0x3)
	{
		/* a single page */
		int w, h;
		sprite_size(r, &w, &h);
		return h == 2 || w == 8 || ((CC(r).CLAMP.WMS | CC(r).CLAMP.WMT) & 0x2);
	}
	if (mask != 0x1)
		return false;

	/* WRC 4 does them in vertical strips, page aligned, from a texture
	 * twice the frame's width (its pages twice as wide) */
	trunc4(mn->x, mn->y, mx->x, mx->y, rc);
	if (CC(r).TEX0.TBW == (CC(r).FRAME.FBW * 2) && gs_lm_page_aligned_mask(CC(r).FRAME.PSM, rc) == 0xffff)
	{
		int w, h;
		sprite_size(r, &w, &h);
		if (h == 2 || w == 8 || ((CC(r).CLAMP.WMS | CC(r).CLAMP.WMT) & 0x2))
			return true;
	}
	return false;
}

bool gs_hw_is_channel_shuffle_identity(const gs_renderer_hw* r, bool position)
{
	const GIFRegCLAMP cl = CC(r).CLAMP;
	const bool u_masked = cl.WMS == CLAMP_REGION_REPEAT && (cl.MINU & 8) == 0;
	const bool v_masked = cl.WMT == CLAMP_REGION_REPEAT && (cl.MINV & 2) == 0;
	u32 i;

	if (!r->gs.PRIM->FST)
		return true;

	for (i = 0; i + 1 < r->gs.m_index.tail; i += 2)
	{
		const int ia = r->gs.m_index.buff[i], ib = r->gs.m_index.buff[i + 1];
		const int ax = VTX(r, ia).XYZ.X, ay = VTX(r, ia).XYZ.Y, bx = VTX(r, ib).XYZ.X, by = VTX(r, ib).XYZ.Y;
		const int au = VTX(r, ia).U, av = VTX(r, ia).V, bu = VTX(r, ib).U, bv = VTX(r, ib).V;
		const int w = abs(bx - ax) >> 4, h = abs(by - ay) >> 4;
		const int uw = abs(bu - au) >> 4, vh = abs(bv - av) >> 4;
		int umin, vmin, u_first, u_last, v_first, v_last, u, v, flip, sx, sy, x0, y0;

		if (w == 0 || h == 0 || uw != w || vh != h)
			return false;

		/* the texels a 1:1 sprite lands on: its first coordinate is its
		 * first pixel's, each pixel after one on */
		umin = imin(au, bu);
		vmin = imin(av, bv);
		u_first = umin >> 4;
		u_last = (umin + ((w - 1) << 4)) >> 4;
		v_first = vmin >> 4;
		v_last = (vmin + ((h - 1) << 4)) >> 4;

		if (!u_masked && (u_first >> 3) != (u_last >> 3))
			return false;
		if (!v_masked && (v_first >> 1) != (v_last >> 1))
			return false;
		if (!position)
			continue;

		/* the pixel the first texel aliases (the PSMT8 view of a PSMCT32
		 * page, ps_convert_rgba_8i in reverse), against where it is drawn */
		u = u_first;
		v = v_first;
		if (cl.WMS == CLAMP_REGION_REPEAT)
			u = (u & (int)cl.MINU) | (int)cl.MAXU;
		if (cl.WMT == CLAMP_REGION_REPEAT)
			v = (v & (int)cl.MINV) | (int)cl.MAXV;
		flip = (((v >> 1) ^ (v >> 2)) & 1) << 2;
		sx = ((u & 7) ^ flip) | ((u >> 4) << 3);
		sy = ((v >> 2) << 1) | (v & 1);
		x0 = (imin(ax, bx) - (int)CTX(r)->XYOFFSET.OFX) >> 4;
		y0 = (imin(ay, by) - (int)CTX(r)->XYOFFSET.OFY) >> 4;
		if (sx != x0 || sy != y0)
			return false;
	}
	return true;
}

void gs_hw_joined_rect(const int a[4], const int b[4], int out[4])
{
	int t[4];
	const int* pick = b;
	if (rempty(a))
		pick = b;
	else if ((rintersect(b, a, t), req(t, b)))
		pick = a;
	else if ((rintersect(a, b, t), req(t, a)))
		pick = b;
	else if ((a[0] == b[0] && a[2] == b[2] && b[1] <= a[3] && a[1] <= b[3]) ||
		(a[1] == b[1] && a[3] == b[3] && b[0] <= a[2] && a[0] <= b[2]))
	{
		out[0] = imin(a[0], b[0]);
		out[1] = imin(a[1], b[1]);
		out[2] = imax(a[2], b[2]);
		out[3] = imax(a[3], b[3]);
		return;
	}
	memmove(out, pick, 4 * sizeof(int));
}

bool gs_hw_magnifies_texture(const gs_renderer_hw* r)
{
	const gs_rectf* pn = V4F(VT(r).m_min.p);
	const gs_rectf* px = V4F(VT(r).m_max.p);
	const gs_rectf* tn = V4F(VT(r).m_min.t);
	const gs_rectf* tx = V4F(VT(r).m_max.t);
	const float dx = px->x - pn->x, dy = px->y - pn->y;
	const float ux = (float)fabs(tx->x - tn->x), vy = (float)fabs(tx->y - tn->y);
	return ux * 1.5f < dx || vy * 1.5f < dy;
}

bool gs_hw_draw_within_page(const gs_renderer_hw* r, u32 psm)
{
	const gs_int2 pgs = gs_psm[psm].pgs;
	const gs_recti* m = V4I(r->gs.m_r);
	return m->x >= 0 && m->y >= 0 && m->x / pgs.x == (m->z - 1) / pgs.x && m->y / pgs.y == (m->w - 1) / pgs.y;
}

bool gs_hw_shuffle_keeps_layout(const gs_renderer_hw* r)
{
	return gs_hw_draw_within_page(r, CC(r).FRAME.PSM) && !gs_hw_is_page_copy(r);
}

bool gs_hw_channel_shuffle_covered(const gs_renderer_hw* r)
{
	const gs_rectf* mn = V4F(VT(r).m_min.p);
	const gs_rectf* mx = V4F(VT(r).m_max.p);
	const gs_recti* written = V4I(r->hw.m_channel_shuffle_written);
	int rc[4], s[4], wr[4], t[4], page, tbw, dx, dy;

	trunc4(mn->x + 0.5f, mn->y + 0.5f, mx->x + 0.5f, mx->y + 0.5f, rc);
	/* (an edge on itself is a line a pixel wide) */
	if (rc[0] == rc[2])
		rc[2] = wadd(rc[2], 1);
	if (rc[1] == rc[3])
		rc[3] = wadd(rc[3], 1);
	scissor_in(r, s);
	rintersect(rc, s, rc);
	if (rempty(rc))
		return true;
	page = (int)((((u32)CTX(r)->FRAME.FBP << 5) - r->hw.m_last_channel_shuffle_fbp) >> 5);
	tbw = (int)r->hw.m_last_channel_shuffle_tbw;
	if (tbw < 1)
		tbw = 1;
	dx = (page % tbw) * r->hw.m_last_channel_shuffle_pgs.x;
	dy = (page / tbw) * r->hw.m_last_channel_shuffle_pgs.y;
	rc[0] = wadd(rc[0], dx);
	rc[1] = wadd(rc[1], dy);
	rc[2] = wadd(rc[2], dx);
	rc[3] = wadd(rc[3], dy);
	wr[0] = written->x;
	wr[1] = written->y;
	wr[2] = written->z;
	wr[3] = written->w;
	rintersect(rc, wr, t);
	return req(t, rc);
}

/* --- texture shuffles --------------------------------------------------- */

u32 gs_hw_mask_32_to_16(u32 m)
{
	return ((m >> 3) & 0x1F) | ((m >> 6) & 0x3E0) | ((m >> 9) & 0x7C00) | ((m >> 16) & 0x8000);
}

u32 gs_hw_texture_shuffle_fbmsk(const gs_renderer_hw* r)
{
	const u32 m = gs_hw_mask_32_to_16(CC(r).FRAME.FBMSK & gs_psm[CC(r).FRAME.PSM].fmsk);
	const u32 rb = m & 0xFF, ga = (m >> 8) & 0xFF;
	return ((rb == 0xFF && ga == 0xFF) ? 0x00FFFFFFu : 0) | ((ga == 0xFF) ? 0xFF000000u : 0);
}

void gs_hw_draw_rect_for_pages(u32 bw, u32 psm, u32 num_pages, int out[4])
{
	const gs_int2 pgs = gs_psm[psm].pgs;
	out[0] = 0;
	out[1] = 0;
	out[2] = (int)(bw * (u32)pgs.x);
	out[3] = (int)((num_pages / (bw > 1 ? bw : 1u)) * (u32)pgs.y);
}

/* What the shuffle detection reads of the draw */
typedef struct shuffle_draw
{
	const gs_renderer_hw* r;
	gs_draw_query q;
	u32 verts_per_quad, num_quads;
} shuffle_draw;

/* Quad i's window rect and texel rect, far edges exclusive, the texel
 * rect in the quad's own order */
static bool quad_xy_uv(const shuffle_draw* d, u32 i, int xy[4], int uv[4])
{
	const void* v0;
	const void* v1;
	float fxy[4], fuv[4];
	int t;
	if (i >= d->num_quads)
		return false;
	if (!gs_draw_quad_corners(&d->q, d->r->gs.m_vertex.buff, d->r->gs.m_index.buff + d->verts_per_quad * i, &v0, &v1))
		return false;
	gs_draw_quad_bbox_window(&d->q, v0, v1, fxy, fuv, true);
	gs_draw_quad_rasterized_points(fxy, fuv, true);
	trunc4(fxy[0], fxy[1], fxy[2], fxy[3], xy);
	xy[2] = wadd(xy[2], 1);
	xy[3] = wadd(xy[3], 1);
	/* (top-left and bottom-right for the bias, then back) */
	trunc4((float)floor(fuv[0]), (float)floor(fuv[1]), (float)floor(fuv[2]), (float)floor(fuv[3]), uv);
	{
		const bool sx = fuv[0] > fuv[2], sy = fuv[1] > fuv[3];
		const int x0 = imin(uv[0], uv[2]), y0 = imin(uv[1], uv[3]);
		const int x1 = wadd(imax(uv[0], uv[2]), 1), y1 = wadd(imax(uv[1], uv[3]), 1);
		uv[0] = x0;
		uv[1] = y0;
		uv[2] = x1;
		uv[3] = y1;
		if (sx)
		{
			t = uv[0];
			uv[0] = uv[2];
			uv[2] = t;
		}
		if (sy)
		{
			t = uv[1];
			uv[1] = uv[3];
			uv[3] = t;
		}
	}
	return true;
}

/* All quads 8x8, positions and texels stepping along opposite axes */
static bool swizzle_shuffle(const shuffle_draw* d, u32 first, const int xy[4], const int uv[4], int xw, int yh, int uw, int vh)
{
	int xy1[4], uv1[4];
	if (!(xw == 8 && yh == 8 && uw == 8 && vh == 8))
		return false;
	if (!quad_xy_uv(d, first + 1, xy1, uv1))
		return false;
	return wabs(wsub(xy1[0], xy[0])) == wabs(wsub(uv1[1], uv[1])) && wabs(wsub(xy1[1], xy[1])) == wabs(wsub(uv1[0], uv[0]));
}

/* The next quad offset by that many pixels, either way along */
static bool next_quad_offset(const shuffle_draw* d, u32 first, const int xy[4], const int uv[4], int offset)
{
	int xy1[4], uv1[4];
	if (!quad_xy_uv(d, first + 1, xy1, uv1))
		return false;
	return (wabs(wsub(xy1[0], xy[2])) == offset && wabs(wsub(uv1[0], uv[2])) == offset) ||
		(wabs(wsub(xy[0], xy1[2])) == offset && wabs(wsub(uv[0], uv1[2])) == offset);
}

static gs_hw_shuffle_info shuffle_none(void)
{
	gs_hw_shuffle_info s;
	s.type = GS_HW_TS_NONE;
	s.channels = 0;
	s.real_16_bit_source = false;
	return s;
}

static gs_hw_shuffle_info detect_shuffle(const gs_renderer_hw* r)
{
	const GIFRegFRAME frame = CTX(r)->FRAME;
	const GIFRegTEX0 tex0 = CTX(r)->TEX0;
	const GIFRegCLAMP clamp = CTX(r)->CLAMP;
	const gs_psm_attr* frame_psm = &gs_psm[frame.PSM];
	const gs_psm_attr* tex_psm = &gs_psm[tex0.PSM];
	const u32 frame_block = (u32)frame.FBP << 5;
	const u32 tail = r->gs.m_index.tail;
	shuffle_draw d;
	gs_hw_shuffle_info out;
	u32 first = 0, fbmsk16, rb_mask, ga_mask, r_mask, g_mask, b_mask, a_mask, ch = 0;
	int xy[4], uv[4], xw, yh, uw, vh, x_u_offset, type = GS_HW_TS_NONE;
	bool two_pixel, swap_columns;

	d.r = r;
	d.verts_per_quad = VT(r).m_primclass == GS_SPRITE_CLASS ? 2 : 6;
	d.num_quads = tail / d.verts_per_quad;

	/* textured, a quad at least, and a 16-bit frame */
	if (!r->gs.PRIM->TME || tail < d.verts_per_quad || (tail % d.verts_per_quad) != 0 || frame_psm->bpp != 16)
		return shuffle_none();
	d.q = gs_state_draw_query(&r->gs);

	if (!quad_xy_uv(&d, first, xy, uv))
		return shuffle_none();
	/* (a first quad that only reverses one column of pixels is skipped) */
	if (wsub(xy[2], xy[0]) == 8 && xy[0] == uv[2] && xy[2] == uv[0])
	{
		if (!quad_xy_uv(&d, ++first, xy, uv))
			return shuffle_none();
	}

	xw = wsub(xy[2], xy[0]);
	yh = wsub(xy[3], xy[1]);
	uw = wabs(wsub(uv[2], uv[0]));
	vh = wabs(wsub(uv[3], uv[1]));
	x_u_offset = wabs(wsub(xy[0], uv[0])) % 16;

	/* Powerdrome's two pixel shuffle, a one off */
	two_pixel = xw == 2 && yh == 2 && uw == 1 && vh == 1 && tex_psm->bpp == 16 && frame_psm->bpp == 16 && d.num_quads == 1;
	if ((xw != uw || (xw % 8) != 0) && !two_pixel)
		return shuffle_none();

	if (tex_psm->bpp == 32)
	{
		/* C32 -> C16: usually B to A, which a C16 -> C16 cannot do */
		if (swizzle_shuffle(&d, first, xy, uv, xw, yh, uw, vh) && frame.FBMSK == 0xFFFF)
			type = GS_HW_TS_SWIZZLE_TEX32;
	}
	else if (two_pixel)
		type = GS_HW_TS_TWO_PIXEL;
	else if (x_u_offset == 0 &&
		(d.num_quads == 1 || next_quad_offset(&d, first, xy, uv, 0) || next_quad_offset(&d, first, xy, uv, 8)) &&
		lower_ones(frame.FBMSK) && tex0.TBP0 != frame_block && is_opaque(r) && !FILTER_LINEAR(r))
		/* the same channel copied, usually A, the lower bits masked */
		type = GS_HW_TS_COPY;
	else if (x_u_offset == 8 &&
		(d.num_quads == 1 || next_quad_offset(&d, first, xy, uv, 0) || next_quad_offset(&d, first, xy, uv, 8)) &&
		clamp.WMS != CLAMP_REGION_REPEAT)
		/* X and U offset: G <-> A and/or R <-> B */
		type = GS_HW_TS_OFFSET;
	else if (clamp.WMS == CLAMP_REGION_REPEAT && ((!(clamp.MINU & 8) && lower_ones(clamp.MINU | 8)) || clamp.MAXU == 8))
		/* region repeat setting or clearing bit 3 picks the channel */
		type = GS_HW_TS_REGION_REPEAT8;
	else if (clamp.WMS == CLAMP_REGION_REPEAT && clamp.MINU == 0xF && (clamp.MAXU & 0xF) == 0 && xw == 16 &&
		(int)clamp.MAXU == xy[0] && d.num_quads == 1)
		/* the same with bit 4 */
		type = GS_HW_TS_REGION_REPEAT16;
	else if (x_u_offset == 0 && xw == 16 && uw == 16 && (xy[0] < xy[2]) != (uv[0] < uv[2]))
		/* X against U reversed: R <-> B and/or G <-> A */
		type = GS_HW_TS_REVERSE;
	else if (swizzle_shuffle(&d, first, xy, uv, xw, yh, uw, vh))
	{
		int xy1[4], uv1[4], xy2[4], uv2[4];
		/* rows missed out between (NFS Undercover's, by its own fix) when
		 * the third quad is 16 pixels below the second */
		if (quad_xy_uv(&d, first + 1, xy1, uv1) && quad_xy_uv(&d, first + 2, xy2, uv2) && wsub(xy2[1], xy1[3]) == 16)
			type = GS_HW_TS_GAPPED_SWIZZLE;
		else
			type = GS_HW_TS_SWIZZLE;
	}

	if (type == GS_HW_TS_NONE)
		return shuffle_none();

	fbmsk16 = gs_hw_mask_32_to_16(CC(r).FRAME.FBMSK);
	fbmsk16 |= fbmsk16 << 16;
	rb_mask = ((fbmsk16 & 0xFF) == 0xFF) ? 0 : 0xFFFFFF;
	ga_mask = (((fbmsk16 >> 8) & 0xFF) == 0xFF) ? 0 : 0xFFFFFF;
	r_mask = b_mask = rb_mask;
	g_mask = a_mask = ga_mask;

	/* strips 8 pixels wide write R, G or B, A */
	if (xw <= 8)
	{
		const int x_offset = wabs(xy[0]) % 16;
		if (x_offset == 0)
			b_mask = a_mask = 0;
		else if (x_offset == 8)
			r_mask = g_mask = 0;
	}

	/* R, G swapped with B, A */
	swap_columns = x_u_offset != 0 || type == GS_HW_TS_REVERSE;

	switch (type)
	{
		case GS_HW_TS_REGION_REPEAT8:
			if (!(clamp.MINU & 8) && lower_ones(clamp.MINU | 8))
			{
				/* reading R, G only */
				ch |= GS_HW_TSC_RED_COPY & r_mask;
				ch |= GS_HW_TSC_RED_TO_BLUE & b_mask;
				ch |= GS_HW_TSC_GREEN_COPY & g_mask;
				ch |= GS_HW_TSC_GREEN_TO_ALPHA & a_mask;
			}
			else if (clamp.MAXU == 8)
			{
				/* reading B, A only */
				ch |= GS_HW_TSC_BLUE_COPY & r_mask;
				ch |= GS_HW_TSC_BLUE_TO_RED & b_mask;
				ch |= GS_HW_TSC_ALPHA_COPY & g_mask;
				ch |= GS_HW_TSC_ALPHA_TO_GREEN & a_mask;
			}
			break;
		case GS_HW_TS_SWIZZLE_TEX32:
			ch = GS_HW_TSC_BLUE_TO_ALPHA;
			break;
		default:
			if (swap_columns)
			{
				ch |= GS_HW_TSC_RED_TO_BLUE & b_mask;
				ch |= GS_HW_TSC_BLUE_TO_RED & r_mask;
				ch |= GS_HW_TSC_GREEN_TO_ALPHA & a_mask;
				ch |= GS_HW_TSC_ALPHA_TO_GREEN & g_mask;
			}
			else
			{
				ch |= GS_HW_TSC_RED_COPY & r_mask;
				ch |= GS_HW_TSC_BLUE_COPY & b_mask;
				ch |= GS_HW_TSC_GREEN_COPY & g_mask;
				ch |= GS_HW_TSC_ALPHA_COPY & a_mask;
			}
			break;
	}

	if (frame_block == tex0.TBP0)
		/* a draw onto its own texture: copies change nothing */
		ch &= ~(GS_HW_TSC_RED_COPY | GS_HW_TSC_GREEN_COPY | GS_HW_TSC_BLUE_COPY | GS_HW_TSC_ALPHA_COPY);
	else if (x_u_offset == 8 && xw >= 16 && type != GS_HW_TS_REGION_REPEAT16)
	{
		/* Quads wide enough, X and U offset, write over channels the game
		 * does not care for: those writes go */
		const int x_page = wsub(xy[0], wadd(xy[0], 32) & ~63);
		const int u_page = wsub(uv[0], wadd(uv[0], 32) & ~63);
		if ((x_page == 0 && u_page == 8) || (x_page == -8 && u_page == 0))
			ch &= ~(GS_HW_TSC_WRITE_BLUE | GS_HW_TSC_WRITE_ALPHA);
		else if ((x_page == 8 && u_page == 0) || (x_page == 0 && u_page == -8))
			ch &= ~(GS_HW_TSC_WRITE_RED | GS_HW_TSC_WRITE_GREEN);
	}

	out.type = type;
	out.channels = ch;
	out.real_16_bit_source = false;
	return out;
}

void gs_hw_detect_texture_shuffle(gs_renderer_hw* r)
{
	const int pc = VT(r).m_primclass;
	if (pc == GS_SPRITE_CLASS || pc == GS_TRIANGLE_CLASS)
		r->hw.m_texture_shuffle_info = detect_shuffle(r);
	else
		r->hw.m_texture_shuffle_info = shuffle_none();
}

void gs_hw_detect_texture_shuffle_second_pass(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex)
{
	gs_hw_shuffle_info* info = &r->hw.m_texture_shuffle_info;
	const gs_psm_attr* tex_psm = &gs_psm[CC(r).TEX0.PSM];
	const gs_psm_attr* frame_psm = &gs_psm[CC(r).FRAME.PSM];

	if (frame_psm->bpp != 16)
		info->type = GS_HW_TS_NONE;
	else if (info->type != GS_HW_TS_NONE)
	{
		/* A 16-bit source that really is one, not 32 bits read as 16:
		 * opaque and not filtered, for fewer false ones */
		if (!tex->m_32_bits_fmt)
		{
			if (CC(r).TEX0.TBP0 != ((u32)CC(r).FRAME.FBP << 5) && rt->m_32_bits_fmt && is_opaque(r) && !FILTER_LINEAR(r) &&
				lower_ones(CC(r).FRAME.FBMSK))
				info->real_16_bit_source = true;
			else
				info->type = GS_HW_TS_NONE;
		}
	}
	else
	{
		/* A 32-bit source and target read as 16 bits (NFS Most Wanted):
		 * nothing a game wants, but drawn as a shuffle the cache keeps
		 * their sizes */
		bool quads = VT(r).m_primclass == GS_SPRITE_CLASS;
		if (!quads && VT(r).m_primclass == GS_TRIANGLE_CLASS)
		{
			const gs_draw_query q = gs_state_draw_query(&r->gs);
			quads = gs_draw_triangles_are_quads(&q, true);
		}
		if (r->gs.PRIM->TME && quads && tex_psm->bpp == 16 && frame_psm->bpp == 16 && rt->m_32_bits_fmt && tex->m_32_bits_fmt)
			info->type = GS_HW_TS_HACK_SHUFFLE;
		else
			info->type = GS_HW_TS_NONE;
	}
}

bool gs_hw_is_split_texture_shuffle(gs_renderer_hw* r, const gs_tc_target* rt)
{
	gs_hw_state* hw = &r->hw;
	const gs_drawing_context* n = &r->gs.m_env.CTXT[r->gs.m_backed_up_ctx];
	const gs_psm_attr* frame_psm = &gs_psm[CC(r).FRAME.PSM];
	const gs_rectf* tn = V4F(VT(r).m_min.t);
	const gs_rectf* tx = V4F(VT(r).m_max.t);
	const gs_recti* valid = V4I(rt->m_valid);
	int pos[4], tex[4], al[4], s[4];
	u32 pages_high, num_pages, rt_half, next_fbp, maybe_next_fbp, next_tbp, maybe_next_tbp, vertical_pages, total_pages;

	/* (the next draw's registers are only there to peek at when dirty) */
	if (r->gs.m_dirty_gs_regs == 0)
		return false;
	if (!gs_hw_next_draw_matches_shuffle(r))
		return false;
	/* another channel shuffled (50 Cent) */
	if (r->gs.m_vertex.buff[r->gs.m_index.buff[0]].f.U != r->gs.m_v.f.U)
		return false;

	/* The positions and texels page aligned, to count in pages; U is 8
	 * off in a texture shuffle */
	pos_rect(r, pos);
	trunc4(tn->x, tn->y, tx->x, tx->y, tex);
	if (abs(wsub(wsub(pos[2], pos[0]), wsub(tex[2], tex[0]))) > 8 || wsub(pos[3], pos[1]) != wsub(tex[3], tex[1]))
		return false;

	/* X may be 8 off either way, but one of them aligned */
	al[0] = imin(pos[0], tex[0]);
	al[1] = imin(pos[1], tex[1]);
	al[2] = imax(pos[2], tex[2]);
	al[3] = imax(pos[3], tex[3]);
	/* (both 8 on in a copy with a shuffle: Psi-Ops) */
	if ((al[0] & 7) != 0 || al[0] > 8 || (al[2] & 7) != 0 || al[1] != 0 || (al[3] & (frame_psm->pgs.y - 1)) != 0)
		return false;

	/* Matrix Path of Neo draws 512x512 scissored to 512x448 */
	scissor_in(r, s);
	rintersect(al, s, al);
	/* (no width: nothing shuffled, and a divisor below) */
	if (wsub(al[2], al[0]) <= 0)
		return false;

	/* as many pages in the positions as in the texels */
	pages_high = (u32)wsub(al[3], al[1]) / (u32)frame_psm->pgs.y;
	num_pages = CTX(r)->FRAME.FBW * pages_high;
	/* Jurassic - The Hunted redoes one row of a split 512 high, not 448 */
	rt_half = (u32)((((wsub(valid->w, valid->y) / gs_psm[rt->m_TEX0.PSM].pgs.y) / 2) * (int)rt->m_TEX0.TBW) +
		(int)(rt->m_TEX0.TBP0 >> 5));
	/* the next draw's FRAME and TEX0 in line (the offset Draw took off put
	 * back; no wrap); Jak 3 splits a 128x128 texture of width 256 by its
	 * lower half, then 2 pages on */
	next_fbp = (CC(r).FRAME.FBP + hw->m_split_texture_shuffle_pages) + num_pages;
	maybe_next_fbp = CC(r).FRAME.FBP + ((CTX(r)->FRAME.FBW * 64) / (u32)wsub(al[2], al[0]));
	next_tbp = CC(r).TEX0.TBP0 + (hw->m_split_texture_shuffle_pages + num_pages) * GS_BLOCKS_PER_PAGE;
	maybe_next_tbp = CC(r).TEX0.TBP0 + (GS_BLOCKS_PER_PAGE * ((CTX(r)->TEX0.TBW * 64) / (u32)wsub(al[2], al[0])));

	if (n->TEX0.TBP0 != next_tbp && n->TEX0.TBP0 != maybe_next_tbp && n->TEX0.TBP0 != (rt_half << 5))
		return false;
	/* (some games leave FBP alone) */
	if (n->FRAME.FBP != next_fbp && n->FRAME.FBP != CC(r).FRAME.FBP && n->FRAME.FBP != maybe_next_fbp && n->FRAME.FBP != rt_half)
		return false;

	if (hw->m_split_texture_shuffle_pages == 0)
	{
		hw->m_split_texture_shuffle_start_FBP = CC(r).FRAME.FBP;
		hw->m_split_texture_shuffle_start_TBP = CC(r).TEX0.TBP0;
		/* a width of 1 put back to the target's, for the rect at the end */
		hw->m_split_texture_shuffle_fbw = CC(r).FRAME.FBW == 1 ? rt->m_TEX0.TBW : CC(r).FRAME.FBW;
		/* (a divisor: no shuffle to follow without one) */
		if (hw->m_split_texture_shuffle_fbw == 0)
			return false;
	}

	vertical_pages = pages_high;
	total_pages = num_pages;
	/* past half way with the next draw at the half: drawing over */
	if (n->FRAME.FBP == rt_half && num_pages > (rt_half - (rt->m_TEX0.TBP0 >> 5)))
	{
		vertical_pages = (u32)((wsub(valid->w, valid->y) / gs_psm[rt->m_TEX0.PSM].pgs.y) / 2);
		total_pages = vertical_pages * rt->m_TEX0.TBW;
	}
	if ((hw->m_split_texture_shuffle_pages % hw->m_split_texture_shuffle_fbw) == 0)
		hw->m_split_texture_shuffle_pages_high += vertical_pages;
	hw->m_split_texture_shuffle_pages += total_pages;
	return true;
}

void gs_hw_split_texture_shuffle_draw_rect(const gs_renderer_hw* r, int out[4])
{
	const gs_int2 pgs = gs_psm[CC(r).FRAME.PSM].pgs;
	int rc[4], s[4];
	pos_rect(r, rc);
	scissor_in(r, s);
	rintersect(rc, s, rc);
	/* Crash Twinsanity moves FBP and TBP0, the rect half the shuffle's;
	 * others move TBP0 alone and draw on the second half of the frame,
	 * the rect right */
	if (CTX(r)->FRAME.FBP != r->hw.m_split_texture_shuffle_start_FBP)
	{
		const int pages_high = wsub(rc[3], rc[1]) + pgs.y - 1;
		rc[3] = (int)(r->hw.m_split_texture_shuffle_pages_high + (u32)(pages_high / pgs.y)) * pgs.y;
	}
	/* page aligned all the same, for the 8 either way */
	out[0] = 0;
	out[1] = 0;
	out[2] = wadd(rc[2], pgs.x - 1) & ~(pgs.x - 1);
	out[3] = wadd(rc[3], pgs.y - 1) & ~(pgs.y - 1);
}
