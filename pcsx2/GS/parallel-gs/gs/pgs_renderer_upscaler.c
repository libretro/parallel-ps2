/* SPDX-License-Identifier: LGPL-3.0+ */

/* The renderer's motion pass for a frontend's temporal upscaler: how far
 * what each pixel of a scanout shows moved, its depth, and where it is
 * translucent (shaders/upscaler_motion.h), drawn from the triangles
 * pgs_upscaler.c writes. MSVC C89. */

#include <string.h>

#include "pgs_renderer.h"
#include "pgs_upscaler.h"
#include "../Granite/vulkan/cmdbuf_handles.h"
#include "shaders/upscaler_motion.inc"

/* shaders/upscaler_motion.h */
#define PGS_UPSCALER_PASS_DEPTH 0u
#define PGS_UPSCALER_PASS_MOTION 1u
#define PGS_UPSCALER_PASS_MASK 2u

typedef struct pgs_upscaler_push
{
	float scale[2];
	float jitter[2];
	uint32_t pass;
} pgs_upscaler_push;

/* (in the order the frontend is told of them) */
static const VkFormat pgs_upscaler_formats[PGS_UPSCALER_IMAGES] = {
	VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R8_UNORM
};
static const char *const pgs_upscaler_names[PGS_UPSCALER_IMAGES] = { "Motion", "Depth", "Translucency" };
typedef char pgs_upscaler_triangle_size[sizeof(pgs_upscaler_triangle) == 80 ? 1 : -1];

VkFormat pgs_renderer_upscaler_format(unsigned image)
{
	return pgs_upscaler_formats[image];
}

int pgs_renderer_upscaler_init(pgs_renderer *r, granite_device *device)
{
	granite_resource_layout vertex, depth, motion;
	granite_shader *vs, *depth_fs, *motion_fs;
	unsigned i;

	/* what each target is drawn with and read as */
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
	{
		const VkFormatFeatureFlags2 need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			(i == PGS_UPSCALER_DEPTH ? (VkFormatFeatureFlags2)VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT : 0);
		if (!granite_device_format_supported(device, pgs_upscaler_formats[i], need, VK_IMAGE_TILING_OPTIMAL))
			return 0;
	}

	memset(&vertex, 0, sizeof(vertex));
	vertex.sets[0].storage_buffer_mask = 1u << 0;
	vertex.sets[0].meta[0] = 1;
	vertex.output_mask = 3;
	vertex.push_constant_size = sizeof(pgs_upscaler_push);
	memset(&depth, 0, sizeof(depth));
	depth.input_mask = 1;
	depth.output_mask = 1;
	memset(&motion, 0, sizeof(motion));
	motion.sets[0].separate_image_mask = 1u << 1;
	motion.sets[0].fp_mask = 1u << 1;
	motion.sets[0].meta[1] = 1;
	motion.input_mask = 3;
	motion.output_mask = 1;
	motion.push_constant_size = sizeof(pgs_upscaler_push);

	vs = granite_device_request_shader(device, pgs_upscaler_motion_vert, sizeof(pgs_upscaler_motion_vert), &vertex);
	depth_fs = granite_device_request_shader(device, pgs_upscaler_depth_frag, sizeof(pgs_upscaler_depth_frag), &depth);
	motion_fs = granite_device_request_shader(device, pgs_upscaler_motion_frag, sizeof(pgs_upscaler_motion_frag),
	                                          &motion);
	if (!vs || !depth_fs || !motion_fs)
		return 0;
	r->upscaler_programs[0] = granite_device_request_program(device, vs, depth_fs);
	r->upscaler_programs[1] = granite_device_request_program(device, vs, motion_fs);
	return r->upscaler_programs[0] && r->upscaler_programs[1];
}

/* The state each target is drawn with */
static void pgs_upscaler_set_state(pgs_renderer *r, granite_cmdbuf *cmd, unsigned image)
{
	granite_cmdbuf_set_opaque_sprite_state(cmd);
	granite_cmdbuf_set_program(cmd, r->upscaler_programs[image != PGS_UPSCALER_DEPTH]);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	if (image == PGS_UPSCALER_DEPTH)
	{
		granite_cmdbuf_set_blend_enable(cmd, 1);
		granite_cmdbuf_set_blend_op(cmd, VK_BLEND_OP_MAX, VK_BLEND_OP_MAX);
		granite_cmdbuf_set_blend_factors(cmd, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE,
		                                 VK_BLEND_FACTOR_ONE);
	}
}

void pgs_renderer_upscaler_pipelines(pgs_renderer *r, granite_pipeline_compile *compiles)
{
	granite_cmdbuf *cmd;
	unsigned i;
	cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
	{
		granite_render_pass_signature sig;
		granite_render_pass_info ops;
		const granite_cached_render_pass *pass;
		memset(&sig, 0, sizeof(sig));
		sig.formats[0] = pgs_upscaler_formats[i];
		sig.samples[0] = VK_SAMPLE_COUNT_1_BIT;
		sig.num_color = 1;
		pass = granite_device_recreate_render_pass(r->device, &sig, NULL);
		memset(&ops, 0, sizeof(ops));
		ops.store_attachments = 1u << 0;
		ops.clear_attachments = 1u << 0;
		granite_device_recreate_render_pass(r->device, &sig, &ops);
		memset(&compiles[i], 0, sizeof(compiles[i]));
		pgs_upscaler_set_state(r, cmd, i);
		granite_cmdbuf_extract_graphics_pipeline_state(cmd, &compiles[i], pass);
	}
	granite_device_submit_discard(r->device, &cmd);
}

/* One target of the pass */
static void pgs_upscaler_draw_target(pgs_renderer *r, granite_cmdbuf *cmd, unsigned image,
	const granite_image_handle *target, const granite_image_handle *depth, VkDeviceSize offset,
	const pgs_upscaler_frame *frame, uint32_t pass)
{
	VkClearColorValue clear_color;
	pgs_upscaler_push push;

	granite_cmdbuf_image_barrier_handle(cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
	                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
	memset(&clear_color, 0, sizeof(clear_color));
	granite_cmdbuf_begin_image_pass(cmd, &r->device->caches, target, 1u << 0, 0, 1u << 0, &clear_color);
	if (frame->triangles)
	{
		pgs_upscaler_set_state(r, cmd, image);
		granite_cmdbuf_set_storage_buffer_range(cmd, 0, 0, r->buffers.pos_scratch.gpu_buffer, offset,
		                                        (VkDeviceSize)frame->triangles * sizeof(pgs_upscaler_triangle));
		if (depth)
			granite_cmdbuf_set_image(cmd, 0, 1, depth->views.view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, depth->cookie);
		push.scale[0] = 2.0f / (float)granite_image_width(target, 0);
		push.scale[1] = 2.0f / (float)granite_image_height(target, 0);
		push.jitter[0] = frame->jitter_x;
		push.jitter[1] = frame->jitter_y;
		push.pass = pass;
		granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
		granite_cmdbuf_draw(cmd, 3, frame->triangles, 0, 0);
	}
	granite_cmdbuf_end_render_pass(cmd);
}

void pgs_renderer_upscaler_pass(pgs_renderer *r, granite_cmdbuf *cmd, const pgs_upscaler_map *maps, unsigned count,
	const pgs_vsync_info *info, pgs_scanout_result *result)
{
	pgs_upscaler_triangle *triangles;
	pgs_upscaler_frame frame;
	granite_image_handle **images = result->upscaler_images;
	struct granite_image_info image_info;
	VkDeviceSize offset;
	unsigned i;

	triangles = (pgs_upscaler_triangle *)pgs_renderer_upscaler_begin(r,
		(VkDeviceSize)PGS_UPSCALER_MAX_TRIANGLES * sizeof(pgs_upscaler_triangle));
	if (!triangles || !pgs_upscaler_show(info->upscaler, maps, count, triangles, &frame))
		return;
	offset = pgs_renderer_upscaler_end(r, (VkDeviceSize)frame.triangles * sizeof(pgs_upscaler_triangle));

	granite_image_info_sampled(&image_info, maps[0].width, maps[0].height, VK_FORMAT_R8_UNORM);
	image_info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
	{
		if (i == PGS_UPSCALER_MASK && !frame.translucent)
			continue;
		image_info.format = pgs_upscaler_formats[i];
		pgs_renderer_acquire_scanout_image(r, &images[i], &image_info, info->upscaler_recycle[i]);
		if (!images[i])
		{
			while (i-- > 0)
			{
				if (images[i])
					granite_image_release(images[i]);
				images[i] = NULL;
			}
			return;
		}
		granite_device_name_image(r->device, images[i], pgs_upscaler_names[i]);
	}

	granite_cmdbuf_begin_region(cmd, "upscaler-motion", NULL);
	pgs_upscaler_draw_target(r, cmd, PGS_UPSCALER_DEPTH, images[PGS_UPSCALER_DEPTH], NULL, offset, &frame,
	                         PGS_UPSCALER_PASS_DEPTH);
	granite_cmdbuf_image_barrier_handle(cmd, images[PGS_UPSCALER_DEPTH], VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                                    VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
	                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
	                                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
	pgs_upscaler_draw_target(r, cmd, PGS_UPSCALER_MOTION, images[PGS_UPSCALER_MOTION], images[PGS_UPSCALER_DEPTH],
	                         offset, &frame, PGS_UPSCALER_PASS_MOTION);
	if (images[PGS_UPSCALER_MASK])
		pgs_upscaler_draw_target(r, cmd, PGS_UPSCALER_MASK, images[PGS_UPSCALER_MASK], images[PGS_UPSCALER_DEPTH],
		                         offset, &frame, PGS_UPSCALER_PASS_MASK);
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
		if (images[i])
			granite_cmdbuf_image_barrier_handle(cmd, images[i],
				i == PGS_UPSCALER_DEPTH ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
				info->dst_layout,
				i == PGS_UPSCALER_DEPTH ? (VkPipelineStageFlags2)VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT :
				(VkPipelineStageFlags2)VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				i == PGS_UPSCALER_DEPTH ? (VkAccessFlags2)0 : (VkAccessFlags2)VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
				info->dst_stage, info->dst_access);
	granite_cmdbuf_end_region(cmd);

	result->upscaler_jitter_x = frame.jitter_x;
	result->upscaler_jitter_y = frame.jitter_y;
	result->upscaler_reset = frame.reset;
}
