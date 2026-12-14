// The instance hazard test as gs_renderer.cpp had it at 53c3a8c9a:
// page_rect_overlaps, instance_has_hazard and compute_instance_hazard_mask's
// pair loop, the rects handed in (they are built the same way on both
// sides). The reference pgs_instance_hazard_equiv checks pgs_util.c
// against.
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include "common.h"
#include "pgs_util.h"

namespace pgs_instance_hazard_reference
{
typedef ParallelGS::pgs_page_rect PageRect;
static constexpr uint32_t MaxRenderPassInstances = 8;
struct RenderPass
{
	struct Instance
	{
		bool z_sensitive;
		bool z_write;
	};
};

static bool page_rect_overlaps(const PageRect &a, const PageRect &b)
{
	// TODO: Ignore page wrapping for now ...
	uint32_t a_start_page = a.base_page;
	uint32_t a_end_page = a.base_page + (a.page_height - 1) * a.page_stride + a.page_width - 1;

	uint32_t b_start_page = b.base_page;
	uint32_t b_end_page = b.base_page + (b.page_height - 1) * b.page_stride + b.page_width - 1;

	uint32_t overlap_lo = std::max<uint32_t>(a_start_page, b_start_page);
	uint32_t overlap_hi = std::min<uint32_t>(a_end_page, b_end_page);

	return overlap_lo <= overlap_hi;
}

static bool instance_has_hazard(const RenderPass::Instance &a, const RenderPass::Instance &b,
                                const PageRect &a_fb_rect, const PageRect &a_z_rect,
                                const PageRect &b_fb_rect, const PageRect &b_z_rect)
{
	if (page_rect_overlaps(a_fb_rect, b_fb_rect))
		return true;
	if (b.z_sensitive && page_rect_overlaps(a_fb_rect, b_z_rect))
		return true;
	if (a.z_sensitive && page_rect_overlaps(b_fb_rect, a_z_rect))
		return true;
	if (a.z_sensitive && b.z_sensitive && (a.z_write || b.z_write) && page_rect_overlaps(a_z_rect, b_z_rect))
		return true;

	return false;
}


static bool instance_hazard_mask(uint8_t (&mask)[MaxRenderPassInstances], const RenderPass::Instance *instance,
                                 uint32_t num_instances, const PageRect *fb_rects, const PageRect *z_rects)
{
	memset(mask, 0, sizeof(mask));
	bool has_hazard = false;
	for (uint32_t i = 0; i < num_instances; i++)
	{
		for (uint32_t j = i + 1; j < num_instances; j++)
		{
			if (instance_has_hazard(instance[i], instance[j], fb_rects[i], z_rects[i], fb_rects[j], z_rects[j]))
			{
				mask[i] |= 1u << j;
				mask[j] |= 1u << i;
				has_hazard = true;
			}
		}
	}

	return has_hazard;
}
}
