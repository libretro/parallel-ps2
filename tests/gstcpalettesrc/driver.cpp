/* GSTCPaletteSource.c held to the C++ it replaced (reference.cpp): the
 * palette at random CLUT addresses looked up among random render
 * targets, and random palettes attached to a source, in two worlds with
 * a device and a palette map each, the C run in one and the C++ in the
 * other. What each found (the target, where in it, its scale and sample
 * point), the device work (alpha unscaled, palette textures made) and the
 * sources' palettes and alpha left are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCPaletteSource.h"
#include "GS/Renderers/Common/GSDeviceBase.h"

int g_ref_hpo;
const u32* g_ref_clut;

static void quiet(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = quiet;
/* GSTCSurface.c's, which these do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }

static int s_fails;
static unsigned long long s_rng = 13;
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
	unsigned long long content;
};
struct Op
{
	int kind, a, b;
	float r[8];
	int shader, flags;
	unsigned long long hash;
	bool operator==(const Op& o) const { return !memcmp(this, &o, sizeof(*this)); }
};
#define NT 6
#define NX 2048
struct World
{
	alignas(32) unsigned char dev[sizeof(GSDevice)];
	gs_device_ops ops;
	gs_texture_ops tops;
	Tex tex[NX];
	int made;
	std::vector<Op> log;
	RefTarget t[NT];
	RefSource s;
	RefTC tc;
	u64 pal_memory;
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
static Tex* make_tex(World* w, int x, int y, unsigned format)
{
	Tex* t = &w->tex[w->made++ % NX];
	memset(t, 0, sizeof(*t));
	t->w = w;
	t->id = w->made;
	t->base.m_ops = &w->tops;
	t->base.m_size.x = x;
	t->base.m_size.y = y;
	t->base.m_format = static_cast<decltype(t->base.m_format)>(format);
	return t;
}
static int tex_update(gs_texture* t, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	unsigned long long h = 1469598103934665603ull;
	const u8* p = static_cast<const u8*>(data);
	for (int i = 0; i < (r->right - r->left) * 4; i++)
		h = (h ^ p[i]) * 1099511628211ull;
	reinterpret_cast<Tex*>(t)->content = h;
	log_to(reinterpret_cast<Tex*>(t)->w, 6, t, nullptr, nullptr, nullptr, layer, pitch, h);
	return 1;
}
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_texture(gs_device* dev, int w, int h, int levels, unsigned format, bool prefer_reuse)
{
	const float r[4] = {(float)w, (float)h, (float)format, (float)levels};
	log_to(world_of(dev), 1, nullptr, nullptr, r, nullptr, 0, prefer_reuse);
	return &make_tex(world_of(dev), w, h, format)->base;
}
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	const float r[4] = {(float)w, (float)h, (float)format, 0};
	log_to(world_of(dev), 2, nullptr, nullptr, r, nullptr, 0, clear);
	return &make_tex(world_of(dev), w, h, format)->base;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	log_to(world_of(dev), 3, t, nullptr, nullptr, nullptr, 0, 0);
	reinterpret_cast<Tex*>(t)->recycled++;
}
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

/* --- random targets around the CLUT, the same in both worlds --- */
static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32};

static void make_targets(u32 cbp)
{
	unsigned seed[NT][20];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 20; j++)
			seed[k][j] = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.stretch_rect = op_stretch;
		w->tops.update = tex_update;
		reinterpret_cast<gs_device*>(w->dev)->m_ops = &w->ops;
		w->tc.m_rts.clear();
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			t.m_dirty.clear();
			t.id = k;
			t.m_type = GS_TC_RENDER_TARGET;
			t.m_used = s[0] % 6 != 0;
			t.m_TEX0.U64 = 0;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.PSM = s_psms[s[1] % 5];
			/* (at the CLUT, a few pages before it, or anywhere) */
			t.m_TEX0.TBP0 = s[2] % 3 == 0 ? cbp : s[2] % 3 == 1 ? (cbp - (s[3] % 4) * 32 - (s[3] >> 4) % 32) & 0x3fff : s[3] % 16384;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.TBW = s[4] % 6;
			t.m_end_block = (t.m_TEX0.TBP0 + (s[5] % 3 ? 640 : s[5] % 128)) & 0x3fff;
			t.m_scale = s[6] % 3 == 0 ? 1.0f : s[6] % 3 == 1 ? 2.0f : 3.0f;
			t.m_half_pixel_shift = s[6] % 2;
			t.m_unscaled_size.x = 640;
			t.m_unscaled_size.y = 448;
			t.m_valid = s[7] % 4 ? GSVector4i(0, 0, 640, 448) : GSVector4i((int)(s[8] % 64), (int)(s[8] >> 8) % 64, (int)(s[9] % 640), (int)(s[9] >> 10) % 448);
			t.m_drawn_since_read = s[10] % 4 ? t.m_valid : GSVector4i((int)(s[11] % 64), (int)(s[11] >> 8) % 64, (int)(s[11] >> 14) % 96, (int)(s[12] % 96));
			t.m_rt_alpha_scale = s[13] % 3 == 0;
			t.m_alpha_max = (int)(s[13] % 3);
			t.m_alpha_min = 0;
			t.m_valid_alpha_low = s[14] % 2;
			t.m_valid_alpha_high = s[14] % 3 == 0;
			Tex* const tx = make_tex(w, (int)(640 * t.m_scale), (int)(448 * t.m_scale), GS_TEX_COLOR);
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&tx->base);
			for (int n = (int)(s[15] % 3) - 1; n > 0; n--)
			{
				GSDirtyRect dr;
				memset(&dr, 0, sizeof(dr));
				dr.r = GSVector4i((int)(s[16] % 80), (int)(s[16] >> 8) % 80, 0, 0);
				dr.r.z = dr.r.x + 1 + (int)(s[17] % 40);
				dr.r.w = dr.r.y + 1 + (int)(s[17] >> 8) % 40;
				dr.psm = t.m_TEX0.PSM;
				dr.bw = t.m_TEX0.TBW;
				dr.rgba._u32 = 0xf;
				gs_dirty_rect_list_push(&t.m_dirty, &dr);
			}
			w->tc.m_rts.InsertFront(&t);
		}
		w->log.clear();
	}
}

static bool same_after()
{
	for (int k = 0; k < NT; k++)
		if (id_of(s_w[0].t[k].m_texture) != id_of(s_w[1].t[k].m_texture) || s_w[0].t[k].m_rt_alpha_scale != s_w[1].t[k].m_rt_alpha_scale)
			return false;
	return true;
}

static bool same_sources()
{
	const RefSource& a = s_w[0].s;
	const RefSource& b = s_w[1].s;
	if (!a.m_palette_obj != !b.m_palette_obj || id_of(a.m_palette) != id_of(b.m_palette)
		|| a.m_valid_alpha_minmax != b.m_valid_alpha_minmax || a.m_alpha_minmax.min != b.m_alpha_minmax.min
		|| a.m_alpha_minmax.max != b.m_alpha_minmax.max)
		return false;
	if (a.m_palette_obj && (a.m_palette_obj->m_pal != b.m_palette_obj->m_pal || a.m_palette_obj->m_refs != b.m_palette_obj->m_refs
		|| memcmp(a.m_palette_obj->m_clut, b.m_palette_obj->m_clut, a.m_palette_obj->m_pal * 4)))
		return false;
	return true;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 40000;
	static u32 cluts[24][256];
	int i, hits[4] = {0, 0, 0, 0};

	gs_util_init();
	gs_tc_palette_pools_init();
	for (int wi = 0; wi < 2; wi++)
		gs_tc_palette_map_init(&s_w[wi].tc.m_palette_map, &s_w[wi].pal_memory);
	for (i = 0; i < 24; i++)
		for (int j = 0; j < 256; j++)
			cluts[i][j] = i % 3 == 0 ? (u32)j * 0x01010101u : (u32)rnd(1u << 31) * 2u + rnd(2);

	for (i = 0; i < n; i++)
	{
		g_ref_hpo = (int)rnd(GS_HPO_COUNT);
		if (rnd(3))
		{
			const u32 cbp = rnd(16384);
			make_targets(cbp);
			const u32 cpsm = rnd(3) ? PSMCT32 : rnd(2) ? PSMCT16 : PSMCT16S;
			const u32 cbw = rnd(2) ? 0 : rnd(6);
			const GSVector2i size = rnd(2) ? GSVector2i(16, 16) : GSVector2i(8, 2);
			const int sz[2] = {size.x, size.y};
			int coff[2] = {-1, -1};
			float cs = -1, csm = -1, rs = -1, rsm = -1;
			GSVector2i roff(-1, -1);
			g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
			gs_tc_target* const ct = gs_tc_lookup_palette_target(s_w[0].tc.m_rts.C(), cbp, cpsm, cbw, sz, g_ref_hpo, coff, &cs, &csm);
			GSTexture* const rt = s_w[1].tc.LookupPaletteSource(cbp, cpsm, cbw, roff, &rs, &rsm, size);
			CHECK(id_of(ct ? ct->m_texture : nullptr) == id_of(rt), "the target found", i);
			CHECK(!ct || (coff[0] == roff.x && coff[1] == roff.y && cs == rs && csm == rsm), "where and how it is read", i);
			CHECK(s_w[0].log == s_w[1].log, "the device work", i);
			CHECK(same_after(), "the targets left", i);
			hits[0] += ct != nullptr;
			hits[1] += ct && (coff[0] | coff[1]) != 0;
		}
		else
		{
			/* a few attaches on one source, its palette given back after */
			const int k = (int)rnd(NT);
			for (int wi = 0; wi < 2; wi++)
			{
				memset(static_cast<gs_tc_source*>(&s_w[wi].s), 0, sizeof(gs_tc_source));
				s_w[wi].s.m_TEX0.PSM = rnd(2) ? PSMT8H : PSMT8;
				s_w[wi].t[k].m_alpha_min = (int)rnd(256);
				s_w[wi].t[k].m_alpha_max = s_w[wi].t[k].m_alpha_min + (int)rnd(256 - s_w[wi].t[k].m_alpha_min);
				s_w[wi].t[k].m_valid_alpha_low = rnd(2);
				s_w[wi].t[k].m_valid_alpha_high = rnd(2);
				s_w[wi].s.m_from_target = rnd(3) ? reinterpret_cast<GSTCTarget*>(&s_w[wi].t[k]) : nullptr;
			}
			/* (both worlds' choices the same) */
			s_w[1].s.m_TEX0 = s_w[0].s.m_TEX0;
			s_w[1].s.m_base_block = s_w[1].s.m_TEX0.TBP0;
			s_w[1].s.m_block_shift = 14;
			s_w[1].t[k].m_alpha_min = s_w[0].t[k].m_alpha_min;
			s_w[1].t[k].m_alpha_max = s_w[0].t[k].m_alpha_max;
			s_w[1].t[k].m_valid_alpha_low = s_w[0].t[k].m_valid_alpha_low;
			s_w[1].t[k].m_valid_alpha_high = s_w[0].t[k].m_valid_alpha_high;
			s_w[1].s.m_from_target = s_w[0].s.m_from_target ? reinterpret_cast<GSTCTarget*>(&s_w[1].t[k]) : nullptr;
			s_w[0].log.clear();
			s_w[1].log.clear();
			const int calls = 1 + (int)rnd(3);
			for (int c = 0; c < calls; c++)
			{
				const u32* const clut = cluts[rnd(24)];
				const u16 pal = rnd(2) ? 256 : 16;
				const bool need = rnd(2) != 0, upd = rnd(3) != 0;
				if (rnd(5) == 0)
				{
					GS_TC_TEX* const g0 = reinterpret_cast<GS_TC_TEX*>(&s_w[0].tex[5].base);
					GSTexture* const g1 = reinterpret_cast<GSTexture*>(&s_w[1].tex[5].base);
					g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
					gs_tc_source_attach_gpu_clut(&s_w[0].s, g0);
					g_gs_device_c = reinterpret_cast<gs_device*>(s_w[1].dev);
					s_w[1].tc.AttachPaletteToSource(&s_w[1].s, g1);
				}
				else
				{
					g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
					gs_tc_source_attach_palette(&s_w[0].s, &s_w[0].tc.m_palette_map, clut, pal, need, upd);
					g_gs_device_c = reinterpret_cast<gs_device*>(s_w[1].dev);
					g_ref_clut = clut;
					s_w[1].tc.AttachPaletteToSource(&s_w[1].s, pal, need, upd);
					hits[2] += upd && s_w[0].s.m_from_target && s_w[0].s.m_TEX0.PSM == PSMT8H;
				}
				CHECK(same_sources(), "the source's palette and alpha", i);
			}
			CHECK(s_w[0].log == s_w[1].log, "the palette textures made", i);
			for (int wi = 0; wi < 2; wi++)
				if (s_w[wi].s.m_palette_obj)
					gs_tc_palette_release(s_w[wi].s.m_palette_obj);
			hits[3]++;
		}
	}
	CHECK(hits[0] > n / 30 && hits[1] > n / 200 && hits[2] > n / 100, "(the cases reach every path)", 0);
	printf("  %d cases: %d palettes found in a target, %d inside one, %d attaches narrowed by a target, %d sources\n", n, hits[0],
		hits[1], hits[2], hits[3]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
