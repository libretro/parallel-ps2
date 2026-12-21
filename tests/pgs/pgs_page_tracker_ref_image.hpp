/* The page tracker test's stand-in for Granite's Vulkan image: a counted
 * object with an id and a layer count, its end recorded
 * (pgs_page_tracker_equiv.cpp). */
#pragma once
#include <stdint.h>
#include "../ref_pgs_cxx/intrusive.hpp"

/* (the shared structs want the Vulkan type; the headers are not here) */
typedef uint64_t VkDeviceAddress;

void pgs_tracker_test_image_destroyed(uint32_t id);

namespace Vulkan
{
struct ImageCreateInfo
{
	uint32_t layers;
};
struct ImageDeleter
{
	void operator()(struct Image *image);
};
struct Image : Util::IntrusivePtrEnabled<Image, ImageDeleter>
{
	uint32_t id;
	ImageCreateInfo info;
	const ImageCreateInfo &get_create_info() const { return info; }
};
inline void ImageDeleter::operator()(Image *image)
{
	pgs_tracker_test_image_destroyed(image->id);
	delete image;
}
using ImageHandle = Util::IntrusivePtr<Image>;
}
