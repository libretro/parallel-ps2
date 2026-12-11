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

#include "GSPsm.h"

gs_psm_attr gs_psm[64];

static void gs_psm_set2(gs_int2* v, int x, int y)
{
	v->x = x;
	v->y = y;
}

void gs_psm_init(void)
{
	int i;

	/* Unlisted modes read as PSMCT32 */
	for (i = 0; i < 64; i++)
	{
		gs_psm_attr* p = &gs_psm[i];
		p->info  = gs_swizzle32;
		p->bpp   = p->trbpp = 32;
		p->pal   = 0;
		p->fmt   = GS_PSM_FMT_NONE;
		gs_psm_set2(&p->bs, 8, 8);
		gs_psm_set2(&p->pgs, 64, 32);
		p->msk   = 0xff;
		p->depth = 0;
		p->fmsk  = 0xffffffff;
	}

	gs_psm[PSGPU24].info  = gs_swizzle16;
	gs_psm[PSMCT16].info  = gs_swizzle16;
	gs_psm[PSMCT16S].info = gs_swizzle16S;
	gs_psm[PSMT8].info    = gs_swizzle8;
	gs_psm[PSMT4].info    = gs_swizzle4;
	gs_psm[PSMZ32].info   = gs_swizzle32Z;
	gs_psm[PSMZ24].info   = gs_swizzle32Z;
	gs_psm[PSMZ16].info   = gs_swizzle16Z;
	gs_psm[PSMZ16S].info  = gs_swizzle16SZ;

	gs_psm[PSGPU24].bpp = 16;
	gs_psm[PSMCT16].bpp = gs_psm[PSMCT16S].bpp = 16;
	gs_psm[PSMT8].bpp   = 8;
	gs_psm[PSMT4].bpp   = 4;
	gs_psm[PSMZ16].bpp  = gs_psm[PSMZ16S].bpp = 16;

	gs_psm[PSMCT24].trbpp = 24;
	gs_psm[PSGPU24].trbpp = 16;
	gs_psm[PSMCT16].trbpp = gs_psm[PSMCT16S].trbpp = 16;
	gs_psm[PSMT8].trbpp   = gs_psm[PSMT8H].trbpp = 8;
	gs_psm[PSMT4].trbpp   = gs_psm[PSMT4HL].trbpp = gs_psm[PSMT4HH].trbpp = 4;
	gs_psm[PSMZ24].trbpp  = 24;
	gs_psm[PSMZ16].trbpp  = gs_psm[PSMZ16S].trbpp = 16;

	gs_psm[PSMT8].pal = gs_psm[PSMT8H].pal = 256;
	gs_psm[PSMT4].pal = gs_psm[PSMT4HL].pal = gs_psm[PSMT4HH].pal = 16;

	gs_psm[PSMCT32].fmt  = gs_psm[PSMZ32].fmt  = GS_PSM_FMT_32;
	gs_psm[PSMCT24].fmt  = gs_psm[PSMZ24].fmt  = GS_PSM_FMT_24;
	gs_psm[PSMCT16].fmt  = gs_psm[PSMZ16].fmt  = GS_PSM_FMT_16;
	gs_psm[PSMCT16S].fmt = gs_psm[PSMZ16S].fmt = GS_PSM_FMT_16;

	gs_psm_set2(&gs_psm[PSGPU24].bs, 16, 8);
	gs_psm_set2(&gs_psm[PSMCT16].bs, 16, 8);
	gs_psm_set2(&gs_psm[PSMCT16S].bs, 16, 8);
	gs_psm_set2(&gs_psm[PSMT8].bs, 16, 16);
	gs_psm_set2(&gs_psm[PSMT4].bs, 32, 16);
	gs_psm_set2(&gs_psm[PSMZ16].bs, 16, 8);
	gs_psm_set2(&gs_psm[PSMZ16S].bs, 16, 8);

	gs_psm_set2(&gs_psm[PSGPU24].pgs, 64, 64);
	gs_psm_set2(&gs_psm[PSMCT16].pgs, 64, 64);
	gs_psm_set2(&gs_psm[PSMCT16S].pgs, 64, 64);
	gs_psm_set2(&gs_psm[PSMT8].pgs, 128, 64);
	gs_psm_set2(&gs_psm[PSMT4].pgs, 128, 128);
	gs_psm_set2(&gs_psm[PSMZ16].pgs, 64, 64);
	gs_psm_set2(&gs_psm[PSMZ16S].pgs, 64, 64);

	gs_psm[PSMCT24].msk = 0x3f;
	gs_psm[PSMZ24].msk  = 0x3f;
	gs_psm[PSMT8H].msk  = 0xc0;
	gs_psm[PSMT4HL].msk = 0x40;
	gs_psm[PSMT4HH].msk = 0x80;

	gs_psm[PSMZ32].depth  = 1;
	gs_psm[PSMZ24].depth  = 1;
	gs_psm[PSMZ16].depth  = 1;
	gs_psm[PSMZ16S].depth = 1;

	gs_psm[PSMCT24].fmsk  = 0x00FFFFFF;
	gs_psm[PSGPU24].fmsk  = 0x00FFFFFF;
	gs_psm[PSMCT16].fmsk  = 0x80F8F8F8;
	gs_psm[PSMCT16S].fmsk = 0x80F8F8F8;
	gs_psm[PSMT8H].fmsk   = 0xFF000000;
	gs_psm[PSMT4HL].fmsk  = 0x0F000000;
	gs_psm[PSMT4HH].fmsk  = 0xF0000000;
	gs_psm[PSMZ24].fmsk   = 0x00FFFFFF;
	gs_psm[PSMZ16].fmsk   = 0x80F8F8F8;
	gs_psm[PSMZ16S].fmsk  = 0x80F8F8F8;
}

/* Block numbers here are right for colour formats only */
static u32 gs_psm_bn(u32 bp, u32 bw, u32 psm, int x, int y)
{
	gs_offset o = gs_offset_make(&gs_psm[psm].info, bp, bw, 0);
	return gs_offset_bn(&o, x, y);
}

u32 gs_psm_start_block(u32 bp, u32 bw, u32 psm, int l, int t)
{
	const gs_int2 pgs = gs_psm[psm].pgs;
	u32 result = gs_psm_bn(bp, bw, psm, l, t);
	if ((l & (pgs.x - 1)) == 0 && (t & (pgs.y - 1)) == 0)
		result &= ~(u32)(GS_BLOCKS_PER_PAGE - 1);
	return result;
}

u32 gs_psm_end_block(u32 bp, u32 bw, u32 psm, int r, int b)
{
	const gs_int2 pgs = gs_psm[psm].pgs;
	/* (a rect's far side can be INT_MIN, from a texture coordinate run to
	 * -inf: one before it wraps, as the CPU does, without overflowing) */
	u32 result = gs_psm_bn(bp, bw, psm, (int)((u32)r - 1u), (int)((u32)b - 1u));
	/* Z formats' real last block is lower */
	if ((r & (pgs.x - 1)) == 0 && (b & (pgs.y - 1)) == 0)
		result = ((result + GS_BLOCKS_PER_PAGE - 1) & ~(u32)(GS_BLOCKS_PER_PAGE - 1)) - 1;
	return result;
}

u32 gs_psm_end_block_unwrapped(u32 bp, u32 bw, u32 psm, int r, int b)
{
	const u32 result = gs_psm_end_block(bp, bw, psm, r, b);
	return result < bp ? result + GS_MAX_BLOCKS : result;
}

int gs_psm_has_overlap(u32 src_bp, u32 src_bw, u32 src_psm, const int* src_rect,
	u32 dst_bp, u32 dst_bw, u32 dst_psm, const int* dst_rect)
{
	const u32 pmask = GS_BLOCKS_PER_PAGE - 1;
	u32 src_start = gs_psm_start_block(src_bp, src_bw, src_psm, src_rect[0], src_rect[1]) & ~pmask;
	u32 dst_start = gs_psm_start_block(dst_bp, dst_bw, dst_psm, dst_rect[0], dst_rect[1]) & ~pmask;
	u32 src_end   = (gs_psm_end_block_unwrapped(src_bp, src_bw, src_psm, src_rect[2], src_rect[3]) + 1 + pmask) & ~pmask;
	u32 dst_end   = (gs_psm_end_block_unwrapped(dst_bp, dst_bw, dst_psm, dst_rect[2], dst_rect[3]) + 1 + pmask) & ~pmask;

	if (dst_end > GS_MAX_BLOCKS && src_end < dst_start)
	{
		src_start += GS_MAX_BLOCKS;
		src_end   += GS_MAX_BLOCKS;
	}
	else if (src_end > GS_MAX_BLOCKS && dst_end < src_start)
	{
		dst_start += GS_MAX_BLOCKS;
		dst_end   += GS_MAX_BLOCKS;
	}
	return src_start < dst_end && dst_start < src_end;
}

/* Bounding page interval before wrapping. The swizzle permutes blocks
 * inside a page; an unaligned base can also touch the following page. */
static int gs_psm_physical_page_span(u32 bp, u32 bw, u32 psm, const int* r, u32* start, u64* count)
{
	gs_offset o;
	u32 x0, x1, y0, y1;
	u64 first, end;
	if (r[0] >= r[2] || r[1] >= r[3])
		return 0;
	if (psm >= 64 || !gs_psm[psm].info.block_swizzle || r[0] < 0 || r[1] < 0)
		return -1;
	o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	x0 = (u32)r[0] >> o.swz.page_shift_x;
	x1 = ((u32)r[2] - 1u) >> o.swz.page_shift_x;
	y0 = (u32)r[1] >> o.swz.page_shift_y;
	y1 = ((u32)r[3] - 1u) >> o.swz.page_shift_y;
	first = (u64)(bp >> 5) + (u64)y0 * (u32)o.bw_pg + x0;
	end = (u64)(bp >> 5) + (u64)y1 * (u32)o.bw_pg + x1 + 1u + ((bp & 31u) != 0);
	*start = (u32)first;
	*count = end - first;
	return 1;
}

int gs_psm_has_overlap_for_memory(u32 src_bp, u32 src_bw, u32 src_psm, const int* src_rect,
	u32 dst_bp, u32 dst_bw, u32 dst_psm, const int* dst_rect, u32 bytes)
{
	u32 a, b, ae, be;
	u64 ac, bc;
	int av, bv;
	if (bytes == VM_SIZE)
		return gs_psm_has_overlap(src_bp, src_bw, src_psm, src_rect, dst_bp, dst_bw, dst_psm, dst_rect);
	if (bytes != 2u * VM_SIZE)
		return 1;
	av = gs_psm_physical_page_span(src_bp, src_bw, src_psm, src_rect, &a, &ac);
	bv = gs_psm_physical_page_span(dst_bp, dst_bw, dst_psm, dst_rect, &b, &bc);
	if (!av || !bv)
		return 0;
	if (av < 0 || bv < 0 || ac >= 1024u || bc >= 1024u)
		return 1;
	a &= 1023u; b &= 1023u;
	ae = a + (u32)ac; be = b + (u32)bc;
	return (a < be && b < ae) || (ae > 1024u && b < ae - 1024u) ||
		(be > 1024u && a < be - 1024u);
}

/* Expanded endpoints use the same swizzle and page rounding; only the
 * physical wrap period changes. Four-MiB entry points retain their code. */
u32 gs_psm_start_block_for_memory(u32 bp, u32 bw, u32 psm, int l, int t, u32 bytes)
{
	gs_offset o;
	u32 result;
	const gs_int2 pgs = gs_psm[psm].pgs;
	if (bytes != 2u * VM_SIZE)
		return gs_psm_start_block(bp, bw, psm, l, t);
	o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	if (gs_psm[psm].depth)
	{
		const u64 first = (u64)bp +
			(u64)((u32)t >> o.swz.page_shift_y) * (u32)o.bw_pg * GS_BLOCKS_PER_PAGE +
			(u64)((u32)l >> o.swz.page_shift_x) * GS_BLOCKS_PER_PAGE;
		return (u32)first & (2u * GS_MAX_BLOCKS - 1u) & ~(u32)(GS_BLOCKS_PER_PAGE - 1u);
	}
	result = gs_offset_bn_nowrap(&o, l, t) & (2u * GS_MAX_BLOCKS - 1u);
	if ((l & (pgs.x - 1)) == 0 && (t & (pgs.y - 1)) == 0)
		result &= ~(u32)(GS_BLOCKS_PER_PAGE - 1);
	return result;
}

u32 gs_psm_end_block_for_memory(u32 bp, u32 bw, u32 psm, int r, int b, u32 bytes)
{
	gs_offset o;
	u32 result;
	const gs_int2 pgs = gs_psm[psm].pgs;
	if (bytes != 2u * VM_SIZE)
		return gs_psm_end_block(bp, bw, psm, r, b);
	o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	if (gs_psm[psm].depth)
	{
		/* A partial Z page's last pixel need not be its highest block.
		 * Bound the page geometry instead of underestimating that tail. */
		const u64 last = (u64)bp +
			(u64)(((u32)b - 1u) >> o.swz.page_shift_y) * (u32)o.bw_pg * GS_BLOCKS_PER_PAGE +
			(u64)(((u32)r - 1u) >> o.swz.page_shift_x) * GS_BLOCKS_PER_PAGE + GS_BLOCKS_PER_PAGE - 1u;
		return ((u32)last & (2u * GS_MAX_BLOCKS - 1u)) | (GS_BLOCKS_PER_PAGE - 1u);
	}
	result = gs_offset_bn_nowrap(&o, (int)((u32)r - 1u), (int)((u32)b - 1u)) & (2u * GS_MAX_BLOCKS - 1u);
	if ((r & (pgs.x - 1)) == 0 && (b & (pgs.y - 1)) == 0)
		result = ((result + GS_BLOCKS_PER_PAGE - 1) & ~(u32)(GS_BLOCKS_PER_PAGE - 1)) - 1;
	return result;
}

u32 gs_psm_end_block_unwrapped_for_memory(u32 bp, u32 bw, u32 psm, int r, int b, u32 bytes)
{
	u32 result;
	if (bytes != 2u * VM_SIZE)
		return gs_psm_end_block_unwrapped(bp, bw, psm, r, b);
	result = gs_psm_end_block_for_memory(bp, bw, psm, r, b, bytes);
	return result < bp ? result + 2u * GS_MAX_BLOCKS : result;
}
