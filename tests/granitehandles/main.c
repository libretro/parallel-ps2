/* Granite's buffers and images as C handles (Granite/vulkan/
 * buffer_create.h, image_make.h, granite_handles.h):
 * - a handle starts with one reference; retain and release from four
 *   threads at once; the owner's retire runs exactly once, after the
 *   last release, for every handle;
 * - an image handle holds its state and views as given, and makes a
 *   framebuffer (with the compatible pass the caches give for its format
 *   and samples: any clear, load and store) exactly when it has a view
 *   and is a colour attachment of one level and one layer;
 * - a level's size never falls below 1, and a level's view is its own
 *   only when the image has one per level. */
#include <stdio.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "buffer_create.h"
#include "image_make.h"
#include "object_cache.h"
#include "VKLoader.h"

static int s_failed;
#define CHECK(c, ...) do { if (!(c)) { printf("granitehandles: " __VA_ARGS__); printf("\n"); s_failed = 1; return 1; } } while (0)

void pgs_log(int level, const char *fmt, ...) { (void)level; (void)fmt; }
/* (memory_allocator.c, linked for buffer_create.c, reads it; never called here) */
PFN_vkGetPhysicalDeviceMemoryProperties2 pcsx2_vkGetPhysicalDeviceMemoryProperties2;

static uint64_t s_rng = 0xD1B54A32D192ED03ull;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 11); }
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* the owner: counts what it retired */
#define NUM 64
static retro_atomic_int_t s_retired_buffers[NUM], s_retired_images[NUM];
static granite_buffer_handle s_buffers[NUM];
static granite_image_handle s_images[NUM];
static void retire_buffer(void *device, struct granite_buffer_handle *h)
{
	(void)device;
	retro_atomic_fetch_add_int(&s_retired_buffers[h - s_buffers], 1);
}
static void retire_image(void *device, struct granite_image_handle *h)
{
	(void)device;
	retro_atomic_fetch_add_int(&s_retired_images[h - s_images], 1);
}
static const granite_handle_owner s_owner = { NULL, retire_buffer, retire_image };

/* the fake driver for the framebuffers and their passes */
static long s_framebuffers, s_passes;
static VkFramebufferCreateInfo s_last_fb;
static VkResult VKAPI_CALL f_create_fb(VkDevice d, const VkFramebufferCreateInfo *i, const VkAllocationCallbacks *a,
	VkFramebuffer *f) { (void)d; (void)a; s_last_fb = *i; *f = (VkFramebuffer)(uintptr_t)(0x9000 + ++s_framebuffers); return VK_SUCCESS; }
static VkResult VKAPI_CALL f_create_pass(VkDevice d, const VkRenderPassCreateInfo2 *i, const VkAllocationCallbacks *a,
	VkRenderPass *p) { (void)d; (void)i; (void)a; *p = (VkRenderPass)(uintptr_t)(0x5000 + ++s_passes); return VK_SUCCESS; }
static void VKAPI_CALL f_destroy_pass(VkDevice d, VkRenderPass p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }

static void churn(void *user)
{
	unsigned k, i;
	uint64_t r = (uint64_t)(uintptr_t)user * 0x9E3779B97F4A7C15ull + 1;
	(void)user;
	for (k = 0; k < 20000; k++)
	{
		r ^= r << 13; r ^= r >> 7; r ^= r << 17;
		i = (unsigned)(r % NUM);
		/* a reference taken and dropped: never the last */
		if (r & 1)
		{
			granite_buffer_retain(&s_buffers[i]);
			granite_buffer_release(&s_buffers[i]);
		}
		else
		{
			granite_image_retain(&s_images[i]);
			granite_image_release(&s_images[i]);
		}
	}
}

static int run(void)
{
	static struct VulkanDeviceTable table;
	granite_object_caches caches;
	const VkDevice device = (VkDevice)(uintptr_t)0x42;
	unsigned i, round, framebuffers = 0;

	table.vkCreateFramebuffer = f_create_fb;
	table.vkCreateRenderPass2 = f_create_pass;
	table.vkDestroyRenderPass = f_destroy_pass;

	for (round = 0; round < 20; round++)
	{
		sthread_t *threads[4];
		granite_object_caches_init(&caches);
		granite_object_caches_set_device(&caches, device, &table, 1, 0, 0, 0);

		for (i = 0; i < NUM; i++)
		{
			struct granite_buffer b;
			struct granite_image im;
			struct granite_image_views v;
			unsigned extra = rnd_n(4), k;
			int attachment, has_view;
			memset(&b, 0, sizeof(b));
			b.buffer = (VkBuffer)(uintptr_t)(0x100 + i);
			b.info.size = 1 + rnd_n(1 << 20);
			granite_buffer_handle_init(&s_buffers[i], &s_owner, 32u * (i + 1), &b);
			CHECK(s_buffers[i].cookie == 32u * (i + 1) && s_buffers[i].state.buffer == b.buffer &&
			      s_buffers[i].state.info.size == b.info.size && s_buffers[i].owner == &s_owner, "buffer %u's state", i);

			memset(&im, 0, sizeof(im));
			memset(&v, 0, sizeof(v));
			attachment = (int)rnd_n(2);
			has_view = rnd_n(4) != 0;
			im.image = (VkImage)(uintptr_t)(0x200 + i);
			granite_image_info_sampled(&im.info, 1 + rnd_n(64), 1 + rnd_n(64), rnd_n(2) ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R32_UINT);
			if (attachment)
				im.info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
			im.info.levels = rnd_n(3) ? 1 : 2;
			im.info.layers = rnd_n(3) ? 1 : 2;
			im.info.samples = VK_SAMPLE_COUNT_1_BIT;
			if (has_view)
				v.view = (VkImageView)(uintptr_t)(0x300 + i);
			if (im.info.levels > 1 && rnd_n(2))
			{
				v.mip_view_count = im.info.levels;
				for (k = 0; k < v.mip_view_count; k++)
					v.mip_views[k] = (VkImageView)(uintptr_t)(0x400 + 16 * i + k);
			}
			{
				const long before = s_framebuffers;
				const int want = has_view && attachment && im.info.levels == 1 && im.info.layers == 1;
				granite_image_handle_init(&s_images[i], &s_owner, 32u * (i + 100), &im, &v, &caches);
				CHECK(!memcmp(&s_images[i].state, &im, sizeof(im)) && !memcmp(&s_images[i].views, &v, sizeof(v)) &&
				      s_images[i].cookie == 32u * (i + 100), "image %u's state", i);
				CHECK((s_framebuffers - before) == want && (s_images[i].framebuffer != VK_NULL_HANDLE) == want &&
				      (s_images[i].compatible_render_pass != NULL) == want, "image %u: framebuffer %d", i, want);
				if (want)
				{
					const uint32_t f = (uint32_t)im.info.format, smp = 1;
					CHECK(s_images[i].compatible_render_pass ==
					      granite_caches_request_render_pass(&caches, 1, &f, &smp, 1, 2, 3, 1) &&
					      s_last_fb.width == im.info.width && s_last_fb.height == im.info.height &&
					      s_last_fb.attachmentCount == 1 && s_last_fb.pAttachments[0] == v.view &&
					      s_last_fb.renderPass == s_images[i].compatible_render_pass->render_pass,
					      "image %u: its framebuffer", i);
					framebuffers++;
				}
			}
			CHECK(granite_image_width(&s_images[i], 0) == im.info.width &&
			      granite_image_width(&s_images[i], 31) == 1 && granite_image_height(&s_images[i], 31) == 1 &&
			      granite_image_height(&s_images[i], 1) == (im.info.height >> 1 ? im.info.height >> 1 : 1u),
			      "image %u: its sizes", i);
			for (k = 0; k < im.info.levels; k++)
				CHECK(granite_image_mip_view(&s_images[i], k) == (v.mip_view_count ? v.mip_views[k] : v.view),
				      "image %u: level %u's view", i, k);

			retro_atomic_int_init(&s_retired_buffers[i], 0);
			retro_atomic_int_init(&s_retired_images[i], 0);
			for (k = 0; k < extra; k++)
			{
				granite_buffer_retain(&s_buffers[i]);
				granite_image_retain(&s_images[i]);
			}
			for (k = 0; k < extra; k++)
			{
				granite_buffer_release(&s_buffers[i]);
				granite_image_release(&s_images[i]);
			}
		}

		for (i = 0; i < 4; i++)
			threads[i] = sthread_create(churn, (void *)(uintptr_t)(i + 1 + 4 * round));
		for (i = 0; i < 4; i++)
			sthread_join(threads[i]);

		for (i = 0; i < NUM; i++)
			CHECK(retro_atomic_load_acquire_int(&s_retired_buffers[i]) == 0 &&
			      retro_atomic_load_acquire_int(&s_retired_images[i]) == 0, "round %u: %u retired too soon", round, i);
		for (i = 0; i < NUM; i++)
		{
			granite_buffer_release(&s_buffers[i]);
			granite_image_release(&s_images[i]);
			CHECK(retro_atomic_load_acquire_int(&s_retired_buffers[i]) == 1 &&
			      retro_atomic_load_acquire_int(&s_retired_images[i]) == 1, "round %u: %u not retired once", round, i);
		}
		granite_object_caches_deinit(&caches);
	}
	printf("granitehandles: %u buffers and images, 4 threads churning their references, each retired once; "
	       "%u framebuffers where due\n", 20u * NUM, framebuffers);
	return 0;
}

int main(void)
{
	run();
	return s_failed;
}
