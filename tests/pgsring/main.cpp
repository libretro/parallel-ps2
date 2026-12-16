// pgs_scanout_images.c against the code it replaces (reference.hpp, cut
// from git): random runs of frames - the frontend's slot count and index
// changing, dupes, scanouts of a few sizes taking spares or new images,
// releases - with every slot, every spare in order and every image's
// reference count compared after each step; and the deinterlacer's field
// ring over runs of fields of a few sizes, with progressive stretches
// between.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reference.hpp"
#include "pgs_scanout_images.h"

using namespace ParallelGS;

enum { MAX_IMAGES = 1 << 16 };
static ref::Image a_img[MAX_IMAGES];
struct BImage { int refs; uint32_t w, h; };
static BImage b_img[MAX_IMAGES];
static int n_img;

static void b_retain(void *p) { static_cast<BImage *>(p)->refs++; }
static void b_release(void *p) { static_cast<BImage *>(p)->refs--; }
static const pgs_image_ops b_ops = { b_retain, b_release };
static pgs_sync_ring ring;
static pgs_field_ring fields;

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(uint32_t n)
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (uint32_t)((rng >> 16) % n);
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

static int id_a(const ref::Image *p) { return p ? int(p - a_img) : -1; }
static int id_b(const void *p) { return p ? int(static_cast<const BImage *>(p) - b_img) : -1; }

static void compare(const char *what, int step)
{
	for (uint32_t i = 0; i < PGS_SYNC_SLOTS_MAX; i++)
	{
		int a = i < ref::vsync_images.size() ? id_a(ref::vsync_images[i].p) : -1;
		int b = id_b(ring.slot[i].image);
		CHECK(a == b, "%s %d: slot %u %d vs %d", what, step, i, a, b);
		if (b >= 0)
			CHECK(ring.slot[i].width == b_img[b].w && ring.slot[i].height == b_img[b].h, "%s %d: slot %u size", what, step, i);
	}
	CHECK(ref::last_handed_slot == ring.last, "%s %d: last %u vs %u", what, step, ref::last_handed_slot, ring.last);
	CHECK(ref::spare_vsync_images.size() == ring.spares.count, "%s %d: spares %zu vs %u", what, step,
	      ref::spare_vsync_images.size(), ring.spares.count);
	for (uint32_t i = 0; i < ring.spares.count && i < ref::spare_vsync_images.size(); i++)
	{
		int b = id_b(ring.spares.ref[i].image);
		CHECK(id_a(ref::spare_vsync_images[i].p) == b, "%s %d: spare %u", what, step, i);
		if (b >= 0)
			CHECK(ring.spares.ref[i].width == b_img[b].w && ring.spares.ref[i].height == b_img[b].h, "%s %d: spare %u size",
			      what, step, i);
	}
	for (int i = 0; i < n_img; i++)
		CHECK(a_img[i].refs == b_img[i].refs && a_img[i].refs >= 0, "%s %d: image %d refs %d vs %d", what, step, i,
		      a_img[i].refs, b_img[i].refs);
}

static ref::Image *ref_create(uint32_t w, uint32_t h)
{
	a_img[n_img] = { 1, w, h };
	b_img[n_img] = { 1, w, h };
	return &a_img[n_img++];
}
static ref::Device ref_device = { ref_create };

static void compare_fields(const char *what, int step)
{
	for (int i = 0; i < 4; i++)
	{
		const int b = id_b(fields.field[i].image);
		CHECK(id_a(ref::vsync_last_fields[i].p) == b, "%s %d: field %d %d vs %d", what, step, i,
		      id_a(ref::vsync_last_fields[i].p), b);
		if (b >= 0)
			CHECK(fields.field[i].width == b_img[b].w && fields.field[i].height == b_img[b].h, "%s %d: field %d size",
			      what, step, i);
	}
	const int b = id_b(fields.spare.image);
	CHECK(id_a(ref::scanout_field_spare.p) == b, "%s %d: field spare %d vs %d", what, step,
	      id_a(ref::scanout_field_spare.p), b);
	if (b >= 0)
		CHECK(fields.spare.width == b_img[b].w && fields.spare.height == b_img[b].h, "%s %d: field spare size", what, step);
	for (int i = 0; i < n_img; i++)
		CHECK(a_img[i].refs == b_img[i].refs && a_img[i].refs >= 0, "%s %d: image %d refs %d vs %d", what, step, i,
		      a_img[i].refs, b_img[i].refs);
}

static void field_runs(int runs)
{
	static const uint32_t sizes[][2] = { { 640, 224 }, { 640, 256 }, { 512, 224 } };
	ref::device = &ref_device;
	for (int run = 0; run < runs; run++)
	{
		n_img = 0;
		const uint32_t nsizes = 1 + rnd(3);
		for (int step = 0; step < 200 && n_img < MAX_IMAGES - 2; step++)
		{
			if (rnd(12) == 0)
			{
				/* a progressive stretch: the ring let go */
				ref::field_clear();
				pgs_field_ring_release(&fields, &b_ops);
				compare_fields("clear", step);
				continue;
			}
			const uint32_t *sz = sizes[rnd(nsizes)];
			const int before = n_img;
			ref::ImageHandle a = ref::field_take(ref::Vulkan::ImageCreateInfo{ sz[0], sz[1] });
			void *b = pgs_field_ring_take_spare(&fields, sz[0], sz[1], &b_ops);
			if (!b && n_img == before + 1)
				b = &b_img[before];
			CHECK(id_a(a.p) == id_b(b), "field take %d: %d vs %d", step, id_a(a.p), id_b(b));
			if (!b)
				break;
			const pgs_image_ref merged = { b, static_cast<BImage *>(b)->w, static_cast<BImage *>(b)->h };
			ref::field_push(std::move(a));
			pgs_field_ring_push(&fields, merged, &b_ops);
			compare_fields("push", step);
		}
		ref::field_clear();
		pgs_field_ring_release(&fields, &b_ops);
		compare_fields("end", run);
		for (int i = 0; i < n_img; i++)
			CHECK(b_img[i].refs == 0, "field image %d leaked: %d", i, b_img[i].refs);
	}
}

int main(int argc, char **argv)
{
	int runs = argc > 1 ? atoi(argv[1]) : 400;
	static const uint32_t sizes[][2] = { { 640, 448 }, { 640, 224 }, { 512, 448 }, { 1280, 896 }, { 704, 480 } };
	for (int run = 0; run < runs; run++)
	{
		ref::pgs_release_vsync_images();
		ref::vsync_images.clear();
		pgs_sync_ring_release(&ring, &b_ops);
		n_img = 0;
		uint32_t slots = 1 + rnd(4) * (rnd(4) ? 1 : 8);
		if (slots > 32)
			slots = 32;
		uint32_t index = 0;
		const uint32_t nsizes = 1 + rnd(5);
		for (int step = 0; step < 300 && n_img < MAX_IMAGES - 2; step++)
		{
			const uint32_t r = rnd(100);
			if (r < 3)
			{
				/* the mask changes */
				uint32_t slots2 = 1 + rnd(rnd(2) ? 4 : 32);
				slots = slots2;
			}
			if (r >= 3 && r < 5)
			{
				ref::pgs_release_vsync_images();
				pgs_sync_ring_release(&ring, &b_ops);
				compare("release", step);
				continue;
			}
			/* the frontend's index: usually the next, sometimes skipping
			 * ahead (it showed frames on its own), sometimes anywhere */
			const uint32_t k = rnd(10);
			index = k < 6 ? (index + 1) % slots : k < 9 ? (index + 1 + rnd(slots)) % slots : rnd(slots);
			if (index >= slots)
				index = 0;
			if (rnd(8) == 0)
				continue; /* a dupe: no image, nothing turns */

			ref::repeat(slots, index);
			pgs_sync_ring_repeat(&ring, slots, index, &b_ops);
			compare("repeat", step);

			/* the scanout: a spare of its size, or a new image */
			const uint32_t *sz = sizes[rnd(nsizes)];
			ref::Vulkan::ImageCreateInfo info = { sz[0], sz[1] };
			ref::ImageHandle a = ref::take(info);
			void *b = pgs_image_spares_take(&ring.spares, sz[0], sz[1]);
			CHECK(id_a(a.p) == id_b(b), "take %d: %d vs %d", step, id_a(a.p), id_b(b));
			if (!a.p && !b)
			{
				a_img[n_img] = { 1, sz[0], sz[1] };
				b_img[n_img] = { 1, sz[0], sz[1] };
				a = ref::ImageHandle(&a_img[n_img]);
				b = &b_img[n_img];
				n_img++;
			}
			compare("take", step);
			if (!a.p || !b)
				break;
			pgs_image_ref handed = { b, static_cast<BImage *>(b)->w, static_cast<BImage *>(b)->h };
			ref::hand_over(slots, index, std::move(a));
			pgs_sync_ring_hand_over(&ring, slots, index, handed, &b_ops);
			compare("hand over", step);
		}
	}
	ref::pgs_release_vsync_images();
	pgs_sync_ring_release(&ring, &b_ops);
	compare("end", 0);
	for (int i = 0; i < n_img; i++)
		CHECK(b_img[i].refs == 0, "image %d leaked: %d", i, b_img[i].refs);
	field_runs(runs);
	printf("pgsring: %s (%d)\n", fails ? "FAIL" : "ok", fails);
	return fails != 0;
}
