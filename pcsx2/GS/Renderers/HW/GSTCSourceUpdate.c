/* See GSTCSourceUpdate.h. C89. */
#include <string.h>

#include "GSTCSourceUpdate.h"
#include "../Common/GSTextureBase.h"
#include "../../GSLocalMemory.h"
#include "../../GSPsm.h"
#include "../../gs_vector.h"

extern gs_lm_psm gs_lm_psm_table[64];

static int tc_min(int a, int b) { return a < b ? a : b; }
static int tc_max(int a, int b) { return a > b ? a : b; }
static void tc_get(int out[4], gs_vec4i v) { gs_v4i_storeu(out, v); }

/* GSVector4i::rintersect: each edge clamped into b */
static void tc_isect(int out[4], const int a[4], const int b[4])
{
	out[0] = tc_min(tc_max(a[0], b[0]), b[2]);
	out[1] = tc_min(tc_max(a[1], b[1]), b[3]);
	out[2] = tc_min(tc_max(a[2], b[0]), b[2]);
	out[3] = tc_min(tc_max(a[3], b[1]), b[3]);
}

static gs_texture* tc_tex(GS_TC_TEX* t) { return (gs_texture*)t; }

/* The first count of the rects written go to the texture */
static void tc_flush(gs_tc_source* s, u32 count, int layer, const gs_offset* off, const gs_tc_hash_read* rd)
{
	/* (no paletted format copied from a framebuffer comes here: those are
	 * 8 or 4 bits in local memory and 32 in the texture) */
	const gs_lm_psm* const psm = &gs_lm_psm_table[s->m_TEX0.PSM];
	const gs_tc_region region = layer == 0 ? s->m_region : gs_tc_region_for_mip(s->m_region, (u32)layer);
	gs_texture* const tex = tc_tex(s->m_texture);
	gs_lm_read_texture_fn rtx = psm->rtx;
	int tw, th, tex_r[4], pitch;
	u32 i;

	/* (a region can be past TW/TH; TW/TH past 11 wrap at 2048 anyway and
	 * crash where texture mapping is not supported, as in Direct3D11) */
	tw = tc_max(gs_tc_region_max_x(region) - gs_tc_region_min_x(region), 1 << tc_min((int)s->m_TEX0.TW, 11));
	th = tc_max(gs_tc_region_max_y(region) - gs_tc_region_min_y(region), 1 << tc_min((int)s->m_TEX0.TH, 11));
	gs_tc_region_rect(region, tw, th, tex_r);
	pitch = (int)((size_t)tc_max(tw, psm->attr.bs.x) * sizeof(u32));
	if (s->m_palette)
	{
		pitch >>= 2;
		rtx = psm->rtxP;
	}
	pitch = (int)(((u32)pitch + 31u) & ~31u);

	for (i = 0; i < count; i++)
	{
		int r[4], rint[4];
		gs_texture_rect tr;
		const u8* src;
		tc_get(r, s->m_write.rect[i]);
		/* mapped where it lies inside the texture, nothing left or above
		 * the region */
		if (r[2] <= tex_r[2] && r[3] <= tex_r[3] && r[0] >= tex_r[0] && r[1] >= tex_r[1])
		{
			gs_texture_map m;
			tr.left = r[0] - tex_r[0];
			tr.top = r[1] - tex_r[1];
			tr.right = r[2] - tex_r[0];
			tr.bottom = r[3] - tex_r[1];
			if (tex->m_ops->map(tex, &m, &tr, layer))
			{
				rtx(rd->mem, off, r, m.bits, m.pitch, &s->m_TEXA);
				tex->m_ops->unmap(tex);
				continue;
			}
		}
		tc_isect(rint, r, tex_r);
		if (rint[2] - rint[0] == 0 || rint[3] - rint[1] == 0)
			continue;
		rtx(rd->mem, off, r, rd->scratch, pitch, &s->m_TEXA);
		/* (offset into a region's texture) */
		src = rd->scratch + (u32)pitch * (u32)tc_max(tex_r[1] - r[1], 0)
			+ ((u32)tc_max(tex_r[0] - r[0], 0) << (s->m_palette ? 0 : 2));
		tr.left = rint[0] - tex_r[0];
		tr.top = rint[1] - tex_r[1];
		tr.right = rint[2] - tex_r[0];
		tr.bottom = rint[3] - tex_r[1];
		tex->m_ops->update(tex, &tr, src, pitch, layer);
	}
	if (count < s->m_write.count)
		memmove(&s->m_write.rect[0], &s->m_write.rect[count], (s->m_write.count - count) * sizeof(s->m_write.rect[0]));
	s->m_write.count -= count;
}

/* A block's rect, joined to the one before where they make one, the
 * first of three flushed */
static void tc_write(gs_tc_source* s, int x, int y, int z, int w, int layer, const gs_offset* off, const gs_tc_hash_read* rd)
{
	s->m_write.rect[s->m_write.count++] = gs_v4i_set4(x, y, z, w);
	while (s->m_write.count >= 2)
	{
		int a[4], b[4];
		tc_get(a, s->m_write.rect[s->m_write.count - 2]);
		tc_get(b, s->m_write.rect[s->m_write.count - 1]);
		if (a[0] != b[2] && a[1] == b[1] && a[2] == b[0] && a[3] == b[3])
			a[2] = b[2]; /* right */
		else if (a[1] != b[3] && a[0] == b[0] && a[2] == b[2] && a[3] == b[1])
			a[3] = b[3]; /* down */
		else
			break;
		s->m_write.rect[s->m_write.count - 2] = gs_v4i_set4(a[0], a[1], a[2], a[3]);
		s->m_write.count--;
	}
	if (s->m_write.count > 2)
		tc_flush(s, 1, layer, off, rd);
}

/* A level hashed, and expanded again when the hash moved */
static void tc_preload_level(gs_tc_source* s, int level, const gs_tc_hash_read* rd)
{
	/* (m_TEX0 is the level's) */
	const u64 hash = gs_tc_hash_texture(rd->mem, &s->m_TEX0, &s->m_TEXA, s->m_region, rd->scratch);
	const u8 bit = (u8)(1u << level);

	/* complete again, whether the hash matches or not; a black texture
	 * hashes to 0, so the valid bit too */
	s->m_complete_layers |= bit;
	if ((s->m_valid_hashes & bit) && s->m_layer_hash[level] == hash)
		return;
	s->m_valid_hashes |= bit;
	s->m_layer_hash[level] = hash;
	if (!s->m_valid_alpha_minmax)
		gs_tc_preload(rd, &s->m_TEX0, &s->m_TEXA, gs_tc_region_for_mip(s->m_region, (u32)level), s->m_palette != NULL,
			s->m_texture, level, NULL);
	else
	{
		/* (all of the alpha found again) */
		GSAlphaMinMax a;
		gs_tc_preload(rd, &s->m_TEX0, &s->m_TEXA, gs_tc_region_for_mip(s->m_region, (u32)level), s->m_palette != NULL,
			s->m_texture, level, &a);
		s->m_alpha_minmax.min = (u8)tc_min(s->m_alpha_minmax.min, a.min);
		s->m_alpha_minmax.max = (u8)tc_max(s->m_alpha_minmax.max, a.max);
	}
}

void gs_tc_source_update(gs_tc_source* s, const int rect[4], int level, const gs_tc_hash_read* rd)
{
	const gs_lm_psm* const psm = &gs_lm_psm_table[s->m_TEX0.PSM];
	const int bsx = psm->attr.bs.x, bsy = psm->attr.bs.y;
	int r[4], region_r[4], cut[4], x, y;
	gs_offset off;
	gs_bn_helper bn;
	u32 blocks = 0;

	s->m_age = 0;
	if (s->m_from_target)
		s->m_from_target->m_age = 0;
	if (s->m_target || s->m_from_hash_cache || (s->m_complete_layers & (1u << level)))
		return;
	if (s->m_base_block == s->m_TEX0.TBP0 && gs_tc_can_preload_size(s->m_TEX0.TW, s->m_TEX0.TH, rd->preloading))
	{
		tc_preload_level(s, level, rd);
		return;
	}

	gs_tc_region_rect(s->m_region, 1 << s->m_TEX0.TW, 1 << s->m_TEX0.TH, region_r);
	memcpy(r, rect, sizeof(r));
	/* (clamped to the region; the rect is in it already) */
	if (s->m_region.bits != 0)
		tc_isect(r, r, region_r);
	tc_get(r, gs_v4i_ralign_outside(gs_v4i_set4(r[0], r[1], r[2], r[3]), &psm->attr.bs));
	tc_isect(cut, r, region_r);
	if (memcmp(cut, region_r, sizeof(cut)) == 0)
		s->m_complete_layers |= (u8)(1u << level);

	off = gs_offset_make(&psm->attr.info, s->m_base_block, s->m_TEX0.TBW, s->m_TEX0.PSM);
	gs_bn_init(&bn, &off, r[0], r[1]);
	if (!s->m_valid_init)
	{
		memset(s->m_valid, 0, sizeof(s->m_valid));
		s->m_valid_init = true;
	}
	for (y = r[1]; y < r[3]; y += bsy, gs_bn_next_y(&bn))
		for (x = r[0]; x < r[2]; x += bsx, gs_bn_next_x(&bn))
		{
			u32 addr, row, col;
			if (s->m_repeating)
			{
				const int i = (bn.blk_y << 7) + bn.blk_x;
				addr = i % GS_MAX_BLOCKS;
			}
			else
				addr = gs_bn_value(&bn);
			row = addr >> 5u;
			col = 1u << (addr & 31u);
			if ((s->m_valid[row] & col) == 0)
			{
				s->m_valid[row] |= col;
				tc_write(s, x, y, x + bsx, y + bsy, level, &off, rd);
				blocks++;
			}
		}
	if (blocks > 0)
		tc_flush(s, s->m_write.count, level, &off, rd);
}

void gs_tc_source_update_layer(gs_tc_source* s, const GIFRegTEX0* TEX0, const int rect[4], int layer,
	const gs_tc_hash_read* rd)
{
	GIFRegTEX0 old;
	u32 old_base;
	if (layer > 6 || s->m_target || TEX0->U64 == s->m_layer_TEX0[layer].U64)
		return;
	old = s->m_TEX0;
	old_base = s->m_base_block;
	s->m_layer_TEX0[layer] = *TEX0;
	s->m_TEX0 = *TEX0;
	s->m_base_block = (TEX0->TBP0 + old_base - old.TBP0) & (gs_tc_surface_block_count((const gs_tc_surface*)s) - 1u);
	gs_tc_source_update(s, rect, layer, rd);
	s->m_TEX0 = old;
	s->m_base_block = old_base;
}
