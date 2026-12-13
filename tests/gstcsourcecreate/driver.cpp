/* GSTCSourceCreate.c held to the C++ it replaced (reference.cpp): random
 * sources made for random draws' textures - from a target's pages
 * gathered, at an offset in it (sampled in place, its region the offset,
 * a region clamp behind it kept), the whole target sampled in place or
 * copied, its depth converted, its pixels made indices (scaled or not),
 * half of it (the Snowblind engine), the alpha rescaled on the way; or
 * from local memory, the targets missed there invalidated, the hash
 * cache's texture or one made (indices for the GPU's palette), the
 * parked targets read first - kept for the draw or put in the map, in
 * two worlds, the C in one and the C++ in the other. Everything each did
 * (the device's calls, rectangles to the bit), what it made field by
 * field, the memory counted, the targets and the source map are
 * compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCSources.h"
#include "GS/GSDrawQuery.h"
#include <libretro.h>

int g_ref_mipmap_mode;
bool g_ref_gpu_palette;
const u32* g_ref_clut;
RefDevice g_ref_device;
RefRenderer g_ref_renderer;

static int s_fails;
static unsigned long long s_rng = 61;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 6
#define NC 6
#define NH 3
struct World
{
	std::vector<long long> log;
	RefTarget t[NT];
	gs_texture ttex[NT];
	gs_texture made[NC];
	int nmade;
	gs_tc_hash_entry hash[NH];
	gs_tc_source_map& map = *new gs_tc_source_map;
	int shuffle_calls, fz_calls, share_calls, make_calls, hash_calls;
};
static World s_w[2];
static int s_cur;
static RefTC* s_ref;
static gs_tc_sources_env s_env;
static gs_tc_drop_env s_denv;
static gs_tc_hash_read s_rd;
static gs_tc_source* s_ctemp;
static u64 s_cmem;
static u32 s_clut[256];
static gs_texture s_gpu_clut;
static unsigned s_seed;
static bool s_check_gather;
static u64 s_gather_area;

void RefLog(long long a, long long b, long long c, long long d, long long e)
{
	const long long v[5] = {a, b, c, d, e};
	s_w[s_cur].log.insert(s_w[s_cur].log.end(), v, v + 5);
}
static void logw(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0) { RefLog(a, b, c, d, e); }
long long RefRect(const int* r) { return (((r[0] * 4096ll + r[1]) * 4096ll + r[2]) * 4096ll) + r[3]; }
long long RefF4(const float* f)
{
	unsigned long long h = 1469598103934665603ull;
	for (int k = 0; k < 4; k++)
	{
		u32 b;
		memcpy(&b, &f[k], 4);
		h = (h ^ b) * 1099511628211ull;
	}
	return (long long)h;
}
long long RefTargetId(const gs_tc_target* t)
{
	if (!t)
		return -1;
	for (int wi = 0; wi < 2; wi++)
		for (int k = 0; k < NT; k++)
			if (t == static_cast<const gs_tc_target*>(&s_w[wi].t[k]))
				return k;
	return -2;
}
long long RefTexId(const void* t)
{
	if (!t)
		return -1;
	for (int wi = 0; wi < 2; wi++)
	{
		for (int k = 0; k < NT; k++)
			if (t == &s_w[wi].ttex[k])
				return k;
		for (int k = 0; k < NC; k++)
			if (t == &s_w[wi].made[k])
				return 100 + k;
		if (t == &s_gpu_clut)
			return 50;
		for (int k = 0; k < NH; k++)
			if (t == (const void*)&s_w[wi].hash[k])
				return 60 + k;
	}
	return -2;
}
static long long hash_id(const gs_tc_hash_entry* h)
{
	for (int wi = 0; wi < 2; wi++)
		for (int k = 0; k < NH; k++)
			if (h == &s_w[wi].hash[k])
				return k;
	return h ? -2 : -1;
}

/* --- the renderer and the rest, alike in both worlds, call by call --- */
bool RefRenderer::TestChannelShuffle(RefTarget* t)
{
	const bool r = ((s_seed >> (s_w[s_cur].shuffle_calls++ % 8)) & 7) == 0;
	logw(60, RefTargetId(t), r);
	return r;
}
bool RefRenderer::IsTBPFrameOrZ(u32 tbp, bool frame_only)
{
	const bool r = ((s_seed >> (8 + (tbp + s_w[s_cur].fz_calls++) % 7)) & 3) == 0;
	logw(61, tbp * 2 + frame_only, r);
	return r;
}
bool RefRenderer::ChannelsSharedTEX0FRAME()
{
	const bool r = ((s_seed >> (16 + s_w[s_cur].share_calls++ % 4)) & 1) != 0;
	logw(62, r);
	return r;
}
gs_tc_hash_entry* RefTC::LookupHashCache(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, bool& paltex, const u32* clut, const GSVector2i* lod, GSTCSourceRegion region)
{
	logw(55);
	return gs_tc_hash_lookup(nullptr, nullptr, &TEX0, &TEXA, &paltex, clut, lod ? lod->v : nullptr, region);
}

static gs_texture* make_tex(int w, int h, unsigned fmt)
{
	World* const wd = &s_w[s_cur];
	if (((s_seed >> (20 + wd->make_calls++ % 6)) & 15) == 0 || wd->nmade == NC)
		return nullptr;
	gs_texture* const t = &wd->made[wd->nmade++];
	memset(t, 0, sizeof(*t));
	t->m_size.x = w;
	t->m_size.y = h;
	t->m_format = static_cast<GSTextureFormatKind>(fmt);
	return t;
}

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

static void dev_copy_rect(gs_device*, gs_texture* s, gs_texture* d, const gs_recti* r, u32 x, u32 y)
{
	if (s_check_gather)
	{
		CHECK(r->x >= 0 && r->y >= 0 && r->z <= s->m_size.x && r->w <= s->m_size.y, "gather source bounds", 0);
		CHECK((u64)x + r->z - r->x <= (u64)d->m_size.x && (u64)y + r->w - r->y <= (u64)d->m_size.y, "gather destination bounds", 0);
		s_gather_area += (u64)(r->z-r->x)*(u64)(r->w-r->y);
	}
	logw(51, RefTexId(s) * 100 + RefTexId(d), RefRect(&r->x), x, y);
}
static void dev_stretch_rect(gs_device*, gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr, int shader, bool linear)
{
	if (s_check_gather)
	{
		CHECK(sr->x >= 0 && sr->y >= 0 && sr->z <= 1 && sr->w <= 1, "gather normalized source bounds", 0);
		CHECK(dr->x >= 0 && dr->y >= 0 && dr->z <= d->m_size.x && dr->w <= d->m_size.y, "gather stretch destination bounds", 0);
		s_gather_area += (u64)((dr->z-dr->x)*(dr->w-dr->y));
	}
	logw(50, RefTexId(s) * 100 + RefTexId(d), RefF4(&sr->x), RefF4(&dr->x), shader * 2 + linear);
}
static void dev_convert_indexed(gs_device*, gs_texture* s, float scale, u32 x, u32 y, u32 sbw, u32 spsm, gs_texture* d, u32 dbw, u32 dpsm)
{
	float f[4] = {scale, 0, 0, 0};
	logw(52, RefTexId(s) * 100 + RefTexId(d), RefF4(f), x * 100000ll + y, (sbw * 64ll + spsm) * 100000 + dbw * 64 + dpsm);
}
static gs_device_ops s_ops;
static gs_device s_dev;

extern "C" {
/* (the merge's local memory reads, which this does not reach) */
GSLocalMemoryPsm gs_lm_psm_table[64];
gs_device* g_gs_device_c = &s_dev;
gs_texture* gs_device_create_render_target(gs_device*, int w, int h, unsigned format, bool clear)
{
	logw(56, w, h, format * 2 + clear);
	return make_tex(w, h, format);
}
gs_texture* gs_device_create_texture(gs_device*, int w, int h, int levels, unsigned format, bool prefer_reuse)
{
	logw(57, w * 10000ll + h, levels, format * 2 + prefer_reuse);
	return make_tex(w, h, format);
}
int gs_device_mipmap_levels_for_size(int w, int h)
{
	int n = 1;
	while ((w | h) > 1)
	{
		w >>= 1;
		h >>= 1;
		n++;
	}
	return n;
}
void gs_device_recycle(gs_device*, gs_texture* t) { logw(58, RefTexId(t)); }
void gs_tc_palette_release(gs_tc_palette*) {}
void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale)
{
	logw(22, RefTargetId(t) + (scale ? 1000 : 0));
	/* (its texture made over, as the real one does) */
	t->m_texture = reinterpret_cast<GS_TC_TEX*>(&s_w[s_cur].made[NC - 1]);
	t->m_rt_alpha_scale = false;
}
void gs_tc_invalidate_type(const gs_tc_drop_env* e, int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only, const gs_tc_target* keep)
{
	CHECK(s_cur == 1 || (e == &s_denv && !keep), "the invalidation's cache", 0);
	logw(54, type, bp * 100 + write_psm, write_fbmsk, dirty_only);
}
void gs_tc_park_flush(gs_tc_park* p, gs_tc_drop* d, u32 bp, u32 end_bp, const gs_tc_drop_env* env)
{
	CHECK(p == s_env.park && d == s_env.drop && env == &s_denv, "the park's cache", 0);
	logw(53, bp, end_bp);
}
gs_tc_hash_entry* gs_tc_hash_lookup(gs_tc_hash_cache* c, const gs_tc_hash_read* rd, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA,
	bool* paltex, const u32* clut, const int* lod, gs_tc_region region)
{
	CHECK(s_cur == 1 || (c == s_env.hash && rd && rd->q && rd->mem == s_rd.mem), "the hash cache's read", 0);
	logw(59, (long long)TEX0->U64, (long long)TEXA->U64 * 2 + *paltex, (lod ? lod[0] * 31 + lod[1] : 5) * 2 + (clut != nullptr),
		(long long)region.bits);
	const unsigned k = (s_seed >> (24 + s_w[s_cur].hash_calls++ % 4)) & 7;
	if (k == 1)
		*paltex = !*paltex;
	return k < 4 ? nullptr : &s_w[s_cur].hash[k % NH];
}
void gs_tc_source_attach_palette(gs_tc_source*, gs_tc_palette_map*, const u32* clut, u16 pal, bool need, bool minmax)
{
	logw(27, pal, need, minmax, clut == s_clut);
}
void gs_tc_source_attach_gpu_clut(gs_tc_source*, GS_TC_TEX* gpu_clut) { logw(36, RefTexId(gpu_clut)); }
void gs_tc_source_set_pages(gs_tc_source*, gs_local_memory*, int) { logw(24); }
void gs_tc_hash_release(gs_tc_hash_entry*) {}
void gs_tc_source_update(gs_tc_source*, const int*, int, const gs_tc_hash_read*) {}
void gs_tc_target_apply_dirty(gs_tc_target*) {}
void gs_tc_invalidate_sources_from_target(const gs_tc_target*) {}
bool gs_tc_full_rect_dirty_mask(gs_tc_target*, u32) { return false; }
bool gs_tc_target_resize_texture_ex(gs_tc_target*, int, int, bool) { return true; }
bool gs_tc_copy_rgb_from_depth(gs_tc_target*, gs_tc_target*, void (*)(gs_tc_target*), u64*, gs_fast_list*) { return true; }
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory*, const gs_offset*, const int*, u8*, int, const GIFRegTEXA*) {}
}
static void c_update(gs_tc_target* t) { logw(20, RefTargetId(t)); }
static bool c_frame_or_z(void*, u32 tbp) { return g_ref_renderer.IsTBPFrameOrZ(tbp); }
static bool c_frame_shares(void*, u32 tbp) { return g_ref_renderer.IsTBPFrameOrZ(tbp, true) && g_ref_renderer.ChannelsSharedTEX0FRAME(); }
static bool c_shuffle(void*, gs_tc_target* t) { return g_ref_renderer.TestChannelShuffle(static_cast<RefTarget*>(t)); }
static u32 c_frame_block(void*) { return g_ref_renderer.ctx.FRAME.block; }
static u32 c_zbuf_block(void*) { return g_ref_renderer.ctx.ZBUF.block; }
static u32 c_fbmsk(void*) { return g_ref_renderer.ctx.FRAME.FBMSK; }
static void c_draw_query(void*, gs_draw_query* q)
{
	memset(q, 0, sizeof(*q));
	logw(55);
}

static const u32 s_tpsms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16};
static const u32 s_spsms[] = {PSMCT32, PSMCT24, PSMCT16, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMZ32, PSMZ16};

static GIFRegTEX0 tex0(u32 bp, u32 bw, u32 psm, u32 tw, u32 th)
{
	GIFRegTEX0 t;
	t.U64 = 0;
	t.TBP0 = bp;
	t.TBW = bw;
	t.PSM = psm;
	t.TW = tw;
	t.TH = th;
	return t;
}

static void make_world(u32 base)
{
	unsigned seed[NT][10];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 10; j++)
			seed[k][j] = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const u32 p = s_tpsms[s[0] % 8];
			static const float scales[] = {1.0f, 2.0f, 1.5f, 3.0f};
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.m_type = gs_psm[p].depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
			t.m_TEX0 = tex0((base + (s[1] % 4) * 32) & 0x3fff, 1 + s[2] % 10, p, 0, 0);
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_unscaled_size.x = 64 * (1 + (int)(s[3] % 8));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[4] % 12));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_scale = scales[s[5] % 4];
			t.m_32_bits_fmt = s[6] & 1;
			t.m_rt_alpha_scale = (s[6] >> 1) % 3 == 0;
			t.m_alpha_min = (int)(s[7] % 256);
			t.m_alpha_max = (int)((s[7] >> 8) % 256);
			gs_texture& tx = w->ttex[k];
			memset(&tx, 0, sizeof(tx));
			/* (bigger than the target, smaller now and then, or none) */
			tx.m_size.x = (int)ceilf(t.m_unscaled_size.x * t.m_scale) + (s[8] % 4 == 0 ? 64 : s[8] % 4 == 1 ? -1 - (int)(s[9] % 16) : 0);
			tx.m_size.y = (int)ceilf(t.m_unscaled_size.y * t.m_scale) + (s[8] % 5 == 0 ? 32 : s[8] % 5 == 1 ? -1 : 0);
			if (s[9] % 23 == 0)
				tx.m_size.x = 0;
			tx.m_format = GSTextureFormatKind::Color;
			t.m_texture = static_cast<GSTexture*>(&tx);
		}
		for (int k = 0; k < NH; k++)
		{
			memset(&w->hash[k], 0, sizeof(w->hash[k]));
			w->hash[k].texture = reinterpret_cast<GS_TC_TEX*>(&w->hash[k]);
			w->hash[k].alpha_minmax.min = (u8)(10 * k);
			w->hash[k].alpha_minmax.max = (u8)(200 + k);
			w->hash[k].valid_alpha_minmax = k & 1;
		}
		w->nmade = 0;
		w->shuffle_calls = w->fz_calls = w->share_calls = w->make_calls = w->hash_calls = 0;
		w->log.clear();
	}
}

static void sig_source(std::vector<long long>& v, const gs_tc_source* s)
{
	if (!s)
	{
		v.push_back(-1);
		return;
	}
	u32 sc;
	memcpy(&sc, &s->m_scale, 4);
	const long long a[] = {(long long)s->m_TEX0.U64, (long long)s->m_TEXA.U64, RefTexId(s->m_texture), sc, s->m_unscaled_size.x,
		s->m_unscaled_size.y, s->m_shared_texture, s->m_target, s->m_target_direct, s->m_scaled_indexed,
		RefTargetId(reinterpret_cast<const gs_tc_target*>(s->m_from_target)), (long long)s->m_from_target_TEX0.U64, s->m_32_bits_fmt,
		RefRect(s->m_valid_rect.v), s->m_end_block, (long long)s->m_region.bits, s->m_valid_alpha_minmax, s->m_alpha_minmax.min,
		s->m_alpha_minmax.max, s->m_lod.x, s->m_lod.y, hash_id(s->m_from_hash_cache), s->m_alive};
	v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
}

static void sig_world(std::vector<long long>& v, int wi)
{
	World* const w = &s_w[wi];
	for (int k = 0; k < NT; k++)
	{
		const RefTarget& t = w->t[k];
		v.push_back(t.m_half_pixel_shift);
		v.push_back(RefTexId(t.m_texture));
		v.push_back(t.m_rt_alpha_scale);
	}
	v.push_back(w->map.count);
}

static void keep_source(gs_tc_source*) {}

/* The device callbacks independently check bounds and exact written area.
 * The allocation is smaller than a page in either or both dimensions. */
static void gather_fragments()
{
	static const int scales[3] = {1,2,8};
	int si, alpha, tw, th, width, height, scale, cases = 0;
	gs_tc_source_args a;
	gs_tc_source* src;
	RefTarget* t;
	gs_tc_region region;
	u64 memory;
	s_check_gather = true;
	for (si=0;si<3;si++)
		for (alpha=0;alpha<2;alpha++)
			for (tw=0;tw<=7;tw++)
				for (th=0;th<=7;th++)
				{
					make_world(4096);
					s_seed = 0x3fffffffu; s_cur=0; s_ctemp=nullptr; s_cmem=1000000;
					scale=scales[si]; width=1<<tw; height=1<<th;
					t=&s_w[0].t[0];
					t->m_TEX0=tex0(4096,10,PSMCT32,0,0); t->m_base_block=4096;
					t->m_end_block=gs_psm_end_block(4096,10,PSMCT32,640,224);
					t->m_unscaled_size.x=640;t->m_unscaled_size.y=224;t->m_scale=(float)scale;
					t->m_rt_alpha_scale=alpha!=0;t->m_32_bits_fmt=true;
					s_w[0].ttex[0].m_size.x=640*scale;s_w[0].ttex[0].m_size.y=224*scale;
					memset(&a,0,sizeof(a));a.TEX0=tex0(4096+15*32,1,PSMCT32,tw,th);
					a.r[2]=width;a.r[3]=height;
					region=gs_tc_region_create(a.TEX0,a.CLAMP);s_gather_area=0;
					src=gs_tc_create_source(&s_env,&a,t,false,0,0,1,region,nullptr);
					CHECK(src != nullptr,"gather source made",cases);
					CHECK(s_gather_area == (u64)width*height*scale*scale,"gather exact destination area",cases);
					if(src)
					{
						CHECK(src->m_unscaled_size.x==width && src->m_unscaled_size.y==height,"gather native dimensions",cases);
						gs_tc_source_map_remove_all(&s_w[0].map,keep_source);
						src->m_shared_texture=true;memory=0;gs_tc_source_delete(src,&memory);
					}
					cases++;
				}
	s_check_gather=false;
	printf("  page fragments: %d cases, exact coverage and bounds\n",cases);
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 40000;
	int i, hits[8] = {0};
	static RefTC ref = {{s_w[1].map}, 0, nullptr};

	s_ref = &ref;
	gs_util_init();
	for (int j = 0; j < 256; j++)
		s_clut[j] = j * 0x01010101u;
	gs_tc_source_pool_init(sizeof(gs_tc_source), 4);
	for (int wi = 0; wi < 2; wi++)
		gs_tc_source_map_init(&s_w[wi].map);
	s_ops.copy_rect = dev_copy_rect;
	s_ops.stretch_rect = dev_stretch_rect;
	s_ops.convert_to_indexed_texture = dev_convert_indexed;
	s_dev.m_ops = &s_ops;

	s_env.src = &s_w[0].map;
	s_env.drop_env = &s_denv;
	s_env.palettes = reinterpret_cast<gs_tc_palette_map*>(&s_denv);
	s_env.clut = s_clut;
	s_env.rd = &s_rd;
	s_rd.mem = reinterpret_cast<gs_local_memory*>(&s_rd);
	s_env.temporary = &s_ctemp;
	s_env.source_memory = &s_cmem;
	s_env.update_target = c_update;
	s_env.hash = reinterpret_cast<gs_tc_hash_cache*>(&s_rd);
	s_env.park = reinterpret_cast<gs_tc_park*>(&s_ops);
	s_env.drop = reinterpret_cast<gs_tc_drop*>(&s_dev);
	s_env.frame_or_z = c_frame_or_z;
	s_env.frame_block = c_frame_block;
	s_env.zbuf_block = c_zbuf_block;
	s_env.frame_fbmsk = c_fbmsk;
	s_env.frame_shares_texture = c_frame_shares;
	s_env.channel_shuffle = c_shuffle;
	s_env.draw_query = c_draw_query;
	g_ref_clut = s_clut;
	gather_fragments();

	for (i = 0; i < n; i++)
	{
		const u32 base = rnd(40) << 5;
		make_world(base);
		s_seed = rnd(1u << 30);
		g_ref_mipmap_mode = s_rd.mipmap_mode = (int)rnd(3);
		g_ref_gpu_palette = s_env.gpu_palette = rnd(2);
		g_ref_device.features.indexed4_conversion = s_env.indexed4 = rnd(2);
		g_ref_renderer.ctx.FRAME.block = rnd(3) ? base : rnd(0x4000);
		g_ref_renderer.ctx.ZBUF.block = rnd(3) ? base + 32 : rnd(0x4000);
		g_ref_renderer.ctx.FRAME.FBMSK = rnd(2) ? 0 : 0xff000000u;

		/* the texture and where it is read from */
		const int ti = (int)rnd(NT);
		const bool with_dst = rnd(4) != 0;
		const RefTarget& T = s_w[0].t[ti];
		const u32 psm = rnd(2) ? T.m_TEX0.PSM : s_spsms[rnd(9)];
		const GIFRegTEX0 TEX0 = tex0((T.m_TEX0.TBP0 + (rnd(3) ? 0 : 32 * rnd(4))) & 0x3fff, rnd(3) ? T.m_TEX0.TBW : 1 + rnd(10), psm,
			3 + rnd(8), 3 + rnd(8));
		GIFRegTEXA TEXA;
		TEXA.U64 = 0;
		TEXA.TA0 = rnd(256);
		TEXA.TA1 = rnd(256);
		TEXA.AEM = rnd(2);
		GIFRegCLAMP CLAMP;
		CLAMP.U64 = 0;
		CLAMP.WMS = rnd(2) ? 0 : rnd(4);
		CLAMP.WMT = rnd(2) ? 0 : rnd(4);
		CLAMP.MINU = rnd(2) ? 0 : rnd(200);
		CLAMP.MAXU = rnd(1300);
		CLAMP.MINV = rnd(2) ? 0 : rnd(200);
		CLAMP.MAXV = rnd(1300);
		const gs_tc_region region = gs_tc_region_create(TEX0, CLAMP);
		const int x = rnd(3) ? 0 : (int)rnd(200), y = rnd(3) ? 0 : (int)rnd(200);
		const GSVector4i r(x, y, x + 1 + (int)rnd(500), y + 1 + (int)rnd(500));
		const GSVector2i lodv((int)rnd(2), (int)rnd(4));
		const bool with_lod = rnd(4) == 0;
		const int kind = (int)rnd(6);
		const bool half_right = kind == 1;
		const int page_gather = kind == 2 ? 1 : 0;
		int xo = 0, yo = 0;
		if (kind == 3)
		{
			xo = (int)rnd(3) * 64 - (rnd(4) == 0 ? 128 : 0);
			yo = (int)rnd(3) * 32 - (rnd(4) == 0 ? 64 : 0);
		}
		const bool gpu = rnd(4) == 0;
		void* const gpu_clut = gpu ? &s_gpu_clut : nullptr;

		/* C */
		s_cur = 0;
		s_ctemp = nullptr;
		s_cmem = 1000000;
		gs_tc_source_args a = {};
		memset(&a, 0, sizeof(a));
		a.TEX0 = TEX0;
		a.TEXA = TEXA;
		a.CLAMP = CLAMP;
		memcpy(a.r, r.v, sizeof(a.r));
		a.lod = with_lod ? lodv.v : nullptr;
		gs_tc_source* const cs = gs_tc_create_source(&s_env, &a, with_dst ? &s_w[0].t[ti] : nullptr, half_right, xo, yo, page_gather, region,
			gpu_clut);
		/* C++ */
		s_cur = 1;
		ref.m_temporary_source = nullptr;
		ref.m_source_memory_usage = 1000000;
		GSTCSourceRegion rr;
		rr.bits = region.bits;
		RefSource* const rs = ref.CreateSource(TEX0, TEXA, with_dst ? &s_w[1].t[ti] : nullptr, half_right, xo, yo, with_lod ? &lodv : nullptr,
			&r, static_cast<GSTexture*>(static_cast<gs_texture*>(gpu_clut)), rr, page_gather);

		hits[!cs ? 0 : !with_dst ? 1 : kind == 2 ? 2 : kind == 3 ? 3 : kind == 1 ? 4 : 5]++;
		hits[6] += s_ctemp != nullptr;

		CHECK(s_w[0].log == s_w[1].log, "what each did", i);
		if (s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++)
			{
				printf("   %s:", wi ? "C++" : "C");
				for (long long q : s_w[wi].log)
					printf(" %lld", q);
				printf("\n");
			}
		std::vector<long long> va, vb;
		sig_source(va, cs);
		sig_source(vb, rs);
		CHECK(va == vb, "the source", i);
		CHECK((s_ctemp != nullptr) == (ref.m_temporary_source != nullptr) && (!s_ctemp || s_ctemp == cs) &&
			(!ref.m_temporary_source || ref.m_temporary_source == rs), "the draw's source", i);
		CHECK(s_cmem == ref.m_source_memory_usage, "the memory counted", i);
		va.clear();
		vb.clear();
		sig_world(va, 0);
		sig_world(vb, 1);
		CHECK(va == vb, "the targets and the source map", i);
		if (s_fails && i < 3)
			break;

		/* (the sources made go) */
		for (int wi = 0; wi < 2; wi++)
		{
			gs_tc_source* const s = wi ? static_cast<gs_tc_source*>(rs) : cs;
			if (!s)
				continue;
			if (s_w[wi].map.count)
				gs_tc_source_map_remove_all(&s_w[wi].map, [](gs_tc_source*) {});
			s->m_from_hash_cache = nullptr;
			s->m_shared_texture = true;
			u64 m = 0;
			gs_tc_source_delete(s, &m);
		}
	}
	CHECK(hits[0] > n / 100 && hits[1] > n / 10 && hits[2] > n / 50 && hits[3] > n / 50 && hits[4] > n / 50 && hits[5] > n / 20 &&
		hits[6] > n / 50, "(the cases reach every path)", 0);
	printf("  %d cases: %d none, %d from memory, %d gathered, %d at an offset, %d halves, %d whole; %d for the draw only\n", n,
		hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6]);
	for (int wi = 0; wi < 2; wi++)
	{
		gs_tc_source_map_free(&s_w[wi].map);
		delete &s_w[wi].map;
	}
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
