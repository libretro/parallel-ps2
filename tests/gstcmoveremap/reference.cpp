/* The texture cache's move remaps as GSTextureCache.cpp had them before
 * GSTCMoveRemap.c, kept as the reference the C is held to: the bodies as
 * they were, the device and scratch buffers swapped for the test's. */
#include "reference.h"

namespace RefMove
{

	bool GetMoveElementLayout(u32 psm, MoveElementLayout& l)
	{
		switch (psm)
		{
			case PSMCT32: case PSMZ32:  l.nibbles = 8; l.addr_shift = 0; l.fixed = 0; return true;
			case PSMCT24: case PSMZ24:  l.nibbles = 6; l.addr_shift = 0; l.fixed = 0; return true;
			case PSMCT16: case PSMCT16S:
			case PSMZ16: case PSMZ16S:  l.nibbles = 4; l.addr_shift = 1; l.fixed = -1; return true;
			case PSMT8:                 l.nibbles = 2; l.addr_shift = 2; l.fixed = -1; return true;
			case PSMT4:                 l.nibbles = 1; l.addr_shift = 3; l.fixed = -1; return true;
			case PSMT8H:                l.nibbles = 2; l.addr_shift = 0; l.fixed = 6; return true;
			case PSMT4HL:               l.nibbles = 1; l.addr_shift = 0; l.fixed = 6; return true;
			case PSMT4HH:               l.nibbles = 1; l.addr_shift = 0; l.fixed = 7; return true;
			default:                    return false;
		}
	}

	/* The word and first nibble of pixel (x, y) of a buffer. */
	__fi void MoveElementAt(const MoveElementLayout& l, u32 psm, u32 bp, u32 bw, int x, int y, u32& word, u32& nibble)
	{
		const u32 addr = gs_swizzle_pa(&gs_psm[psm].info, x, y, bp, bw);
		word = (addr >> l.addr_shift) & 0xFFFFFu;
		nibble = (l.fixed >= 0) ? static_cast<u32>(l.fixed) : (addr & ((1u << l.addr_shift) - 1u)) * l.nibbles;
	}

	/* Where each word of a page sits in a 32-bit page: x | y << 6, for the
	 * colour layout and for the depth one. */
	const u16* MovePageInverse(bool depth)
	{
		static u16 s_inverse[2][2048];
		static bool s_built = false;
		if (!s_built)
		{
			for (int layout = 0; layout < 2; layout++)
			{
				const u32 psm = layout ? PSMZ32 : PSMCT32;
				for (int y = 0; y < 32; y++)
					for (int x = 0; x < 64; x++)
						s_inverse[layout][gs_swizzle_pa(&gs_psm[psm].info, x, y, 0, 1) & 2047u] = static_cast<u16>(x | (y << 6));
			}
			s_built = true;
		}
		return s_inverse[depth ? 1 : 0];
	}

	/* A target that holds a word per pixel, laid out from a page boundary. */
	bool IsWordTarget(const RefTarget* t)
	{
		const u32 psm = t->m_TEX0.PSM;
		return (psm == PSMCT32 || psm == PSMCT24 || psm == PSMZ32 || psm == PSMZ24) && t->m_TEX0.TBW > 0 &&
			   (t->m_TEX0.TBP0 & 31u) == 0 && t->m_texture && t->m_scale >= 1.0f && t->m_scale == floorf(t->m_scale);
	}

	/* The target pixel holding a word, false when the target does not. */
	__fi bool TargetPixelOfWord(const RefTarget* t, const u16* inverse, u32 word, int& x, int& y)
	{
		const u32 tbw = t->m_TEX0.TBW;
		const u32 page = ((word >> 11) - (t->m_TEX0.TBP0 >> 5)) & 511u;
		const u32 in = inverse[word & 2047u];
		x = static_cast<int>((page % tbw) * 64 + (in & 63u));
		y = static_cast<int>((page / tbw) * 32 + (in >> 6));
		return x < t->m_unscaled_size.x && y < t->m_unscaled_size.y;
	}
}

using namespace RefMove;

void RefMoves::ClearMoveRemaps()
{
	for (size_t n = 0; n < m_move_remaps.count; n++)
		ref_recycle(GS_ARRAY_AT(&m_move_remaps, MoveRemap, n).texture);
	m_move_remaps.count = 0;
}

RefMoves::MoveRemap* RefMoves::BuildMoveRemap(const u32 move[12], RefTarget* src, RefTarget* dst)
{
	const u32 SBP = move[0], SBW = move[1], SPSM = move[2], DBP = move[5], DBW = move[6], DPSM = move[7];
	const int sx = static_cast<int>(move[3]), sy = static_cast<int>(move[4]);
	const int dx = static_cast<int>(move[8]), dy = static_cast<int>(move[9]);
	const int w = static_cast<int>(move[10]), h = static_cast<int>(move[11]);
	MoveElementLayout sl, dl;
	if (!GetMoveElementLayout(SPSM, sl) || !GetMoveElementLayout(DPSM, dl))
		return nullptr;

	const u16* s_inv = MovePageInverse(gs_psm[src->m_TEX0.PSM].depth != 0);
	const u16* d_inv = MovePageInverse(gs_psm[dst->m_TEX0.PSM].depth != 0);
	const u32 entries = 8u / dl.nibbles;

	MoveRecord* recs = static_cast<MoveRecord*>(ref_scratch(0,
		sizeof(MoveRecord) * static_cast<size_t>(w) * static_cast<size_t>(h)));
	size_t rec_count = 0;
	if (!recs)
		return nullptr;
	GSVector4i drect(INT_MAX, INT_MAX, INT_MIN, INT_MIN), srect(INT_MAX, INT_MAX, INT_MIN, INT_MIN);
	u32 s_lo = 0xFFFFFFFFu, s_hi = 0, d_lo = 0xFFFFFFFFu, d_hi = 0;
	for (int j = 0; j < h; j++)
	{
		for (int i = 0; i < w; i++)
		{
			u32 sw, sn, dw, dn;
			int tsx, tsy, tdx, tdy;
			MoveElementAt(sl, SPSM, SBP, SBW, sx + i, sy + j, sw, sn);
			MoveElementAt(dl, DPSM, DBP, DBW, dx + i, dy + j, dw, dn);
			if (!TargetPixelOfWord(src, s_inv, sw, tsx, tsy) || !TargetPixelOfWord(dst, d_inv, dw, tdx, tdy))
				return nullptr;
			/* The source must hold the element's data, the destination
			 * pixel exist; a slot is a whole element of the destination. */
			if (!src->m_valid.rintersect(GSVector4i(tsx, tsy, tsx + 1, tsy + 1)).eq(GSVector4i(tsx, tsy, tsx + 1, tsy + 1)) ||
				(dn % dl.nibbles) != 0)
				return nullptr;
			MoveRecord r;
			r.dx = static_cast<u16>(tdx);
			r.dy = static_cast<u16>(tdy);
			r.sx = static_cast<u16>(tsx);
			r.sy = static_cast<u16>(tsy);
			r.slot = static_cast<u8>(dn / dl.nibbles);
			r.sn = static_cast<u8>(sn);
			recs[rec_count++] = r;
			drect = drect.runion(GSVector4i(tdx, tdy, tdx + 1, tdy + 1));
			srect = srect.runion(GSVector4i(tsx, tsy, tsx + 1, tsy + 1));
			s_lo = pcsx2_min_u(s_lo, sw); s_hi = pcsx2_max_u(s_hi, sw);
			d_lo = pcsx2_min_u(d_lo, dw); d_hi = pcsx2_max_u(d_hi, dw);
		}
	}
	if (rec_count == 0)
		return nullptr;

	/* The GS moves one pixel after another, and a move whose destination
	 * overwrites nibbles it has yet to read depends on that order; those
	 * stay in local memory. */
	if (s_lo <= d_hi && d_lo <= s_hi)
	{
		if (!g_ref_marks)
			return nullptr;
		u64* const s_marks = g_ref_marks;
		bool overlap = false;
		for (int pass = 0; pass < 3 && !overlap; pass++)
		{
			for (int j = 0; j < h && !overlap; j++)
			{
				for (int i = 0; i < w; i++)
				{
					u32 word, nib;
					if (pass == 1)
						MoveElementAt(sl, SPSM, SBP, SBW, sx + i, sy + j, word, nib);
					else
						MoveElementAt(dl, DPSM, DBP, DBW, dx + i, dy + j, word, nib);
					const u32 count = (pass == 1) ? sl.nibbles : dl.nibbles;
					for (u32 k = 0; k < count; k++)
					{
						const u32 bit = word * 8u + nib + k;
						u64& m = s_marks[bit >> 6];
						const u64 b = 1ull << (bit & 63u);
						if (pass == 0)
							m |= b;
						else if (pass == 2)
							m &= ~b;
						else if (m & b)
							overlap = true;
					}
				}
			}
		}
		if (overlap)
		{
			/* Clear what the marking pass left. */
			for (int j = 0; j < h; j++)
				for (int i = 0; i < w; i++)
				{
					u32 word, nib;
					MoveElementAt(dl, DPSM, DBP, DBW, dx + i, dy + j, word, nib);
					for (u32 k = 0; k < dl.nibbles; k++)
						s_marks[(word * 8u + nib + k) >> 6] &= ~(1ull << ((word * 8u + nib + k) & 63u));
				}
			return nullptr;
		}
	}

	const int rw = drect.width(), rh = drect.height();
	if (srect.width() > 8191 || srect.height() > 8191 || rw * static_cast<int>(entries) > 16384)
		return nullptr;

	const size_t table_count = static_cast<size_t>(rw) * entries * static_cast<size_t>(rh);
	const size_t covered_count = static_cast<size_t>(rw) * static_cast<size_t>(rh);
	u32* table = static_cast<u32*>(ref_scratch(1, table_count * sizeof(u32)));
	u8* covered = static_cast<u8*>(ref_scratch(2, covered_count));
	if (!table || !covered)
		return nullptr;
	memset(table, 0, table_count * sizeof(u32));
	memset(covered, 0, covered_count);
	for (size_t n = 0; n < rec_count; n++)
	{
		const MoveRecord& r = recs[n];
		const int x = r.dx - drect.x, y = r.dy - drect.y;
		table[static_cast<size_t>(y) * rw * entries + static_cast<size_t>(x) * entries + r.slot] =
			0x80000000u | (static_cast<u32>(r.sn) << 26) | (static_cast<u32>(r.sy - srect.y) << 13) | static_cast<u32>(r.sx - srect.x);
		covered[static_cast<size_t>(y) * rw + x] |= static_cast<u8>(((1u << dl.nibbles) - 1u) << (r.slot * dl.nibbles));
	}
	bool has_old = false;
	u8 written = 0;
	for (size_t n = 0; n < covered_count; n++)
	{
		has_old |= (covered[n] != 0xFF);
		written |= covered[n];
	}
	/* Bits the move leaves come from the target, which has to hold them. */
	if (has_old && !dst->m_valid.rintersect(drect).eq(drect))
		return nullptr;

	RefTex* tex = ref_create(rw * static_cast<int>(entries), rh);
	if (!tex)
		return nullptr;
	ref_update(tex, rw * static_cast<int>(entries), rh, table, rw * static_cast<int>(entries) * 4);

	if (m_move_remaps.count >= RefMoves::MAX_MOVE_REMAPS)
	{
		size_t oldest = 0;
		for (size_t n = 1; n < m_move_remaps.count; n++)
			if (GS_ARRAY_AT(&m_move_remaps, MoveRemap, n).last_use < GS_ARRAY_AT(&m_move_remaps, MoveRemap, oldest).last_use)
				oldest = n;
		ref_recycle(GS_ARRAY_AT(&m_move_remaps, MoveRemap, oldest).texture);
		gs_array_erase(&m_move_remaps, oldest);
	}

	MoveRemap* slot = static_cast<MoveRemap*>(gs_array_push(&m_move_remaps));
	if (!slot)
	{
		ref_recycle(tex);
		return nullptr;
	}
	MoveRemap& m = *slot;
	m.texture = tex;
	m.dst_rect = drect;
	m.src_rect = srect;
	memcpy(m.move, move, sizeof(m.move));
	m.src_tex0[0] = src->m_TEX0.TBP0; m.src_tex0[1] = src->m_TEX0.TBW; m.src_tex0[2] = src->m_TEX0.PSM;
	m.dst_tex0[0] = dst->m_TEX0.TBP0; m.dst_tex0[1] = dst->m_TEX0.TBW; m.dst_tex0[2] = dst->m_TEX0.PSM;
	m.last_use = m_move_remap_clock;
	m.src_type = static_cast<u8>(src->m_type);
	m.nibbles = dl.nibbles;
	m.entries = static_cast<u8>(entries);
	m.has_old = has_old;
	m.writes_rgb = (written & 0x3F) != 0;
	m.writes_alpha = (written & 0xC0) != 0;
	return slot;
}
