/* GSTCSourceLookup.c held to the C++ it replaced (reference.cpp): random
 * texture lookups over random render targets, depth buffers and sources
 * - a source found in the map (in the region's page first, dropped when
 * its target ends before the read), or the render target holding the
 * texture: at its base (pages gathered at another width), half of it
 * down, its pages through another base or at a block inside one, inside
 * it at an offset (by page, by layout, behind it by the region clamp,
 * the draw moved for a frame there) or merged, an 8/4-bit view of a
 * page; targets dropped where the EE wrote over them or straddled,
 * resized, brought up to date, their RGB from depth or what they drew
 * read back; a depth buffer read as colour; the source made, its alpha
 * from its target and its palette attached - in two worlds, the C in one
 * and the C++ in the other. Everything each did, what it returned, the
 * targets, their lists and the source map are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCSources.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include <libretro.h>

bool g_ref_no_depth;
bool g_ref_cpu_fb;
int g_ref_tex_in_rt;
bool g_ref_indexed4;
const u32* g_ref_clut;
const void* g_ref_gpu_clut;
RefRenderer g_ref_renderer;
extern "C" int gs_state_n;
int gs_state_n;

static int s_fails;
static unsigned long long s_rng = 91;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 12
#define NS 12
#define NP 3
#define NQ 4
struct World
{
	std::vector<long long> log;
	RefTarget t[NT];
	bool alive[NT];
	RefSource s[NS];
	RefSource made;
	gs_tc_palette* pal;
	gs_tc_source_map& map = *new gs_tc_source_map;
	gs_array_t transfers;
	gs_flat_map_t offsets;
	int read_calls, depth_calls, create_calls;
};
static World s_w[2];
static int s_cur;
static RefTC* s_ref;
static FastList<RefTarget*> s_clists[2];
static gs_tc_sources_env s_env;
static gs_tc_drop_env s_denv;
static gs_tc_hash_read s_rd;
static gs_tc_readback s_rb;
static u32 s_clut[256] __attribute__((aligned(64)));
static int s_gpu_clut;
static unsigned s_seed;
static u32 s_frame_block;

void RefLog(long long a, long long b, long long c, long long d, long long e)
{
	const long long v[5] = {a, b, c, d, e};
	s_w[s_cur].log.insert(s_w[s_cur].log.end(), v, v + 5);
}
static void logw(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0) { RefLog(a, b, c, d, e); }
long long RefRect(const int* r) { return (((r[0] * 4096ll + r[1]) * 4096ll + r[2]) * 4096ll) + r[3]; }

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
long long RefSourceId(const gs_tc_source* s)
{
	if (!s)
		return -1;
	for (int wi = 0; wi < 2; wi++)
	{
		for (int k = 0; k < NS; k++)
			if (s == static_cast<const gs_tc_source*>(&s_w[wi].s[k]))
				return k;
		if (s == static_cast<const gs_tc_source*>(&s_w[wi].made))
			return 100;
	}
	return -2;
}

/* --- the rest of the cache, the test's, alike in both worlds --- */
static bool read_result() { return ((s_seed >> (s_w[s_cur].read_calls++ % 16)) & 1) != 0; }
static gs_tc_source* depth_result()
{
	const unsigned k = (s_seed >> (8 + (s_w[s_cur].depth_calls++ % 8) * 3)) & 7;
	return k < 5 ? nullptr : &s_w[s_cur].s[k];
}
static gs_tc_source* create_result()
{
	return ((s_seed >> (20 + s_w[s_cur].create_calls++ % 4)) & 7) == 0 ? nullptr : &s_w[s_cur].made;
}

bool RefTC::Read(RefTarget* t, const GSVector4i& r)
{
	const bool did = read_result();
	logw(37, RefTargetId(t), RefRect(r), did);
	return did;
}
RefSource* RefTC::LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
	const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha,
	bool palette)
{
	logw(38, (long long)TEX0.U64, RefRect(r), (long long)TEXA.U64 * 7 + (long long)CLAMP.U64,
		is_depth * 64 + palette * 32 + possible_shuffle * 16 + linear * 8 + req_color * 4 + req_alpha * 2 + (frame_fbp & 1));
	return static_cast<RefSource*>(depth_result());
}
RefSource* RefTC::CreateMergedSource(GIFRegTEX0 TEX0, GIFRegTEXA TEXA, GSTCSourceRegion region, float scale)
{
	logw(40, (long long)TEX0.U64, (long long)TEXA.U64, (long long)region.bits, (long long)(scale * 16));
	return static_cast<RefSource*>(create_result());
}
RefSource* RefTC::CreateSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, RefTarget* t, bool half_right, int x_offset,
	int y_offset, const GSVector2i* lod, const GSVector4i* src_range, const void* gpu_clut, GSTCSourceRegion region, int page_gather)
{
	logw(39, (long long)TEX0.U64 * 3 + (long long)TEXA.U64, RefTargetId(t) * 1000 + half_right * 100 + page_gather * 10 + (gpu_clut != nullptr),
		x_offset * 100000ll + y_offset, (long long)region.bits ^ (src_range ? RefRect(*src_range) : 7) ^ (lod ? lod->x * 31 + lod->y : 5));
	return static_cast<RefSource*>(create_result());
}
static void target_gone(gs_tc_target* t)
{
	logw(41, RefTargetId(t));
	s_w[s_cur].alive[RefTargetId(t)] = false;
}
void RefDelete(RefTarget* t) { target_gone(t); }
static void src_destroy(gs_tc_source* s) { logw(42, RefSourceId(s)); }

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

extern "C" {
gs_device* g_gs_device_c;
void gs_device_recycle(gs_device*, gs_texture*) {}
void gs_tc_palette_release(gs_tc_palette*) {}
void gs_tc_source_set_pages(gs_tc_source*, gs_local_memory*, int) {}
bool gs_tc_full_rect_dirty_mask(gs_tc_target*, u32) { return false; }
bool gs_tc_target_resize_texture_ex(gs_tc_target*, int, int, bool) { return true; }
void gs_tc_source_update(gs_tc_source* s, const int r[4], int level, const gs_tc_hash_read* rd)
{
	CHECK(rd == &s_rd, "the hash read passed", 0);
	logw(23, RefSourceId(s), RefRect(r), level);
}
void gs_tc_source_attach_palette(gs_tc_source* s, gs_tc_palette_map* map, const u32* clut, u16 pal, bool need, bool minmax)
{
	CHECK(map == s_env.palettes && clut == s_clut, "the palette from the map and CLUT", 0);
	logw(27, RefSourceId(s), pal, need, minmax);
}
void gs_tc_source_attach_gpu_clut(gs_tc_source* s, GS_TC_TEX* gpu_clut) { logw(36, RefSourceId(s), gpu_clut != nullptr); }
bool gs_tc_copy_rgb_from_depth(gs_tc_target* dst, gs_tc_target* depth_src, void (*update)(gs_tc_target*), u64* mem, gs_fast_list* heights)
{
	CHECK(update == s_env.update_target && mem == s_env.target_memory && heights == s_env.heights, "the copy's cache", 0);
	logw(26, RefTargetId(dst), RefTargetId(depth_src));
	return true;
}
void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale) { logw(22, RefTargetId(t) + (scale ? 1000 : 0)); }
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t) { logw(34, RefTargetId(t)); }
void gs_tc_resize_target(gs_tc_target* t, const int rect[4], u32 tbp, u32 psm, u32 tbw)
{
	logw(35, RefTargetId(t), RefRect(rect), tbp * 100 + psm, tbw);
}
bool gs_tc_read(gs_tc_readback* rb, gs_tc_target* t, const int r[4])
{
	CHECK(rb == &s_rb, "the readback", 0);
	const bool did = read_result();
	logw(37, RefTargetId(t), RefRect(r), did);
	return did;
}
gs_tc_source* gs_tc_lookup_depth_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_depth, bool palette, bool* as_colour)
{
	CHECK(e == &s_env, "the depth lookup's cache", 0);
	*as_colour = false;
	logw(38, (long long)a->TEX0.U64, RefRect(a->r), (long long)a->TEXA.U64 * 7 + (long long)a->CLAMP.U64,
		is_depth * 64 + palette * 32 + a->possible_shuffle * 16 + a->linear * 8 + a->req_color * 4 + a->req_alpha * 2 + (a->frame_fbp & 1));
	return depth_result();
}
void gs_tc_hash_release(gs_tc_hash_entry*) {}
void gs_tc_target_apply_dirty(gs_tc_target*) {}
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory*, const gs_offset*, const int*, u8*, int, const GIFRegTEXA*) {}
}
static void c_update(gs_tc_target* t) { logw(20, RefTargetId(t)); }
static void c_destroy(void*, gs_tc_target* t) { target_gone(t); }
static bool c_frame_or_z(void*, u32) { return false; }
static u32 c_frame_block(void* ctx)
{
	CHECK(ctx == s_ref, "the frame's context", 0);
	return s_frame_block;
}
static void c_offset_draw(void*, s32 fbp, s32 zbp, s32 x, s32 y) { logw(33, fbp, zbp, x, y); }
extern "C" gs_tc_source* gs_tc_create_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_target* t, bool half_right, int x_offset, int y_offset,
	int page_gather, gs_tc_region region, void* gpu_clut)
{
	CHECK(e == &s_env, "the create's cache", 0);
	logw(39, (long long)a->TEX0.U64 * 3 + (long long)a->TEXA.U64, RefTargetId(t) * 1000 + half_right * 100 + page_gather * 10 + (gpu_clut != nullptr),
		x_offset * 100000ll + y_offset, (long long)region.bits ^ RefRect(a->r) ^ (a->lod ? a->lod[0] * 31 + a->lod[1] : 5));
	return create_result();
}
extern "C" gs_tc_source* gs_tc_create_merged_source(const gs_tc_sources_env*, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, gs_tc_region region, float scale)
{
	logw(40, (long long)TEX0.U64, (long long)TEXA.U64, (long long)region.bits, (long long)(scale * 16));
	return create_result();
}

extern "C" gs_tc_source* gs_tc_create_merged_source_at(const gs_tc_sources_env* e, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, gs_tc_region region, float scale, u32 base)
{
	CHECK((base & 0x3fffu) == TEX0.TBP0, "physical merge low bits", 0);
	return gs_tc_create_merged_source(e, TEX0, TEXA, region, scale);
}

static const u32 s_tpsms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16};
static const u32 s_spsms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMZ32, PSMZ16};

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

static void make_world(u32 base, u32 bw)
{
	unsigned seed[NT][12], sseed[NS][10], qseed[NQ];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 12; j++)
			seed[k][j] = rnd(1u << 30);
	for (int k = 0; k < NS; k++)
		for (int j = 0; j < 10; j++)
			sseed[k][j] = rnd(1u << 30);
	const unsigned nq = rnd(NQ + 1);
	for (unsigned k = 0; k < NQ; k++)
		qseed[k] = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		FastList<RefTarget*>* const lists = wi ? s_ref->m_dst : s_clists;
		lists[0].clear();
		lists[1].clear();
		w->read_calls = w->depth_calls = w->create_calls = 0;
		for (int k = 0; k < NP; k++)
		{
			for (int j = 0; j < 256; j++)
				w->pal[k].m_clut[j] = k ? s_clut[j] : s_clut[j] ^ (j == 9);
			w->pal[k].m_pal = k == 2 ? 16 : 256;
		}
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const u32 p = s_tpsms[s[0] % 8];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			w->alive[k] = true;
			t.m_type = gs_psm[p].depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
			const u32 tbw = s[1] % 4 ? bw : (s[1] % 3 ? 15 + (s[1] >> 4) % 4 : 1 + (s[1] >> 8) % 10);
			const u32 off = (s[2] % 6) * 32 + (s[2] % 9 == 0 ? (s[3] % 4) * 4 : 0);
			t.m_TEX0 = tex0((base + off) & 0x3fff, tbw, p, 0, 0);
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			/* (a wide one's half down inside it) */
			t.m_unscaled_size.x = tbw >= 15 && s[11] % 2 ? (int)tbw * 64 : 64 * (1 + (int)(s[3] % 6));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[4] % 10));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y - (s[5] % 4 == 0 ? 32 : 0));
			t.m_age = s[5] % 5 == 1 ? 2 : (int)(s[5] >> 4) % 2;
			t.m_used = s[6] % 6 != 0;
			t.m_valid_alpha_low = s[6] & 2;
			t.m_valid_alpha_high = s[6] & 4;
			t.m_valid_rgb = (s[6] & 8) || s[6] % 3 == 0;
			t.m_32_bits_fmt = gs_psm[p].trbpp != 16 || (s[6] & 16);
			t.m_was_dst_matched = (s[6] >> 5) % 3 == 0;
			t.m_drawn_at_width = (s[6] >> 7) & 1;
			t.m_scale = 1.0f + (s[6] >> 8) % 3;
			t.m_last_draw = (int)(s[7] % 40);
			t.m_alpha_min = (int)(s[7] >> 8) % 256;
			t.m_alpha_max = (int)(s[7] >> 16) % 256;
			t.m_drawn_since_read = s[8] % 3 ? GSVector4i(0, 0, t.m_unscaled_size.x, 32 * (1 + (int)(s[8] >> 4) % 4)) : GSVector4i::zero();
			if (s[9] % 3 == 0)
				gs_tc_target_add_dirty(&t, GSVector4i((int)(s[9] >> 4) % 2 * 32, 0, t.m_unscaled_size.x, s[9] % 2 ? t.m_unscaled_size.y : 32).v,
					s[10] % 4 ? p : s_tpsms[s[10] % 8], t.m_TEX0.TBW, RGBAMask{s[10] % 5 ? GSUtil::GetChannelMask(p) : 0x8u});
			RefTarget* const tp = &t;
			lists[t.m_type].InsertFront(tp);
		}
		gs_tc_source_map_remove_all(&w->map, [](gs_tc_source*) {});
		for (int k = 0; k < NS; k++)
		{
			const unsigned* s = sseed[k];
			RefSource& src = w->s[k];
			const RefTarget& T = w->t[s[0] % NT];
			const u32 p = s[1] % 3 ? T.m_TEX0.PSM : s_spsms[s[1] % 10];
			memset(static_cast<gs_tc_source*>(&src), 0, sizeof(gs_tc_source));
			src.m_alive = GS_TC_SOURCE_ALIVE;
			src.m_TEX0 = tex0(T.m_TEX0.TBP0, s[2] % 3 ? T.m_TEX0.TBW : 1 + s[2] % 8, p, 6 + s[3] % 3, 5 + (s[3] >> 4) % 3);
			src.m_base_block = src.m_TEX0.TBP0;
			src.m_block_shift = 14;
			src.m_TEXA.U64 = s[4] % 3;
			src.m_target = s[5] % 3 != 0;
			src.m_target_direct = s[5] % 2;
			src.m_from_target = s[5] % 4 ? reinterpret_cast<GSTCTarget*>(static_cast<gs_tc_target*>(&w->t[s[0] % NT])) : nullptr;
			src.m_32_bits_fmt = s[6] & 1;
			src.m_palette = s[6] % 5 == 1 ? reinterpret_cast<GS_TC_TEX*>(&w->pal[0]) : nullptr;
			src.m_palette_obj = s[6] % 3 ? &w->pal[s[6] % NP] : nullptr;
			src.m_scale = 1.0f;
			if (s[7] % 4 == 0)
				src.m_region.SetX(0, 64 + (int)(s[7] >> 4) % 1200);
			src.m_end_block = gs_psm_end_block(src.m_TEX0.TBP0, src.m_TEX0.TBW, p, 64, 32);
			const gs_offset off = gs_offset_make(&gs_psm[p].info, src.m_TEX0.TBP0, src.m_TEX0.TBW, p);
			gs_offset_page_looper(&src.m_pages, &off, 0, 0, 64, 32);
			gs_tc_source_map_add(&w->map, &src);
		}
		memset(static_cast<gs_tc_source*>(&w->made), 0, sizeof(gs_tc_source));
		w->transfers.count = 0;
		for (unsigned k = 0; k < nq; k++)
		{
			gs_upload_queue q;
			memset(&q, 0, sizeof(q));
			const RefTarget& T = w->t[qseed[k] % NT];
			q.blit.DBP = qseed[k] % 3 ? T.m_TEX0.TBP0 : (qseed[k] >> 4) % 0x4000;
			q.blit.DPSM = (qseed[k] >> 2) % 2 ? T.m_TEX0.PSM : s_spsms[(qseed[k] >> 6) % 10];
			q.rect = GSVector4i(0, 0, 64 << ((qseed[k] >> 8) % 4), 32 << ((qseed[k] >> 10) % 4));
			q.draw = 10 + (int)k + ((qseed[k] >> 12) % 3 == 0 ? 3 : 0);
			*static_cast<gs_upload_queue*>(gs_array_push(&w->transfers)) = q;
		}
		gs_flat_map_clear(&w->offsets);
		w->log.clear();
	}
}

static void sig_world(std::vector<long long>& v, int wi)
{
	World* const w = &s_w[wi];
	FastList<RefTarget*>* const lists = wi ? s_ref->m_dst : s_clists;
	for (int k = 0; k < NT; k++)
	{
		const RefTarget& t = w->t[k];
		const long long a[] = {w->alive[k], t.m_valid_rgb, RefRect(t.m_drawn_since_read), (long long)t.m_dirty.count, (long long)t.m_TEX0.U64};
		v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
	}
	for (int type = 0; type < 2; type++)
	{
		for (RefTarget* t : lists[type])
			v.push_back(RefTargetId(t));
		v.push_back(-9);
	}
	v.push_back(w->map.count);
	for (u32 p = 0; p < GS_MAX_PAGES; p++)
		for (u16 i = gs_fast_list_first(&w->map.map[p]); i; i = gs_fast_list_next(&w->map.map[p], i))
			v.push_back(p * 1000 + RefSourceId(*static_cast<gs_tc_source* const*>(gs_fast_list_data(&w->map.map[p], i))));
}

static void sig_source(std::vector<long long>& v, const gs_tc_source* s)
{
	v.push_back(RefSourceId(s));
	if (!s)
		return;
	const long long a[] = {(long long)(s->m_scale * 16), s->m_valid_alpha_minmax, s->m_alpha_minmax.min, s->m_alpha_minmax.max};
	v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 40000;
	int i, hits[10] = {0};
	static RefTC ref = {{}, {s_w[1].map, src_destroy}, {}, nullptr};

	s_ref = &ref;
	gs_util_init();
	for (int j = 0; j < 256; j++)
		s_clut[j] = j * 0x01010101u;
	for (int wi = 0; wi < 2; wi++)
	{
		s_w[wi].pal = new gs_tc_palette[NP];
		memset(s_w[wi].pal, 0, sizeof(gs_tc_palette) * NP);
		gs_tc_source_map_init(&s_w[wi].map);
		gs_array_init(&s_w[wi].transfers, sizeof(gs_upload_queue));
		gs_array_reserve(&s_w[wi].transfers, NQ);
	}
	gs_tc_surface_offset_cache_init(&s_w[0].offsets);
	gs_tc_surface_offset_cache_init(&ref.m_surface_offset_cache);
	g_ref_renderer.transfers = &s_w[1].transfers;

	s_denv.destroy = c_destroy;
	s_env.src = &s_w[0].map;
	s_env.src_destroy = src_destroy;
	s_env.drop_env = &s_denv;
	s_env.lists[0] = s_clists[0].C();
	s_env.lists[1] = s_clists[1].C();
	s_env.palettes = reinterpret_cast<gs_tc_palette_map*>(&s_rd);
	s_env.clut = s_clut;
	s_env.rd = &s_rd;
	s_env.target_memory = reinterpret_cast<u64*>(&s_rb);
	s_env.heights = s_clists[1].C();
	s_env.update_target = c_update;
	s_env.offsets = &s_w[0].offsets;
	s_env.rb = &s_rb;
	s_env.transfers = &s_w[0].transfers;
	s_env.frame_or_z = c_frame_or_z;
	s_env.frame_block = c_frame_block;
	s_env.offset_draw = c_offset_draw;
	s_env.ctx = s_ref;
	g_ref_clut = s_clut;

	for (i = 0; i < n; i++)
	{
		/* (at the top of memory, some targets wrap round) */
		const u32 base = rnd(5) ? rnd(40) << 5 : 0x3f00 - 32 * rnd(4), wbw = 1 + rnd(8);
		make_world(base, wbw);
		s_seed = rnd(1u << 30);
		g_ref_no_depth = s_env.no_depth = rnd(8) == 0;
		g_ref_cpu_fb = s_env.cpu_fb_conversion = rnd(5) == 0;
		g_ref_tex_in_rt = s_env.tex_in_rt = (int)rnd(3);
		g_ref_indexed4 = s_env.indexed4 = rnd(2);
		g_ref_gpu_clut = s_env.gpu_clut = rnd(3) ? nullptr : &s_gpu_clut;
		gs_state_n = 40 + (int)rnd(10);

		/* the texture: a source's, near a target's, or about */
		const RefTarget& T = s_w[0].t[rnd(NT)];
		GIFRegTEX0 TEX0;
		const int pick = (int)rnd(12);
		bool ps = rnd(3) == 0;
		int x = rnd(3) ? 0 : (int)rnd(200), y = rnd(3) ? 0 : (int)rnd(200);
		/* (before the texture's base, now and then) */
		if (rnd(12) == 0)
			x = -(int)rnd(64);
		if (rnd(12) == 0)
			y = -(int)rnd(64);
		GSVector4i r = rnd(3) == 0 ? GSVector4i(0, 0, 64 << rnd(3), 32 << rnd(4))
		                           : GSVector4i(x, y, x + 1 + (int)rnd(400), y + 1 + (int)rnd(400));
		GIFRegCLAMP CLAMP;
		CLAMP.U64 = 0;
		CLAMP.WMS = rnd(2) ? 0 : rnd(4);
		CLAMP.WMT = rnd(2) ? 0 : rnd(4);
		CLAMP.MINU = rnd(2) ? 0 : (rnd(2) ? 64 * rnd(3) : rnd(200));
		CLAMP.MAXU = rnd(1300);
		CLAMP.MINV = rnd(2) ? 0 : (rnd(2) ? 32 * rnd(3) : rnd(200));
		CLAMP.MAXV = rnd(1300);
		if (pick == 0)
			TEX0 = s_w[0].s[rnd(NS)].m_TEX0;
		else if (pick == 1)
		{
			/* at a block inside a page of the target, kept to its blocks */
			TEX0 = tex0((T.m_TEX0.TBP0 + 32 * rnd(3) + (1u << rnd(5))) & 0x3fff, T.m_TEX0.TBW, T.m_TEX0.PSM, 6, 6);
			r = GSVector4i(0, 0, 8 << rnd(2), 8 << rnd(2));
		}
		else if (pick == 2)
		{
			/* pages before the target, the region clamp's corner on it */
			const u32 psm = rnd(2) ? T.m_TEX0.PSM : (rnd(2) ? PSMCT16 : s_spsms[rnd(10)]);
			const gs_int2 pg = gs_psm[psm].pgs;
			const u32 tbw = rnd(4) ? T.m_TEX0.TBW : 1 + rnd(10);
			const u32 px = rnd(3), py = 1 + rnd(3);
			TEX0 = tex0((T.m_TEX0.TBP0 - (py * tbw + px) * 32) & 0x3fff, tbw, psm, 6 + rnd(3), 6 + rnd(3));
			CLAMP.WMS = CLAMP.WMT = 2;
			CLAMP.MINU = pg.x * px;
			CLAMP.MAXU = CLAMP.MINU + pg.x - 1;
			CLAMP.MINV = pg.y * py;
			CLAMP.MAXV = CLAMP.MINV + pg.y - 1;
		}
		else if (pick == 3)
		{
			/* 16 bits read pages into a 32-bit target, a shuffle */
			static const u32 p16[] = {PSMZ16, PSMZ16S, PSMCT16, PSMCT16S};
			TEX0 = tex0((T.m_TEX0.TBP0 + 32 * (1 + rnd(3))) & 0x3fff, T.m_TEX0.TBW, p16[rnd(4)], 6, 6);
			r = GSVector4i(0, 0, 64 << rnd(2), 64 << rnd(2));
			ps = rnd(4) != 0;
		}
		else if (pick == 4)
		{
			/* half the target down, as 4 or 8 bits or its own format */
			static const u32 ph[] = {PSMT4, PSMT8, PSMCT32, PSMCT16};
			const RefTarget* W = &T;
			for (int k = 0; k < NT; k++)
				if (s_w[0].t[k].m_TEX0.TBW >= 15 && s_w[0].t[k].m_unscaled_size.x >= 960)
					W = &s_w[0].t[k];
			TEX0 = tex0((W->m_TEX0.TBP0 + W->m_TEX0.TBW * 0x10) & 0x3fff, W->m_TEX0.TBW, rnd(2) ? ph[rnd(4)] : W->m_TEX0.PSM, 6, 6);
			r = GSVector4i(0, 0, 64, 32 << rnd(2));
		}
		else
		{
			u32 bp = T.m_TEX0.TBP0;
			const int where = (int)rnd(8);
			if (where == 1)
				bp += 32 * (1 + rnd(6));
			else if (where == 2)
				bp += 1 + rnd(31);
			else if (where == 3)
				bp += T.m_TEX0.TBW * 0x10;
			else if (where == 4)
				bp -= 32 * (1 + rnd(4));
			else if (where == 5)
				bp = rnd(0x4000);
			const u32 tbw = rnd(3) ? T.m_TEX0.TBW : (rnd(2) ? T.m_TEX0.TBW * 2 : 1 + rnd(10));
			TEX0 = tex0(bp & 0x3fff, tbw, rnd(2) ? T.m_TEX0.PSM : s_spsms[rnd(10)], 4 + rnd(8), 4 + rnd(8));
		}
		GIFRegTEXA TEXA;
		TEXA.U64 = 0;
		TEXA.TA0 = rnd(256);
		TEXA.TA1 = rnd(256);
		TEXA.AEM = rnd(2);
		if (rnd(3) == 0)
			TEXA.U64 = rnd(3);
		const GSVector2i lodv((int)rnd(2), (int)rnd(3));
		const bool with_lod = rnd(4) == 0;
		const bool is_color = rnd(4) != 0, linear = rnd(2), req_color = rnd(4) != 0, req_alpha = rnd(3) != 0;
		const u32 frame_fbp = rnd(3) ? 0xFFFFFFFFu : (rnd(3) ? T.m_TEX0.TBP0 : TEX0.TBP0);
		g_ref_renderer.ctx.FRAME.block = s_frame_block = rnd(2) ? TEX0.TBP0 : T.m_TEX0.TBP0;

		/* C */
		s_cur = 0;
		gs_tc_source_args a = {};
		a.TEX0 = TEX0;
		a.TEXA = TEXA;
		a.CLAMP = CLAMP;
		memcpy(a.r, r.v, sizeof(a.r));
		a.linear = linear;
		a.lod = with_lod ? lodv.v : nullptr;
		a.possible_shuffle = ps;
		a.frame_fbp = frame_fbp;
		a.req_color = req_color;
		a.req_alpha = req_alpha;
		gs_tc_source* const cs = gs_tc_lookup_source(&s_env, &a, is_color);
		/* C++ */
		s_cur = 1;
		RefSource* const rs = ref.LookupSource(is_color, TEX0, TEXA, CLAMP, r, with_lod ? &lodv : nullptr, ps, linear, frame_fbp, req_color, req_alpha);

		const long long id = RefSourceId(cs);
		hits[id < 0 ? 0 : id < 100 ? 1 : 2]++;
		for (size_t k = 0; k < s_w[0].log.size(); k += 5)
		{
			const long long c = s_w[0].log[k];
			hits[3] += c == 41;
			hits[4] += c == 35;
			hits[5] += c == 37;
			hits[6] += c == 26;
			hits[7] += c == 38;
			hits[8] += c == 40;
			hits[9] += c == 39 && s_w[0].log[k + 2] >= 0;
		}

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
		va.clear();
		vb.clear();
		sig_world(va, 0);
		sig_world(vb, 1);
		CHECK(va == vb, "the targets and the source map", i);
		if (s_fails && i < 3)
			break;
	}
	CHECK(hits[0] > n / 50 && hits[1] > n / 50 && hits[2] > n / 10 && hits[3] > n / 200 && hits[4] > n / 100 && hits[5] > n / 500 &&
		hits[6] > n / 500 && hits[7] > n / 200 && hits[8] > n / 500 && hits[9] > n / 50, "(the cases reach every path)", 0);
	printf("  %d cases: %d none, %d found, %d made; %d targets dropped, %d resized, %d read back, %d RGB from depth, "
		"%d depth lookups, %d merged, %d made from a target\n", n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6],
		hits[7], hits[8], hits[9]);
	for (int wi = 0; wi < 2; wi++)
	{
		gs_tc_source_map_free(&s_w[wi].map);
		delete &s_w[wi].map;
		delete[] s_w[wi].pal;
		gs_array_free(&s_w[wi].transfers);
	}
	gs_flat_map_free(&s_w[0].offsets);
	gs_flat_map_free(&ref.m_surface_offset_cache);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
