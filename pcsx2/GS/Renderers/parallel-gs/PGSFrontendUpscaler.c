/* SPDX-License-Identifier: LGPL-3.0+ */

/* The frontend's temporal upscaler (PGSFrontendUpscaler.h). MSVC C89. */

#include <string.h>

#include "../Vulkan/VKLoaderPlatformDefines.h"
#include "pgs_gs.h"
#include "pgs_upscaler.h"
#include "PGSFrontendD3D12.h"
#include "PGSFrontendUpscaler.h"
#include "../../GSLibretroHooks.h"

/* Set and cleared while no renderer is open */
static const struct retro_hw_render_upscaler_interface *pgs_fu_iface;

static struct
{
	pgs_upscaler *upscaler;
	int refused;              /* no memory for it: not asked again */
	struct retro_hw_upscaler_request request;
	int factor;               /* frames are drawn at 2^factor; -1: not for the upscaler */
	int field;                /* one field a frame, at the frame's height */
	uint32_t width, height;   /* the last picture, at its native size */
	uint32_t lod_width;       /* the width the LOD bias is for */
	int lod_bias;
	pgs_sync_ring rings[PGS_UPSCALER_IMAGES];
	struct retro_hw_upscaler_inputs inputs;
} pgs_fu;

static const pgs_image_ops pgs_fu_image_ops = {
	(void (*)(void *))granite_image_retain, (void (*)(void *))granite_image_release
};

void pgs_frontend_upscaler_attach(retro_environment_t cb)
{
	const struct retro_hw_render_upscaler_interface *iface = NULL;
	if (cb && !cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&iface))
		iface = NULL;
	pgs_fu_iface = iface && iface->interface_version == RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION &&
	               iface->get_request && iface->set_inputs ? iface : NULL;
}

int pgs_frontend_upscaler_possible(void)
{
	return pgs_fu_iface != NULL;
}

/* Queried by the frontend thread, which owns the GS ring. Merely
 * advertising the interface does not mean a request could be met. */
int pgs_frontend_upscaler_active(void)
{
	return pgs_fu.upscaler && pgs_fu.factor >= 0;
}

/* Samples of the grid: a frame's rows and columns, or a field's, which has
 * twice the rows for its lines */
static uint32_t pgs_fu_samples(int factor, int field)
{
	return 1u << (2 * factor + (field ? 1 : 0));
}

int pgs_frontend_upscaler_begin(pgs_gs *gs, uint32_t *samples, int loading)
{
	struct retro_hw_upscaler_request request;
	const PrivRegisterState *priv = &gs->priv_registers;
	/* (the same as pgs_gs_vsync takes a field rendered game by) */
	const int field = priv->smode2.INT && priv->smode2.FFMD && priv->smode1.CMOD != PGS_SMODE1_CMOD_PROGRESSIVE;
	const uint32_t width = pgs_fu.width ? pgs_fu.width : (gs->field_display_width ? gs->field_display_width : 640);
	const uint32_t height = pgs_fu.height ? pgs_fu.height : (gs->field_display_width ? 480 : 448);
	/* (16 is what there is memory for: more would have it made again) */
	const uint32_t device_most = pgs_renderer_max_super_sampling(&gs->renderer);
	const uint32_t most = device_most < 16 ? device_most : 16;
	pgs_upscaler_range range;
	uint32_t phases;
	int factor = -1, max_factor = 2, current, resized;

	memset(&request, 0, sizeof(request));
	if (pgs_fu_iface && gs->renderer.upscaler_programs[0] && !pgs_fu.refused &&
	    pgs_fu_iface->get_request(pgs_fu_iface->handle, &request))
	{
		range.want_width = request.render_width;
		range.want_height = request.render_height;
		range.min_width = request.min_render_width;
		range.min_height = request.min_render_height;
		range.max_width = request.max_render_width;
		range.max_height = request.max_render_height;
		/* what is drawn at stands while what is asked for does */
		current = request.render_width == pgs_fu.request.render_width &&
		          request.render_height == pgs_fu.request.render_height && field == pgs_fu.field ? pgs_fu.factor : -1;
		while (max_factor && pgs_fu_samples(max_factor, field) > most)
			max_factor--;
		factor = pgs_upscaler_factor(&range, width, height, max_factor, current);
		/* (a field at its own size is put together with the one before) */
		if (field && factor == 0)
			factor = max_factor && (width << 1) <= range.max_width && (height << 1) <= range.max_height ? 1 : -1;
	}
	if (factor > 0 && !pgs_gs_prepare_super_sampling_rate(gs, pgs_fu_samples(factor, field), 1, loading))
	{
		*samples = 0;
		factor = -1;
	}
	if (factor >= 0 && !pgs_fu.upscaler)
	{
		pgs_fu.upscaler = pgs_upscaler_new();
		if (!pgs_fu.upscaler)
		{
			pgs_fu.refused = 1;
			factor = -1;
		}
	}

	if (factor >= 0 && (request.mip_bias != pgs_fu.request.mip_bias ||
	    request.render_width != pgs_fu.request.render_width || width != pgs_fu.lod_width))
	{
		pgs_fu.lod_width = width;
		pgs_fu.lod_bias = pgs_upscaler_lod_bias(request.mip_bias, request.render_width, width);
	}
	resized = request.output_width != pgs_fu.request.output_width ||
	          request.output_height != pgs_fu.request.output_height;
	pgs_fu.request = request;
	if (factor < 0)
	{
		if (pgs_fu.factor >= 0 && pgs_fu.upscaler)
			pgs_upscaler_reset(pgs_fu.upscaler);
		pgs_fu.factor = -1;
		pgs_gs_set_upscaler(gs, NULL, 0);
		return 0;
	}

	if (resized || factor != pgs_fu.factor || field != pgs_fu.field)
	{
		pgs_fu.factor = factor;
		pgs_fu.field = field;
		pgs_upscaler_reset(pgs_fu.upscaler);
	}
	/* Eight frames for each pixel the upscaler makes of one */
	{
		const float ratio = request.output_width ? (float)request.output_width / (float)(width << factor) : 1.0f;
		phases = (uint32_t)(8.0f * ratio * ratio + 0.5f);
		if (phases < 8)
			phases = 8;
		else if (phases > 64)
			phases = 64;
		/* odd, so that run-ahead, which draws each frame twice, gets to
		 * every one of them */
		phases |= 1;
	}
	pgs_upscaler_configure(pgs_fu.upscaler, (uint32_t)factor, (uint32_t)(factor + (field ? 1 : 0)), phases);
	pgs_gs_set_upscaler(gs, pgs_fu.upscaler, pgs_fu.lod_bias);
	*samples = factor ? pgs_fu_samples(factor, field) : 1;
	return 1;
}

void pgs_frontend_upscaler_scanout(pgs_vsync_info *info)
{
	unsigned i;
	if (pgs_fu.factor < 0 || !pgs_fu.upscaler)
		return;
	info->high_resolution_scanout = (uint32_t)pgs_fu.factor;
	info->high_res_scanout_filtered = 0;
	info->high_res_scanout_full_field = 1;
	info->upscaler = pgs_fu.upscaler;
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
		info->upscaler_recycle[i] = &pgs_fu.rings[i].spares;
}

void pgs_frontend_upscaler_shown(const pgs_scanout_result *result)
{
	if (pgs_fu.factor < 0 || !result->image)
		return;
	pgs_fu.width = granite_image_width(result->image, 0);
	pgs_fu.height = granite_image_height(result->image, 0);
	if (result->high_resolution_scanout)
	{
		/* (a field's picture is half a line short) */
		pgs_fu.width >>= pgs_fu.factor;
		pgs_fu.height = (pgs_fu.height + (1u << pgs_fu.factor) - 1) >> pgs_fu.factor;
	}
}

void pgs_frontend_upscaler_repeat(uint32_t slots, uint32_t index)
{
	unsigned i;
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
		pgs_sync_ring_repeat(&pgs_fu.rings[i], slots, index, &pgs_fu_image_ops);
}

static void pgs_fu_image(const granite_image_handle *image, unsigned kind, struct retro_hw_upscaler_image *out)
{
	memset(out, 0, sizeof(*out));
	if (!image)
		return;
	out->width = granite_image_width(image, 0);
	out->height = granite_image_height(image, 0);
	if (pgs_d3d12_is_open())
		out->image = pgs_d3d12_resource((uint64_t)(uintptr_t)image->state.image, &out->format, &out->state);
	else
	{
		out->image = (uint64_t)(uintptr_t)image->state.image;
		out->view = (uint64_t)(uintptr_t)image->views.view;
		out->format = (unsigned)pgs_renderer_upscaler_format(kind);
		out->state = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}
}

void pgs_frontend_upscaler_inputs(const pgs_scanout_result *result)
{
	struct retro_hw_upscaler_inputs *in = &pgs_fu.inputs;
	if (!pgs_fu_iface || pgs_fu.factor < 0)
		return;
	if (!result->upscaler_images[PGS_UPSCALER_MOTION])
	{
		pgs_fu_iface->set_inputs(pgs_fu_iface->handle, NULL);
		return;
	}
	memset(in, 0, sizeof(*in));
	in->flags = RETRO_HW_UPSCALER_DEPTH_INVERTED | (result->upscaler_reset ? RETRO_HW_UPSCALER_RESET : 0);
	pgs_fu_image(result->upscaler_images[PGS_UPSCALER_MOTION], PGS_UPSCALER_MOTION, &in->motion_vectors);
	pgs_fu_image(result->upscaler_images[PGS_UPSCALER_DEPTH], PGS_UPSCALER_DEPTH, &in->depth);
	pgs_fu_image(result->upscaler_images[PGS_UPSCALER_MASK], PGS_UPSCALER_MASK, &in->transparency_mask);
	in->jitter_x = result->upscaler_jitter_x;
	in->jitter_y = result->upscaler_jitter_y;
	in->mv_scale_x = 1.0f;
	in->mv_scale_y = 1.0f;
	pgs_fu_iface->set_inputs(pgs_fu_iface->handle, in);
}

void pgs_frontend_upscaler_hand_over(uint32_t slots, uint32_t index, pgs_scanout_result *result)
{
	unsigned i;
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
	{
		pgs_image_ref handed;
		granite_image_handle *image = result->upscaler_images[i];
		handed.image = image;
		handed.width = image ? granite_image_width(image, 0) : 0;
		handed.height = image ? granite_image_height(image, 0) : 0;
		result->upscaler_images[i] = NULL;
		pgs_sync_ring_hand_over(&pgs_fu.rings[i], slots, index, handed, &pgs_fu_image_ops);
	}
}

void pgs_frontend_upscaler_reset(void)
{
	if (pgs_fu.upscaler)
		pgs_upscaler_reset(pgs_fu.upscaler);
}

void pgs_frontend_upscaler_release_images(void)
{
	unsigned i;
	for (i = 0; i < PGS_UPSCALER_IMAGES; i++)
		pgs_sync_ring_release(&pgs_fu.rings[i], &pgs_fu_image_ops);
}

void pgs_frontend_upscaler_close(pgs_gs *gs)
{
	if (gs->upscaler)
		pgs_gs_set_upscaler(gs, NULL, 0);
	pgs_frontend_upscaler_release_images();
	pgs_upscaler_free(pgs_fu.upscaler);
	memset(&pgs_fu, 0, sizeof(pgs_fu));
	pgs_fu.factor = -1;
}
