/* See GSTCMoveRemap.h. C89. */
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "GSTCMoveRemap.h"
#include "../Common/GSScratch.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSPsm.h"

/* An element's place: destination pixel, source pixel, the slot of the
 * destination's word and the source's first nibble */
typedef struct tc_move_record
{
	u16 dx, dy, sx, sy;
	u8 slot, sn;
} tc_move_record;

static struct gs_scratch s_recs, s_table, s_covered;
/* a bit per nibble of local memory, 1 MiB */
#define TC_MOVE_MARKS ((1u << 20) * 8u / 64u)
static u64* s_marks;

void gs_tc_move_scratch_init(void)
{
	gs_scratch_get(&s_recs, sizeof(tc_move_record) * GS_TC_MOVE_ELEMENTS);
	gs_scratch_get(&s_table, sizeof(u32) * GS_TC_MOVE_ELEMENTS * 2);
	gs_scratch_get(&s_covered, GS_TC_MOVE_ELEMENTS);
	if (!s_marks)
		s_marks = (u64*)calloc(TC_MOVE_MARKS, sizeof(u64));
}

void gs_tc_move_scratch_free(void)
{
	gs_scratch_free(&s_recs);
	gs_scratch_free(&s_table);
	gs_scratch_free(&s_covered);
	free(s_marks);
	s_marks = NULL;
}

typedef struct tc_move_layout
{
	u8 nibbles;    /* of a pixel */
	u8 addr_shift; /* pixel address to word address */
	s8 fixed;      /* the pixel's first nibble, when its format fixes it */
} tc_move_layout;

static bool tc_move_layout_get(u32 psm, tc_move_layout* l)
{
	switch (psm)
	{
		case PSMCT32: case PSMZ32:  l->nibbles = 8; l->addr_shift = 0; l->fixed = 0; return true;
		case PSMCT24: case PSMZ24:  l->nibbles = 6; l->addr_shift = 0; l->fixed = 0; return true;
		case PSMCT16: case PSMCT16S:
		case PSMZ16: case PSMZ16S:  l->nibbles = 4; l->addr_shift = 1; l->fixed = -1; return true;
		case PSMT8:                 l->nibbles = 2; l->addr_shift = 2; l->fixed = -1; return true;
		case PSMT4:                 l->nibbles = 1; l->addr_shift = 3; l->fixed = -1; return true;
		case PSMT8H:                l->nibbles = 2; l->addr_shift = 0; l->fixed = 6; return true;
		case PSMT4HL:               l->nibbles = 1; l->addr_shift = 0; l->fixed = 6; return true;
		case PSMT4HH:               l->nibbles = 1; l->addr_shift = 0; l->fixed = 7; return true;
		default:                    return false;
	}
}

unsigned gs_tc_move_nibbles(u32 psm)
{
	tc_move_layout l;
	return tc_move_layout_get(psm, &l) ? l.nibbles : 0;
}

/* The word and first nibble of pixel (x, y) of a buffer */
static void tc_move_element_at(const tc_move_layout* l, u32 psm, u32 bp, u32 bw, int x, int y, u32* word, u32* nibble)
{
	const u32 addr = gs_swizzle_pa(&gs_psm[psm].info, x, y, bp, bw);
	*word = (addr >> l->addr_shift) & 0xFFFFFu;
	*nibble = l->fixed >= 0 ? (u32)l->fixed : (addr & ((1u << l->addr_shift) - 1u)) * l->nibbles;
}

/* Where each word of a page sits in a 32-bit page: x | y << 6, for the
 * colour layout and for the depth one */
static const u16* tc_move_page_inverse(bool depth)
{
	static u16 s_inverse[2][2048];
	static bool s_built = false;
	if (!s_built)
	{
		int layout, x, y;
		for (layout = 0; layout < 2; layout++)
		{
			const u32 psm = layout ? PSMZ32 : PSMCT32;
			for (y = 0; y < 32; y++)
				for (x = 0; x < 64; x++)
					s_inverse[layout][gs_swizzle_pa(&gs_psm[psm].info, x, y, 0, 1) & 2047u] = (u16)(x | (y << 6));
		}
		s_built = true;
	}
	return s_inverse[depth ? 1 : 0];
}

bool gs_tc_move_word_target(const gs_tc_target* t)
{
	const u32 psm = t->m_TEX0.PSM;
	return (psm == PSMCT32 || psm == PSMCT24 || psm == PSMZ32 || psm == PSMZ24) && t->m_TEX0.TBW > 0
		&& (t->m_base_block & 31u) == 0 && t->m_texture && t->m_scale >= 1.0f && t->m_scale == (float)(int)t->m_scale;
}

/* The target pixel holding a word, false when the target does not */
static bool tc_move_pixel_of_word(const gs_tc_target* t, const u16* inverse, u32 word, int* x, int* y)
{
	const u32 tbw = t->m_TEX0.TBW;
	const u32 page = ((word >> 11) - (t->m_base_block >> 5)) & 511u;
	const u32 in = inverse[word & 2047u];
	*x = (int)((page % tbw) * 64 + (in & 63u));
	*y = (int)((page / tbw) * 32 + (in >> 6));
	return *x < t->m_unscaled_size.x && *y < t->m_unscaled_size.y;
}

static void tc_valid_of(const gs_tc_target* t, int v[4])
{
	gs_v4i_storeu(v, *(const gs_vec4i*)(const void*)&t->m_valid);
}

/* r within v */
static bool tc_inside(const int v[4], const int r[4])
{
	return r[0] >= v[0] && r[1] >= v[1] && r[2] <= v[2] && r[3] <= v[3];
}

/* Whether the move writes nibbles it has yet to read: the destination's
 * marked, the source's tested, the marks cleared */
static bool tc_move_overlaps(const tc_move_layout* sl, const tc_move_layout* dl, const u32 mv[12])
{
	const int sx = (int)mv[3], sy = (int)mv[4], dx = (int)mv[8], dy = (int)mv[9];
	const int w = (int)mv[10], h = (int)mv[11];
	bool overlap = false;
	int pass, i, j;
	u32 k;
	for (pass = 0; pass < 3 && !overlap; pass++)
		for (j = 0; j < h && !overlap; j++)
			for (i = 0; i < w; i++)
			{
				u32 word, nib, count;
				if (pass == 1)
					tc_move_element_at(sl, mv[2], mv[0], mv[1], sx + i, sy + j, &word, &nib);
				else
					tc_move_element_at(dl, mv[7], mv[5], mv[6], dx + i, dy + j, &word, &nib);
				count = pass == 1 ? sl->nibbles : dl->nibbles;
				for (k = 0; k < count; k++)
				{
					const u32 bit = word * 8u + nib + k;
					u64* const m = &s_marks[bit >> 6];
					const u64 b = (u64)1 << (bit & 63u);
					if (pass == 0)
						*m |= b;
					else if (pass == 2)
						*m &= ~b;
					else if (*m & b)
						overlap = true;
				}
			}
	if (overlap)
		/* (what the marking pass left) */
		for (j = 0; j < h; j++)
			for (i = 0; i < w; i++)
			{
				u32 word, nib;
				tc_move_element_at(dl, mv[7], mv[5], mv[6], dx + i, dy + j, &word, &nib);
				for (k = 0; k < dl->nibbles; k++)
					s_marks[(word * 8u + nib + k) >> 6] &= ~((u64)1 << ((word * 8u + nib + k) & 63u));
			}
	return overlap;
}

static void tc_union_px(int r[4], int x, int y)
{
	if (x < r[0]) r[0] = x;
	if (y < r[1]) r[1] = y;
	if (x + 1 > r[2]) r[2] = x + 1;
	if (y + 1 > r[3]) r[3] = y + 1;
}

gs_tc_move_remap* gs_tc_move_remap_build(gs_tc_move_remaps* m, const u32 move[12], const gs_tc_target* src,
	const gs_tc_target* dst)
{
	const u32 SBP = move[0], SBW = move[1], SPSM = move[2], DBP = move[5], DBW = move[6], DPSM = move[7];
	const int sx = (int)move[3], sy = (int)move[4], dx = (int)move[8], dy = (int)move[9];
	const int w = (int)move[10], h = (int)move[11];
	tc_move_layout sl, dl;
	const u16* s_inv;
	const u16* d_inv;
	u32 entries;
	tc_move_record* recs;
	size_t rec_count = 0, n, table_count, covered_count;
	int drect[4], srect[4], s_valid[4], d_valid[4];
	u32 s_lo = 0xFFFFFFFFu, s_hi = 0, d_lo = 0xFFFFFFFFu, d_hi = 0;
	int i, j, rw, rh;
	u32* table;
	u8* covered;
	bool has_old = false;
	u8 written = 0;
	gs_texture* tex;
	gs_texture_rect tr;
	gs_tc_move_remap* slot;

	if (!tc_move_layout_get(SPSM, &sl) || !tc_move_layout_get(DPSM, &dl))
		return NULL;
	s_inv = tc_move_page_inverse(gs_psm[src->m_TEX0.PSM].depth != 0);
	d_inv = tc_move_page_inverse(gs_psm[dst->m_TEX0.PSM].depth != 0);
	entries = 8u / dl.nibbles;
	recs = (tc_move_record*)gs_scratch_at(&s_recs, sizeof(tc_move_record) * (size_t)w * (size_t)h);
	if (!recs)
		return NULL;
	drect[0] = drect[1] = srect[0] = srect[1] = INT_MAX;
	drect[2] = drect[3] = srect[2] = srect[3] = INT_MIN;
	tc_valid_of(src, s_valid);
	tc_valid_of(dst, d_valid);

	for (j = 0; j < h; j++)
		for (i = 0; i < w; i++)
		{
			u32 sw, sn, dw, dn;
			int tsx, tsy, tdx, tdy, px[4];
			tc_move_record* r;
			tc_move_element_at(&sl, SPSM, SBP, SBW, sx + i, sy + j, &sw, &sn);
			tc_move_element_at(&dl, DPSM, DBP, DBW, dx + i, dy + j, &dw, &dn);
			if (!tc_move_pixel_of_word(src, s_inv, sw, &tsx, &tsy) || !tc_move_pixel_of_word(dst, d_inv, dw, &tdx, &tdy))
				return NULL;
			/* the source holds the element's data; a slot is a whole
			 * element of the destination */
			px[0] = tsx;
			px[1] = tsy;
			px[2] = tsx + 1;
			px[3] = tsy + 1;
			if (!tc_inside(s_valid, px) || (dn % dl.nibbles) != 0)
				return NULL;
			r = &recs[rec_count++];
			r->dx = (u16)tdx;
			r->dy = (u16)tdy;
			r->sx = (u16)tsx;
			r->sy = (u16)tsy;
			r->slot = (u8)(dn / dl.nibbles);
			r->sn = (u8)sn;
			tc_union_px(drect, tdx, tdy);
			tc_union_px(srect, tsx, tsy);
			if (sw < s_lo) s_lo = sw;
			if (sw > s_hi) s_hi = sw;
			if (dw < d_lo) d_lo = dw;
			if (dw > d_hi) d_hi = dw;
		}
	if (rec_count == 0)
		return NULL;

	/* The GS moves one pixel after another, and a move whose destination
	 * overwrites nibbles it has yet to read depends on that order: those
	 * stay in local memory */
	if (s_lo <= d_hi && d_lo <= s_hi && (!s_marks || tc_move_overlaps(&sl, &dl, move)))
		return NULL;

	rw = drect[2] - drect[0];
	rh = drect[3] - drect[1];
	if (srect[2] - srect[0] > 8191 || srect[3] - srect[1] > 8191 || rw * (int)entries > 16384)
		return NULL;
	table_count = (size_t)rw * entries * (size_t)rh;
	covered_count = (size_t)rw * (size_t)rh;
	table = (u32*)gs_scratch_at(&s_table, table_count * sizeof(u32));
	covered = (u8*)gs_scratch_at(&s_covered, covered_count);
	if (!table || !covered)
		return NULL;
	memset(table, 0, table_count * sizeof(u32));
	memset(covered, 0, covered_count);
	for (n = 0; n < rec_count; n++)
	{
		const tc_move_record* const r = &recs[n];
		const int x = r->dx - drect[0], y = r->dy - drect[1];
		table[(size_t)y * rw * entries + (size_t)x * entries + r->slot] =
			0x80000000u | ((u32)r->sn << 26) | ((u32)(r->sy - srect[1]) << 13) | (u32)(r->sx - srect[0]);
		covered[(size_t)y * rw + x] |= (u8)(((1u << dl.nibbles) - 1u) << (r->slot * dl.nibbles));
	}
	for (n = 0; n < covered_count; n++)
	{
		has_old |= covered[n] != 0xFF;
		written |= covered[n];
	}
	/* bits the move leaves come from the target, which has to hold them */
	if (has_old && !tc_inside(d_valid, drect))
		return NULL;

	tex = gs_device_create_texture(g_gs_device_c, rw * (int)entries, rh, 1, GS_TEX_COLOR, false);
	if (!tex)
		return NULL;
	tr.left = tr.top = 0;
	tr.right = rw * (int)entries;
	tr.bottom = rh;
	tex->m_ops->update(tex, &tr, table, rw * (int)entries * 4, 0);

	if (m->count >= GS_TC_MOVE_REMAPS_MAX)
	{
		size_t oldest = 0;
		for (n = 1; n < m->count; n++)
			if (m->items[n].last_use < m->items[oldest].last_use)
				oldest = n;
		gs_device_recycle(g_gs_device_c, (gs_texture*)m->items[oldest].texture);
		memmove(&m->items[oldest], &m->items[oldest + 1], (m->count - oldest - 1) * sizeof(m->items[0]));
		m->count--;
	}

	slot = &m->items[m->count++];
	slot->texture = (GS_TC_TEX*)tex;
	memcpy(slot->dst_rect, drect, sizeof(drect));
	memcpy(slot->src_rect, srect, sizeof(srect));
	memcpy(slot->move, move, sizeof(slot->move));
	slot->src_tex0[0] = src->m_base_block;
	slot->src_tex0[1] = src->m_TEX0.TBW;
	slot->src_tex0[2] = src->m_TEX0.PSM;
	slot->dst_tex0[0] = dst->m_base_block;
	slot->dst_tex0[1] = dst->m_TEX0.TBW;
	slot->dst_tex0[2] = dst->m_TEX0.PSM;
	slot->last_use = m->clock;
	slot->src_type = (u8)src->m_type;
	slot->nibbles = dl.nibbles;
	slot->entries = (u8)entries;
	slot->has_old = has_old;
	slot->writes_rgb = (written & 0x3F) != 0;
	slot->writes_alpha = (written & 0xC0) != 0;
	return slot;
}

void gs_tc_move_remaps_clear(gs_tc_move_remaps* m)
{
	size_t n;
	for (n = 0; n < m->count; n++)
		gs_device_recycle(g_gs_device_c, (gs_texture*)m->items[n].texture);
	m->count = 0;
}
