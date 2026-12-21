/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSInterface::promote_render_pass_to_backbuffer as it was before
 * pgs_backbuffer.c (gs/gs_interface.cpp, cut from git), on stand-ins for
 * the render pass, its textures' images and the renderer's copy, which
 * records the region copied, with the texture clamp restored to what it
 * was before f10835f689 (see below). tests/pgs/pgs_backbuffer_equiv
 * holds the C to it. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <limits.h>
#include <vector>
#include <algorithm>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"
#include "pgs_vertex_kernels.h"

namespace RefBackbuffer
{
using namespace ParallelGS;
struct VkOffset2D { int32_t x, y; };
struct VkExtent2D { uint32_t width, height; };
struct VkRect2D { VkOffset2D offset; VkExtent2D extent; };
namespace Vulkan
{
struct ImageCreateInfo { uint32_t levels; };
struct Image
{
	uint32_t width, height;
	ImageCreateInfo info;
	uint32_t get_width() const { return width; }
	uint32_t get_height() const { return height; }
	const ImageCreateInfo &get_create_info() const { return info; }
};
struct ImageView { Image image; const Image &get_image() const { return image; } };
}
struct TextureInfo { const Vulkan::ImageView *view; TexInfo info; };
struct Copy { bool made; VkRect2D rect; int texture; };
struct ImageHandle
{
	Copy c = {};
	void reset() { c = {}; }
};
struct PromotedBackbuffer { ImageHandle img; };
struct RenderPass
{
	struct Instance { struct { Reg64<FRAMEBits> frame; } fb; };
	Instance instances[8];
	uint32_t num_instances;
	uint32_t num_primitives;
	const TextureInfo *textures;
	uint32_t num_textures;
};
struct Renderer
{
	const TextureInfo *textures;
	ImageHandle copy_cached_texture(const Vulkan::Image &img, const VkRect2D &rect)
	{
		ImageHandle h;
		h.c.made = true;
		h.c.rect = rect;
		h.c.texture = int(reinterpret_cast<const Vulkan::ImageView *>(&img) - textures[0].view);
		return h;
	}
};
struct Interface
{
	struct { bool backbuffer_promotion = true; } hacks;
	uint32_t vram_size = 4 * 1024 * 1024;
	struct
	{
		PrimitiveAttribute *prim;
		VertexAttribute *attributes;
		std::vector<StateVector> state_vectors;
		const TextureInfo *tex_infos;
	} render_pass;
	Renderer renderer;
	PromotedBackbuffer promoted[8];
	/* every instance's frame buffer is promoted: instance i's FBP is i */
	PromotedBackbuffer *find_promoted_backbuffer(uint32_t fbp) { return fbp < 8 ? &promoted[fbp] : nullptr; }
	void promote(const RenderPass &rp);
};

void Interface::promote(const RenderPass &rp)
{
	if (!hacks.backbuffer_promotion)
		return;

	for (uint32_t instance = 0; instance < rp.num_instances; instance++)
	{
		const RenderPass::Instance &inst = rp.instances[instance];
		uint32_t fbp = inst.fb.frame.desc.page(vram_size);
		PromotedBackbuffer *promoted = find_promoted_backbuffer(fbp);
		if (!promoted)
			continue;

		promoted->img.reset();

		ivec2 lo = { INT32_MAX, INT32_MAX };
		ivec2 hi = { INT32_MIN, INT32_MIN };
		bool is_valid_blit = true;
		uint32_t promoted_tex_index = UINT32_MAX;

		for (uint32_t prim = 0; prim < rp.num_primitives; prim++)
		{
			uint32_t state = render_pass.prim[prim].state;
			uint32_t state_index = (state >> STATE_INDEX_BIT_OFFSET) & ((1 << STATE_INDEX_BIT_COUNT) - 1);
			uint32_t prim_instance = (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
			                         ((1 << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1);

			if (prim_instance != instance)
				continue;

			if ((state & (1u << STATE_BIT_SPRITE)) == 0)
			{
				is_valid_blit = false;
				break;
			}

			StateVector &s = render_pass.state_vectors[state_index];
			if ((s.combiner & COMBINER_TME_BIT) == 0)
			{
				is_valid_blit = false;
				break;
			}

			uint32_t tex_index = (render_pass.prim[prim].tex >> TEX_TEXTURE_INDEX_OFFSET) &
			                     ((1 << TEX_TEXTURE_INDEX_BITS) - 1);

			// Ignore texture feedback.
			if (tex_index >= rp.num_textures)
			{
				is_valid_blit = false;
				break;
			}

			if (promoted_tex_index != UINT32_MAX && tex_index != promoted_tex_index)
			{
				is_valid_blit = false;
				break;
			}

			promoted_tex_index = tex_index;

			// Ignore if mipmapped.
			if (rp.textures[tex_index].view->get_image().get_create_info().levels > 1)
			{
				is_valid_blit = false;
				break;
			}

			ivec2 uv0;
			ivec2 uv1;

			// Crude heuristic, just look at the bounding box being sampled.
			// Promote that region to be the new backbuffer.
			if ((state & (1 << STATE_BIT_PERSPECTIVE)) != 0)
			{
				VertexAttribute &attr0 = render_pass.attributes[3 * prim + 0];
				VertexAttribute &attr1 = render_pass.attributes[3 * prim + 1];

				// The region to promote is read off these coordinates,
				// so a Q they cannot be computed from means there is no
				// region to promote, not a region at whatever the host
				// happens to make of an infinity.
				if (!pgs_q_is_usable(attr0.q) || !pgs_q_is_usable(attr1.q))
				{
					is_valid_blit = false;
					break;
				}

				constexpr float rounding_epsilon = 1.0f / 1024.0f;
				const vec4 &tsz = rp.textures[tex_index].info.sizes;
				uv0 = ivec2{ pgs_f32_to_i32_sat((attr0.st.x / attr0.q) * tsz.x + rounding_epsilon),
				             pgs_f32_to_i32_sat((attr0.st.y / attr0.q) * tsz.y + rounding_epsilon) };
				uv1 = ivec2{ pgs_f32_to_i32_sat((attr1.st.x / attr1.q) * tsz.x + rounding_epsilon),
				             pgs_f32_to_i32_sat((attr1.st.y / attr1.q) * tsz.y + rounding_epsilon) };
			}
			else
			{
				uv0 = ivec2{ int32_t(render_pass.attributes[3 * prim + 0].uv.x) >> PGS_SUBPIXEL_BITS,
				             int32_t(render_pass.attributes[3 * prim + 0].uv.y) >> PGS_SUBPIXEL_BITS };
				uv1 = ivec2{ int32_t(render_pass.attributes[3 * prim + 1].uv.x) >> PGS_SUBPIXEL_BITS,
				             int32_t(render_pass.attributes[3 * prim + 1].uv.y) >> PGS_SUBPIXEL_BITS };
			}

			pgs_pair_min2(&lo, &uv0, &lo);
			pgs_pair_min2(&lo, &uv1, &lo);
			pgs_pair_max2(&hi, &uv0, &hi);
			pgs_pair_max2(&hi, &uv1, &hi);
		}

		if (!is_valid_blit)
			continue;

		const Vulkan::Image &img = render_pass.tex_infos[promoted_tex_index].view->get_image();

		// For purposes of promoting frame to field rendering more gracefully, assume
		// that any field based blit should round the blit rect to something reasonable.
		// Assume that if the height is close enough to these standard progressive heights, we should snap to that.
		// Crude heuristic, but it's very hard to deduce frame to field blending without making some assumptions.
		if (lo.y <= 2)
			lo.y = 0;

		static const int snapped_heights[] = { 224 * 2, 240 * 2, 256 * 2, 288 * 2 };

		if (lo.y == 0)
		{
			for (int snapped_height : snapped_heights)
			{
				if (std::abs(hi.y - snapped_height) <= 2)
				{
					hi.y = snapped_height;
					break;
				}
			}
		}

		{
			const ivec2 img_lo = { 0, 0 };
			const ivec2 img_hi = { int32_t(img.get_width()), int32_t(img.get_height()) };
			/* As before f10835f689 (muglm::clamp(lo, 0, size)): that
			 * commit's pgs_pair_clamp(lo_bound, hi_bound, &lo, &lo) wrote
			 * the upper clamp over the lower one, so a region left of or
			 * above the texture's origin reached the copy with a negative
			 * offset. pgs_backbuffer.c clamps both again. */
			lo.x = std::min(std::max(lo.x, img_lo.x), img_hi.x);
			lo.y = std::min(std::max(lo.y, img_lo.y), img_hi.y);
			hi.x = std::min(std::max(hi.x, img_lo.x), img_hi.x);
			hi.y = std::min(std::max(hi.y, img_lo.y), img_hi.y);
		}

		// Assume bottom-right rules leading to rounding down here.
		// Missing a pixel is better than including too many pixels since it may contain garbage.

		ivec2 extent = { hi.x - lo.x, hi.y - lo.y };
		if (extent.x > 0 && extent.y > 0)
		{
			// The cached texture has been recycled, so need to make a copy of it for later scanout.
			// We don't know yet if we need to resolve the multisamples, so just copy all samples as-is.
			// This should happen at most once per frame, so it's not a big deal.
			promoted->img = renderer.copy_cached_texture(
					img, VkRect2D{{lo.x, lo.y}, {uint32_t(extent.x), uint32_t(extent.y)}});
		}
	}
}
}
