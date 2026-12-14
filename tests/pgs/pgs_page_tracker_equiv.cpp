/* pgs_page_tracker.c against the C++ it replaces
 * (pgs_page_tracker_reference.cpp). Both trackers take the same long run
 * of random calls over a small GS memory, so that pages overlap and lists
 * fill: frame buffer reads and writes, copies (overlapping ones too),
 * external and host writes, palette clobbers, cached textures of one to
 * three levels (registered only when not found, as the GS interface
 * does) and short-term ones, texture reads, cache invalidations with and
 * without a palette instance, flushes, submissions and memory pressure.
 * Every answer must match, every call each makes of its host in the same
 * order (flushes, page syncs, hashes forgotten, images recycled, the
 * timeline asked for), and at the end the images still held must be
 * released, the same ones. Run once with a page's room as it ships and
 * once with LRPS2_TEST_PGS_PAGE_TEXTURES making it 3. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <algorithm>
#include "pgs_page_tracker_ref_host.hpp"
#include "pgs_page_tracker.h"

using namespace ParallelGS;

static uint64_t s_rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* hashes as the GS interface makes them: all 64 bits used, so that the
 * low bits the map goes by collide and its probing and erasing run */
static uint64_t texture_hash(uint64_t k)
{
	k += 0x9E3779B97F4A7C15ull;
	k = (k ^ (k >> 30)) * 0xBF58476D1CE4E5B9ull;
	k = (k ^ (k >> 27)) * 0x94D049BB133111EBull;
	return k ^ (k >> 31);
}

/* --- the host's calls, recorded per side --------------------------------- */
static std::vector<uint64_t> s_log[2];
static std::vector<uint32_t> s_destroyed[2];
static int s_side;
static uint64_t s_timeline;
static unsigned s_records;

static void record(uint32_t a, uint64_t b, uint64_t c)
{
	s_log[s_side].push_back(a);
	s_log[s_side].push_back(b);
	s_log[s_side].push_back(c);
	s_records++;
}
void ParallelGS::pgs_tracker_test_record(uint32_t a, uint64_t b, uint64_t c) { record(a, b, c); }
uint64_t ParallelGS::pgs_tracker_test_timeline() { return s_timeline; }
void pgs_tracker_test_image_destroyed(uint32_t id)
{
	/* (in the log where it happens: the C's recycle marks it the same) */
	s_destroyed[0].push_back(id);
	s_log[0].push_back(0xd0d0);
}
extern "C" void pgs_log(int level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

/* the C side's images: an id each */
struct CImage
{
	uint32_t id;
};

static void c_flush(void *, uint32_t flags, pgs_flush_reason reason) { record(1, flags, (uint64_t)reason); }
static void c_sync_host_vram_page(void *, uint32_t page, uint32_t block_mask) { record(2, page, block_mask); }
static void c_sync_vram_host_page(void *, uint32_t page) { record(3, page, 0); }
static void c_sync_shadow_page(void *, uint32_t page) { record(4, page, 0); }
static void c_invalidate_texture_hash(void *, uint64_t hash, int clut) { record(5, hash, clut != 0); }
static void c_forget_in_render_pass_memoization(void *) { record(6, 0, 0); }
static void c_recycle_image(void *, void *image)
{
	CImage *const i = (CImage *)image;
	record(7, i->id, 0);
	/* (the host drops it: as the C++'s handle going) */
	s_destroyed[1].push_back(i->id);
	s_log[1].push_back(0xd0d0);
	delete i;
}
static void c_release_image(void *, void *image)
{
	CImage *const i = (CImage *)image;
	s_destroyed[1].push_back(i->id);
	delete i;
}
static void c_forget_short_term_textures(void *) { record(8, 0, 0); }
static uint64_t c_query_timeline(void *)
{
	record(9, 0, 0);
	return s_timeline;
}
static void c_mark_texture_state_dirty_with_flush(void *) { record(10, 0, 0); }

static unsigned s_fails, s_checks;
#define CHECK(cond, ...)                                                                                             \
	do                                                                                                               \
	{                                                                                                                \
		s_checks++;                                                                                                  \
		if (!(cond) && s_fails++ < 10)                                                                               \
		{                                                                                                            \
			printf("FAIL op %u: ", op);                                                                              \
			printf(__VA_ARGS__);                                                                                     \
			printf("\n");                                                                                            \
		}                                                                                                            \
	} while (0)

static PageRect rnd_rect(void)
{
	PageRect r;
	r.base_page = rnd_n(160);
	r.page_width = 1 + rnd_n(rnd_n(4) ? 2 : 5);
	r.page_height = 1 + rnd_n(rnd_n(4) ? 2 : 4);
	r.page_stride = rnd_n(4) ? r.page_width : 1 + rnd_n(10);
	switch (rnd_n(4))
	{
	case 0: r.block_mask = UINT32_MAX; break;
	case 1: r.block_mask = 1u << rnd_n(32); break;
	case 2: r.block_mask = rnd() | 1; break;
	default: r.block_mask = 0xffffu << (16 * rnd_n(2)); break;
	}
	switch (rnd_n(4))
	{
	case 0: r.write_mask = UINT32_MAX; break;
	case 1: r.write_mask = 0xffffffu; break;
	case 2: r.write_mask = 0xffu << 24; break;
	default: r.write_mask = 0xfu << (24 + 4 * rnd_n(2)); break;
	}
	return r;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 202000;
	const uint32_t num_pages = 64;
	GSInterface iface;
	PageTracker *old_t = new PageTracker(iface);
	pgs_page_tracker c_t;
	pgs_page_tracker_host host;
	uint32_t next_image = 1;
	unsigned op, registered = 0, cpu_uploads = 0, found = 0, hazards = 0;

	host.ctx = NULL;
	host.flush = c_flush;
	host.sync_host_vram_page = c_sync_host_vram_page;
	host.sync_vram_host_page = c_sync_vram_host_page;
	host.sync_shadow_page = c_sync_shadow_page;
	host.invalidate_texture_hash = c_invalidate_texture_hash;
	host.forget_in_render_pass_memoization = c_forget_in_render_pass_memoization;
	host.recycle_image = c_recycle_image;
	host.release_image = c_release_image;
	host.forget_short_term_textures = c_forget_short_term_textures;
	host.query_timeline = c_query_timeline;
	host.mark_texture_state_dirty_with_flush = c_mark_texture_state_dirty_with_flush;

	old_t->set_num_pages(num_pages);
	pgs_page_tracker_init(&c_t, &host);
	if (!pgs_page_tracker_set_num_pages(&c_t, num_pages, MaxTextures))
	{
		printf("FAIL: no memory\n");
		return 1;
	}

	for (op = 0; op < n; op++)
	{
		/* every 2000 calls, a stretch of caching on a few pages with no
		 * flushes, ended by writes there: the lists fill */
		const int caching = ((op / 2000) & 1) || op + 2000 >= n;
		static const uint32_t s_caching_kinds[] = { 11, 12, 13, 14, 14, 14, 8, 10, 15, 20 };
		uint32_t kind = caching ? s_caching_kinds[rnd_n(sizeof(s_caching_kinds) / sizeof(s_caching_kinds[0]))] : rnd_n(24);
		PageRect a = rnd_rect(), b = rnd_rect();
		if (caching)
		{
			/* (six pages, a different six each stretch; the last
			 * stretch takes in the last page of memory and wraps) */
			const uint32_t window = op + 2000 >= n ? num_pages - 3 : (op / 4000) * 7;
			a.base_page = window + rnd_n(6);
			b.base_page = window + rnd_n(6);
			/* the writes that end it, a few blocks at a time, so that
			 * some miss what the textures left out of a page read;
			 * none at the very end, so that images are still held */
			if (op % 2000 >= 1990 && op + 20 < n)
			{
				kind = rnd_n(2) ? 4 : 5;
				if (rnd_n(2))
					a.block_mask = 1u << rnd_n(32);
				if (rnd_n(2))
					a.write_mask = 0xfu << (24 + 4 * rnd_n(2));
			}
		}
		uint64_t ro = 0, rc = 0;

		if (rnd_n(64) == 0)
			s_timeline += rnd_n(3);

		switch (kind)
		{
		case 0:
			s_side = 0; old_t->mark_external_write(a);
			s_side = 1; pgs_page_tracker_mark_external_write(&c_t, &a);
			break;
		case 1: case 2:
			s_side = 0; old_t->mark_fb_write(a);
			s_side = 1; pgs_page_tracker_mark_fb_write(&c_t, &a);
			break;
		case 3:
			s_side = 0; old_t->mark_fb_read(a);
			s_side = 1; pgs_page_tracker_mark_fb_read(&c_t, &a);
			break;
		case 4:
			s_side = 0; old_t->mark_transfer_write(a);
			s_side = 1; pgs_page_tracker_mark_transfer_write(&c_t, &a);
			break;
		case 5:
			if (rnd_n(2))
				b.base_page = a.base_page + rnd_n(2);
			s_side = 0; ro = old_t->mark_transfer_copy(a, b);
			s_side = 1; rc = pgs_page_tracker_mark_transfer_copy(&c_t, &a, &b) != 0;
			hazards += (unsigned)ro;
			break;
		case 6:
		{
			const uint32_t clut = rnd_n(2) ? UINT32_MAX : rnd_n(4);
			s_side = 0; old_t->invalidate_texture_cache(clut);
			s_side = 1; pgs_page_tracker_invalidate_texture_cache(&c_t, clut);
			break;
		}
		case 7:
			s_side = 0; old_t->invalidate_fb_write_short_term_references();
			s_side = 1; pgs_page_tracker_invalidate_fb_write_short_term_references(&c_t);
			break;
		case 8: case 9:
			s_side = 0; old_t->mark_texture_read(a);
			s_side = 1; pgs_page_tracker_mark_texture_read(&c_t, &a);
			break;
		case 10:
		{
			PageRectCLUT oc;
			pgs_page_rect_clut cc;
			static_cast<PageRect &>(oc) = a;
			oc.csa_mask = rnd_n(2) ? 1u << rnd_n(32) : rnd();
			cc.rect = a;
			cc.csa_mask = oc.csa_mask;
			s_side = 0; old_t->register_cached_clut_clobber(oc);
			s_side = 1; pgs_page_tracker_register_cached_clut_clobber(&c_t, &cc);
			break;
		}
		case 11: case 12: case 13:
		{
			/* a cached texture, registered when not found, as the GS
			 * interface does */
			const uint64_t hash = texture_hash(rnd_n(48));
			PageRect levels[3];
			const uint32_t num_levels = 1 + (rnd_n(3) ? 0 : rnd_n(3));
			const uint32_t csa = rnd_n(2) ? 0 : 1u << rnd_n(32);
			const uint32_t clut = rnd_n(4);
			const uint32_t layers = rnd_n(4) ? 1 : 2;
			Vulkan::ImageHandle found_old;
			void *found_c;
			uint32_t l;
			for (l = 0; l < num_levels; l++)
			{
				levels[l] = l ? rnd_rect() : a;
				if (rnd_n(2))
					levels[l].page_width = levels[l].page_height = 1;
			}
			s_side = 0; found_old = old_t->find_cached_texture(hash);
			s_side = 1; found_c = pgs_page_tracker_find_cached_texture(&c_t, hash);
			CHECK((found_old ? found_old->id : 0) == (found_c ? ((CImage *)found_c)->id : 0), "find %llu",
			      (unsigned long long)hash);
			found += found_old ? 1 : 0;
			found_old.reset();
			if (!found_c)
			{
				Vulkan::Image *const oi = new Vulkan::Image();
				CImage *const ci = new CImage;
				oi->id = ci->id = next_image++;
				oi->info.layers = layers;
				s_side = 0;
				ro = (uint64_t)old_t->register_cached_texture(levels, num_levels, csa, clut, hash, Vulkan::ImageHandle(oi));
				s_side = 1;
				rc = (uint64_t)pgs_page_tracker_register_cached_texture(&c_t, levels, num_levels, csa, clut, hash, ci, layers);
				registered++;
				cpu_uploads += ro == (uint64_t)PageTracker::UploadStrategy::CPU;
			}
			break;
		}
		case 14:
		{
			PageRect levels[2];
			const uint32_t num_levels = 1 + rnd_n(2);
			const uint64_t hash = texture_hash(1000 + rnd_n(16));
			levels[0] = a;
			levels[1] = b;
			s_side = 0; old_t->register_short_term_cached_texture(levels, num_levels, hash);
			s_side = 1; pgs_page_tracker_register_short_term_cached_texture(&c_t, levels, num_levels, hash);
			break;
		}
		case 15:
			s_side = 0; ro = old_t->get_host_read_timeline(a) ^ (old_t->get_host_write_timeline(b) << 1)
			                 ^ (old_t->get_submitted_host_write_timeline(a) << 2);
			s_side = 1; rc = pgs_page_tracker_get_host_read_timeline(&c_t, &a)
			                 ^ (pgs_page_tracker_get_host_write_timeline(&c_t, &b) << 1)
			                 ^ (pgs_page_tracker_get_submitted_host_write_timeline(&c_t, &a) << 2);
			break;
		case 16:
		{
			const uint64_t max = s_timeline + rnd_n(3) - 1;
			s_side = 0; ro = old_t->acquire_host_write(a, max);
			s_side = 1; rc = pgs_page_tracker_acquire_host_write(&c_t, &a, max) != 0;
			if (ro && rnd_n(2))
			{
				s_side = 0; old_t->commit_host_write(a);
				s_side = 1; pgs_page_tracker_commit_host_write(&c_t, &a);
			}
			break;
		}
		case 17:
			s_side = 0; old_t->commit_punchthrough_host_write(a);
			s_side = 1; pgs_page_tracker_commit_punchthrough_host_write(&c_t, &a);
			break;
		case 18:
		{
			const uint32_t reason = rnd_n(7);
			s_side = 0; old_t->flush_render_pass((FlushReason)reason);
			s_side = 1; pgs_page_tracker_flush_render_pass(&c_t, (pgs_flush_reason)reason);
			break;
		}
		case 19:
		{
			const uint32_t reason = rnd_n(7);
			s_side = 0; ro = old_t->mark_submission_timeline((FlushReason)reason);
			s_side = 1; rc = pgs_page_tracker_mark_submission_timeline(&c_t, (pgs_flush_reason)reason);
			break;
		}
		case 20:
			s_side = 0; ro = old_t->texture_may_super_sample(a) | (old_t->page_has_fb_read_write(a) << 1)
			                 | (old_t->page_has_fb_write(b) << 2) | (old_t->page_is_copy_cached_sensitive(a) << 3);
			s_side = 1; rc = (uint64_t)(pgs_page_tracker_texture_may_super_sample(&c_t, &a) != 0)
			                 | ((uint64_t)(pgs_page_tracker_page_has_fb_read_write(&c_t, &a) != 0) << 1)
			                 | ((uint64_t)(pgs_page_tracker_page_has_fb_write(&c_t, &b) != 0) << 2)
			                 | ((uint64_t)(pgs_page_tracker_page_is_copy_cached_sensitive(&c_t, &a) != 0) << 3);
			break;
		case 21:
			s_side = 0; old_t->mark_memory_pressure();
			s_side = 1; pgs_page_tracker_mark_memory_pressure(&c_t);
			/* fall through */
		case 22:
			s_side = 0; old_t->flush_if_memory_pressure();
			s_side = 1; pgs_page_tracker_flush_if_memory_pressure(&c_t);
			break;
		default:
			if (rnd_n(2))
			{
				s_side = 0; old_t->clear_cache_pages();
				s_side = 1; pgs_page_tracker_clear_cache_pages(&c_t);
			}
			else
			{
				s_side = 0; old_t->clear_copy_pages();
				s_side = 1; pgs_page_tracker_clear_copy_pages(&c_t);
			}
			break;
		}
		CHECK(ro == rc, "kind %u: %llx against %llx", kind, (unsigned long long)ro, (unsigned long long)rc);
		CHECK(s_log[0] == s_log[1], "kind %u: the host's calls differ (%zu against %zu)", kind, s_log[0].size(),
		      s_log[1].size());
		s_log[0].clear();
		s_log[1].clear();
	}

	printf("  (%llu textures given up for a page's room, %llu writes forgot short-term textures)\n",
	       (unsigned long long)c_t.textures_given_up, (unsigned long long)c_t.short_term_forgets);
	/* the images still held, released when the trackers go */
	s_side = 0;
	delete old_t;
	s_side = 1;
	pgs_page_tracker_free(&c_t);
	std::sort(s_destroyed[0].begin(), s_destroyed[0].end());
	std::sort(s_destroyed[1].begin(), s_destroyed[1].end());
	CHECK(s_destroyed[0] == s_destroyed[1] && s_destroyed[0].size() == next_image - 1,
	      "images released: %zu against %zu of %u", s_destroyed[0].size(), s_destroyed[1].size(), next_image - 1);

	printf("%s: pgs_page_tracker, %u calls, %u checks, %u host calls (%u textures registered, %u found, %u uploaded "
	       "on the CPU, %u copy hazards), %u differ\n",
	       s_fails ? "FAIL" : "PASS", n, s_checks, s_records, registered, found, cpu_uploads, hazards, s_fails);
	return s_fails != 0;
}
