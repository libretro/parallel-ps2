/* GSTCRelayout.c held to the C++ it replaced (reference.cpp): the same
 * random targets, in two worlds with a device each, the C run in one and
 * the C++ in the other, and everything each did to its device (textures
 * made, given back and freed, every copy with its rectangles, shader and
 * masks), to the cache (targets brought up to date, sources dropped, the
 * memory count, the heights remembered) and left in its targets
 * compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>

#include "reference.h"
#include "GS/Renderers/HW/GSTCRelayout.h"
#include "GS/GSUtil.h"

GSDevice* g_ref_device;
RefTC* g_ref_tc;
RefLM::psm_t RefLM::m_psm[64];

static int s_fails;
static unsigned long long s_rng = 77;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

/* --- two worlds --- */
struct World;
struct Tex
{
	gs_texture base;
	World* w;
	int id;
	int recycled;
	int freed;
};
struct Op
{
	int kind, a, b;
	float r[8];
	int shader, flags;
	bool operator==(const Op& o) const { return !memcmp(this, &o, sizeof(*this)); }
};
#define NT 8
#define NX 96
struct World
{
	alignas(32) unsigned char dev[sizeof(GSDevice)];
	gs_device_ops ops;
	gs_texture_ops tops;
	Tex tex[NX];
	int made;
	bool fail_create;
	std::vector<Op> log;
	RefTarget t[NT];
};
static World s_w[2];

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static int id_of(const void* t) { return t ? reinterpret_cast<const Tex*>(t)->id : -1; }
static void log_to(World* w, int kind, const void* a, const void* b, const float* r1, const float* r2, int shader, int flags)
{
	Op o;
	memset(&o, 0, sizeof(o));
	o.kind = kind;
	o.a = id_of(a);
	o.b = id_of(b);
	if (r1) memcpy(o.r, r1, 16);
	if (r2) memcpy(o.r + 4, r2, 16);
	o.shader = shader;
	o.flags = flags;
	w->log.push_back(o);
}
static void tex_free(gs_texture* t)
{
	Tex* const x = reinterpret_cast<Tex*>(t);
	log_to(x->w, 7, t, nullptr, nullptr, nullptr, 0, 0);
	x->freed++;
}
static Tex* make_tex(World* w, int x, int y, unsigned format, bool depth)
{
	Tex* t = &w->tex[w->made % NX];
	memset(t, 0, sizeof(*t));
	t->w = w;
	t->id = w->made++;
	t->base.m_ops = &w->tops;
	t->base.m_size.x = x;
	t->base.m_size.y = y;
	t->base.m_format = static_cast<decltype(t->base.m_format)>(format);
	t->base.m_type = static_cast<decltype(t->base.m_type)>(depth ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET);
	return t;
}
static gs_texture* create(gs_device* dev, int w, int h, unsigned format, bool clear, bool depth)
{
	World* const wd = world_of(dev);
	const float r[4] = {(float)w, (float)h, (float)format, (float)depth};
	log_to(wd, 1, nullptr, nullptr, r, nullptr, 0, clear);
	return wd->fail_create ? nullptr : &make_tex(wd, w, h, format, depth)->base;
}
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return create(dev, w, h, format, clear, false);
}
gs_texture* gs_device_create_depth_stencil(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return create(dev, w, h, format, clear, true);
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	log_to(world_of(dev), 2, t, nullptr, nullptr, nullptr, 0, 0);
	reinterpret_cast<Tex*>(t)->recycled++;
}
/* the cache's, in the C world */
void gs_tc_target_apply_dirty(gs_tc_target* t)
{
	log_to(&s_w[0], 8, nullptr, nullptr, nullptr, nullptr, static_cast<RefTarget*>(t)->id, 0);
}
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t)
{
	log_to(&s_w[0], 9, nullptr, nullptr, nullptr, nullptr, static_cast<const RefTarget*>(t)->id, 0);
}
}
/* ... and in the C++ one */
void RefTarget::Update() { log_to(&s_w[1], 8, nullptr, nullptr, nullptr, nullptr, id, 0); }
void RefTC::InvalidateSourcesFromTarget(const RefTarget* t) { log_to(&s_w[1], 9, nullptr, nullptr, nullptr, nullptr, t->id, 0); }
/* (the alpha pass is GSTCTargetOps.c's, held to its own C++ elsewhere) */
void RefTarget::UnscaleRTAlpha()
{
	gs_device* const save = g_gs_device_c;
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[1].dev);
	gs_tc_target_rt_alpha(this, false);
	g_gs_device_c = save;
}

static void op_copy(gs_device* d, gs_texture* s, gs_texture* t, const gs_recti* r, u32 x, u32 y)
{
	const float f[4] = {(float)r->x, (float)r->y, (float)r->z, (float)r->w};
	const float g[4] = {(float)x, (float)y, 0, 0};
	log_to(world_of(d), 3, s, t, f, g, 0, 0);
}
static void op_stretch(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, int shader, bool linear)
{
	log_to(world_of(d), 4, s, t, &sr->x, &dr->x, shader, linear);
}
static void op_stretch_mask(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, bool r, bool g, bool b, bool a, int shader)
{
	log_to(world_of(d), 5, s, t, &sr->x, &dr->x, shader, r | g << 1 | b << 2 | a << 3);
}

/* --- the targets, the same in both worlds --- */
static void make_targets()
{
	unsigned seed[NT][32];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 32; j++)
			seed[k][j] = rnd(1u << 30);
	const u32 base = rnd(64) << 5;
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.copy_rect = op_copy;
		w->ops.stretch_rect = op_stretch;
		w->ops.stretch_rect_mask = op_stretch_mask;
		w->tops.free = tex_free;
		gs_device* const d = reinterpret_cast<gs_device*>(w->dev);
		d->m_ops = &w->ops;
		w->made = 0;
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const bool depth = s[0] % 5 == 0;
			t.m_dirty.clear();
			t.id = k;
			t.m_type = depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
			t.m_TEX0.U64 = 0;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.PSM = depth ? (s[1] % 2 ? PSMZ32 : PSMZ16) : (s[1] % 4 == 0 ? PSMCT16 : s[1] % 4 == 1 ? PSMCT24 : PSMCT32);
			/* (most page aligned, after the base, so one can take another's pages) */
			t.m_TEX0.TBP0 = base + (s[2] % 6 ? (s[2] % 48) << 5 : s[2] % 1536);
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			/* (now and then a wide one, its end far on: big enough relaid to pass the texture limit) */
			t.m_TEX0.TBW = s[3] % 13 ? s[3] % 11 : 32 + s[3] % 32;
			t.m_end_block = (t.m_TEX0.TBP0 + 31 + (s[3] % 13 ? s[4] % 2048 : 8000 + s[4] % 8000)) & 0x3fff;
			t.m_scale = s[5] % 3 == 0 ? 1.0f : s[5] % 3 == 1 ? 2.0f : 1.5f;
			/* (some short of a whole page) */
			t.m_unscaled_size.x = 64 * (1 + (int)(s[6] % 10)) - (s[6] % 7 == 0 ? 16 : 0);
			t.m_unscaled_size.y = 32 * (1 + (int)(s[7] % 14)) - (s[7] % 5 == 0 ? 8 : 0);
			if (s[8] % 4 == 0)
				t.m_valid = GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y);
			else
				t.m_valid = GSVector4i((int)(s[9] % 40), (int)(s[10] % 40), (int)(s[11] % 700), (int)(s[12] % 500));
			t.m_drawn_since_read = s[13] % 3 ? t.m_valid : GSVector4i((int)(s[9] % 70), (int)(s[10] % 70), (int)(s[14] % 600), (int)(s[15] % 480));
			t.m_alpha_max = (int)(s[16] % 300) - 20;
			t.m_alpha_min = (int)(s[17] % 200) - 10;
			t.m_alpha_range = s[17] % 2;
			t.m_rt_alpha_scale = s[18] % 4 == 0;
			t.m_valid_alpha_low = s[19] % 2;
			t.m_valid_alpha_high = s[19] % 3 == 0;
			t.m_valid_rgb = s[20] % 3 != 0;
			Tex* const tx = make_tex(w, (int)(t.m_unscaled_size.x * t.m_scale) - (s[21] % 5 == 0 ? 3 : 0),
				(int)(t.m_unscaled_size.y * t.m_scale), s[21] % 9 == 0 ? GS_TEX_UNORM8 : depth ? GS_TEX_DEPTH_STENCIL : GS_TEX_COLOR, depth);
			tx->base.m_state = static_cast<decltype(tx->base.m_state)>(s[22] % 3);
			if (s[22] % 2)
				tx->base.m_clear_value.color = s[23];
			else
				tx->base.m_clear_value.depth = (float)(s[23] % 1000) / 999.0f;
			t.m_texture = s[24] % 40 ? reinterpret_cast<GS_TC_TEX*>(&tx->base) : nullptr;
			for (int n = (int)(s[25] % 4); n > 0; n--)
			{
				GSDirtyRect dr;
				memset(&dr, 0, sizeof(dr));
				dr.r = GSVector4i((int)((s[26] >> (n * 3)) % 400), (int)((s[27] >> n) % 300), 0, 0);
				dr.r.z = dr.r.x + 8 + (int)((s[28] >> n) % 200);
				dr.r.w = dr.r.y + 8 + (int)((s[29] >> n) % 200);
				dr.psm = (s[30] >> n) % 3 ? t.m_TEX0.PSM : PSMCT16;
				dr.bw = (s[30] >> n) % 5 ? t.m_TEX0.TBW : (s[31] >> n) % 8;
				dr.rgba._u32 = 1u + ((s[26] >> n) % 15);
				gs_dirty_rect_list_push(&t.m_dirty, &dr);
			}
		}
		/* two spare textures, a relayout's source in the old layout */
		make_tex(w, 640, 448, GS_TEX_DEPTH_STENCIL, true);
		make_tex(w, 1280, 896, GS_TEX_COLOR, false);
		w->log.clear();
	}
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
}

static bool same_heights(const gs_fast_list* a, const gs_fast_list* b)
{
	u16 i = gs_fast_list_first(a), j = gs_fast_list_first(b);
	for (; i && j; i = gs_fast_list_next(a, i), j = gs_fast_list_next(b, j))
		if (memcmp(gs_fast_list_data(a, i), gs_fast_list_data(b, j), sizeof(gs_tc_target_height)))
			return false;
	return !i && !j;
}

static const char* s_why = "";
static bool same_targets()
{
	for (int k = 0; k < NT; k++)
	{
		const RefTarget& a = s_w[0].t[k];
		const RefTarget& b = s_w[1].t[k];
		if (id_of(a.m_texture) != id_of(b.m_texture) || a.m_TEX0.U64 != b.m_TEX0.U64
			|| a.m_unscaled_size.x != b.m_unscaled_size.x || a.m_unscaled_size.y != b.m_unscaled_size.y
			|| !a.m_valid.eq(b.m_valid) || !a.m_drawn_since_read.eq(b.m_drawn_since_read)
			|| a.m_alpha_max != b.m_alpha_max || a.m_alpha_min != b.m_alpha_min || a.m_alpha_range != b.m_alpha_range
			|| a.m_rt_alpha_scale != b.m_rt_alpha_scale || a.m_valid_rgb != b.m_valid_rgb
			|| a.m_valid_alpha_low != b.m_valid_alpha_low || a.m_valid_alpha_high != b.m_valid_alpha_high
			|| a.m_end_block != b.m_end_block || a.m_dirty.count != b.m_dirty.count)
		{
			s_why = "target fields";
			if (getenv("DUMP"))
				printf("t%d tex %d/%d size %d,%d/%d,%d valid %d,%d,%d,%d/%d,%d,%d,%d drawn %d,%d,%d,%d/%d,%d,%d,%d tbw %u/%u dirty %d/%d\n", k,
					id_of(a.m_texture), id_of(b.m_texture), a.m_unscaled_size.x, a.m_unscaled_size.y, b.m_unscaled_size.x, b.m_unscaled_size.y,
					a.m_valid.x, a.m_valid.y, a.m_valid.z, a.m_valid.w, b.m_valid.x, b.m_valid.y, b.m_valid.z, b.m_valid.w,
					a.m_drawn_since_read.x, a.m_drawn_since_read.y, a.m_drawn_since_read.z, a.m_drawn_since_read.w,
					b.m_drawn_since_read.x, b.m_drawn_since_read.y, b.m_drawn_since_read.z, b.m_drawn_since_read.w,
					(unsigned)a.m_TEX0.TBW, (unsigned)b.m_TEX0.TBW, (int)a.m_dirty.count, (int)b.m_dirty.count);
			return false;
		}
		for (size_t n = 0; n < a.m_dirty.count; n++)
			if (!a.m_dirty.items[n].r.eq(b.m_dirty.items[n].r) || a.m_dirty.items[n].psm != b.m_dirty.items[n].psm
				|| a.m_dirty.items[n].bw != b.m_dirty.items[n].bw || a.m_dirty.items[n].rgba._u32 != b.m_dirty.items[n].rgba._u32)
			{
				s_why = "dirty";
				return false;
			}
	}
	for (int k = 0; k < NX; k++)
	{
		const Tex& a = s_w[0].tex[k];
		const Tex& b = s_w[1].tex[k];
		if (a.id != b.id || a.recycled != b.recycled || a.freed != b.freed || a.base.m_state != b.base.m_state
			|| memcmp(&a.base.m_clear_value, &b.base.m_clear_value, sizeof(a.base.m_clear_value)))
		{
			s_why = "textures";
			if (getenv("DUMP"))
				printf("tex %d: id %d/%d rec %d/%d freed %d/%d state %d/%d\n", k, a.id, b.id, a.recycled, b.recycled, a.freed, b.freed,
					(int)a.base.m_state, (int)b.base.m_state);
			return false;
		}
	}
	return true;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 30000;
	static RefTC ref;
	static FastList<gs_tc_target_height> heights;
	static u64 c_mem;
	int i, hits[6] = {0, 0, 0, 0, 0, 0};

	gs_util_init();
	g_ref_tc = &ref;
	gs_tc_relayout_bind(&c_mem, heights.C());
	for (i = 0; i < 64; i++)
	{
		RefLM::m_psm[i].pgs = GSVector2i(gs_psm[i].pgs.x, gs_psm[i].pgs.y);
		RefLM::m_psm[i].bpp = gs_psm[i].bpp;
	}

	for (i = 0; i < n; i++)
	{
		make_targets();
		s_w[0].fail_create = s_w[1].fail_create = rnd(15) == 0;
		c_mem = ref.m_target_memory_usage = 1ull << 40;
		const int ia = (int)rnd(NT);
		int ib = (int)rnd(NT);
		if (ib == ia) ib = (ib + 1) % NT;
		RefTarget* const ca = &s_w[0].t[ia];
		RefTarget* const ra = &s_w[1].t[ia];
		RefTarget* const cb = &s_w[0].t[ib];
		RefTarget* const rb = &s_w[1].t[ib];
		const int kind = (int)rnd(6);
		bool a = true, b = true;

		if (!ca->m_texture && kind != 3 && kind != 4)
			continue;
		switch (kind)
		{
			case 0:
			{
				const int w = rnd(3) ? (int)(32 * (1 + rnd(12))) : ca->m_unscaled_size.x;
				const int h = rnd(3) ? (int)(16 * (1 + rnd(30))) : ca->m_unscaled_size.y;
				const bool recycle = rnd(3) != 0;
				a = gs_tc_target_resize_texture_ex(ca, w, h, recycle);
				b = ra->ResizeTexture(w, h, recycle);
				break;
			}
			case 1:
			{
				/* (half of them just past the valid area) */
				const GSVector4i r = rnd(2) ? GSVector4i((int)rnd(40), (int)rnd(40), (int)rnd(900), (int)rnd(700))
					: GSVector4i(0, 0, ca->m_valid.z + (int)rnd(5), ca->m_valid.w + (int)rnd(5));
				const u32 tbp = rnd(2) ? ca->m_TEX0.TBP0 : rnd(16384), psm = rnd(2) ? ca->m_TEX0.PSM : PSMCT32, tbw = rnd(11);
				gs_tc_resize_target(ca, r.v, tbp, psm, tbw);
				ref.ResizeTarget(ra, r, tbp, psm, tbw);
				break;
			}
			case 2:
			{
				/* (mostly wider, within the buffer width or just past it) */
				const int max_w = (int)((ca->m_TEX0.TBW ? ca->m_TEX0.TBW : 1u) * (u32)gs_psm[ca->m_TEX0.PSM].pgs.x);
				const int w = rnd(4) ? ca->m_unscaled_size.x + (int)rnd((unsigned)std::max(1, max_w - ca->m_unscaled_size.x + 8)) : (int)rnd(900);
				a = gs_tc_widen_target(ca, w);
				b = ref.WidenTarget(ra, w);
				break;
			}
			case 3:
			{
				const GSVector4i dr = rnd(3) ? GSVector4i((int)rnd(200), (int)rnd(200), (int)rnd(900), (int)rnd(700)) : GSVector4i::zero();
				const bool keep = rnd(2) != 0;
				/* (mostly one in front of the other, same format and scale) */
				if (rnd(4))
				{
					for (int wi = 0; wi < 2; wi++)
					{
						RefTarget* const x = &s_w[wi].t[ia];
						RefTarget* const y = &s_w[wi].t[ib];
						y->m_scale = x->m_scale;
						y->m_TEX0.PSM = x->m_TEX0.PSM;
						if (y->m_TEX0.TBP0 > x->m_TEX0.TBP0)
						{
							const u32 bp = y->m_TEX0.TBP0;
							y->m_TEX0.TBP0 = x->m_TEX0.TBP0;
							y->m_base_block = y->m_TEX0.TBP0;
							y->m_block_shift = 14;
							x->m_TEX0.TBP0 = bp;
							x->m_base_block = x->m_TEX0.TBP0;
							x->m_block_shift = 14;
						}
					}
				}
				a = gs_tc_copy_target_pages_into(ca, cb, dr.v, keep);
				b = ref.CopyTargetPagesInto(ra, rb, dr, keep);
				break;
			}
			case 4:
			{
				const u32 tbw = rnd(12);
				const int mh = rnd(2) ? 0 : (int)rnd(600);
				const int from = (int)rnd(4) - 1; /* -1 or 0: none; the spares */
				const ShaderConvert sh = rnd(2) ? ShaderConvert::COPY : ShaderConvert::FLOAT32_TO_RGBA8;
				GS_TC_TEX* const cf = from > 0 ? reinterpret_cast<GS_TC_TEX*>(&s_w[0].tex[NT + from - 1].base) : nullptr;
				GSTexture* const rf = from > 0 ? reinterpret_cast<GSTexture*>(&s_w[1].tex[NT + from - 1].base) : nullptr;
				a = gs_tc_relayout_target_width(ca, tbw, mh, cf, static_cast<int>(sh));
				b = ref.RelayoutTargetWidth(ra, tbw, mh, rf, sh);
				break;
			}
			default:
			{
				const u32 tbw = rnd(12);
				const bool keep_none = rnd(2) != 0;
				/* (some that cover the new layout to the pixel, or just short of it) */
				const GSVector4i dr = rnd(2) ? GSVector4i((int)rnd(5) - 3, (int)rnd(5) - 3, rnd(2) ? 64 * (int)rnd(24) : (int)rnd(1400),
					rnd(2) ? 32 * (int)rnd(60) : (int)rnd(1000)) : GSVector4i::zero();
				a = gs_tc_relayout_target(ca, tbw, keep_none, dr.v);
				b = ref.RelayoutTarget(ra, tbw, keep_none, dr);
				break;
			}
		}
		hits[kind] += !s_w[0].log.empty();
		if (!(s_w[0].log == s_w[1].log) && getenv("DUMP") && s_fails < 2)
			for (int wi = 0; wi < 2; wi++)
				for (const Op& o : s_w[wi].log)
					printf("w%d k%d a%d b%d [%.9g %.9g %.9g %.9g | %.9g %.9g %.9g %.9g] sh%d f%d\n", wi, o.kind, o.a, o.b,
						o.r[0], o.r[1], o.r[2], o.r[3], o.r[4], o.r[5], o.r[6], o.r[7], o.shader, o.flags);
		CHECK(a == b, "what it returned", i);
		CHECK(s_w[0].log == s_w[1].log, "the device and cache work", i);
		if (!same_targets() && s_fails < 3)
			printf("  (%s, kind %d)\n", s_why, kind);
		CHECK(same_targets(), "the targets and textures left", i);
		CHECK(c_mem == ref.m_target_memory_usage, "the memory count", i);
		CHECK(same_heights(heights.C(), ref.m_target_heights.C()), "the heights remembered", i);
	}
	for (i = 0; i < 6; i++)
		CHECK(hits[i] > n / 40, "(the cases reach every operation)", i);
	printf("  %d cases: %d resized, %d grown, %d widened, %d took pages, %d relaid by width, %d relaid\n", n, hits[0], hits[1],
		hits[2], hits[3], hits[4], hits[5]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
