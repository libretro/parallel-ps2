/* GSTCMoveRemap.c held to the C++ it replaced (reference.cpp) on random
 * moves between random targets: which moves make a remap, what is in it
 * (the table uploaded, the rectangles, the flags) and the list kept, its
 * least recently used dropped when full, over long runs of moves. */
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "reference.h"
#include "GS/Renderers/HW/GSTCMoveRemap.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureFormat.h"
#include "GS/GSUtil.h"

static int s_fails;
static unsigned long long s_rng = 99;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (step %d)\n", what, (int)(i)); } } while (0)

static u64 rows_sum(const void* data, int w, int h, int pitch)
{
	u64 s = 1469598103934665603ull;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w * 4; x++)
			s = (s ^ static_cast<const u8*>(data)[y * pitch + x]) * 1099511628211ull;
	return s;
}

/* --- the reference's device and scratch --- */
static RefTex s_ref_tex[1 << 16];
static unsigned s_ref_made;
u64* g_ref_marks;
static void* s_ref_scratch[3];
RefTex* ref_create(int w, int h)
{
	RefTex* t = &s_ref_tex[s_ref_made++ & 0xffff];
	t->w = w;
	t->h = h;
	t->sum = 0;
	t->recycled = 0;
	return t;
}
void ref_update(RefTex* t, int w, int h, const void* data, int pitch) { t->sum = rows_sum(data, w, h, pitch); }
void ref_recycle(RefTex* t) { t->recycled++; }
void* ref_scratch(int which, size_t bytes)
{
	static const size_t room[3] = {sizeof(MoveRecord) * GS_TC_MOVE_ELEMENTS, sizeof(u32) * GS_TC_MOVE_ELEMENTS * 2, GS_TC_MOVE_ELEMENTS};
	return bytes <= room[which] ? s_ref_scratch[which] : nullptr;
}

/* --- the C's --- */
struct CTex
{
	gs_texture base;
	u64 sum;
	int recycled;
};
static CTex s_c_tex[1 << 16];
static unsigned s_c_made;
static int c_update(gs_texture* t, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	(void)layer;
	reinterpret_cast<CTex*>(t)->sum = rows_sum(data, r->right - r->left, r->bottom - r->top, pitch);
	return 1;
}
static const gs_texture_ops s_c_ops = {nullptr, c_update, nullptr, nullptr, nullptr};
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_texture(gs_device* dev, int w, int h, int mipmap_levels, unsigned format, bool prefer_reuse)
{
	(void)dev; (void)mipmap_levels; (void)format; (void)prefer_reuse;
	CTex* t = &s_c_tex[s_c_made++ & 0xffff];
	memset(t, 0, sizeof(*t));
	t->base.m_ops = &s_c_ops;
	t->base.m_size.x = w;
	t->base.m_size.y = h;
	return &t->base;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	(void)dev;
	reinterpret_cast<CTex*>(t)->recycled++;
}
}

/* --- targets, the same in both --- */
#define TARGETS 8
static gs_tc_target s_ct[TARGETS];
static RefTarget s_rt[TARGETS];
static const u32 s_tpsm[] = {PSMCT32, PSMCT32, PSMZ32, PSMCT24, PSMZ24, PSMCT16};
static const u32 s_mpsm[] = {PSMCT32, PSMZ32, PSMCT24, PSMZ24, PSMCT16, PSMCT16S, PSMZ16, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMT8};

static void make_target(int k)
{
	gs_tc_target& t = s_ct[k];
	RefTarget& r = s_rt[k];
	memset(&t, 0, sizeof(t));
	t.m_TEX0.U64 = 0;
	t.m_base_block = t.m_TEX0.TBP0;
	t.m_block_shift = 14;
	t.m_TEX0.PSM = s_tpsm[rnd(6)];
	t.m_TEX0.TBP0 = (rnd(8) ? rnd(0x200) << 5 : rnd(0x4000)) & 0x3fff;
	t.m_base_block = t.m_TEX0.TBP0;
	t.m_block_shift = 14;
	t.m_TEX0.TBW = rnd(10) ? 1 + rnd(10) : 0;
	t.m_unscaled_size.x = (int)(t.m_TEX0.TBW ? t.m_TEX0.TBW : 1) * 64;
	t.m_unscaled_size.y = 32 * (1 + (int)rnd(16));
	const GSVector4i valid = rnd(3) ? GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y)
		: GSVector4i(0, 0, (int)rnd(t.m_unscaled_size.x + 1), (int)rnd(t.m_unscaled_size.y + 1));
	gs_v4i_storeu(&t.m_valid, gs_v4i_loadu(valid.v));
	t.m_texture = rnd(16) ? reinterpret_cast<GS_TC_TEX*>(&t) : nullptr;
	t.m_scale = rnd(4) ? 1.0f : rnd(2) ? 2.0f : 1.5f;
	t.m_type = gs_psm[t.m_TEX0.PSM].depth ? 1 : 0;
	r.m_TEX0 = t.m_TEX0;r.m_TEX0 = t.m_TEX0;
	r.m_valid = valid;
	r.m_unscaled_size = GSVector2i(t.m_unscaled_size.x, t.m_unscaled_size.y);
	r.m_texture = t.m_texture;
	r.m_scale = t.m_scale;
	r.m_type = t.m_type;
}

static bool same_remap(const gs_tc_move_remap& c, const RefMoves::MoveRemap& r)
{
	return !memcmp(c.dst_rect, r.dst_rect.v, sizeof(c.dst_rect)) && !memcmp(c.src_rect, r.src_rect.v, sizeof(c.src_rect))
		&& !memcmp(c.move, r.move, sizeof(c.move)) && !memcmp(c.src_tex0, r.src_tex0, sizeof(c.src_tex0))
		&& !memcmp(c.dst_tex0, r.dst_tex0, sizeof(c.dst_tex0)) && c.last_use == r.last_use && c.src_type == r.src_type
		&& c.nibbles == r.nibbles && c.entries == r.entries && c.has_old == r.has_old && c.writes_rgb == r.writes_rgb
		&& c.writes_alpha == r.writes_alpha && reinterpret_cast<CTex*>(c.texture)->sum == r.texture->sum;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 20000;
	static gs_tc_move_remaps cm;
	static RefMoves rm;
	int i, built = 0, evicted = 0, old_kept = 0;

	gs_util_init();
	gs_tc_move_scratch_init();
	g_ref_marks = static_cast<u64*>(calloc((1u << 20) * 8u / 64u, sizeof(u64)));
	s_ref_scratch[0] = malloc(sizeof(MoveRecord) * GS_TC_MOVE_ELEMENTS);
	s_ref_scratch[1] = malloc(sizeof(u32) * GS_TC_MOVE_ELEMENTS * 2);
	s_ref_scratch[2] = malloc(GS_TC_MOVE_ELEMENTS);
	gs_array_init(&rm.m_move_remaps, sizeof(RefMoves::MoveRemap));
	gs_array_reserve(&rm.m_move_remaps, RefMoves::MAX_MOVE_REMAPS);
	for (i = 0; i < TARGETS; i++)
		make_target(i);
	for (i = 0; i < 64; i++)
		CHECK(gs_tc_move_nibbles((u32)i) == (unsigned)[&] { RefMove::MoveElementLayout l; return RefMove::GetMoveElementLayout((u32)i, l) ? l.nibbles : 0; }(), "nibbles", i);

	for (i = 0; i < n; i++)
	{
		if (rnd(200) == 0)
			make_target((int)rnd(TARGETS));
		const int a = (int)rnd(TARGETS), b = (int)rnd(TARGETS);
		CHECK(gs_tc_move_word_target(&s_ct[a]) == RefMove::IsWordTarget(&s_rt[a]), "word target", i);

		/* a move between the two targets' buffers, sometimes elsewhere */
		const gs_tc_target& s = s_ct[a];
		const gs_tc_target& d = s_ct[b];
		u32 mv[12];
		mv[0] = rnd(6) ? (s.m_TEX0.TBP0 + (rnd(4) << 5) + (rnd(4) ? 0 : rnd(32))) & 0x3fff : rnd(0x4000);
		mv[1] = rnd(4) ? s.m_TEX0.TBW : 1 + rnd(10);
		mv[2] = s_mpsm[rnd(13)];
		mv[3] = rnd(64);
		mv[4] = rnd(64);
		mv[5] = rnd(6) ? (d.m_TEX0.TBP0 + (rnd(4) << 5) + (rnd(4) ? 0 : rnd(32))) & 0x3fff : rnd(0x4000);
		mv[6] = rnd(4) ? d.m_TEX0.TBW : 1 + rnd(10);
		mv[7] = rnd(3) ? mv[2] : s_mpsm[rnd(13)];
		mv[8] = rnd(64);
		mv[9] = rnd(64);
		mv[10] = 1 + rnd(rnd(8) ? 32 : 160);
		mv[11] = 1 + rnd(rnd(8) ? 32 : 160);
		if (mv[1] == 0) mv[1] = 1;
		if (mv[6] == 0) mv[6] = 1;
		if (rnd(5) == 0)
		{
			/* within one target: the overlap test's business */
			mv[5] = mv[0];
			mv[6] = mv[1];
		}
		if (rnd(3) == 0)
		{
			cm.clock++;
			rm.m_move_remap_clock++;
		}

		/* (built only between word targets, as MoveInTargets asks) */
		if (!gs_tc_move_word_target(&s_ct[a]) || !gs_tc_move_word_target(&s_ct[b]))
			continue;
		const size_t before = cm.count;
		const gs_tc_move_remap* c = gs_tc_move_remap_build(&cm, mv, &s_ct[a], &s_ct[b]);
		const RefMoves::MoveRemap* r = rm.BuildMoveRemap(mv, &s_rt[a], &s_rt[b]);
		CHECK(!c == !r, "a remap made or not", i);
		if (c && r)
		{
			CHECK(same_remap(*c, *r), "the remap", i);
			built++;
			evicted += before == GS_TC_MOVE_REMAPS_MAX;
			old_kept += c->has_old;
		}
		CHECK(cm.count == rm.m_move_remaps.count, "the list's count", i);
		if (i % 64 == 0 || (c && before == GS_TC_MOVE_REMAPS_MAX))
			for (size_t k = 0; k < cm.count && k < rm.m_move_remaps.count; k++)
				CHECK(same_remap(cm.items[k], GS_ARRAY_AT(&rm.m_move_remaps, RefMoves::MoveRemap, k)), "the list", i);
		if (rnd(5000) == 0)
		{
			gs_tc_move_remaps_clear(&cm);
			rm.ClearMoveRemaps();
		}
	}
	/* every texture given back once it left the list, and only then */
	gs_tc_move_remaps_clear(&cm);
	rm.ClearMoveRemaps();
	for (unsigned k = 0; k < s_c_made && k < (1u << 16); k++)
		CHECK(s_c_tex[k].recycled == 1, "every remap texture recycled once", (int)k);
	CHECK(s_c_made == s_ref_made, "as many textures made", 0);
	CHECK(built > n / 20 && evicted > 0 && old_kept > 0, "(the moves reach every outcome)", 0);
	printf("  %d moves: %d remapped, %d evicting, %d keeping old bits\n", n, built, evicted, old_kept);
	gs_tc_move_scratch_free();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
