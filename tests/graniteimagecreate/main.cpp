// What making an image or a buffer works out, in C
// (Granite/vulkan/image_create.c), against the device code it replaced
// (reference.hpp, from git): mip chains, usage features, view types and
// usage, queue family sharing for buffers and uploaded images, buffers'
// create info and alignment, and the upload buffer's layout, on random
// and edge inputs.
#include <stdio.h>
#include <string.h>
#include "image_create.h"
#include "reference.hpp"

static uint64_t rng = 0xd1b54a32d192ed03ull;
static uint32_t rnd()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return uint32_t(rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }
/* sizes as images have them, sometimes anything */
static uint32_t extent()
{
	switch (rnd_n(4))
	{
	case 0: return 1u << rnd_n(32);
	case 1: return 1 + rnd_n(4096);
	case 2: return 1 + rnd_n(16);
	default: return rnd() | 1u << rnd_n(32);
	}
}

int main()
{
	unsigned runs = 1000000, differ = 0, uploads = 0, refused = 0;
	for (unsigned run = 0; run < runs; run++)
	{
		/* mip chains (a zero extent has none in Vulkan: the old code's
		 * answer was 0, wrapped, the C's 1) */
		const uint32_t w = extent(), h = extent(), d = rnd_n(4) ? 1 : extent();
		const VkExtent3D e = { w, h, d };
		if (Old::image_num_miplevels(e) != granite_image_num_levels(w, h, d))
			differ++;

		const VkImageUsageFlags usage = rnd() & 0x3ff;
		if (Old::image_usage_to_features(usage) != granite_image_usage_features(usage))
			differ++;

		Old::ImageCreateInfo info = {};
		info.layers = rnd_n(3) ? 1 : 1 + rnd_n(8);
		info.misc = rnd_n(4) ? 0 : rnd();
		info.type = VK_IMAGE_TYPE_2D;
		info.depth = 1;
		if (Old::get_image_view_type(info) !=
		    granite_image_view_type(info.layers, (info.misc & Old::IMAGE_MISC_FORCE_ARRAY_BIT) != 0))
			differ++;

		const VkFormatFeatureFlags2 optimal = rnd_n(2) ? VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | rnd() : rnd() & ~VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT;
		const VkImageUsageFlags any_usage = rnd() | (rnd_n(2) ? 0x80000000u : 0);
		if (Old::view_usage(any_usage, optimal) !=
		    granite_image_view_usage(any_usage, (optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) != 0))
			differ++;

		/* queue families: the same family for several queues, some
		 * absent */
		uint32_t fam[3];
		for (auto &f : fam)
			f = rnd_n(4) == 0 ? VK_QUEUE_FAMILY_IGNORED : rnd_n(3);
		{
			VkBufferCreateInfo a = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
			uint32_t old_sharing[3] = {}, new_sharing[3] = {};
			Old::fill_buffer_sharing_indices(fam, a, old_sharing);
			/* (create_buffer as it is now) */
			VkBufferCreateInfo b = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
			b.queueFamilyIndexCount = granite_queue_sharing(fam, 3, new_sharing);
			if (b.queueFamilyIndexCount > 1)
			{
				b.sharingMode = VK_SHARING_MODE_CONCURRENT;
				b.pQueueFamilyIndices = new_sharing;
			}
			else
				b.queueFamilyIndexCount = 0;
			if (a.sharingMode != b.sharingMode || a.queueFamilyIndexCount != b.queueFamilyIndexCount ||
			    (a.pQueueFamilyIndices == nullptr) != (b.pQueueFamilyIndices == nullptr) ||
			    memcmp(old_sharing, new_sharing, sizeof(uint32_t) * a.queueFamilyIndexCount))
				differ++;
			/* the image's: graphics and transfer */
			uint32_t old_img[3], new_img[3], old_n = 0;
			Old::add_unique_family(old_img, old_n, fam[0]);
			Old::add_unique_family(old_img, old_n, fam[2]);
			const uint32_t two[2] = { fam[0], fam[2] };
			const uint32_t new_n = granite_queue_sharing(two, 2, new_img);
			if (old_n != new_n || memcmp(old_img, new_img, sizeof(uint32_t) * old_n))
				differ++;
		}

		/* buffers' create info and alignment (below 4 GiB: the old code
		 * cut the alignment to 32 bits) */
		{
			VkBufferCreateInfo a, b;
			uint32_t sa[3] = {}, sb[3] = {};
			const VkDeviceSize size = (VkDeviceSize(rnd()) << rnd_n(20)) + 1;
			const VkBufferUsageFlags bu = rnd() & 0x1ffff;
			const bool bda = rnd_n(2);
			memset(&b, 0xcd, sizeof(b));
			Old::buffer_create_info(a, size, bu, bda, fam, sa);
			granite_buffer_create_info(&b, size, bu, bda, fam, 3, sb);
			if (a.sType != b.sType || a.pNext != b.pNext || a.flags != b.flags || a.size != b.size ||
			    a.usage != b.usage || a.sharingMode != b.sharingMode ||
			    a.queueFamilyIndexCount != b.queueFamilyIndexCount ||
			    (a.pQueueFamilyIndices == nullptr) != (b.pQueueFamilyIndices == nullptr) ||
			    (b.pQueueFamilyIndices && b.pQueueFamilyIndices != sb) ||
			    memcmp(sa, sb, sizeof(uint32_t) * a.queueFamilyIndexCount))
				differ++;
			const VkDeviceSize req = VkDeviceSize(1) << rnd_n(rnd_n(2) ? 12 : 31);
			const VkDeviceSize atom = rnd_n(4) ? VkDeviceSize(1) << rnd_n(9) : rnd_n(300);
			if (Old::buffer_alignment(req, atom) != granite_buffer_alignment(req, atom))
				differ++;
		}

		/* upload layouts */
		Old::ImageCreateInfo up = {};
		static const VkFormat known[] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R8G8B8A8_UNORM,
		                                  VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_B8G8R8A8_UNORM };
		up.format = rnd_n(4) ? known[rnd_n(6)] : VkFormat(rnd_n(4) ? rnd_n(130) : 1000156000 + rnd_n(34));
		up.type = rnd_n(8) ? VK_IMAGE_TYPE_2D : VkImageType(rnd_n(3));
		up.layers = rnd_n(8) ? 1 : rnd_n(4);
		up.width = rnd_n(2) ? 1 + rnd_n(256) : extent();
		up.height = rnd_n(2) ? 1 + rnd_n(256) : extent();
		up.levels = rnd_n(6) ? 1 + rnd_n(3) : rnd_n(rnd_n(2) ? 33 : 40);
		std::vector<VkBufferImageCopy> old_blits;
		VkBufferImageCopy new_blits[GRANITE_IMAGE_MAX_LEVELS];
		memset(new_blits, 0xcd, sizeof(new_blits));
		const VkDeviceSize old_size = up.levels > GRANITE_IMAGE_MAX_LEVELS ? 0 : Old::staging_layout(up, old_blits);
		const VkDeviceSize new_size = granite_image_upload_layout(up.format, up.type, up.width, up.height,
		                                                          up.layers, up.levels, new_blits);
		if (old_size != new_size ||
		    (old_size && memcmp(old_blits.data(), new_blits, sizeof(VkBufferImageCopy) * up.levels)))
			differ++;
		if (new_size)
			uploads++;
		else
			refused++;
	}

	/* past 32 levels an upload is refused (the old code took them, for an
	 * image Vulkan cannot make) */
	VkBufferImageCopy blits[GRANITE_IMAGE_MAX_LEVELS];
	if (granite_image_upload_layout(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, 1, 1, 1, 33, blits) != 0 ||
	    granite_image_upload_layout(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, 1, 1, 1, 32, blits) != 32)
		differ++;
	/* past 4 GiB the alignment is kept whole */
	if (granite_buffer_alignment(VkDeviceSize(1) << 33, 64) != VkDeviceSize(1) << 33)
		differ++;
	if (granite_image_num_levels(0, 0, 0) != 1)
		differ++;

	printf("%s: granite image creation, %u runs (%u uploads laid out, %u refused), %u differ\n",
	       differ ? "FAIL" : "PASS", runs, uploads, refused, differ);
	return differ ? 1 : 0;
}
