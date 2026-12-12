/* See GSTCSources.h. C89. */
#include <stddef.h>
#include <string.h>

#include "GSTCSources.h"
#include "GSObjectPool.h"
#include "GSTCPaletteSource.h"
#include "GSTCSourceUpdate.h"
#include "GSTCTargetOps.h"
#include "GSTCTranslate.h"
#include "GSTCRelayout.h"
#include "GSTCDrop.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSLocalMemoryMaps.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"

#include <libretro.h>

extern retro_log_printf_t log_cb;

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))
#define SRC_ITEM(l, i) (*(gs_tc_source**)gs_fast_list_data((l), (i)))

static gs_object_pool_t s_pool;
static size_t s_size;

void gs_tc_source_pool_init(size_t size, unsigned count)
{
	s_size = size;
	gs_object_pool_init(&s_pool, size, count);
}

gs_tc_source* gs_tc_source_new(const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	gs_tc_source* const s = (gs_tc_source*)gs_object_pool_take(&s_pool, s_size);
	if (!s)
		return NULL;
	/* All but the page bits and the map positions, which are 3 KB the
	 * source clears or fills before it reads them */
	memset(s, 0, offsetof(gs_tc_source, m_valid));
	memset((u8*)s + offsetof(gs_tc_source, m_valid_init), 0,
		offsetof(gs_tc_source, m_erase_it) - offsetof(gs_tc_source, m_valid_init));
	s->m_surface_index = 0;
	s->m_end_block = GS_TC_MAX_BP;
	s->m_alive = GS_TC_SOURCE_ALIVE;
	s->m_alpha_minmax.max = 255u;
	s->m_TEX0 = *TEX0;
	s->m_base_block = TEX0->TBP0;
	s->m_block_shift = 14;
	s->m_TEXA = *TEXA;
	return s;
}

static u64 tex_bytes(const gs_texture* t)
{
	return (u64)(u32)(t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4));
}

void gs_tc_source_delete(gs_tc_source* s, u64* memory)
{
	static bool said = false;
	if (!s)
		return;
	/* One destroyed already (a stale temporary source, freed twice) reads
	 * a cleared marker; one neither alive nor cleared was overwritten.
	 * Either way nothing is freed: a leak is recoverable, a corrupt heap
	 * is not. Said once: it can fire thousands of times a second. */
	if (s->m_alive != GS_TC_SOURCE_ALIVE)
	{
		if (!said)
		{
			said = true;
			if (log_cb)
				log_cb(RETRO_LOG_ERROR,
					"GS: destroying a source that is %s (marker 0x%08x, source %p). "
					"Nothing freed; this is said once.\n",
					(s->m_alive == 0) ? "already destroyed" : "not a source at all", s->m_alive, (void*)s);
		}
		return;
	}
	s->m_alive = 0;

	gs_page2tile_map_put(s->m_p2t);
	s->m_p2t = NULL;

	/* the reference taken attaching it; the palette is the map's */
	if (s->m_palette_obj)
	{
		gs_tc_palette_release(s->m_palette_obj);
		s->m_palette_obj = NULL;
	}

	/* (a shared texture is another's) */
	if (!s->m_shared_texture && !s->m_from_hash_cache && s->m_texture)
	{
		gs_texture* const tex = (gs_texture*)s->m_texture;
		*memory -= tex_bytes(tex);
		gs_device_recycle(g_gs_device_c, tex);
	}
	gs_object_pool_give(&s_pool, s);
}

gs_tc_source* gs_tc_find_source(gs_fast_list* l, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA, const u32* clut,
	const void* gpu_clut, const int lod[2], gs_tc_region region, bool fixed)
{
	return gs_tc_find_source_at(l, TEX0, TEXA, clut, gpu_clut, lod, region, fixed, TEX0->TBP0);
}

gs_tc_source* gs_tc_find_source_at(gs_fast_list* l, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA, const u32* clut,
	const void* gpu_clut, const int lod[2], gs_tc_region region, bool fixed, u32 base_block)
{
	const gs_psm_attr* const psm_s = &gs_psm[TEX0->PSM];
	u16 i;
	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_source* const s = SRC_ITEM(l, i);

		if (s->m_base_block != base_block)
			continue;

		/* TBP0 TBW PSM TW TH */
		if (((TEX0->U32[0] ^ s->m_TEX0.U32[0]) | ((TEX0->U32[1] ^ s->m_TEX0.U32[1]) & 3)) != 0)
			continue;

		/* (a target's is converted on the GPU: no more to match) */
		if (!s->m_target)
		{
			if (psm_s->pal > 0)
			{
				/* a GPU CLUT draw takes no CPU-converted texture, and one
				 * converted on the CPU must have been with this CLUT */
				if (gpu_clut && !s->m_palette)
					continue;
				if (!s->m_palette && !gs_tc_source_clut_match(s, clut, psm_s->pal))
					continue;
			}
			else if (psm_s->fmt > 0 && s->m_TEXA.U64 != TEXA->U64)
			{
				/* (alpha expanded on the CPU, by TEXA) */
				continue;
			}

			/* A fixed TEX0 needs the region's texture: the base likely
			 * does not hold it */
			if ((s->m_region.bits != 0 || fixed) && s->m_region.bits != region.bits)
				continue;

			/* the same mip levels (none, 0,0, without mipmapping) */
			if (s->m_lod.x != lod[0] || s->m_lod.y != lod[1])
				continue;
		}

		gs_fast_list_move_front(l, i);
		return s;
	}
	return NULL;
}

/* A depth target t holding bp in its blocks, the rect of the read in it */
static bool rect_in_target(const gs_tc_source_args* a, const gs_tc_target* t, int target_rc[4])
{
	const u32 bp = gs_tc_source_args_base(a), psm = a->TEX0.PSM, bw = a->TEX0.TBW;
	const gs_psm_attr* const psm_s = &gs_psm[psm];
	const gs_int2 page_size = gs_psm[t->m_TEX0.PSM].pgs;
	int new_rect[4];

	memcpy(new_rect, a->r, sizeof(new_rect));
	if (a->linear)
	{
		new_rect[2] -= 1;
		new_rect[3] -= 1;
	}
	if (!gs_tc_can_translate(bp, bw, psm, a->r, t->m_base_block, t->m_TEX0.PSM, t->m_TEX0.TBW))
		return false;

	if (psm_s->depth == gs_psm[t->m_TEX0.PSM].depth)
		gs_tc_translate_rect_by_page(target_rc, t->m_base_block, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, bp, psm,
			bw, new_rect, false);
	else
	{
		/* Not page aligned: the whole pages it covers, to be safe. (What
		 * an earlier target left in target_rc is where it starts.) */
		int nr[4];
		if (psm_s->bpp != gs_psm[t->m_TEX0.PSM].bpp)
		{
			const gs_int2 dst_page_size = psm_s->pgs;
			nr[0] = target_rc[0] / page_size.x * dst_page_size.x;
			nr[1] = target_rc[1] / page_size.y * dst_page_size.y;
			nr[2] = (target_rc[2] + (page_size.x - 1)) / page_size.x * dst_page_size.x;
			nr[3] = (target_rc[3] + (page_size.y - 1)) / page_size.y * dst_page_size.y;
		}
		else
		{
			nr[0] = target_rc[0] & ~(page_size.x - 1);
			nr[1] = target_rc[1] & ~(page_size.y - 1);
			nr[2] = (new_rect[2] + (page_size.x - 1)) & ~(page_size.x - 1);
			nr[3] = (new_rect[3] + (page_size.y - 1)) & ~(page_size.y - 1);
		}
		gs_tc_translate_rect_by_page(target_rc, t->m_base_block, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM,
			bp & ~((1u << 5) - 1), psm, bw, nr, false);
	}
	return target_rc[0] < target_rc[2] && target_rc[1] < target_rc[3];
}

static bool valid_alpha(const gs_tc_target* t)
{
	return (t->m_valid_alpha_low | t->m_valid_alpha_high) != 0;
}

gs_tc_source* gs_tc_lookup_depth_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_depth,
	bool palette, bool* as_colour)
{
	const u32 bp = gs_tc_source_args_base(a), psm = a->TEX0.PSM;
	const gs_psm_attr* const psm_s = &gs_psm[psm];
	const gs_tc_region region = gs_tc_region_create(a->TEX0, a->CLAMP);
	static const int no_lod[2] = {0, 0};
	gs_fast_list* const dss = e->lists[GS_TC_DEPTH_STENCIL];
	gs_fast_list* const rts = e->lists[GS_TC_RENDER_TARGET];
	gs_tc_target* dst = NULL;
	gs_tc_source* src;
	bool inside_target = false;
	int target_rc[4];
	u16 i;

	*as_colour = false;
	if (e->no_depth)
		return NULL;

	/* (color formats with palettes come here too) */
	src = gs_tc_find_source_at(&e->src->map[(bp >> 5) % GS_MAX_PAGES], &a->TEX0, &a->TEXA, e->clut, psm_s->pal > 0 ? e->gpu_clut : NULL,
		no_lod, region, gs_tc_region_fixed(region, 1 << a->TEX0.TW, 1 << a->TEX0.TH), bp);
	if (src)
	{
		gs_tc_source_update(src, a->r, 0, e->rd);
		return src;
	}

	/* This frame's only: a postprocessing effect, it seems */
	memcpy(target_rc, a->r, sizeof(target_rc));
	for (i = gs_fast_list_first(dss); i; i = gs_fast_list_next(dss, i))
	{
		gs_tc_target* const t = TC_ITEM(dss, i);

		if (!t->m_used || (t->m_dirty.count != 0 && !is_depth))
			continue;

		if (gs_util_has_shared_bits_bp(bp, psm, t->m_base_block, t->m_TEX0.PSM))
		{
			if (t->m_age == 0)
			{
				/* the one */
				dst = t;
				inside_target = false;
				break;
			}
			else if (t->m_age == 1)
			{
				/* better than nothing (Full Spectrum Warrior) */
				dst = t;
				inside_target = false;
			}
		}
		else if (!dst && bp >= t->m_base_block && bp < t->m_end_block && rect_in_target(a, t, target_rc))
		{
			dst = t;
			inside_target = true;
		}
	}

	/* No alpha in the depth: a colour target there with it */
	if (dst && psm_s->trbpp != 24 && !valid_alpha(dst))
	{
		for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
		{
			gs_tc_target* const t = TC_ITEM(rts, i);
			const bool same_size =
				dst->m_unscaled_size.x == t->m_unscaled_size.x && dst->m_unscaled_size.y == t->m_unscaled_size.y;
			if (t->m_age > 1 || t->m_base_block != bp || t->m_TEX0.TBW != a->TEX0.TBW || !valid_alpha(t))
				continue;

			/* (a source: it is not brought up to date later) */
			if (gs_tc_full_rect_dirty_mask(t, 0x7))
				e->update_target(t);
			else if (!t->m_valid_rgb || !same_size)
			{
				if (!same_size)
				{
					gs_tc_target_resize_texture_ex(t, t->m_unscaled_size.x, t->m_unscaled_size.y, true);
					t->m_valid = dst->m_valid;
				}
				gs_tc_copy_rgb_from_depth(t, dst, e->update_target, e->target_memory, e->heights);
			}

			dst = t;
			if (gs_util_channel_mask(psm) & 0x8)
				gs_tc_target_rt_alpha(t, false);
			inside_target = false;
			break;
		}
	}

	/* Then as depth, a colour target there (Silent Hill 4) */
	if (!dst && is_depth)
	{
		for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
		{
			gs_tc_target* const t = TC_ITEM(rts, i);
			if (t->m_age <= 1 && t->m_used && t->m_dirty.count == 0 &&
				gs_util_has_shared_bits_bp(bp, psm, t->m_base_block, t->m_TEX0.PSM))
			{
				dst = t;
				inside_target = false;
				break;
			}
		}
	}

	if (!dst)
	{
		/* It could be junk in local memory, but better than no draw */
		*as_colour = is_depth;
		return NULL;
	}

	/* the target's texture, shared */
	src = gs_tc_source_new(&a->TEX0, &a->TEXA);
	if (src)
		gs_tc_surface_set_backing((gs_tc_surface*)src, bp, e->rd->mem->m_vm_bytes);
	if (!src)
		return NULL;
	src->m_texture = dst->m_texture;
	src->m_scale = dst->m_scale;
	src->m_unscaled_size = dst->m_unscaled_size;
	src->m_shared_texture = true;
	src->m_target = true; /* the renderer converts it as it needs */
	src->m_target_direct = true;
	src->m_from_target = dst;
	src->m_from_target_TEX0 = dst->m_TEX0;
	src->m_from_target_base_block = dst->m_base_block;
	src->m_32_bits_fmt = dst->m_32_bits_fmt;
	src->m_valid_rect = dst->m_valid;
	src->m_end_block = dst->m_end_block;

	/* (a region of the target) */
	if (inside_target)
	{
		gs_tc_region_set_x(&src->m_region, target_rc[0], target_rc[2]);
		gs_tc_region_set_y(&src->m_region, target_rc[1], target_rc[3]);
	}

	if (e->frame_or_z(e->ctx, dst->m_base_block))
		*e->temporary = src;
	else
	{
		gs_tc_source_set_pages(src, e->rd->mem, e->rd->preloading);
		gs_tc_source_map_add(e->src, src);
	}

	if (palette)
		gs_tc_source_attach_palette(src, e->palettes, e->clut, psm_s->pal, true, true);
	return src;
}
