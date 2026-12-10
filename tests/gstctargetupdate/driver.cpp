/* GSTCTargetUpdate.c held to the C++ it replaced (reference.cpp): the
 * same random targets with random dirty rects over random local memory,
 * in two worlds with a device each, the C run in one and the C++ in the
 * other. What each uploaded (hashed as each upload texture goes back),
 * every draw with its rects, masks and shader, the parked targets
 * flushed, and the targets' alpha, scaling and dirt left are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCTargetUpdate.h"
#include "GS/GSUtil.h"

GSDevice* g_ref_device;
gs_local_memory* g_ref_mem;
bool g_ref_no_depth;
bool g_ref_partial;
u8* g_ref_scratch;
struct gs_scratch s_scratch_dirty;

static void quiet(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = quiet;
/* GSTCSurface.c's, which these do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }

static int s_fails;
static unsigned long long s_rng = 5;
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
	bool upload; /* the one with the buffer */
};
struct Op
{
	int kind, a, b;
	float r[8];
	int shader, flags;
	unsigned long long hash;
	bool operator==(const Op& o) const { return !memcmp(this, &o, sizeof(*this)); }
};
#define NT 4
#define NX 64
#define BUF_W 1024
#define BUF_H 1024
struct World
{
	alignas(32) unsigned char dev[sizeof(GSDevice)];
	gs_device_ops ops;
	gs_texture_ops tops;
	Tex tex[NX];
	int made;
	bool map_ok, no_multi;
	u8* buf;
	std::vector<Op> log;
	RefTarget t[NT];
};
static World s_w[2];

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static int id_of(const void* t) { return t ? reinterpret_cast<const Tex*>(t)->id : -1; }
static void log_to(World* w, int kind, const void* a, const void* b, const float* r1, const float* r2, int shader, int flags,
	unsigned long long hash = 0)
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
	o.hash = hash;
	w->log.push_back(o);
}
static unsigned long long hash_of(const u8* p, size_t n)
{
	unsigned long long h = 1469598103934665603ull, v;
	size_t i;
	for (i = 0; i + 8 <= n; i += 8)
	{
		memcpy(&v, p + i, 8);
		h = (h ^ v) * 1099511628211ull;
		h ^= h >> 29;
	}
	for (; i < n; i++)
		h = (h ^ p[i]) * 1099511628211ull;
	return h;
}
static int tex_map(gs_texture* t, gs_texture_map* m, const gs_texture_rect* r, int layer)
{
	Tex* const x = reinterpret_cast<Tex*>(t);
	const float f[4] = {r ? (float)r->left : -1.f, r ? (float)r->top : -1.f, r ? (float)r->right : -1.f, r ? (float)r->bottom : -1.f};
	log_to(x->w, 10, t, nullptr, f, nullptr, layer, x->w->map_ok);
	if (!x->w->map_ok || !x->upload)
		return 0;
	m->pitch = x->base.m_size.x * 4;
	m->bits = x->w->buf + (r ? r->top * m->pitch + r->left * 4 : 0);
	return 1;
}
static void tex_unmap(gs_texture* t) { log_to(reinterpret_cast<Tex*>(t)->w, 11, t, nullptr, nullptr, nullptr, 0, 0); }
static int tex_update(gs_texture* t, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	Tex* const x = reinterpret_cast<Tex*>(t);
	const float f[4] = {(float)r->left, (float)r->top, (float)r->right, (float)r->bottom};
	log_to(x->w, 12, t, nullptr, f, nullptr, layer, pitch);
	for (int y = r->top; y < r->bottom; y++)
		memcpy(x->w->buf + (size_t)y * x->base.m_size.x * 4 + r->left * 4, static_cast<const u8*>(data) + (size_t)(y - r->top) * pitch,
			(size_t)(r->right - r->left) * 4);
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
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_texture(gs_device* dev, int w, int h, int levels, unsigned format, bool prefer_reuse)
{
	World* const wd = world_of(dev);
	const float r[4] = {(float)w, (float)h, (float)format, (float)levels};
	log_to(wd, 1, nullptr, nullptr, r, nullptr, 0, prefer_reuse);
	if (w > BUF_W || h > BUF_H || w <= 0 || h <= 0)
		return nullptr;
	Tex* const t = make_tex(wd, w, h, format, GS_TEXTYPE_TEXTURE);
	t->upload = true;
	memset(wd->buf, 0xcd, (size_t)w * h * 4);
	return &t->base;
}
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	const float r[4] = {(float)w, (float)h, (float)format, 0};
	log_to(world_of(dev), 13, nullptr, nullptr, r, nullptr, 0, clear);
	return &make_tex(world_of(dev), w, h, format, GS_TEXTYPE_RENDER_TARGET)->base;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	Tex* const x = reinterpret_cast<Tex*>(t);
	World* const wd = world_of(dev);
	log_to(wd, 2, t, nullptr, nullptr, nullptr, 0, 0,
		x->upload ? hash_of(wd->buf, (size_t)x->base.m_size.x * x->base.m_size.y * 4) : 0);
	x->recycled++;
}
void gs_tc_flush_parked(u32 bp, u32 end_bp)
{
	const float r[4] = {(float)bp, (float)end_bp, 0, 0};
	log_to(&s_w[0], 8, nullptr, nullptr, r, nullptr, 0, 0);
}
}
void RefFlushParked(u32 bp, u32 end_bp)
{
	const float r[4] = {(float)bp, (float)end_bp, 0, 0};
	log_to(&s_w[1], 8, nullptr, nullptr, r, nullptr, 0, 0);
}
/* (the alpha pass is GSTCTargetOps.c's, held to its own C++ elsewhere) */
void RefTarget::UnscaleRTAlpha()
{
	gs_device* const save = g_gs_device_c;
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[1].dev);
	gs_tc_target_rt_alpha(this, false);
	g_gs_device_c = save;
}

static void op_stretch(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, int shader, bool linear)
{
	log_to(world_of(d), 4, s, t, &sr->x, &dr->x, shader, linear);
}
static void op_stretch_mask(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, bool r, bool g, bool b, bool a, int shader)
{
	log_to(world_of(d), 5, s, t, &sr->x, &dr->x, shader, r | g << 1 | b << 2 | a << 3);
}
static void op_multi(gs_device* d, const gs_multi_stretch_rect* rects, u32 n, gs_texture* t, int shader)
{
	for (u32 i = 0; i < n; i++)
		log_to(world_of(d), 6, rects[i].src, t, &rects[i].src_rect.x, &rects[i].dst_rect.x, shader,
			rects[i].linear | rects[i].wmask.key << 1 | (int)n << 16);
}

/* --- the targets, the same in both worlds --- */
/* (an 8-bit one too, which takes no alpha range) */
static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16, PSMZ16S, PSMT8};

static void make_targets(int many)
{
	unsigned seed[NT][24];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 24; j++)
			seed[k][j] = rnd(1u << 30);
	const bool map_ok = rnd(3) != 0, no_multi = rnd(4) == 0;
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.stretch_rect = op_stretch;
		w->ops.stretch_rect_mask = op_stretch_mask;
		w->ops.draw_multi_stretch_rects = no_multi ? nullptr : op_multi;
		w->tops.map = tex_map;
		w->tops.unmap = tex_unmap;
		w->tops.update = tex_update;
		w->map_ok = map_ok;
		gs_device* const d = reinterpret_cast<gs_device*>(w->dev);
		d->m_ops = &w->ops;
		w->made = 0;
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const u32 psm = s_psms[s[0] % 9];
			const bool depth = psm >= PSMZ32;
			t.m_dirty.clear();
			t.id = k;
			t.m_age = 7;
			t.m_type = depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
			t.m_TEX0.U64 = 0;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.PSM = psm;
			t.m_TEX0.TBP0 = (s[1] % 512) << 5;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.TBW = 1 + s[2] % 10;
			t.m_end_block = (t.m_TEX0.TBP0 + 31 + s[3] % 4096) & 0x3fff;
			t.m_scale = s[4] % 3 == 0 ? 1.0f : s[4] % 3 == 1 ? 2.0f : 1.5f;
			t.m_unscaled_size.x = 64 * (1 + (int)(s[5] % 10));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[6] % 16));
			if (s[7] % 3 == 0 || s[17] % 4 < 2)
				t.m_valid = GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y);
			else
				t.m_valid = GSVector4i((int)(s[8] % 40), (int)(s[9] % 40), (int)(s[10] % 700), (int)(s[11] % 560));
			t.m_alpha_max = (int)(s[12] % 300) - 20;
			t.m_alpha_min = (int)(s[13] % 200) - 10;
			t.m_alpha_range = s[13] % 2;
			t.m_rt_alpha_scale = s[14] % 4 == 0;
			Tex* const tx = make_tex(w, (int)(t.m_unscaled_size.x * t.m_scale), (int)(t.m_unscaled_size.y * t.m_scale),
				depth ? GS_TEX_DEPTH_STENCIL : GS_TEX_COLOR, depth ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET);
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&tx->base);
			unsigned r = s[15];
			/* (as many as a target holds; or the one whole valid area, or
			 * all but its last rows) */
			const int n = s[16] % 9 == 0 ? 0 : many ? GS_DIRTY_MAX + 2 : s[17] % 4 < 2 && s[18] % 2 == 0 ? 1 : (int)(1 + s[16] % 5);
			for (int j = 0; j < n; j++)
			{
				GSDirtyRect dr;
				memset(&dr, 0, sizeof(dr));
				r = r * 1103515245u + 12345u;
				/* (one of them all of the valid area now and then) */
				if (j == 0 && s[17] % 4 == 0)
					dr.r = t.m_valid;
				else if (j == 0 && s[17] % 4 == 1)
					dr.r = GSVector4i(t.m_valid.x, t.m_valid.y, t.m_valid.z, t.m_valid.w - 16 * (1 + (int)(s[18] % 3)));
				else if (many)
				{
					dr.r = GSVector4i((int)((r >> 4) % (u32)(t.m_unscaled_size.x - 8)), (int)((r >> 14) % (u32)(t.m_unscaled_size.y - 8)), 0, 0);
					dr.r.z = dr.r.x + 1 + (int)((r >> 20) % 8);
					dr.r.w = dr.r.y + 1 + (int)((r >> 24) % 8);
				}
				else
				{
					dr.r = GSVector4i((int)((r >> 4) % 600) - 16, (int)((r >> 14) % 500) - 8, 0, 0);
					r = r * 1103515245u + 12345u;
					dr.r.z = dr.r.x + (int)((r >> 4) % 200) - 4;
					dr.r.w = dr.r.y + (int)((r >> 14) % 160) - 4;
				}
				r = r * 1103515245u + 12345u;
				dr.psm = (r >> 8) % 4 ? psm : s_psms[(r >> 12) % 8];
				dr.bw = t.m_TEX0.TBW;
				dr.rgba._u32 = (r >> 20) % 4 ? 0xfu : (r >> 24) % 16;
				gs_dirty_rect_list_push(&t.m_dirty, &dr);
			}
		}
		w->log.clear();
	}
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
}

static bool same_targets()
{
	for (int k = 0; k < NT; k++)
	{
		const RefTarget& a = s_w[0].t[k];
		const RefTarget& b = s_w[1].t[k];
		if (id_of(a.m_texture) != id_of(b.m_texture) || a.m_age != b.m_age || a.m_alpha_max != b.m_alpha_max
			|| a.m_alpha_min != b.m_alpha_min || a.m_alpha_range != b.m_alpha_range || a.m_rt_alpha_scale != b.m_rt_alpha_scale
			|| a.m_dirty.count != b.m_dirty.count)
			return false;
	}
	for (int k = 0; k < NX; k++)
		if (s_w[0].tex[k].id != s_w[1].tex[k].id || s_w[0].tex[k].recycled != s_w[1].tex[k].recycled)
			return false;
	return true;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 6000;
	static gs_local_memory mem;
	int i, hits[4] = {0, 0, 0, 0};

	gs_util_init();
	gs_tc_target_ops_init();
	gs_tc_target_update_init();
	gs_scratch_get(&s_scratch_dirty, sizeof(GSDevice::MultiStretchRect) * GS_TC_SCRATCH_DIRTY);
	if (!gs_local_memory_init(&mem))
	{
		printf("FAIL: no local memory\n");
		return 1;
	}
	g_ref_mem = &mem;
	/* (a palette for the 8-bit target's reads) */
	static u32 clut[256];
	for (i = 0; i < 256; i++)
		clut[i] = (u32)i * 0x01010101u;
	mem.m_clut32 = clut;
	static std::vector<u8> scratch_c(4 * 1024 * 1024 + 64), scratch_r(4 * 1024 * 1024 + 64);
	u8* const sc = reinterpret_cast<u8*>((reinterpret_cast<uintptr_t>(scratch_c.data()) + 31) & ~uintptr_t(31));
	g_ref_scratch = reinterpret_cast<u8*>((reinterpret_cast<uintptr_t>(scratch_r.data()) + 31) & ~uintptr_t(31));
	static std::vector<u8> buf0(BUF_W * BUF_H * 4), buf1(BUF_W * BUF_H * 4);
	s_w[0].buf = buf0.data();
	s_w[1].buf = buf1.data();

	for (i = 0; i < n; i++)
	{
		if (i % 64 == 0)
		{
			/* noise; an alpha a page, so rects differ in range; one alpha */
			u32* const vm = reinterpret_cast<u32*>(mem.m_vm8);
			const u32 kind = rnd(3);
			u32 x = rnd(1u << 30) | 1u, a = 0;
			for (u32 j = 0; j < 1024 * 1024; j++)
			{
				x = x * 1664525u + 1013904223u;
				if ((j & 2047) == 0)
					a = rnd(256) << 24;
				vm[j] = kind == 0 ? x : kind == 1 ? ((x >> 8) | a) : ((x >> 8) | 0x40000000u);
			}
		}
		make_targets(rnd(40) == 0);
		g_ref_no_depth = rnd(8) == 0;
		g_ref_partial = rnd(3) != 0;
		gs_tc_update_env env;
		env.mem = &mem;
		env.scratch = sc;
		env.no_depth = g_ref_no_depth;
		env.partial = g_ref_partial;
		const int k = (int)rnd(NT);
		RefTarget* const ct = &s_w[0].t[k];
		RefTarget* const rt = &s_w[1].t[k];
		const int kind = rnd(4) ? 0 : 1;
		if (kind == 0)
		{
			const bool cannot = rnd(3) == 0;
			gs_tc_target_update_dirty(ct, cannot, &env);
			rt->Update(cannot);
		}
		else
		{
			const GSVector4i rc((int)rnd(600) - 20, (int)rnd(500) - 20, (int)rnd(700), (int)rnd(600));
			gs_tc_target_update_if_dirty_intersects(ct, rc.v, &env);
			rt->UpdateIfDirtyIntersects(rc);
		}
		hits[kind] += s_w[0].log.size() > 2;
		hits[2] += ct->m_rt_alpha_scale;
		for (const Op& o : s_w[0].log)
			hits[3] += o.kind == 10 && o.r[0] >= 0 && o.flags;
		if (!(s_w[0].log == s_w[1].log) && getenv("DUMP") && s_fails < 2)
			for (int wi = 0; wi < 2; wi++)
				for (const Op& o : s_w[wi].log)
					printf("w%d k%d a%d b%d [%.9g %.9g %.9g %.9g | %.9g %.9g %.9g %.9g] sh%d f%x h%llx\n", wi, o.kind, o.a, o.b,
						o.r[0], o.r[1], o.r[2], o.r[3], o.r[4], o.r[5], o.r[6], o.r[7], o.shader, o.flags, o.hash);
		CHECK(s_w[0].log == s_w[1].log, "the uploads, draws and flushes", i);
		CHECK(same_targets(), "the targets left", i);
	}
	CHECK(hits[0] > n / 3 && hits[1] > n / 40 && hits[2] > n / 40 && hits[3] > n / 40, "(the cases reach every path)", 0);
	printf("  %d cases: %d updated, %d updated on a meeting rect, %d alpha scaled after, %d rects mapped\n", n, hits[0], hits[1],
		hits[2], hits[3]);
	gs_tc_target_update_free();
	gs_tc_target_ops_free();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
