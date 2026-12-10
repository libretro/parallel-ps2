/* GSTCMove.c held to the C++ it replaced (reference.cpp): random moves
 * between random targets - copies between them (in a texture of their
 * own when they overlap), runs of strips, page moves, Final Fantasy
 * XII's shuffles and moves between formats remapped, with the device and
 * the cache's lookups now and then failing - in two worlds with a device
 * each, the C in one and the C++ in the other. Every answer, everything
 * each did to its device (textures made, copies, stretches, remaps
 * uploaded, texel moves) and to the cache (targets brought up to date,
 * looked up, sources dropped, shuffles drawn), and the targets, lists,
 * heights, remaps, strip state and memory count left are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCMove.h"
#include <libretro.h>

GSDevice* g_ref_device;
bool g_ref_directx;

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

static int s_fails;
static unsigned long long s_rng = 91;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 8  /* targets made at the start */
#define NS 8  /* and room for those the moves make */
#define NX 512
struct World;
struct Tex
{
	gs_texture base;
	World* w;
	int id;
};
struct World
{
	alignas(32) unsigned char dev[sizeof(GSDevice)];
	gs_device_ops ops;
	gs_texture_ops tops;
	Tex tex[NX];
	int made;
	std::vector<long long> log;
	RefTarget t[NT + NS];
	int next_target;
	u64 mem;
	FastList<gs_tc_target_height> heights_c; /* (the C world's; the C++ one's are its cache's) */
};
static World s_w[2];
static RefTC s_ref;
static FastList<RefTarget*> s_clists[2];
static gs_flat_map_t s_coffsets;
static gs_tc_move_remaps s_cremaps;
static gs_tc_move_state s_cstate;
static gs_tc_move_env s_env;
static bool s_fail_create, s_fail_target;
static int s_found; /* the lookup finds this target, -1 none */

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static int id_of(const void* t) { return t ? reinterpret_cast<const Tex*>(t)->id : -1; }
static long long fbits(float f)
{
	u32 b;
	memcpy(&b, &f, 4);
	return b;
}
static void logw(World* w, long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0, long long f = 0, long long g = 0)
{
	const long long v[7] = {a, b, c, d, e, f, g};
	w->log.insert(w->log.end(), v, v + 7);
}
static void tex_free(gs_texture* t) { logw(reinterpret_cast<Tex*>(t)->w, 8, id_of(t)); }
static int tex_update(gs_texture* t, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	unsigned long long sum = 1469598103934665603ull;
	for (int y = 0; y < r->bottom - r->top; y++)
	{
		const u8* p = static_cast<const u8*>(data) + (size_t)y * pitch;
		for (int x = 0; x < (r->right - r->left) * 4; x++)
			sum = (sum ^ p[x]) * 1099511628211ull;
	}
	logw(reinterpret_cast<Tex*>(t)->w, 7, id_of(t), r->left * 100000ll + r->top, r->right * 100000ll + r->bottom, (long long)(sum >> 1), layer);
	return 1;
}
static Tex* make_tex(World* w, int x, int y, unsigned format, int type)
{
	Tex* t = &w->tex[w->made % NX];
	memset(t, 0, sizeof(*t));
	t->w = w;
	t->id = w->made++;
	t->base.m_ops = &w->tops;
	t->base.m_size.x = x;
	t->base.m_size.y = y;
	t->base.m_format = static_cast<decltype(t->base.m_format)>(format);
	t->base.m_type = static_cast<decltype(t->base.m_type)>(type);
	return t;
}
static gs_texture* create(gs_device* dev, int w, int h, unsigned format, bool clear, int type)
{
	World* const wd = world_of(dev);
	logw(wd, 1, w, h, format, type, clear);
	return s_fail_create ? nullptr : &make_tex(wd, w, h, format, type)->base;
}
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return create(dev, w, h, format, clear, GS_TEXTYPE_RENDER_TARGET);
}
gs_texture* gs_device_create_depth_stencil(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return create(dev, w, h, format, clear, GS_TEXTYPE_DEPTH_STENCIL);
}
gs_texture* gs_device_create_texture(gs_device* dev, int w, int h, int levels, unsigned format, bool prefer_reuse)
{
	(void)prefer_reuse;
	logw(world_of(dev), 9, w, h, levels, format);
	return &make_tex(world_of(dev), w, h, format, GS_TEXTYPE_TEXTURE)->base;
}
void gs_device_recycle(gs_device* dev, gs_texture* t) { logw(world_of(dev), 2, id_of(t)); }
/* (the local memory's transfers, which these do not reach) */
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory*, const gs_offset*, const int*, u8*, int, const GIFRegTEXA*) {}
/* the cache's, which these do not reach */
void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t) { (void)t; }
}
static void op_copy(gs_device* d, gs_texture* s, gs_texture* t, const gs_recti* r, u32 x, u32 y)
{
	logw(world_of(d), 3, id_of(s), id_of(t), r->x * 100000ll + r->y, r->z * 100000ll + r->w, x * 100000ll + y);
}
static void op_stretch(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, int shader, bool linear)
{
	logw(world_of(d), 4, id_of(s), id_of(t), fbits(sr->x) << 32 | fbits(sr->y), fbits(sr->z) << 32 | fbits(sr->w),
		fbits(dr->x) << 32 | fbits(dr->y), (fbits(dr->z) << 32 | fbits(dr->w)) ^ (shader * 7 + linear));
}
static void op_stretch_mask(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, bool r, bool g, bool b, bool a, int shader)
{
	logw(world_of(d), 5, id_of(s), id_of(t), fbits(sr->x) << 32 | fbits(sr->y), fbits(sr->z) << 32 | fbits(sr->w),
		fbits(dr->x) << 32 | fbits(dr->y), (fbits(dr->z) << 32 | fbits(dr->w)) ^ (shader * 64 + (r | g << 1 | b << 2 | a << 3)));
}
static void op_move_texels(gs_device* d, gs_texture* s, gs_texture* t, const gs_rectf* dr, const MoveTexelsConstants* cb)
{
	logw(world_of(d), 6, id_of(s), id_of(t), fbits(dr->x) << 32 | fbits(dr->y), fbits(dr->z) << 32 | fbits(dr->w),
		(long long)cb->dst_origin << 32 | cb->old_base, ((long long)cb->src_base << 32 | cb->remap_base) ^ ((long long)cb->flags << 7));
}

/* --- the cache around the moves, in each world --- */
static RefTarget* spare(int wi, GIFRegTEX0 TEX0, const int size[2], float scale, int type)
{
	World* const w = &s_w[wi];
	if (w->next_target >= NT + NS)
		return nullptr;
	RefTarget* const t = &w->t[w->next_target];
	const gs_dirty_rect_list keep = t->m_dirty;
	memset(static_cast<gs_tc_target*>(t), 0, sizeof(gs_tc_target));
	memcpy(static_cast<gs_dirty_rect_list*>(&t->m_dirty), &keep, sizeof(keep));
	t->m_dirty.clear();
	t->id = w->next_target++;
	t->m_TEX0 = TEX0;
	t->m_base_block = t->m_TEX0.TBP0;
	t->m_block_shift = 14;
	t->m_type = type;
	t->m_scale = scale;
	t->m_unscaled_size.x = size[0];
	t->m_unscaled_size.y = size[1];
	t->m_end_block = gs_psm_end_block(TEX0.TBP0, TEX0.TBW, TEX0.PSM, size[0], size[1]);
	t->m_valid = GSVector4i::zero();
	t->m_drawn_since_read = GSVector4i::zero();
	t->m_texture = reinterpret_cast<GS_TC_TEX*>(&make_tex(w, (int)(size[0] * scale), (int)(size[1] * scale),
		type ? GS_TEX_DEPTH_STENCIL : GS_TEX_COLOR, type ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET)->base);
	return t;
}
static void c_update(void*, gs_tc_target* t) { logw(&s_w[0], 30, static_cast<RefTarget*>(t)->id); }
static void c_update_if(void*, gs_tc_target* t, const int rc[4]) { logw(&s_w[0], 31, static_cast<RefTarget*>(t)->id, rc[0], rc[1], rc[2], rc[3]); }
static gs_tc_target* c_target_for(void*, GIFRegTEX0 TEX0, const int size[2], float scale, int type, const gs_tc_target* keep)
{
	logw(&s_w[0], 20, (long long)TEX0.U64, size[0], size[1], fbits(scale), type * 100 + (keep ? static_cast<const RefTarget*>(keep)->id : -1));
	if (s_fail_target)
		return nullptr;
	if (s_found >= 0)
		return &s_w[0].t[s_found];
	RefTarget* const t = spare(0, TEX0, size, scale, type);
	if (t)
		s_clists[type].InsertFront(t);
	return t;
}
static void c_invalidate(void*, u32 bp, u32 bw, u32 psm, const int r[4]) { logw(&s_w[0], 40, bp, bw, psm, r[0] * 100000ll + r[1], r[2] * 100000ll + r[3]); }
static void c_shuffle(void*, gs_tc_target* t, const int b[4], bool read_ba, bool write_rg)
{
	logw(&s_w[0], 50, static_cast<RefTarget*>(t)->id, b[0] * 100000ll + b[1], b[2] * 100000ll + b[3], read_ba, write_rg);
}
void RefTarget::Update() { logw(&s_w[1], 30, id); }
void RefTarget::UpdateIfDirtyIntersects(const GSVector4i& rc) { logw(&s_w[1], 31, id, rc.x, rc.y, rc.z, rc.w); }
RefTarget* RefTC::LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, const RefTarget* keep)
{
	const int sz[2] = {size.x, size.y};
	logw(&s_w[1], 20, (long long)TEX0.U64, size.x, size.y, fbits(scale), type * 100 + (keep ? keep->id : -1));
	if (s_fail_target)
		return nullptr;
	if (s_found >= 0)
		return &s_w[1].t[s_found];
	RefTarget* const t = spare(1, TEX0, sz, scale, type);
	if (t)
		m_dst[type].InsertFront(t);
	return t;
}
/* (the lookup made it, or none could be had) */
RefTarget* RefTC::CreateTarget(GIFRegTEX0, const GSVector2i&, const GSVector2i&, float, int) { return nullptr; }
void RefInvalidate(u32 bp, u32 bw, u32 psm, const GSVector4i& r) { logw(&s_w[1], 40, bp, bw, psm, r.x * 100000ll + r.y, r.z * 100000ll + r.w); }
void RefShuffleDraw(RefTarget* t, const GSVector4i& b, bool read_ba, bool write_rg)
{
	logw(&s_w[1], 50, t->id, b.x * 100000ll + b.y, b.z * 100000ll + b.w, read_ba, write_rg);
}
RefWorldScope::RefWorldScope() : save(g_gs_device_c)
{
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[1].dev);
	gs_tc_relayout_bind(&s_w[1].mem, s_ref.m_target_heights.C());
}
RefWorldScope::~RefWorldScope()
{
	g_gs_device_c = save;
	gs_tc_relayout_bind(&s_w[0].mem, s_w[0].heights_c.C());
}

/* --- the targets, the same in both worlds --- */
static const u32 s_tpsms[] = {PSMCT32, PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ24, PSMZ16};
static const float s_scales[] = {1.0f, 2.0f, 1.0f, 1.5f};

static void make_world()
{
	unsigned seed[NT][16];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 16; j++)
			seed[k][j] = rnd(1u << 30);
	const u32 base = rnd(64) << 5;
	const float scale = s_scales[rnd(4)];
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
		lists[0].clear();
		lists[1].clear();
		w->made = 0;
		w->next_target = NT;
		w->mem = 0;
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const u32 psm = s_tpsms[s[0] % 8];
			const int type = psm >= PSMZ32 ? 1 : 0;
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.id = k;
			t.m_type = type;
			t.m_TEX0.PSM = psm;
			/* (mostly a page apart, now and then off a page) */
			t.m_TEX0.TBP0 = (base + (s[1] % 20) * 32 + (s[1] % 11 == 0 ? 8 : 0)) & 0x3fff;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.TBW = s[2] % 4 ? 1 + s[2] % 10 : 1;
			/* (now and then at another's base, in its format, another width) */
			if (k && s[12] % 6 == 0)
			{
				t.m_TEX0.TBP0 = w->t[k - 1].m_TEX0.TBP0;
				t.m_base_block = t.m_TEX0.TBP0;
				t.m_block_shift = 14;
				t.m_TEX0.PSM = w->t[k - 1].m_TEX0.PSM;
				t.m_type = w->t[k - 1].m_type;
				t.m_TEX0.TBW = w->t[k - 1].m_TEX0.TBW % 10 + 1;
			}
			/* (mostly one scale: a copy needs both alike) */
			t.m_scale = s[3] % 6 ? scale : s_scales[s[3] % 4];
			t.m_unscaled_size.x = 64 * (1 + (int)(s[4] % 10));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[5] % 14));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, psm, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = s[6] % 3 ? GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y)
			                     : GSVector4i((int)(s[7] % 64), (int)(s[7] >> 8) % 64, (int)(s[8] % 600), (int)(s[8] >> 10) % 400);
			if (s[12] % 8 == 1)
				t.m_valid = GSVector4i::zero();
			t.m_drawn_since_read = t.m_valid;
			t.m_alpha_max = (int)(s[9] % 256);
			t.m_alpha_min = (int)(s[9] >> 8) % 128;
			t.m_alpha_range = s[10] & 1;
			t.m_valid_alpha_low = s[10] & 2;
			t.m_valid_alpha_high = s[10] & 4;
			t.m_valid_rgb = s[10] & 8;
			t.m_rt_alpha_scale = s[10] % 7 == 0;
			t.m_half_pixel_shift = s[10] & 16;
			Tex* const tx = make_tex(w, (int)(t.m_unscaled_size.x * t.m_scale), (int)(t.m_unscaled_size.y * t.m_scale),
				t.m_type ? GS_TEX_DEPTH_STENCIL : GS_TEX_COLOR, t.m_type ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET);
			tx->base.m_state = static_cast<decltype(tx->base.m_state)>(s[11] % 3);
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&tx->base);
			lists[t.m_type].InsertFront(&t);
		}
		w->log.clear();
	}
	/* heights and remaps from before gone, the strip state too */
	s_w[0].heights_c.clear();
	s_ref.m_target_heights.clear();
	gs_flat_map_clear(&s_coffsets);
	gs_flat_map_clear(&s_ref.m_surface_offset_cache);
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	gs_tc_move_remaps_clear(&s_cremaps);
	{
		RefWorldScope sc;
		gs_tc_move_remaps_clear(&s_ref.m_move_remaps);
	}
	gs_tc_move_state_reset(&s_cstate);
	s_ref.m_expected_src_bp = s_ref.m_remembered_src_bp = s_ref.m_expected_dst_bp = s_ref.m_remembered_dst_bp = -1;
	/* (some heights known) */
	for (int k = rnd(4); k > 0; k--)
	{
		const u32 bp = (base + rnd(40) * 32) & 0x3fff, bw = 1 + rnd(10), psm = s_tpsms[rnd(8)];
		const int mw = (int)(64 * (1 + rnd(8))), mh = (int)(32 * (1 + rnd(10)));
		int sz[2];
		gs_tc_target_size(s_w[0].heights_c.C(), bp, bw, psm, mw, mh, true, sz);
		gs_tc_target_size(s_ref.m_target_heights.C(), bp, bw, psm, mw, mh, true, sz);
		/* (some older than a move takes) */
		for (int j = rnd(3) ? 0 : 6 + (int)rnd(10); j > 0; j--)
		{
			gs_tc_target_heights_age(s_w[0].heights_c.C(), 1000);
			gs_tc_target_heights_age(s_ref.m_target_heights.C(), 1000);
		}
	}
	s_w[0].log.clear();
	s_w[1].log.clear();
}

/* --- what is compared --- */
static void sig(std::vector<long long>& v, const RefTarget& t)
{
	const long long a[] = {t.id, id_of(t.m_texture), (long long)t.m_TEX0.U64, t.m_unscaled_size.x, t.m_unscaled_size.y, fbits(t.m_scale),
		t.m_end_block, t.m_type, t.m_alpha_max, t.m_alpha_min, t.m_alpha_range, t.m_valid_alpha_low, t.m_valid_alpha_high, t.m_valid_rgb,
		t.m_rt_alpha_scale, t.m_half_pixel_shift, t.m_valid.x, t.m_valid.y, t.m_valid.z, t.m_valid.w,
		t.m_drawn_since_read.x, t.m_drawn_since_read.y, t.m_drawn_since_read.z, t.m_drawn_since_read.w, (long long)t.m_dirty.count};
	v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
	for (size_t n = 0; n < t.m_dirty.count; n++)
	{
		const gs_dirty_rect& d = t.m_dirty.items[n];
		const long long b[] = {d.r.x, d.r.y, d.r.z, d.r.w, d.psm, d.bw, d.rgba._u32};
		v.insert(v.end(), b, b + 7);
	}
	const gs_texture* const x = reinterpret_cast<const gs_texture*>(t.m_texture);
	if (x)
	{
		v.push_back(x->m_size.x * 100000ll + x->m_size.y);
		v.push_back((long long)x->m_state);
	}
}
static void state(std::vector<long long>& v, int wi)
{
	World* const w = &s_w[wi];
	FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
	const gs_tc_move_remaps* const m = wi ? &s_ref.m_move_remaps : &s_cremaps;
	gs_fast_list* const heights = wi ? s_ref.m_target_heights.C() : w->heights_c.C();
	v.clear();
	for (int k = 0; k < w->next_target; k++)
		sig(v, w->t[k]);
	for (int type = 0; type < 2; type++)
	{
		v.push_back(-1);
		for (RefTarget* t : lists[type])
			v.push_back(t->id);
	}
	for (u16 i = gs_fast_list_first(heights); i; i = gs_fast_list_next(heights, i))
	{
		const gs_tc_target_height* const h = static_cast<const gs_tc_target_height*>(gs_fast_list_data(heights, i));
		long long b[(sizeof(*h) + 7) / 8];
		memset(b, 0, sizeof(b));
		memcpy(b, h, sizeof(*h));
		v.insert(v.end(), b, b + sizeof(b) / 8);
	}
	v.push_back((long long)m->count);
	v.push_back(m->clock);
	for (size_t n = 0; n < m->count; n++)
	{
		const gs_tc_move_remap& r = m->items[n];
		v.insert(v.end(), r.dst_rect, r.dst_rect + 4);
		v.insert(v.end(), r.src_rect, r.src_rect + 4);
		v.insert(v.end(), r.move, r.move + 12);
		v.push_back(id_of(r.texture));
		v.push_back(r.last_use);
		v.push_back(r.src_type * 1000000ll + r.nibbles * 10000 + r.entries * 100 + r.has_old * 4 + r.writes_rgb * 2 + r.writes_alpha);
	}
	if (wi)
	{
		v.push_back(s_ref.m_expected_src_bp);
		v.push_back(s_ref.m_remembered_src_bp);
		v.push_back(s_ref.m_expected_dst_bp);
		v.push_back(s_ref.m_remembered_dst_bp);
	}
	else
	{
		v.push_back(s_cstate.expected_src_bp);
		v.push_back(s_cstate.remembered_src_bp);
		v.push_back(s_cstate.expected_dst_bp);
		v.push_back(s_cstate.remembered_dst_bp);
	}
	v.push_back((long long)w->mem);
}

static const u32 s_mpsms[] = {PSMCT32, PSMCT32, PSMCT16, PSMCT24, PSMZ32, PSMT8H, PSMT8, PSMT4HH, PSMT4HL, PSMT4, PSMZ16};
static const int s_sizes[] = {8, 16, 32, 64, 128, 64, 32};

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 20000;
	int i, hits[12] = {0};
	std::vector<long long> a, b;

	gs_util_init();
	gs_tc_move_scratch_init();
	gs_tc_target_ops_init(); /* (the page copies' rects) */
	gs_tc_surface_offset_cache_init(&s_coffsets);
	gs_tc_surface_offset_cache_init(&s_ref.m_surface_offset_cache);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.copy_rect = op_copy;
		w->ops.stretch_rect = op_stretch;
		w->ops.stretch_rect_mask = op_stretch_mask;
		w->tops.free = tex_free;
		w->tops.update = tex_update;
		reinterpret_cast<gs_device*>(w->dev)->m_ops = &w->ops;
	}
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	gs_tc_relayout_bind(&s_w[0].mem, s_w[0].heights_c.C());
	s_env.ctx = nullptr;
	s_env.lists[0] = s_clists[0].C();
	s_env.lists[1] = s_clists[1].C();
	s_env.heights = s_w[0].heights_c.C();
	s_env.offsets = &s_coffsets;
	s_env.remaps = &s_cremaps;
	s_env.state = &s_cstate;
	s_env.update = c_update;
	s_env.update_if_dirty = c_update_if;
	s_env.target_for = c_target_for;
	s_env.invalidate = c_invalidate;
	s_env.shuffle_draw = c_shuffle;

	u32 last[12] = {0};
	bool have_last = false, last_remapped = false;
	for (i = 0; i < n; i++)
	{
		if (i % 24 == 0)
		{
			make_world();
			have_last = false;
		}
		s_w[0].log.clear();
		s_w[1].log.clear();
		g_ref_directx = s_env.no_partial_copy = rnd(5) == 0;
		s_fail_create = rnd(25) == 0;
		s_fail_target = rnd(6) == 0;
		s_found = rnd(4) ? -1 : (int)rnd(s_w[0].next_target);
		for (int wi = 0; wi < 2; wi++)
			s_w[wi].ops.move_texels = rnd(12) ? op_move_texels : nullptr;
		if (s_w[0].ops.move_texels != s_w[1].ops.move_texels)
			s_w[1].ops.move_texels = s_w[0].ops.move_texels;

		/* a move between targets mostly */
		/* (a page move's between buffers a page wide) */
		int si = (int)rnd(s_w[0].next_target), di = (int)rnd(s_w[0].next_target);
		const unsigned shape = rnd(10);
		if (shape < 2)
			for (int k = 0; k < s_w[0].next_target; k++)
				if (s_w[0].t[(si + k) % s_w[0].next_target].m_TEX0.TBW == 1)
				{
					si = (si + k) % s_w[0].next_target;
					if (rnd(2))
						di = si;
					break;
				}
		const RefTarget& S = s_w[0].t[si];
		const RefTarget& D = s_w[0].t[di];
		u32 SBP, SBW, SPSM, DBP, DBW, DPSM;
		int sx, sy, dx, dy, w, h;
		SPSM = rnd(3) ? S.m_TEX0.PSM : s_mpsms[rnd(11)];
		DPSM = rnd(4) ? SPSM : s_mpsms[rnd(11)];
		SBP = S.m_TEX0.TBP0 + (rnd(5) ? 0 : 32 * rnd(4));
		SBW = rnd(5) ? S.m_TEX0.TBW : 1 + rnd(10);
		DBP = rnd(6) == 0 ? SBP : rnd(8) == 0 ? (S.m_TEX0.TBP0 + 32 * (1 + rnd(60))) & 0x3fff : D.m_TEX0.TBP0;
		DBW = rnd(5) ? (DBP == SBP ? SBW : D.m_TEX0.TBW) : 1 + rnd(10);
		w = s_sizes[rnd(7)];
		h = s_sizes[rnd(7)];
		sx = (int)rnd(8) * 8;
		sy = (int)rnd(8) * 8;
		dx = rnd(3) ? (int)rnd(8) * 8 : 0;
		dy = rnd(3) ? (int)rnd(8) * 8 : 0;
		if (rnd(8) == 0)
			dy += (int)rnd(8); /* (off a block: the height grows by blocks) */
		if (rnd(20) == 0)
			dy = 1100 + (int)rnd(200); /* (past the tallest a frame is) */
		if (rnd(16) == 0)
			DBP = (DBP + 8) & 0x3fff;
		if (shape < 2)
		{
			/* a page move: one page wide buffers, whole pages */
			const gs_int2 pg = gs_psm[SPSM].pgs;
			SBW = DBW = 1;
			DPSM = SPSM;
			w = pg.x;
			h = pg.y * (1 + (int)rnd(3));
			sx = pg.x * (int)rnd(2);
			dx = pg.x * (int)rnd(2);
			sy = pg.y * (int)rnd(3);
			dy = pg.y * (int)rnd(3);
			if (rnd(2))
				DBP += 32 * (1 + rnd(2));
		}
		else if (shape < 3)
		{
			/* Final Fantasy XII's: 16-bit, 8 pixels apart in one buffer */
			SPSM = DPSM = PSMCT16;
			DBP = SBP;
			DBW = SBW;
			dx = sx + (rnd(2) ? 8 : -8);
			if (dx < 0)
			{
				sx += 8;
				dx += 8;
			}
			dy = sy;
		}
		else if (shape < 4 && have_last && s_cstate.expected_src_bp >= 0)
		{
			/* the next strip of a run */
			SBP = (u32)s_cstate.expected_src_bp;
			DBP = (u32)s_cstate.expected_dst_bp;
			SBW = last[1];
			SPSM = last[2];
			DBW = last[6];
			DPSM = last[7];
			w = (int)last[10];
			h = (int)last[11];
			sx = (int)last[3];
			sy = (int)last[4];
			dx = (int)last[8];
			dy = (int)last[9];
			hits[10]++;
		}
		else if (shape < 5)
		{
			/* a strip of pages */
			const gs_int2 pg = gs_psm[SPSM].pgs;
			DPSM = SPSM;
			if (rnd(2))
			{
				w = pg.x;
				h = pg.y * (1 + (int)rnd(2));
			}
			else
			{
				h = pg.y;
				w = pg.x * (1 + (int)rnd(2));
			}
			sx = pg.x * (int)rnd(2);
			sy = pg.y * (int)rnd(2);
		}
		const bool again = last_remapped && rnd(3) != 0;
		if ((shape == 9 && have_last && rnd(2)) || again)
		{
			/* the last move again, the same or a row taller or none: its
			 * remap kept, or not one */
			SBP = last[0]; SBW = last[1]; SPSM = last[2]; sx = (int)last[3]; sy = (int)last[4];
			DBP = last[5]; DBW = last[6]; DPSM = last[7]; dx = (int)last[8]; dy = (int)last[9];
			w = (int)last[10];
			h = (int)last[11] + (rnd(3) ? 0 : rnd(2) ? 8 : -(int)last[11]);
			/* (the targets it was between smaller since, now and then) */
			if (rnd(3) == 0)
			{
				/* (the move's own targets mostly) */
				int k = (int)rnd(s_w[0].next_target);
				const u32 bp = rnd(3) ? DBP : SBP;
				for (int j = 0; j < s_w[0].next_target; j++)
					if (s_w[0].t[(k + j) % s_w[0].next_target].m_TEX0.TBP0 == bp)
					{
						k = (k + j) % s_w[0].next_target;
						break;
					}
				const int what = (int)rnd(3);
				const GSVector4i v((int)rnd(32), (int)rnd(32), 32 + (int)rnd(200), 32 + (int)rnd(200));
				const int ux = 64 * (1 + (int)rnd(4)), uy = 32 * (1 + (int)rnd(4));
				for (int wi = 0; wi < 2; wi++)
				{
					if (what == 0)
						s_w[wi].t[k].m_valid = v;
					else if (what == 1)
						s_w[wi].t[k].m_unscaled_size.x = ux;
					else
						s_w[wi].t[k].m_unscaled_size.y = uy;
				}
			}
			hits[10]++;
		}
		const u32 mv[12] = {SBP, SBW, SPSM, (u32)sx, (u32)sy, DBP, DBW, DPSM, (u32)dx, (u32)dy, (u32)w, (u32)h};
		memcpy(last, mv, sizeof(last));
		have_last = true;

		const unsigned op = again ? 12 : shape < 2 && rnd(2) ? 19 : rnd(20);
		bool c, r;
		if (op < 12)
		{
			c = gs_tc_move(&s_env, SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
			r = s_ref.Move(SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
			hits[c ? 0 : 1]++;
		}
		else if (op < 17)
		{
			/* (word targets both, the destination 32-bit colour) */
			const u32 wp[] = {PSMCT32, PSMCT16, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32};
			if (!again && rnd(2))
			{
				SPSM = wp[rnd(8)];
				DPSM = wp[rnd(7)];
			}
			last_remapped = false;
			c = gs_tc_move_in_targets(&s_env, SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
			r = s_ref.MoveInTargets(SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
			hits[c ? 2 : 3]++;
			last_remapped = c && !again;
		}
		else if (op < 18)
		{
			c = gs_tc_shuffle_move(&s_env, SBP, SBW, SPSM, sx, sy, dx, dy, w, h);
			r = s_ref.ShuffleMove(SBP, SBW, SPSM, sx, sy, dx, dy, w, h);
			hits[c ? 4 : 5]++;
		}
		else
		{
			c = gs_tc_page_move(&s_env, SBP, DBP, SBW, SPSM, sx, sy, dx, dy, w, h);
			r = s_ref.PageMove(SBP, DBP, SBW, SPSM, sx, sy, dx, dy, w, h);
			hits[c ? 6 : 7]++;
		}
		CHECK(c == r, "the move done or not", i);
		CHECK(s_w[0].log == s_w[1].log, "what each did to its device and cache", i);
		if (getenv("DUMP") && s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++, printf("\n"))
				for (size_t j = 0; j < s_w[wi].log.size(); j++)
					printf("%lld%s", s_w[wi].log[j], j % 7 == 6 ? " | " : ",");
		state(a, 0);
		state(b, 1);
		CHECK(a == b, "the targets, lists, heights, remaps, strip state and memory", i);
		if (getenv("DUMP") && a != b && s_fails < 4)
		{
			size_t j = 0;
			while (j < a.size() && j < b.size() && a[j] == b[j])
				j++;
			printf("op %u at %zu of %zu/%zu:", op, j, a.size(), b.size());
			for (size_t k = j > 4 ? j - 4 : 0; k < j + 6 && k < a.size() && k < b.size(); k++)
				printf(" %lld/%lld", a[k], b[k]);
			printf("\n");
		}
		/* what each kind of move reached */
		for (const long long* p = s_w[0].log.data(); p < s_w[0].log.data() + s_w[0].log.size(); p += 7)
		{
			if (*p == 50)
				hits[8]++;
			else if (*p == 6)
				hits[9]++;
			else if (*p == 20)
				hits[11]++;
		}
	}
	CHECK(hits[0] > n / 40 && hits[2] > n / 400 && hits[4] > n / 2000 && hits[6] > n / 1000 && hits[8] > n / 2000 && hits[9] > n / 400
		&& hits[10] > n / 400 && hits[11] > n / 400, "(the cases reach every path)", 0);
	printf("  %d cases: %d moves done, %d not, %d moved in targets, %d not, %d shuffles, %d not, %d page moves, %d not, %d shuffles drawn, "
		"%d texel moves, %d next strips, %d targets made\n",
		n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6], hits[7], hits[8], hits[9], hits[10], hits[11]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
