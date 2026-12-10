/* GSTCReadback.c held to the C++ it replaced (reference.cpp): random
 * targets and sources read back over random local memory, one by one
 * and in batches past their size, with copies that fail to map; the
 * pages' read stamps and restored pages; in two worlds with a device,
 * download textures and local memory each, the C in one and the C++ in
 * the other. The device work (every copy with its rects and shader, the
 * download textures made, mapped and freed), local memory, the stamps,
 * the restored pages and the targets' drawn areas are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCReadback.h"
#include "GS/Renderers/Common/GSDeviceBase.h"

GSDevice* g_ref_device;
gs_local_memory* g_ref_mem;
int g_ref_hpo;
bool g_ref_partial;

static void quiet(enum retro_log_level, const char*, ...) {}
retro_log_printf_t log_cb = quiet;
/* GSTCSurface.c's, which these do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }

static int s_fails;
static unsigned long long s_rng = 29;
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
	int id;
};
struct Dl
{
	gs_download_texture base;
	World* w;
	int id;
	u32 bpp;
	std::vector<u8> buf;
};
#define NT 10
#define NX 64
struct World
{
	alignas(32) unsigned char dev[sizeof(GSDevice)];
	gs_device_ops ops;
	gs_download_texture_ops dops;
	Tex tex[NX];
	int made;
	Dl dl[NX];
	int dl_made;
	bool map_ok, create_ok;
	std::vector<long long> log;
	RefTarget t[NT];
	RefSource s;
	alignas(32) gs_local_memory mem; /* (the C++ local memory's alignment) */
};
static World s_w[2];
static RefTC s_ref;
static gs_tc_readback s_rb;

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static int tid(const void* t) { return t ? reinterpret_cast<const Tex*>(t)->id : -1; }
static void lg(World* w, long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0, long long f = 0, long long g = 0)
{
	const long long v[7] = {a, b, c, d, e, f, g};
	w->log.insert(w->log.end(), v, v + 7);
}
static long long rk(const gs_texture_rect* r) { return ((long long)r->left << 48) ^ ((long long)r->top << 32) ^ ((long long)r->right << 16) ^ r->bottom; }
static long long fk(float f) { u32 u; memcpy(&u, &f, 4); return u; }

static void dl_free(gs_download_texture* t) { Dl* d = reinterpret_cast<Dl*>(t); lg(d->w, 20, d->id); }
static void dl_copy(gs_download_texture* t, const gs_texture_rect* drc, gs_texture* s, const gs_texture_rect* src, u32 level, int packed)
{
	Dl* d = reinterpret_cast<Dl*>(t);
	lg(d->w, 21, d->id, rk(drc), tid(s), rk(src), level, packed);
	/* (what the copy brings, made of where it came from, its rows packed
	 * to its width as the transfer pitch has them) */
	const size_t pitch = (size_t)(drc->right - drc->left) * d->bpp;
	for (int y = drc->top; y < drc->bottom; y++)
		for (int x = drc->left; x < drc->right; x++)
		{
			const u32 v = (u32)(tid(s) * 2654435761u) ^ (u32)((src->left + x - drc->left) * 40503u) ^ (u32)((src->top + y - drc->top) * 2246822519u);
			memcpy(&d->buf[(size_t)(y - drc->top) * pitch + (size_t)(x - drc->left) * d->bpp], &v, d->bpp);
		}
}
static int dl_map(gs_download_texture* t, const gs_texture_rect* rc)
{
	Dl* d = reinterpret_cast<Dl*>(t);
	lg(d->w, 22, d->id, rk(rc), d->w->map_ok);
	if (!d->w->map_ok)
		return 0;
	d->base.m_map_pointer = d->buf.data();
	d->base.m_current_pitch = (u32)(rc->right - rc->left) * d->bpp;
	return 1;
}
static void dl_unmap(gs_download_texture* t) { Dl* d = reinterpret_cast<Dl*>(t); lg(d->w, 23, d->id); }
static void dl_flush(gs_download_texture* t) { Dl* d = reinterpret_cast<Dl*>(t); lg(d->w, 24, d->id); }

static void* op_create_dl(gs_device* dev, u32 w, u32 h, unsigned format)
{
	World* const wd = world_of(dev);
	lg(wd, 25, w, h, format, wd->create_ok);
	if (!wd->create_ok)
		return nullptr;
	Dl* d = &wd->dl[wd->dl_made % NX];
	d->w = wd;
	d->id = ++wd->dl_made;
	memset(&d->base, 0, sizeof(d->base));
	d->base.m_ops = &wd->dops;
	d->base.m_width = w;
	d->base.m_height = h;
	d->base.m_format = static_cast<decltype(d->base.m_format)>(format);
	d->bpp = format == GS_TEX_UINT16 ? 2 : 4;
	d->buf.assign((size_t)w * h * d->bpp, 0xEE);
	return &d->base;
}
static Tex* make_tex(World* w, int x, int y, unsigned format)
{
	Tex* t = &w->tex[w->made % NX];
	memset(t, 0, sizeof(*t));
	t->id = 1000 + w->made++;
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
	lg(wd, 26, w, h, format, clear, wd->create_ok);
	return wd->create_ok ? &make_tex(wd, w, h, format)->base : nullptr;
}
void gs_device_recycle(gs_device* dev, gs_texture* t) { lg(world_of(dev), 27, tid(t)); }
/* (the palette map's, which these do not reach) */
gs_texture* gs_device_create_texture(gs_device*, int, int, int, unsigned, bool) { return nullptr; }
}
static void op_stretch(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, int shader, bool linear)
{
	lg(world_of(d), 28, tid(s), tid(t), (fk(sr->x) << 32) ^ fk(sr->y), (fk(sr->z) << 32) ^ fk(sr->w),
		(fk(dr->x) << 32 ^ fk(dr->y)) ^ (fk(dr->z) << 16) ^ fk(dr->w), shader * 2 + linear);
}

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16, PSMZ16S, PSMT8};

static void make_targets()
{
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.stretch_rect = op_stretch;
		w->ops.create_download_texture = op_create_dl;
		w->dops.free = dl_free;
		w->dops.copy_from_texture = dl_copy;
		w->dops.map = dl_map;
		w->dops.unmap = dl_unmap;
		w->dops.flush = dl_flush;
		reinterpret_cast<gs_device*>(w->dev)->m_ops = &w->ops;
	}
	s_ref.m_dst[0].clear();
	s_ref.m_dst[1].clear();
	for (int k = 0; k < NT; k++)
	{
		unsigned s[20];
		for (int j = 0; j < 20; j++)
			s[j] = rnd(1u << 30);
		const u32 psm = s_psms[s[0] % 9];
		for (int wi = 0; wi < 2; wi++)
		{
			RefTarget& t = s_w[wi].t[k];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.id = k;
			t.m_type = (psm >= PSMZ32 && psm <= PSMZ16S) || s[1] % 7 == 0 ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
			t.m_TEX0.PSM = psm;
			t.m_TEX0.TBP0 = s[2] % 16384;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_scale = s[4] % 3 == 0 ? 1.0f : s[4] % 3 == 1 ? 2.0f : 1.5f;
			t.m_half_pixel_shift = s[4] % 2;
			t.m_unscaled_size.x = s[5] % 25 == 0 ? 2560 : 64 * (1 + (int)(s[5] % 8));
			t.m_unscaled_size.y = s[5] % 25 == 0 ? 64 : 32 * (1 + (int)(s[6] % 10));
			/* (mostly as wide as the target, as a buffer is; now and then
			 * one past 2048, which a transfer cannot write) */
			t.m_TEX0.TBW = s[3] % 3 ? (u32)(t.m_unscaled_size.x / 64) + s[3] % 2 : s[3] % 9;
			t.m_drawn_since_read = s[7] % 3 ? GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y)
			                                : GSVector4i((int)(s[8] % 64), (int)(s[8] >> 8) % 64, (int)(s[9] % 300), (int)(s[9] >> 10) % 200);
			t.m_valid_rgb = s[10] % 4 != 0;
			t.m_valid_alpha_low = s[10] % 2;
			t.m_valid_alpha_high = s[10] % 3 == 0;
			t.m_rt_alpha_scale = s[11] % 3 == 0;
			t.m_last_draw = (int)(s[12] % 50);
			t.m_texture = s[13] % 15 ? reinterpret_cast<GS_TC_TEX*>(&make_tex(&s_w[wi], (int)(t.m_unscaled_size.x * t.m_scale),
				(int)(t.m_unscaled_size.y * t.m_scale), GS_TEX_COLOR)->base) : nullptr;
			if (s[14] % 4 == 0)
			{
				GSDirtyRect dr;
				memset(&dr, 0, sizeof(dr));
				dr.r = GSVector4i((int)(s[15] % 300), (int)(s[15] >> 10) % 200, 0, 0);
				dr.r.z = dr.r.x + 1 + (int)(s[16] % 100);
				dr.r.w = dr.r.y + 1 + (int)(s[16] >> 10) % 100;
				dr.psm = psm;
				dr.bw = t.m_TEX0.TBW;
				dr.rgba._u32 = 1u + s[17] % 15;
				gs_dirty_rect_list_push(&t.m_dirty, &dr);
			}
		}
		s_ref.m_dst[s_w[1].t[k].m_type].InsertFront(&s_w[1].t[k]);
	}
}

static GSVector4i rand_rect(const RefTarget& t)
{
	if (rnd(4) == 0)
		return GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y);
	const int x = (int)rnd(600), y = (int)rnd(400);
	return GSVector4i(x, y, x + (int)rnd(200), y + (int)rnd(150));
}

static unsigned long long mem_hash(const gs_local_memory* m)
{
	const unsigned long long* p = reinterpret_cast<const unsigned long long*>(m->m_vm8);
	unsigned long long h = 0;
	for (size_t i = 0; i < 4 * 1024 * 1024 / 8; i++)
		h = (h ^ p[i]) * 1099511628211ull + (h >> 31);
	return h;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 6000;
	int i, hits[8] = {0, 0, 0, 0, 0, 0, 0, 0};

	gs_util_init();
	for (int wi = 0; wi < 2; wi++)
		if (!gs_local_memory_init(&s_w[wi].mem))
			return printf("FAIL: no local memory\n"), 1;
	{
		u32 x = 77;
		for (size_t j = 0; j < 1024 * 1024; j++)
		{
			x = x * 1664525u + 1013904223u;
			reinterpret_cast<u32*>(s_w[0].mem.m_vm8)[j] = reinterpret_cast<u32*>(s_w[1].mem.m_vm8)[j] = x;
		}
	}
	gs_tc_readback_init(&s_rb);
	s_ref.ClearPageReadDraws();
	memset(s_ref.m_restored_pages, 0, sizeof(s_ref.m_restored_pages));
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
	g_ref_mem = &s_w[1].mem;
	s_rb.mem = &s_w[0].mem;

	for (i = 0; i < n; i++)
	{
		if (i % 6 == 0)
			make_targets();
		/* (restored pages emptied now and then: they only gather) */
		if (i % 50 == 0)
		{
			memset(s_rb.restored, 0, sizeof(s_rb.restored));
			memset(s_ref.m_restored_pages, 0, sizeof(s_ref.m_restored_pages));
		}
		g_ref_hpo = s_rb.half_pixel_offset = (int)rnd(GS_HPO_COUNT);
		g_ref_partial = s_rb.partial = rnd(3) != 0;
		s_w[0].map_ok = s_w[1].map_ok = rnd(12) != 0;
		s_w[0].create_ok = s_w[1].create_ok = rnd(25) != 0;
		const int k = (int)rnd(NT);
		const unsigned op = rnd(10);
		bool a = false, b = false;
		if (op < 3)
		{
			const GSVector4i r = rand_rect(s_w[0].t[k]);
			a = gs_tc_read(&s_rb, &s_w[0].t[k], r.v);
			b = s_ref.Read(&s_w[1].t[k], r);
			hits[0] += a;
		}
		else if (op < 6)
		{
			/* a batch: some reads, past its size at times, then stored */
			static gs_tc_read_batch cb;
			static RefTC::ReadBatch rbt;
			cb.count = cb.shared_used = 0;
			rbt.count = rbt.shared_used = 0;
			const int reads = 1 + (int)rnd(rnd(4) ? 4 : 24);
			for (int j = 0; j < reads; j++)
			{
				const int kk = (int)rnd(NT);
				const GSVector4i r = rand_rect(s_w[0].t[kk]);
				const u32 ch = rnd(3) ? 0xfu : rnd(16);
				const bool qa = gs_tc_read_batch_queue(&s_rb, &cb, &s_w[0].t[kk], r.v, ch);
				const bool qb = s_ref.ReadBatchQueue(&rbt, &s_w[1].t[kk], r, ch);
				CHECK(qa == qb, "a read queued", i);
				hits[1] += qa;
				/* (the drawn area retired, as the cache does on queueing:
				 * what a failed store puts back) */
				if (qa && rnd(2))
				{
					const GSVector4i d = rnd(2) ? GSVector4i::zero() : GSVector4i((int)rnd(64), (int)rnd(64), 64 + (int)rnd(400), 64 + (int)rnd(300));
					s_w[0].t[kk].m_drawn_since_read = s_w[1].t[kk].m_drawn_since_read = d;
				}
			}
			gs_tc_read_batch_store(&s_rb, &cb);
			s_ref.ReadBatchStore(&rbt);
			a = b = true;
		}
		else if (op < 7)
		{
			/* a source's texture read back */
			Tex* const t0 = make_tex(&s_w[0], 32 << rnd(4), 32 << rnd(4), GS_TEX_COLOR);
			Tex* const t1 = make_tex(&s_w[1], t0->base.m_size.x, t0->base.m_size.y, GS_TEX_COLOR);
			for (int wi = 0; wi < 2; wi++)
			{
				memset(static_cast<gs_tc_source*>(&s_w[wi].s), 0, sizeof(gs_tc_source));
				s_w[wi].s.m_TEX0 = s_w[0].t[k].m_TEX0;
				s_w[wi].s.m_base_block = s_w[wi].s.m_TEX0.TBP0;
				s_w[wi].s.m_block_shift = 14;
				s_w[wi].s.m_TEX0.PSM = PSMCT32;
				s_w[wi].s.m_texture = rnd(10) ? reinterpret_cast<GS_TC_TEX*>(&(wi ? t1 : t0)->base) : nullptr;
			}
			s_w[1].s.m_texture = s_w[0].s.m_texture ? reinterpret_cast<GS_TC_TEX*>(&t1->base) : nullptr;
			const GSVector4i r((int)rnd(100), (int)rnd(100), (int)rnd(400), (int)rnd(400));
			gs_tc_read_source(&s_rb, &s_w[0].s, r.v);
			s_ref.Read(&s_w[1].s, r);
			hits[2]++;
		}
		else if (op < 8)
		{
			GIFRegTEX0 T = s_w[0].t[k].m_TEX0;
			T.PSM = s_psms[rnd(8)];
			const GSVector4i r = rand_rect(s_w[0].t[k]);
			const int draw = (int)rnd(60);
			const u32 ch = rnd(16);
			gs_tc_page_reads_stamp(&s_rb, &T, r.v, draw, ch);
			s_ref.StampPageReadDraws(T, r, draw, ch);
			if (rnd(30) == 0)
			{
				gs_tc_page_reads_clear(&s_rb);
				s_ref.ClearPageReadDraws();
			}
			hits[3]++;
		}
		else
		{
			if (rnd(3) == 0)
			{
				u32 changed[GS_MAX_PAGES / 32];
				for (u32 j = 0; j < GS_MAX_PAGES / 32; j++)
					changed[j] = rnd(6) ? 0 : 1u << rnd(32);
				gs_tc_pages_restored(&s_rb, changed);
				s_ref.MemRestored(changed);
			}
			else if (rnd(2))
			{
				gs_fast_list* const lists[2] = {s_ref.m_dst[0].C(), s_ref.m_dst[1].C()};
				/* (the C walks the same targets, as the other world's) */
				gs_tc_pages_restored_targets(&s_rb, lists);
				s_ref.TargetsRestored();
			}
			const u32 bp = rnd(16384), bw = rnd(10), psm = s_psms[rnd(8)];
			const GSVector4i r((int)rnd(400), (int)rnd(300), (int)rnd(800), (int)rnd(600));
			a = gs_tc_take_restored_pages(&s_rb, bp, bw, psm, r.v);
			b = s_ref.TakeRestoredPages(bp, bw, psm, r);
			hits[4] += a;
		}
		CHECK(a == b, "what each answered", i);
		CHECK(s_w[0].log == s_w[1].log, "the device work", i);
		CHECK(!memcmp(s_rb.page_read_draw, s_ref.m_page_read_draw, sizeof(s_ref.m_page_read_draw)), "the pages' read stamps", i);
		CHECK(!memcmp(s_rb.restored, s_ref.m_restored_pages, sizeof(s_ref.m_restored_pages)), "the restored pages", i);
		for (int kk = 0; kk < NT; kk++)
			CHECK(s_w[0].t[kk].m_drawn_since_read.eq(s_w[1].t[kk].m_drawn_since_read), "a target's drawn area", i);
		if (i % 64 == 63 || i == n - 1)
			CHECK(mem_hash(&s_w[0].mem) == mem_hash(&s_w[1].mem), "local memory", i);
		hits[5] += !s_w[0].log.empty();
		s_w[0].log.clear();
		s_w[1].log.clear();
	}
	CHECK(hits[0] > n / 30 && hits[1] > n / 10 && hits[2] > n / 20 && hits[3] > n / 20 && hits[4] > n / 100, "(the cases reach every path)", 0);
	printf("  %d cases: %d reads, %d queued in batches, %d of sources, %d stamps, %d restored pages taken\n", n, hits[0], hits[1],
		hits[2], hits[3], hits[4]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
