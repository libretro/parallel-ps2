/* GSTCTargetOps.c held to the C++ it replaced (reference.cpp): the same
 * random targets, in two worlds with a device each, the C run in one and
 * the C++ in the other, and everything each did to its device (textures
 * made and given back, every copy with its rectangles, shader and masks)
 * and left in its targets compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/GSUtil.h"

GSDevice* g_ref_device;
int g_ref_updates;

/* GSTCSurface.c's, which these do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }
RefLM::psm_t RefLM::m_psm[64];

static int s_fails;
static unsigned long long s_rng = 31;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

/* --- two worlds --- */
struct Tex
{
	gs_texture base;
	int id;
	int recycled;
};
struct Op
{
	int kind, a, b;
	float r[8];
	int shader, flags;
	bool operator==(const Op& o) const { return !memcmp(this, &o, sizeof(*this)); }
};
struct World
{
	alignas(32) unsigned char dev[sizeof(GSDevice)];
	gs_device_ops ops;
	Tex tex[64];
	int made;
	bool fail_create;
	std::vector<Op> log;
	std::vector<int> updates;
	RefTarget t[4];
};
static World s_w[2];

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static int id_of(gs_texture* t) { return t ? reinterpret_cast<Tex*>(t)->id : -1; }
static void log_op(gs_device* d, int kind, gs_texture* a, gs_texture* b, const float* r1, const float* r2, int shader, int flags)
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
	world_of(d)->log.push_back(o);
}
static Tex* make_tex(World* w, int x, int y, unsigned format)
{
	Tex* t = &w->tex[w->made % 64];
	memset(t, 0, sizeof(*t));
	t->id = w->made++;
	t->base.m_size.x = x;
	t->base.m_size.y = y;
	t->base.m_format = static_cast<decltype(t->base.m_format)>(format);
	return t;
}
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	World* const wd = world_of(dev);
	const float r[4] = {(float)w, (float)h, (float)format, 0};
	log_op(dev, 1, nullptr, nullptr, r, nullptr, 0, clear);
	return wd->fail_create ? nullptr : &make_tex(wd, w, h, format)->base;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	log_op(dev, 2, t, nullptr, nullptr, nullptr, 0, 0);
	reinterpret_cast<Tex*>(t)->recycled++;
}
}
static void op_stretch(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, int shader, bool linear)
{
	log_op(d, 3, s, t, &sr->x, &dr->x, shader, linear);
}
static void op_stretch_mask(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, bool r, bool g, bool b, bool a, int shader)
{
	log_op(d, 4, s, t, &sr->x, &dr->x, shader, r | g << 1 | b << 2 | a << 3);
}
static void op_multi(gs_device* d, const gs_multi_stretch_rect* rects, u32 n, gs_texture* t, int shader)
{
	for (u32 i = 0; i < n; i++)
	{
		const GSDevice::MultiStretchRect& r = reinterpret_cast<const GSDevice::MultiStretchRect*>(rects)[i];
		log_op(d, 5, reinterpret_cast<gs_texture*>(r.src), t, r.src_rect.v, r.dst_rect.v, shader, r.linear | r.wmask.wrgba << 1);
	}
}

/* --- the targets, the same in both worlds --- */
static void make_targets(bool multi, bool clip)
{
	unsigned seed_state[4][24];
	for (int k = 0; k < 4; k++)
		for (int j = 0; j < 24; j++)
			seed_state[k][j] = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.stretch_rect = op_stretch;
		w->ops.stretch_rect_mask = op_stretch_mask;
		w->ops.draw_multi_stretch_rects = multi ? op_multi : nullptr;
		gs_device* const d = reinterpret_cast<gs_device*>(w->dev);
		d->m_ops = &w->ops;
		d->m_features.clip_control = clip;
		w->made = 0;
		for (int k = 0; k < 4; k++)
		{
			const unsigned* s = seed_state[k];
			RefTarget& t = w->t[k];
			t.m_dirty.clear();
			t.id = k;
			t.m_type = s[0] % 4 ? 0 : 1;
			t.m_TEX0.U64 = 0;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.PSM = (s[1] % 3) == 0 ? PSMCT16 : PSMCT32;
			t.m_TEX0.TBP0 = (s[2] % 64) << 5;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.TBW = s[3] % 9;
			t.m_scale = s[4] % 3 == 0 ? 1.0f : s[4] % 3 == 1 ? 2.0f : 1.5f;
			t.m_unscaled_size.x = 64 * (1 + (int)(s[5] % 8));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[6] % 14));
			/* (some all of the target, some all its height, some starting past its texture) */
			if (s[7] % 5 == 0)
				t.m_valid = GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y);
			else if (s[7] % 5 == 1)
				t.m_valid = GSVector4i(600 + (int)(s[8] % 900), (int)(s[8] % 16), 1600, (int)(s[10] % 500));
			else if (s[7] % 5 == 2)
				t.m_valid = GSVector4i(0, 0, (int)(s[9] % 600), t.m_unscaled_size.y);
			else
				t.m_valid = GSVector4i((int)(s[7] % 16), (int)(s[8] % 16), (int)(s[9] % 600), (int)(s[10] % 500));
			t.m_alpha_max = (int)(s[11] % 3) - 1;
			t.m_rt_alpha_scale = s[12] % 2;
			t.m_valid_alpha_low = s[13] % 2;
			t.m_valid_alpha_high = s[14] % 3 == 0;
			t.m_valid_rgb = s[15] % 2;
			t.m_32_bits_fmt = s[16] % 2;
			Tex* const tx = make_tex(w, (int)(t.m_unscaled_size.x * t.m_scale), (int)(t.m_unscaled_size.y * t.m_scale),
				s[16] % 7 == 0 ? GS_TEX_UNORM8 : GS_TEX_COLOR);
			tx->base.m_state = static_cast<decltype(tx->base.m_state)>(s[17] % 3);
			tx->base.m_clear_value.depth = (float)(s[18] % 1000) / 999.0f;
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&tx->base);
			for (int n = (int)(s[19] % 4); n > 0; n--)
			{
				GSDirtyRect dr;
				memset(&dr, 0, sizeof(dr));
				dr.r = GSVector4i((int)((s[20] >> (n * 3)) % 300), (int)((s[21] >> n) % 300), 0, 0);
				dr.r.z = dr.r.x + 8 + (int)((s[22] >> n) % 200);
				dr.r.w = dr.r.y + 8 + (int)((s[23] >> n) % 200);
				dr.psm = t.m_TEX0.PSM;
				dr.bw = t.m_TEX0.TBW;
				dr.rgba._u32 = 1u + ((s[20] >> n) % 15);
				gs_dirty_rect_list_push(&t.m_dirty, &dr);
			}
		}
		w->log.clear();
		w->updates.clear();
	}
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
}

void RefTarget::Update() { s_w[1].updates.push_back(id); }
static void c_update(gs_tc_target* t) { s_w[0].updates.push_back(static_cast<RefTarget*>(t)->id); }

static bool same_heights(const gs_fast_list* a, const gs_fast_list* b)
{
	u16 i = gs_fast_list_first(a), j = gs_fast_list_first(b);
	for (; i && j; i = gs_fast_list_next(a, i), j = gs_fast_list_next(b, j))
		if (memcmp(gs_fast_list_data(a, i), gs_fast_list_data(b, j), sizeof(gs_tc_target_height)))
			return false;
	return !i && !j;
}

static bool same_targets()
{
	for (int k = 0; k < 4; k++)
	{
		const RefTarget& a = s_w[0].t[k];
		const RefTarget& b = s_w[1].t[k];
		if (id_of(reinterpret_cast<gs_texture*>(a.m_texture)) != id_of(reinterpret_cast<gs_texture*>(b.m_texture))
			|| a.m_unscaled_size.x != b.m_unscaled_size.x || a.m_unscaled_size.y != b.m_unscaled_size.y
			|| a.m_rt_alpha_scale != b.m_rt_alpha_scale || a.m_valid_rgb != b.m_valid_rgb || a.m_32_bits_fmt != b.m_32_bits_fmt
			|| a.m_dirty.count != b.m_dirty.count)
			return false;
		for (size_t n = 0; n < a.m_dirty.count; n++)
			if (memcmp(&a.m_dirty.items[n], &b.m_dirty.items[n], sizeof(gs_dirty_rect)))
				return false;
	}
	for (int k = 0; k < 64; k++)
	{
		const Tex& a = s_w[0].tex[k];
		const Tex& b = s_w[1].tex[k];
		if (a.id != b.id || a.recycled != b.recycled || a.base.m_state != b.base.m_state
			|| (static_cast<int>(a.base.m_state) == GS_TEXSTATE_CLEARED && a.base.m_clear_value.color != b.base.m_clear_value.color))
			return false;
	}
	return true;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 30000;
	static RefTC ref;
	static FastList<gs_tc_target_height> heights;
	static u64 c_mem;
	int i, copies = 0, grown = 0, alpha = 0;

	gs_util_init();
	gs_tc_target_ops_init();
	for (i = 0; i < 64; i++)
		RefLM::m_psm[i].pgs = GSVector2i(gs_psm[i].pgs.x, gs_psm[i].pgs.y);

	for (i = 0; i < n; i++)
	{
		const bool clip = rnd(2) != 0;
		make_targets(rnd(2) != 0, clip);
		s_w[0].fail_create = s_w[1].fail_create = rnd(12) == 0;
		RefTarget* const ca = &s_w[0].t[rnd(4)];
		const int ia = static_cast<int>(ca - s_w[0].t);
		int ib = (int)rnd(4);
		if (ib == ia) ib = (ib + 1) % 4;
		RefTarget* const ra = &s_w[1].t[ia];
		RefTarget* const cb = &s_w[0].t[ib];
		RefTarget* const rb = &s_w[1].t[ib];

		{
			const u32 c = rnd(1u << 31) * 2u + rnd(2);
			static const ShaderConvert convs[] = {ShaderConvert::RGB5A1_TO_FLOAT16, ShaderConvert::RGBA8_TO_FLOAT16, ShaderConvert::RGBA8_TO_FLOAT24, ShaderConvert::RGBA8_TO_FLOAT32, ShaderConvert::COPY};
			const ShaderConvert cv = convs[rnd(5)];
			const float a = gs_tc_colour_to_depth(c, static_cast<int>(cv), clip);
			const float b = RefTC::ConvertColorToDepth(c, cv);
			CHECK(!memcmp(&a, &b, sizeof(a)), "colour to depth", i);
			const int w = (int)rnd(2049), h = (int)rnd(2049);
			const float sc = rnd(2) ? (float)(1 + rnd(8)) : (float)rnd(1000) / 97.0f;
			int o[2];
			gs_tc_scale_size(o, w, h, sc);
			const GSVector2i rs = RefTC::ScaleRenderTargetSize(GSVector2i(w, h), sc);
			CHECK(o[0] == rs.x && o[1] == rs.y, "a size scaled", i);
		}

		switch (rnd(3))
		{
			case 0:
			{
				const bool scale = rnd(2) != 0;
				gs_tc_target_rt_alpha(ca, scale);
				if (scale) ra->ScaleRTAlpha(); else ra->UnscaleRTAlpha();
				alpha += !s_w[0].log.empty();
				break;
			}
			case 1:
			{
				const u32 sbw = rnd(9), dbw = rnd(9), so = rnd(40), dof = rnd(40);
				const u32 np = rnd(20) ? 1 + rnd(120) : 4096 + rnd(4);
				const ShaderConvert sh = rnd(2) ? ShaderConvert::COPY : ShaderConvert::RGBA8_TO_16_BITS;
				gs_tc_copy_pages(ca, sbw, so, cb, dbw, dof, np, static_cast<int>(sh));
				ref.CopyPages(ra, sbw, so, rb, dbw, dof, np, sh);
				copies += !s_w[0].log.empty();
				break;
			}
			default:
			{
				c_mem = ref.m_target_memory_usage = 1u << 30;
				const bool a = gs_tc_copy_rgb_from_depth(ca, cb, c_update, &c_mem, heights.C());
				const bool b = ref.CopyRGBFromDepthToColor(ra, rb);
				CHECK(a == b && c_mem == ref.m_target_memory_usage, "rgb from depth", i);
				CHECK(s_w[0].updates == s_w[1].updates, "the depth brought up to date", i);
				CHECK(same_heights(heights.C(), ref.m_target_heights.C()), "the heights remembered", i);
				grown += a && c_mem != (1u << 30);
				break;
			}
		}
		if (!(s_w[0].log == s_w[1].log) && getenv("DUMP") && s_fails < 2)
			for (int wi = 0; wi < 2; wi++)
				for (const Op& o : s_w[wi].log)
					printf("w%d k%d a%d b%d [%.9g %.9g %.9g %.9g | %.9g %.9g %.9g %.9g] sh%d f%d\n", wi, o.kind, o.a, o.b,
						o.r[0], o.r[1], o.r[2], o.r[3], o.r[4], o.r[5], o.r[6], o.r[7], o.shader, o.flags);
		CHECK(s_w[0].log == s_w[1].log, "the device work", i);
		CHECK(same_targets(), "the targets and textures left", i);
	}
	CHECK(copies > n / 10 && grown > n / 50 && alpha > n / 30, "(the cases reach every path)", 0);
	printf("  %d cases: %d page copies, %d alpha passes, %d targets grown from depth\n", n, copies, alpha, grown);
	gs_tc_target_ops_free();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
