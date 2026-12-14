/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWTransfer.c against the C++ it replaces (reference.cpp):
 * random EE writes (some past the 2048 border, either way or both),
 * reads (CLUT loads, reads of exactly what was just written, local to
 * local copies onto themselves) and moves (ones the game's fix handles,
 * done ones, ones the cache takes), in every format and width. Both sides
 * see the same transfer from the same state; the transfer direction each
 * leaves and every call made into the texture cache, the game's fix and
 * the state must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCInvalidate.h"
#include "GS/Renderers/HW/GSTCMove.h"

void ref_invalidate_video_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* b, const int rc[4]);
void ref_invalidate_local_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* b, const int rc[4], bool clut);
void ref_move(gs_renderer_hw* r);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
int gs_state_n;
static void RETRO_CALLCONV hwt_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwt_log;

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }

static gs_renderer_hw* s_side[2];
static int s_cur;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static const int s_inv_env_tag = 1, s_move_env_tag = 2;

/* The case's answers, the same for both sides */
static bool s_mv, s_move, s_move_in;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hh_rect(const int r[4])
{
	hh((u32)r[0]);
	hh((u32)r[1]);
	hh((u32)r[2]);
	hh((u32)r[3]);
}

const gs_tc_invalidate_env* gs_tc_invalidate_env_of(gs_tc* tc)
{
	hh(tc == &s_tc ? 1u : 2u);
	return (const gs_tc_invalidate_env*)(const void*)&s_inv_env_tag;
}
const gs_tc_move_env* gs_tc_move_env_of(gs_tc* tc)
{
	hh(tc == &s_tc ? 3u : 4u);
	return (const gs_tc_move_env*)(const void*)&s_move_env_tag;
}
void gs_tc_invalidate_write(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int rect[4], bool target,
	const gs_tc_target* keep, u32 fbmsk)
{
	hh(5u);
	hh((const void*)e == (const void*)&s_inv_env_tag);
	hh(bp);
	hh(bw);
	hh(psm);
	hh_rect(rect);
	hh(target);
	hh(keep ? 6u : 0u);
	hh(fbmsk);
}
void gs_tc_flush_parked_rect(gs_tc* tc, u32 bp, u32 bw, u32 psm, const int r[4])
{
	hh(7u);
	hh(tc == &s_tc);
	hh(bp);
	hh(bw);
	hh(psm);
	hh_rect(r);
}
void gs_tc_sync_local_mem(gs_tc* tc, u32 bp, u32 bw, u32 psm, const int r[4], bool full_flush)
{
	hh(8u);
	hh(tc == &s_tc);
	hh(bp);
	hh(bw);
	hh(psm);
	hh_rect(r);
	hh(full_flush);
}
static void hh_move(const gs_tc_move_env* e, u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx,
	int dy, int w, int h)
{
	hh((const void*)e == (const void*)&s_move_env_tag);
	hh(SBP);
	hh(SBW);
	hh(SPSM);
	hh((u32)sx);
	hh((u32)sy);
	hh(DBP);
	hh(DBW);
	hh(DPSM);
	hh((u32)dx);
	hh((u32)dy);
	hh((u32)w);
	hh((u32)h);
}
bool gs_tc_move(const gs_tc_move_env* e, u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx,
	int dy, int w, int h)
{
	hh(9u);
	hh_move(e, SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	return s_move;
}
bool gs_tc_move_in_targets(const gs_tc_move_env* e, u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW,
	u32 DPSM, int dx, int dy, int w, int h)
{
	hh(10u);
	hh_move(e, SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	return s_move_in;
}
void gs_state_move_base(struct gs_state* s)
{
	hh(11u);
	hh(s == &s_side[s_cur]->gs);
}
static bool hwt_mv(struct gs_renderer_hw* r)
{
	hh(12u);
	hh(r == s_side[s_cur]);
	return s_mv;
}

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32,
	PSMZ24, PSMZ16, PSMZ16S};
#define HWT_NPSM (sizeof(s_psms) / sizeof(s_psms[0]))

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 200000;
	u32 seed, i, fails = 0, calls = 0, split = 0, matched = 0, recursive = 0, taken = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	for (k = 0; k < 2; k++)
	{
		s_side[k] = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
		memset((void*)s_side[k], 0, sizeof(gs_renderer_hw));
		gs_array_init(&s_side[k]->gs.m_draw_transfers, sizeof(gs_upload_queue));
		gs_array_reserve(&s_side[k]->gs.m_draw_transfers, 16);
	}

	for (seed = 1; seed <= n; seed++)
	{
		const u32 op = rnd_n(3);
		const bool clut = rnd_n(4) == 0;
		const bool use_mv = rnd_n(2) != 0;
		GIFRegBITBLTBUF b;
		GIFRegTRXDIR dir;
		GIFRegTRXPOS pos;
		GIFRegTRXREG reg;
		gs_upload_queue q[8];
		int rc[4];
		u32 nq;
		struct
		{
			u32 xdir;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the transfer: buffers of any format and width, the same one or
		 * not; a rect that may pass 2048 */
		memset(&b, 0, sizeof(b));
		b.SBP = rnd_n(0x4000);
		b.SBW = rnd_n(64);
		b.SPSM = s_psms[rnd_n(HWT_NPSM)];
		b.DBP = rnd_n(4) ? rnd_n(0x4000) : b.SBP;
		b.DBW = rnd_n(64);
		b.DPSM = s_psms[rnd_n(HWT_NPSM)];
		rc[0] = (int)rnd_n(2048);
		rc[1] = (int)rnd_n(2048);
		rc[2] = rc[0] + 1 + (int)rnd_n(rnd_n(4) ? 256 : 2048);
		rc[3] = rc[1] + 1 + (int)rnd_n(rnd_n(4) ? 256 : 2048);
		memset(&dir, 0, sizeof(dir));
		dir.XDIR = rnd_n(4);
		memset(&pos, 0, sizeof(pos));
		pos.SSAX = rnd_n(2048);
		pos.SSAY = rnd_n(2048);
		pos.DSAX = rnd_n(2048);
		pos.DSAY = rnd_n(2048);
		memset(&reg, 0, sizeof(reg));
		reg.RRW = rnd_n(4096);
		reg.RRH = rnd_n(4096);

		/* the draws' transfers: now and then exactly what is read */
		gs_state_n = 100 + (int)rnd_n(4);
		nq = rnd_n(9);
		memset(q, 0, sizeof(q));
		for (i = 0; i < nq; i++)
		{
			gs_recti* const qr = (gs_recti*)(void*)&q[i].rect;
			const bool exact = rnd_n(3) == 0;
			q[i].draw = exact || rnd_n(2) ? gs_state_n : gs_state_n - 1;
			q[i].blit.DBP = exact || rnd_n(2) ? b.SBP : rnd_n(0x4000);
			q[i].blit.DPSM = exact || rnd_n(2) ? b.SPSM : s_psms[rnd_n(HWT_NPSM)];
			qr->x = rc[0];
			qr->y = rc[1];
			qr->z = rc[2];
			qr->w = rc[3];
			if (!exact && rnd_n(2))
				(&qr->x)[rnd_n(4)] ^= 1 + (int)rnd_n(4);
		}
		s_mv = rnd_n(2) != 0;
		s_move = rnd_n(3) == 0;
		s_move_in = rnd_n(3) == 0;

		for (k = 0; k < 2; k++)
		{
			gs_renderer_hw* const r = s_side[k];
			r->gs.m_env.BITBLTBUF = b;
			r->gs.m_env.TRXDIR = dir;
			r->gs.m_env.TRXPOS = pos;
			r->gs.m_env.TRXREG = reg;
			r->gs.m_draw_transfers.count = 0;
			for (i = 0; i < nq; i++)
				*(gs_upload_queue*)gs_array_push(&r->gs.m_draw_transfers) = q[i];
			r->hw.m_mv = use_mv ? hwt_mv : NULL;

			s_cur = k;
			s_calls = 0;
			switch (op)
			{
				case 0:
					if (k == 0)
						gs_hw_invalidate_video_mem(r, &b, rc);
					else
						ref_invalidate_video_mem(r, &b, rc);
					break;
				case 1:
					if (k == 0)
						gs_hw_invalidate_local_mem(r, &b, rc, clut);
					else
						ref_invalidate_local_mem(r, &b, rc, clut);
					break;
				default:
					if (k == 0)
						gs_hw_move(r);
					else
						ref_move(r);
					break;
			}
			out[k].xdir  = r->gs.m_env.TRXDIR.XDIR;
			out[k].calls = s_calls;
		}
		calls++;
		split     += op == 0 && (rc[2] > 2048 || rc[3] > 2048);
		recursive += op == 1 && !clut && b.SBP == b.DBP && dir.XDIR == 2;
		for (i = 0; i < nq; i++)
		{
			const gs_recti* const qr = (const gs_recti*)(const void*)&q[i].rect;
			if (op == 1 && !clut && q[i].draw == gs_state_n && q[i].blit.DBP == b.SBP && q[i].blit.DPSM == b.SPSM
				&& qr->x == rc[0] && qr->y == rc[1] && qr->z == rc[2] && qr->w == rc[3])
			{
				matched++;
				break;
			}
		}
		taken += op == 2 && out[0].xdir == 3 && dir.XDIR != 3;
		if ((out[0].xdir != out[1].xdir || out[0].calls != out[1].calls) && fails++ < 12)
			printf("FAIL seed %u op %u\n", seed, op);
	}
	for (k = 0; k < 2; k++)
	{
		gs_array_free(&s_side[k]->gs.m_draw_transfers);
		memalign_free(s_side[k]);
	}
	printf("%s: gshwtransfer, %u transfers (%u split at 2048, %u reads of a fresh write, %u copies onto themselves, %u moves "
		   "the cache took), %u differ\n",
		fails ? "FAIL" : "PASS", calls, split, matched, recursive, taken, fails);
	return fails != 0;
}
