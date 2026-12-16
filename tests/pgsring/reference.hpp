// Cut from git (GSRendererPGS.cpp and GSRenderer::acquire_scanout_image
// before pgs_scanout_images.c): the frontend's sync-slot ring, its give
// back, and the scanout taking a spare, over a counted stand-in image.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include <utility>

namespace ref {
struct Image
{
	int refs;
	uint32_t w, h;
	uint32_t get_width() const { return w; }
	uint32_t get_height() const { return h; }
};
// IntrusivePtr's semantics: a copy counts, a move does not
struct ImageHandle
{
	Image *p = nullptr;
	ImageHandle() = default;
	explicit ImageHandle(Image *q) : p(q) {}
	ImageHandle(const ImageHandle &o) : p(o.p) { if (p) p->refs++; }
	ImageHandle(ImageHandle &&o) noexcept : p(o.p) { o.p = nullptr; }
	ImageHandle &operator=(const ImageHandle &o) { if (o.p) o.p->refs++; reset(); p = o.p; return *this; }
	ImageHandle &operator=(ImageHandle &&o) noexcept { if (this != &o) { reset(); p = o.p; o.p = nullptr; } return *this; }
	~ImageHandle() { reset(); }
	void reset() { if (p) p->refs--; p = nullptr; }
	explicit operator bool() const { return p != nullptr; }
	bool operator==(const ImageHandle &o) const { return p == o.p; }
	Image *operator->() const { return p; }
};
namespace Util { template <typename T> using IntrusivePtr = ImageHandle; }
namespace Vulkan { struct ImageCreateInfo { uint32_t width, height; }; using Image = ref::Image; }

static std::vector<ImageHandle> vsync_images;
static std::vector<ImageHandle> spare_vsync_images;
static uint32_t last_handed_slot = UINT32_MAX;
static int vsync_descs[32];

static void pgs_release_vsync_images()
{
	vsync_images.clear();
	memset(vsync_descs, 0, sizeof(vsync_descs));
	spare_vsync_images.clear();
	last_handed_slot = UINT32_MAX;
}

static void pgs_give_back(ImageHandle& image, uint32_t sync_slots)
{
	uint32_t i;
	if (!image)
		return;
	for (i = 0; i < sync_slots; i++)
		if (vsync_images[i] == image)
		{
			image.reset();
			return;
		}
	/* One per slot is enough; past that the list is only holding sizes
	 * the mode has moved away from. */
	if (spare_vsync_images.size() > sync_slots)
		spare_vsync_images.erase(spare_vsync_images.begin());
	spare_vsync_images.push_back(std::move(image));
}


static inline void repeat(uint32_t sync_slots, uint32_t sync_index)
{
			if (vsync_images.size() < sync_slots)
				vsync_images.resize(sync_slots);
			/* The slots the frontend went through since the last image
			 * was handed over showed that image again - a frame it
			 * repeated on its own, or a dupe - and hold it until they come
			 * round, as its own slot does. */
			if (last_handed_slot < sync_slots && vsync_images[last_handed_slot])
			{
				uint32_t i = (last_handed_slot + 1) % sync_slots;
				for (; i != sync_index && i != last_handed_slot; i = (i + 1) % sync_slots)
				{
					ImageHandle shown = std::move(vsync_images[i]);
					vsync_images[i] = vsync_images[last_handed_slot];
					pgs_give_back(shown, sync_slots);
				}
			}
}

static inline void hand_over(uint32_t sync_slots, uint32_t sync_index, ImageHandle image)
{
	struct { ImageHandle image; } vsync;
	vsync.image = std::move(image);
			{
				ImageHandle done = std::move(vsync_images[sync_index]);
				vsync_images[sync_index] = vsync.image;
				pgs_give_back(done, sync_slots);
			}
			last_handed_slot = sync_index;
}

static inline ImageHandle take(const Vulkan::ImageCreateInfo &info)
{
	std::vector<ImageHandle> *recycle = &spare_vsync_images;
	ImageHandle slot;
	if (recycle)
	{
		for (size_t i = 0, n = recycle->size(); i < n; i++)
		{
			Util::IntrusivePtr<Vulkan::Image> &img = (*recycle)[i];
			if (img->get_width() == info.width && img->get_height() == info.height)
			{
				slot = std::move(img);
				if (i + 1 != n)
					img = std::move(recycle->back());
				recycle->pop_back();
				return slot;
			}
		}
	}

	return slot;
}
}
