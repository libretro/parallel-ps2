/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The renderer's scanout: the CRTC's circuits read out of VRAM, merged
 * the way PMODE says, written back (EXTWRITE) and deinterlaced. See
 * pgs_renderer.h. MSVC C89. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pgs_renderer.h"
#include "pgs_upscaler.h"
#include "pgs_crtc_mode.h"
#include "pgs_scanout.h"
#include "../Granite/vulkan/cmdbuf_handles.h"
#include "../Granite/util/logging.h"
#include "../../../../patch_manager/patch_manager.h"

#ifdef ENABLE_PCSX2_PROFILER
#include "pcsx2/Profiler.h"
#else
#define PROFILE_ZONE_BEGIN(z) 0
#define PROFILE_ZONE_END(z, prev) do { (void)(prev); } while (0)
#endif

/* The privileged registers' fields the scanout reads (gs_registers.h) */
#define SMODE1_LC(p) PGS_REG_FIELD((p)->smode1, 3, 7)
#define SMODE1_CMOD(p) PGS_REG_FIELD((p)->smode1, 13, 2)
#define SMODE1_CMOD_PROGRESSIVE 0u
#define SMODE2_INT(p) PGS_REG_FIELD((p)->smode2, 0, 1)
#define SMODE2_FFMD(p) PGS_REG_FIELD((p)->smode2, 1, 1)
#define SMODE2_DPMS(p) PGS_REG_FIELD((p)->smode2, 2, 2)
#define SYNCV_VDP(p) PGS_REG_FIELD((p)->syncv, 42, 11)
#define EXTWRITE_WRITE(p) PGS_REG_FIELD((p)->extwrite, 0, 1)
#define PMODE_EN1(p) PGS_REG_FIELD((p)->pmode, 0, 1)
#define PMODE_EN2(p) PGS_REG_FIELD((p)->pmode, 1, 1)
#define PMODE_CRTMD(p) PGS_REG_FIELD((p)->pmode, 2, 3)
#define PMODE_MMOD(p) PGS_REG_FIELD((p)->pmode, 5, 1)
#define PMODE_AMOD(p) PGS_REG_FIELD((p)->pmode, 6, 1)
#define PMODE_SLBG(p) PGS_REG_FIELD((p)->pmode, 7, 1)
#define PMODE_ALP(p) PGS_REG_FIELD((p)->pmode, 8, 8)
#define PMODE_MMOD_ALPHA_ALP 1u
#define PMODE_SLBG_ALPHA_BLEND_CIRCUIT2 0u
#define DISPFB_FBW(reg) PGS_REG_FIELD(reg, 9, 6)
#define DISPFB_PSM(reg) PGS_REG_FIELD(reg, 15, 5)
#define DISPFB_DBX(reg) PGS_REG_FIELD(reg, 32, 11)
#define DISPFB_DBY(reg) PGS_REG_FIELD(reg, 43, 11)
#define DISPLAY_DX(reg) PGS_REG_FIELD(reg, 0, 12)
#define DISPLAY_DY(reg) PGS_REG_FIELD(reg, 12, 11)
#define DISPLAY_MAGH(reg) PGS_REG_FIELD(reg, 23, 4)
#define DISPLAY_MAGV(reg) PGS_REG_FIELD(reg, 27, 2)
#define DISPLAY_DW(reg) PGS_REG_FIELD(reg, 32, 12)
#define DISPLAY_DH(reg) PGS_REG_FIELD(reg, 44, 11)
#define EXTBUF_EXBP(p) PGS_REG_FIELD((p)->extbuf, 0, 14)
#define EXTBUF_EXBW(p) PGS_REG_FIELD((p)->extbuf, 14, 6)
#define EXTBUF_FBIN(p) PGS_REG_FIELD((p)->extbuf, 20, 2)
#define EXTBUF_WFFMD(p) PGS_REG_FIELD((p)->extbuf, 22, 1)
#define EXTBUF_EMODA(p) PGS_REG_FIELD((p)->extbuf, 23, 2)
#define EXTBUF_EMODC(p) PGS_REG_FIELD((p)->extbuf, 25, 2)
#define EXTBUF_WDX(p) PGS_REG_FIELD((p)->extbuf, 32, 11)
#define EXTBUF_WDY(p) PGS_REG_FIELD((p)->extbuf, 43, 11)
#define EXTDATA_SX(p) PGS_REG_FIELD((p)->extdata, 0, 12)
#define EXTDATA_SY(p) PGS_REG_FIELD((p)->extdata, 12, 11)
#define EXTDATA_SMPH(p) PGS_REG_FIELD((p)->extdata, 23, 4)
#define EXTDATA_SMPV(p) PGS_REG_FIELD((p)->extdata, 27, 2)
#define EXTDATA_WW(p) PGS_REG_FIELD((p)->extdata, 32, 12)
#define EXTDATA_WH(p) PGS_REG_FIELD((p)->extdata, 44, 11)
#define BGCOLOR_R(p) PGS_REG_FIELD((p)->bgcolor, 0, 8)
#define BGCOLOR_G(p) PGS_REG_FIELD((p)->bgcolor, 8, 8)
#define BGCOLOR_B(p) PGS_REG_FIELD((p)->bgcolor, 16, 8)

static const float pgs_label_color[4] = { 1.0f, 0.8f, 0.8f, 1.0f };

static void pgs_scanout_label(granite_cmdbuf *cmd, const char *fmt, ...)
{
	char label[256];
	va_list ap;
	if (!cmd->debug_markers)
		return;
	va_start(ap, fmt);
	vsnprintf(label, sizeof(label), fmt, ap);
	va_end(ap);
	granite_cmdbuf_insert_label(cmd, label, pgs_label_color);
}

static void pgs_granite_image_retain(void *image)
{
	granite_image_retain((granite_image_handle *)image);
}

static void pgs_granite_image_release(void *image)
{
	granite_image_release((granite_image_handle *)image);
}

const pgs_image_ops granite_image_ops = { pgs_granite_image_retain, pgs_granite_image_release };

granite_image_handle *pgs_renderer_acquire_scanout_image(pgs_renderer *r, granite_image_handle **slot,
	const struct granite_image_info *info, pgs_image_spares *recycle)
{
	/* The kept one first, then one the caller gave back, then a new one.
	 * Every user of these images starts from VK_IMAGE_LAYOUT_UNDEFINED, so
	 * whatever a reused image held is discarded, never read. */
	if (*slot && granite_image_width(*slot, 0) == info->width && granite_image_height(*slot, 0) == info->height)
		return *slot;

	pgs_release_image(slot);

	if (recycle)
	{
		/* (its reference is the slot's now) */
		void *image = pgs_image_spares_take(recycle, info->width, info->height);
		if (image)
		{
			*slot = (granite_image_handle *)image;
			return *slot;
		}
	}

	*slot = granite_device_create_image(r->device, info, NULL);
	return *slot;
}

static void pgs_renderer_sample_crtc_circuit(pgs_renderer *r, granite_cmdbuf *cmd, const granite_image_handle *img,
	uint64_t dispfb, const pgs_sampling_rect *rect, uint32_t super_samples, uint32_t scale_x_log2,
	uint32_t scale_y_log2, int filtered, const granite_image_handle *promoted)
{
	const pgs_dispatch_ctx ctx = pgs_renderer_dispatch_ctx(r, cmd);
	/* (PS1 mode's movie format is uploaded, never drawn: there is nothing
	 * promoted or super-sampled to read of it) */
	if (DISPFB_PSM(dispfb) == PS_GPU24)
	{
		pgs_dispatch_sample_crtc_circuit_gpu24(&ctx, r->sample_quad_gpu24, img, dispfb, rect, super_samples, scale_x_log2,
		                                       scale_y_log2);
		return;
	}
	pgs_dispatch_sample_crtc_circuit(&ctx, r->sample_quad[0], r->sample_quad[1], img, dispfb, rect, super_samples,
	                                 scale_x_log2, scale_y_log2, filtered, promoted);
}

/* The deinterlaced picture of the fields in the ring (a reference of the
 * caller's). */
static granite_image_handle *pgs_renderer_fastmad_deinterlace(pgs_renderer *r, granite_cmdbuf *cmd,
	const pgs_vsync_info *vsync)
{
	struct granite_image_info image_info;
	granite_image_handle *deinterlaced = NULL;
	const granite_image_handle *fields[4];
	pgs_dispatch_ctx ctx;
	int i;

	granite_image_info_sampled(&image_info, r->vsync_fields.field[0].width, r->vsync_fields.field[0].height * 2,
	                           VK_FORMAT_R8G8B8A8_UNORM);
	image_info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
	                   VK_IMAGE_USAGE_SAMPLED_BIT;

	pgs_renderer_acquire_scanout_image(r, &deinterlaced, &image_info, vsync->recycle);
	if (!deinterlaced)
		return NULL;
	granite_device_name_image(r->device, deinterlaced, "Deinterlaced");

	ctx = pgs_renderer_dispatch_ctx(r, cmd);
	for (i = 0; i < 4; i++)
		fields[i] = (const granite_image_handle *)r->vsync_fields.field[i].image;
	pgs_dispatch_weave(&ctx, r->weave_quad, deinterlaced, fields, vsync->phase, vsync->deinterlace,
	                   vsync->dst_layout, vsync->dst_stage, vsync->dst_access);
	return deinterlaced;
}

static void pgs_renderer_label_registers(granite_cmdbuf *cmd, const pgs_priv_regs *priv)
{
	pgs_scanout_label(cmd, "PMODE: SLBG %u - ALP %u - MMOD %u - CRTMD %u - AMOD %u", PMODE_SLBG(priv),
	                  PMODE_ALP(priv), PMODE_MMOD(priv), PMODE_CRTMD(priv), PMODE_AMOD(priv));
	pgs_scanout_label(cmd, "SMODE2: DPMS %u, FFMD %u, INT %u", SMODE2_DPMS(priv), SMODE2_FFMD(priv),
	                  SMODE2_INT(priv));
	/* Unimplemented. */
	pgs_scanout_label(cmd, "EXTWRITE: %u", EXTWRITE_WRITE(priv));
	pgs_scanout_label(cmd, "EXTBUF: 0x%x - stride %u - EMODA %u - EMODC %u - FBIN %u - WDX/Y %u, %u - WFFMD %u",
	                  EXTBUF_EXBP(priv) * PGS_BLOCK_ALIGNMENT_BYTES, EXTBUF_EXBW(priv) * PGS_BUFFER_WIDTH_SCALE,
	                  EXTBUF_EMODA(priv), EXTBUF_EMODC(priv), EXTBUF_FBIN(priv), EXTBUF_WDX(priv), EXTBUF_WDY(priv),
	                  EXTBUF_WFFMD(priv));
	pgs_scanout_label(cmd, "EXTDATA: SX/Y %u, %u - SMPH/V %u, %u - WW/WH %u, %u", EXTDATA_SX(priv),
	                  EXTDATA_SY(priv), EXTDATA_SMPH(priv), EXTDATA_SMPV(priv), EXTDATA_WW(priv), EXTDATA_WH(priv));
}

/* One circuit bound for its blit into the merged image, and its viewport
 * (0: nothing of it shows). */
static int pgs_renderer_blit_circuit(pgs_renderer *r, granite_cmdbuf *cmd, const granite_image_handle *circuit,
	const VkRect2D *crtc_rect, int high_resolution, uint32_t scale_x_log2, uint32_t scale_y_log2, int shift_half_line,
	VkViewport *vp)
{
	granite_cmdbuf_set_program(cmd, r->blit_quad);
	granite_cmdbuf_set_texture_sampler(cmd, 0, 0, circuit, GRANITE_STOCK_SAMPLER_LINEAR_CLAMP);
	memset(vp, 0, sizeof(*vp));
	vp->maxDepth = 1.0f;
	return pgs_scanout_viewport((const pgs_crtc_rect *)crtc_rect, high_resolution, scale_x_log2, scale_y_log2,
	                            shift_half_line, &vp->x);
}

/* The frame buffer a circuit shows, as FRAME's FBP has it */
static uint32_t pgs_upscaler_fbp(const pgs_renderer *r, uint64_t dispfb)
{
	return gs_display_page_decode((uint32_t)dispfb, r->vram_size) & 511u;
}

pgs_scanout_result pgs_renderer_vsync(pgs_renderer *r, const pgs_priv_regs *priv, const pgs_vsync_info *info,
	uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2, const granite_image_handle *promoted1,
	const granite_image_handle *promoted2)
{
	pgs_scanout_result result;
	struct granite_image_info image_info;
	granite_image_handle *circuit[2];
	granite_image_handle *merged = NULL;
	granite_cmdbuf *cmd;
	pgs_scanout_request scanout_req;
	pgs_scanout_plan plan;
	pgs_scanout_circuits circuits;
	const granite_image_handle *promoted[2];
	uint64_t dispfb_bits[2], display_bits[2];
	uint32_t phase_offset[2];
	int enabled[2];
	/* what of each circuit's frame buffer its image is, for an upscaler */
	uint32_t circuit_stride[2] = { 1, 1 };
	VkRect2D crtc_rects[2];
	uint32_t high_resolution_scanout, scanout_scale_x_log2, scanout_scale_y_log2, super_samples;
	uint32_t phase = 0, clock_divider, mode_width, mode_height, real_mode_width;
	uint32_t MMOD, ALP, SLBG;
	int is_interlaced, force_deinterlace, alternative_sampling, double_strike, field_aware_rendering;
	int scanout_filtered, force_progressive, should_deinterlace, will_deinterlace, need_intermediate_pass;
	int scan_offset_x, scan_offset_y;
	float sampling_rate_mhz;
	VkPipelineStageFlags2 dst_stage;
	VkClearColorValue clear_color;
	int zone;
	unsigned c;
	static const char *const circuit_names[2] = { "Circuit1", "Circuit2" };

	memset(&result, 0, sizeof(result));
	if (!r->device)
		return result;

	/* Assume that all pending operations have been flushed. */
	pgs_renderer_ensure_cmd(r, &r->direct_cmd, GRANITE_QUEUE_GRAPHICS);
	cmd = r->direct_cmd;

	granite_cmdbuf_begin_region(cmd, "vsync", NULL);

	granite_image_info_sampled(&image_info, 1, 1, VK_FORMAT_R8G8B8A8_UNORM);
	image_info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
	                   VK_IMAGE_USAGE_SAMPLED_BIT;

	circuit[0] = NULL;
	circuit[1] = NULL;

	force_progressive = info->force_progressive;
	/* How far beyond native, the mode's raster and where it starts (pgs_scanout.c). */
	scanout_req.cmod = SMODE1_CMOD(priv);
	scanout_req.lc = SMODE1_LC(priv);
	scanout_req.interlaced = SMODE2_INT(priv);
	scanout_req.ffmd = SMODE2_FFMD(priv);
	scanout_req.vdp = SYNCV_VDP(priv);
	scanout_req.extwrite = EXTWRITE_WRITE(priv);
	scanout_req.sampling_x_log2 = sampling_rate_x_log2;
	scanout_req.sampling_y_log2 = sampling_rate_y_log2;
	scanout_req.high_resolution = info->high_resolution_scanout;
	scanout_req.force_progressive = force_progressive;
	scanout_req.overscan = info->overscan;
	scanout_req.full_field = info->high_res_scanout_full_field;
	scanout_req.filtered = info->high_res_scanout_filtered;
	pgs_scanout_setup(&scanout_req, &plan);

	high_resolution_scanout = plan.high_resolution;
	is_interlaced = plan.interlaced != 0;
	force_deinterlace = plan.force_deinterlace != 0;
	alternative_sampling = plan.alternative_sampling != 0;
	double_strike = plan.double_strike != 0;
	scanout_scale_x_log2 = plan.scale_x_log2;
	scanout_scale_y_log2 = plan.scale_y_log2;
	field_aware_rendering = plan.field_aware != 0;
	scanout_filtered = plan.filtered != 0;
	super_samples = plan.super_samples;

	if (promoted1 && promoted1->state.info.layers < plan.promoted_layers)
		promoted1 = NULL;
	if (promoted2 && promoted2->state.info.layers < plan.promoted_layers)
		promoted2 = NULL;

	clock_divider = plan.mode.divider;
	scan_offset_x = plan.mode.offset_x;
	scan_offset_y = plan.mode.offset_y;
	mode_width = plan.mode.width;
	mode_height = plan.mode.height;

	switch (plan.kind)
	{
	case PGS_SCANOUT_DTV480:
		pgs_scanout_label(cmd, "DTV 720x480 progressive");
		break;
	case PGS_SCANOUT_NTSC:
		pgs_scanout_label(cmd, "NTSC, field %u", info->phase);
		break;
	case PGS_SCANOUT_NTSC_PROGRESSIVE:
		pgs_scanout_label(cmd, "NTSC, field %u", info->phase);
		pgs_scanout_label(cmd, "Progressive scan");
		break;
	case PGS_SCANOUT_PAL:
		pgs_scanout_label(cmd, "PAL, field %u", info->phase);
		break;
	case PGS_SCANOUT_HDTV_1080I:
		pgs_scanout_label(cmd, "HDTV 1080i, field %u", info->phase);
		break;
	case PGS_SCANOUT_HDTV_720P:
		pgs_scanout_label(cmd, "HDTV 720p");
		break;
	case PGS_SCANOUT_VGA:
		pgs_scanout_label(cmd, "VGA 640x480");
		break;
	case PGS_SCANOUT_UNDOCUMENTED_29:
		pgs_scanout_label(cmd, "Weird undocumented 640x480");
		break;
	default:
		pgs_log(2, "Unknown video format.\n");
		granite_cmdbuf_end_region(cmd);
		zone = PROFILE_ZONE_BEGIN(ZONE_GS_VS_FLUSH);
		pgs_renderer_flush_submit(r, 0);
		PROFILE_ZONE_END(ZONE_GS_VS_FLUSH, zone);
		return result;
	}

	mode_height = pgs_crtc_pal_movie_height(lrps2_patch_manager_display_pal_movie_rows(), mode_height,
	                                        SMODE1_CMOD(priv), SMODE2_INT(priv),
	                                        PMODE_EN1(priv) && DISPFB_FBW(priv->dispfb1), DISPLAY_DH(priv->display1),
	                                        PMODE_EN2(priv) && DISPFB_FBW(priv->dispfb2), DISPLAY_DH(priv->display2));
	/* The verified RR5 profile supplies a complete progressive raster.
	 * Analog component timing otherwise takes the generic 640x448 crop. */
	if (r->field_display_width && SMODE1_CMOD(priv) == SMODE1_CMOD_PROGRESSIVE && !SMODE2_INT(priv))
	{
		mode_width = r->field_display_width;
		mode_height = 480;
		scan_offset_x = (int)(DISPLAY_DX(priv->display2) + clock_divider / 2) / (int)clock_divider;
		scan_offset_y = (int)DISPLAY_DY(priv->display2);
	}

	/* The input may have had a higher resolution: a fake mode with more
	 * lines makes up for it. */
	if (promoted1 && granite_image_height(promoted1, 0) > mode_height)
		mode_height = granite_image_height(promoted1, 0);
	if (promoted2 && granite_image_height(promoted2, 0) > mode_height)
		mode_height = granite_image_height(promoted2, 0);

	if (r->device->debug_marker_sensitive)
		pgs_renderer_label_registers(cmd, priv);

	/* Full-height input, but the CRTC samples only half the lines. Some
	 * games blend two layers with DY = 0 and DY = 1, blending lines 0 and
	 * 1 in phase 0 and 1 and 2 in phase 1. */
	if (alternative_sampling && !force_progressive)
		phase = info->phase;

	/* The circuits read after anti-blur, and where they land (pgs_scanout.c). */
	pgs_scanout_anti_blur(priv->pmode, priv->dispfb1, priv->dispfb2, priv->display1, priv->display2,
	                      info->anti_blur, alternative_sampling, r->vram_size, &circuits);
	if (circuits.anti_blur == PGS_ANTI_BLUR_LAYER0)
		pgs_scanout_label(cmd, "Anti-blur, force layer 0");
	else if (circuits.anti_blur == PGS_ANTI_BLUR_LAYER1)
		pgs_scanout_label(cmd, "Anti-blur, force layer 1");
	MMOD = circuits.mmod;
	ALP = circuits.alp;
	SLBG = circuits.slbg;

	/* Circuit 1 blended by the constant ALP, at ALP 0, puts nothing on
	 * the screen: under a circuit 2 that is on it is not sampled, and
	 * where it would be has no say in where circuit 2 goes. (On its own
	 * it stays, and a blanked screen keeps its size. A feedback write
	 * still takes the merge's alpha from it, and is left as it was.) */
	enabled[0] = circuits.en1 != 0 &&
		!(circuits.en2 != 0 && MMOD == PMODE_MMOD_ALPHA_ALP && ALP == 0 && !EXTWRITE_WRITE(priv));
	enabled[1] = circuits.en2 != 0;
	dispfb_bits[0] = priv->dispfb1;
	dispfb_bits[1] = priv->dispfb2;
	display_bits[0] = priv->display1;
	display_bits[1] = priv->display2;
	promoted[0] = promoted1;
	promoted[1] = promoted2;
	phase_offset[0] = 0;
	phase_offset[1] = 0;

	for (c = 0; c < 2; c++)
	{
		pgs_sampling_rect rect;
		if (!enabled[c])
			continue;

		if (r->device->debug_marker_sensitive)
			pgs_scanout_label(cmd,
			                  "EN%u: 0x%x - %s - stride %u - DBX/Y %u, %u - DX/Y %u, %u - DW/H %u, %u - MAGH/V %u, %u",
			                  c + 1,
			                  gs_display_page_decode((uint32_t)dispfb_bits[c], r->vram_size) * PGS_PAGE_ALIGNMENT_BYTES,
			                  pgs_psm_name(DISPFB_PSM(dispfb_bits[c])), DISPFB_FBW(dispfb_bits[c]) * PGS_BUFFER_WIDTH_SCALE,
			                  DISPFB_DBX(dispfb_bits[c]), DISPFB_DBY(dispfb_bits[c]), DISPLAY_DX(display_bits[c]),
			                  DISPLAY_DY(display_bits[c]), DISPLAY_DW(display_bits[c]), DISPLAY_DH(display_bits[c]),
			                  DISPLAY_MAGH(display_bits[c]), DISPLAY_MAGV(display_bits[c]));

		/* (pgs_scanout.c) */
		pgs_circuit_rect(SMODE2_INT(priv), SMODE2_FFMD(priv), force_progressive, phase, display_bits[c],
		                 promoted[c] ? granite_image_width(promoted[c], 0) : 0,
		                 promoted[c] ? granite_image_height(promoted[c], 0) : 0, &rect);
		phase_offset[c] = rect.phase_offset;
		circuit_stride[c] = rect.phase_stride;
		image_info.width = rect.image_width;
		image_info.height = rect.image_height;

		if (image_info.width && image_info.height)
		{
			if (high_resolution_scanout)
			{
				image_info.width <<= scanout_scale_x_log2;
				image_info.height <<= scanout_scale_y_log2;
			}
			zone = PROFILE_ZONE_BEGIN(ZONE_GS_VS_CIRC);
			circuit[c] = pgs_renderer_acquire_scanout_image(r, &r->scanout_circuits[c], &image_info, info->recycle);
			PROFILE_ZONE_END(ZONE_GS_VS_CIRC, zone);
			if (circuit[c])
			{
				pgs_renderer_sample_crtc_circuit(r, cmd, circuit[c], dispfb_bits[c], &rect, super_samples,
				                                 scanout_scale_x_log2, scanout_scale_y_log2, scanout_filtered,
				                                 promoted[c]);
				granite_device_name_image(r->device, circuit[c], circuit_names[c]);
			}
		}
	}

	pgs_crtc_rects(enabled, display_bits, phase_offset, clock_divider, scan_offset_x, scan_offset_y, mode_width,
	               mode_height, is_interlaced, !info->overscan && !info->crtc_offsets, (pgs_crtc_rect *)crtc_rects);

	real_mode_width = mode_width;
	sampling_rate_mhz = pgs_scanout_sampling_rate(clock_divider, is_interlaced);

	if (info->adapt_to_internal_horizontal_resolution)
	{
		/* The CRTC offset math in the single sampled domain (pgs_scanout.c). */
		const uint32_t shift = high_resolution_scanout ? scanout_scale_x_log2 : 0;
		uint32_t circuit_width[2];
		uint32_t magh[2];
		circuit_width[0] = circuit[0] ? granite_image_width(circuit[0], 0) >> shift : 0;
		circuit_width[1] = circuit[1] ? granite_image_width(circuit[1], 0) >> shift : 0;
		magh[0] = DISPLAY_MAGH(priv->display1) + 1u;
		magh[1] = DISPLAY_MAGH(priv->display2) + 1u;
		pgs_scanout_adapt_width(circuit_width, magh, clock_divider, &sampling_rate_mhz, (pgs_crtc_rect *)crtc_rects,
		                        &mode_width);
	}

	result.mode_width = mode_width;
	result.mode_height = mode_height;
	result.high_resolution_scanout = high_resolution_scanout;
	result.sampling_rate_mhz = sampling_rate_mhz;

	if (info->raw_circuit_scanout && !info->crtc_offsets && !info->overscan &&
	    info->adapt_to_internal_horizontal_resolution && !force_deinterlace && !is_interlaced && !EXTWRITE_WRITE(priv))
	{
		uint32_t effective_mode_width = mode_width;
		uint32_t effective_mode_height = mode_height;
		uint32_t circuit_width[2], circuit_height[2];
		int raw;

		if (high_resolution_scanout)
		{
			effective_mode_width <<= scanout_scale_x_log2;
			effective_mode_height <<= scanout_scale_y_log2;
		}

		/* One circuit read, opaque and within the mode, goes out as it is (pgs_scanout.c). */
		for (c = 0; c < 2; c++)
		{
			circuit_width[c] = circuit[c] ? granite_image_width(circuit[c], 0) : 0;
			circuit_height[c] = circuit[c] ? granite_image_height(circuit[c], 0) : 0;
		}
		raw = pgs_scanout_raw_circuit(circuit_width, circuit_height, MMOD, ALP, SLBG, effective_mode_width,
		                              effective_mode_height);
		if (raw)
		{
			/* the slot's reference goes to the caller */
			result.image = r->scanout_circuits[raw - 1];
			r->scanout_circuits[raw - 1] = NULL;
		}

		if (result.image)
		{
			granite_cmdbuf_image_barrier_handle(cmd, result.image, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
			                                    info->dst_layout, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, info->dst_stage,
			                                    info->dst_access);

			result.internal_width = granite_image_width(result.image, 0) >> scanout_scale_x_log2;
			result.internal_height = granite_image_height(result.image, 0) >> scanout_scale_y_log2;
			result.double_strike = double_strike;

			if (info->upscaler && r->upscaler_programs[0])
			{
				pgs_upscaler_map map;
				map.fbp = pgs_upscaler_fbp(r, dispfb_bits[raw - 1]);
				map.scale_x = high_resolution_scanout ? (float)(1u << scanout_scale_x_log2) : 1.0f;
				map.scale_y = high_resolution_scanout ? (float)(1u << scanout_scale_y_log2) : 1.0f;
				map.offset_x = -(float)DISPFB_DBX(dispfb_bits[raw - 1]) * map.scale_x;
				map.offset_y = -(float)DISPFB_DBY(dispfb_bits[raw - 1]) * map.scale_y;
				map.width = granite_image_width(result.image, 0);
				map.height = granite_image_height(result.image, 0);
				pgs_renderer_upscaler_pass(r, cmd, &map, 1, info, &result);
			}

			zone = PROFILE_ZONE_BEGIN(ZONE_GS_VS_FLUSH);
			pgs_renderer_flush_submit(r, 0);
			PROFILE_ZONE_END(ZONE_GS_VS_FLUSH, zone);
			return result;
		}
	}

	result.internal_width = mode_width;
	result.internal_height = mode_height;
	image_info.width = mode_width << scanout_scale_x_log2;
	image_info.height = mode_height << scanout_scale_y_log2;

	/* No one line flicker from field rendering: half a field line, the
	 * offset between the two fields. */
	if (field_aware_rendering)
		image_info.height -= 1u << (scanout_scale_y_log2 - 1);

	zone = PROFILE_ZONE_BEGIN(ZONE_GS_VS_MERGE);

	/* With deinterlacing the merged field stays here, in the field ring,
	 * and the deinterlaced image is what goes to the caller; otherwise the
	 * merged image itself does, and the caller offers it back once done. */
	should_deinterlace = !high_resolution_scanout && (is_interlaced || force_deinterlace);
	will_deinterlace = !info->skip_deinterlace && should_deinterlace;

	{
		const int img_zone = PROFILE_ZONE_BEGIN(ZONE_GS_VS_IMG);
		if (will_deinterlace)
		{
			/* the field that left the ring, when its size is still the one */
			void *spare = pgs_field_ring_take_spare(&r->vsync_fields, image_info.width, image_info.height,
			                                        &granite_image_ops);
			merged = spare ? (granite_image_handle *)spare : granite_device_create_image(r->device, &image_info, NULL);
		}
		else
			pgs_renderer_acquire_scanout_image(r, &merged, &image_info, info->recycle);
		PROFILE_ZONE_END(ZONE_GS_VS_IMG, img_zone);
	}
	if (!merged)
	{
		granite_cmdbuf_end_region(cmd);
		pgs_renderer_flush_submit(r, 0);
		PROFILE_ZONE_END(ZONE_GS_VS_MERGE, zone);
		memset(&result, 0, sizeof(result));
		return result;
	}

	granite_device_name_image(r->device, merged, "Merged field");

	for (c = 0; c < 2; c++)
		if (circuit[c])
			granite_cmdbuf_image_barrier_handle(cmd, circuit[c], VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
			                                    VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
			                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			                                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

	/* A field taken back from the ring was sampled by the previous
	 * deinterlace; that read ordered before this write. */
	granite_cmdbuf_image_barrier_handle(cmd, merged, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
	                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);

	/* VRAM not rendered to before the sampling is done */
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0);

	memset(&clear_color, 0, sizeof(clear_color));
	clear_color.float32[0] = (float)BGCOLOR_R(priv) * (1.0f / 255.0f);
	clear_color.float32[1] = (float)BGCOLOR_G(priv) * (1.0f / 255.0f);
	clear_color.float32[2] = (float)BGCOLOR_B(priv) * (1.0f / 255.0f);

	granite_cmdbuf_begin_image_pass(cmd, &r->device->caches, merged, 1u << 0, 0, 1u << 0, &clear_color);
	granite_cmdbuf_set_opaque_sprite_state(cmd);

	if (SLBG == PMODE_SLBG_ALPHA_BLEND_CIRCUIT2 && circuit[1])
	{
		VkViewport vp;
		if (pgs_renderer_blit_circuit(r, cmd, circuit[1], &crtc_rects[1], high_resolution_scanout,
		                              scanout_scale_x_log2, scanout_scale_y_log2,
		                              field_aware_rendering && !info->phase, &vp))
		{
			granite_cmdbuf_set_viewport(cmd, &vp);
			granite_cmdbuf_draw(cmd, 3, 1, 0, 0);
		}
	}

	if (circuit[0])
	{
		VkViewport vp;
		if (pgs_renderer_blit_circuit(r, cmd, circuit[0], &crtc_rects[0], high_resolution_scanout,
		                              scanout_scale_x_log2, scanout_scale_y_log2,
		                              field_aware_rendering && !info->phase, &vp))
		{
			granite_cmdbuf_set_viewport(cmd, &vp);

			if (MMOD == PMODE_MMOD_ALPHA_ALP)
			{
				/* Constant blend factor blend. */
				if (ALP != 0xff)
				{
					const float alp = (float)PMODE_ALP(priv) * (1.0f / 255.0f);
					float alps[4];
					alps[0] = alp;
					alps[1] = alp;
					alps[2] = alp;
					alps[3] = alp;
					granite_cmdbuf_set_blend_enable(cmd, 1);
					granite_cmdbuf_set_blend_op(cmd, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD);
					granite_cmdbuf_set_blend_factors(cmd, VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE,
					                                 VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_ZERO);
					/* Dynamic: one pipeline for every ALP, so a fade
					 * builds none. */
					granite_cmdbuf_set_dynamic_blend_constants(cmd, alps);
				}
			}
			else
			{
				/* Normal alpha-blend. */
				granite_cmdbuf_set_blend_enable(cmd, 1);
				granite_cmdbuf_set_blend_op(cmd, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD);
				granite_cmdbuf_set_blend_factors(cmd, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
				                                 VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ZERO);
			}

			granite_cmdbuf_draw(cmd, 3, 1, 0, 0);
		}
	}

	granite_cmdbuf_end_render_pass(cmd);

	need_intermediate_pass = EXTWRITE_WRITE(priv) || is_interlaced || force_deinterlace;
	dst_stage = need_intermediate_pass ? (VkPipelineStageFlags2)VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : info->dst_stage;
	if (EXTWRITE_WRITE(priv))
		dst_stage |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

	granite_cmdbuf_image_barrier_handle(cmd, merged, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                                    need_intermediate_pass ? VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL : info->dst_layout,
	                                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, dst_stage,
	                                    need_intermediate_pass ? (VkAccessFlags2)VK_ACCESS_2_SHADER_SAMPLED_READ_BIT :
	                                    info->dst_access);

	if (EXTWRITE_WRITE(priv))
	{
		const granite_image_handle *readback_image = NULL;
		const uint32_t scanout_width = real_mode_width;
		const uint32_t scanout_height = granite_image_height(merged, 0);

		granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
		granite_cmdbuf_set_program(cmd, r->shaders.extwrite);
		granite_cmdbuf_set_spec_constant_mask(cmd, 3);
		granite_cmdbuf_set_spec_constant(cmd, 0, r->vram_size - 1);
		granite_cmdbuf_set_spec_constant(cmd, 1, (uint32_t)pgs_renderer_can_super_sample(r));
		granite_cmdbuf_set_storage_buffer(cmd, 0, 0, r->buffers.gpu);

		/* The circuit read back: the merged image, or circuit 2 or 1 if read. */
		if (EXTBUF_FBIN(priv) == 0)
			readback_image = merged;
		else if (circuit[1])
			readback_image = circuit[1];
		else if (circuit[0])
			readback_image = circuit[0];

		/* (with the output circuit off: nothing) */
		if (readback_image)
		{
			/* The window, clamped to what the scanout feeds (pgs_scanout.c). */
			pgs_extwrite_push push;
			pgs_page_rect write_rect;
			pgs_extwrite_setup(priv->extbuf, priv->extdata, scanout_width, scanout_height, clock_divider, &push);

			write_rect = pgs_compute_page_rect(EXTBUF_EXBP(priv), EXTBUF_WDX(priv), EXTBUF_WDY(priv),
			                                   push.resolution[0], push.resolution[1], EXTBUF_EXBW(priv), PSMCT32);
			pgs_page_tracker_mark_external_write(r->tracker, &write_rect);
			granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));

			granite_cmdbuf_set_texture_sampler(cmd, 0, 1, readback_image, GRANITE_STOCK_SAMPLER_NEAREST_CLAMP);
			granite_cmdbuf_dispatch(cmd, (push.resolution[0] + 7) / 8, (push.resolution[1] + 7) / 8, 1);
			granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
			                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
		}

		if (!is_interlaced && !force_deinterlace &&
		    (info->dst_stage != VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT ||
		     info->dst_access != VK_ACCESS_2_SHADER_SAMPLED_READ_BIT ||
		     info->dst_layout != VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL))
			granite_cmdbuf_image_barrier_handle(cmd, merged, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, info->dst_layout,
			                                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, info->dst_stage,
			                                    info->dst_access);
	}

	if (will_deinterlace)
	{
		/* The field leaving the ring is next frame's merged image, unless
		 * the ring still holds it under another index (the holes of the
		 * first frames alias); pgs_scanout_images.c. The merged image's
		 * reference is the ring's. */
		pgs_image_ref field;
		field.image = merged;
		field.width = granite_image_width(merged, 0);
		field.height = granite_image_height(merged, 0);
		pgs_field_ring_push(&r->vsync_fields, field, &granite_image_ops);

		/* Crude de-interlace. */
		merged = pgs_renderer_fastmad_deinterlace(r, cmd, info);
	}
	else
		pgs_field_ring_release(&r->vsync_fields, &granite_image_ops);

	granite_cmdbuf_end_region(cmd);

	/* (a picture put together from fields has the motion of none) */
	if (info->upscaler && r->upscaler_programs[0] && !will_deinterlace)
	{
		pgs_upscaler_map maps[2];
		unsigned count = 0;
		for (c = 0; c < 2; c++)
		{
			pgs_upscaler_map *map = &maps[count];
			VkViewport vp;
			float texel_x, texel_y;
			const float scale_x = high_resolution_scanout ? (float)(1u << scanout_scale_x_log2) : 1.0f;
			const float scale_y = high_resolution_scanout ? (float)(1u << scanout_scale_y_log2) : 1.0f;
			if (!circuit[c] || circuit_stride[c] != 1 ||
			    !pgs_scanout_viewport((const pgs_crtc_rect *)&crtc_rects[c], high_resolution_scanout,
			                          scanout_scale_x_log2, scanout_scale_y_log2,
			                          field_aware_rendering && !info->phase, &vp.x))
				continue;
			/* a circuit's pixel in the picture */
			texel_x = vp.width / (float)granite_image_width(circuit[c], 0);
			texel_y = vp.height / (float)granite_image_height(circuit[c], 0);
			map->fbp = pgs_upscaler_fbp(r, dispfb_bits[c]);
			map->scale_x = scale_x * texel_x;
			map->scale_y = scale_y * texel_y;
			map->offset_x = vp.x - (float)DISPFB_DBX(dispfb_bits[c]) * map->scale_x;
			map->offset_y = vp.y - (float)DISPFB_DBY(dispfb_bits[c]) * map->scale_y;
			map->width = granite_image_width(merged, 0);
			map->height = granite_image_height(merged, 0);
			count++;
		}
		if (count)
			pgs_renderer_upscaler_pass(r, cmd, maps, count, info, &result);
	}

	result.image = merged;
	result.interlaced = should_deinterlace;
	result.interlace_phase = info->phase;
	result.double_strike = double_strike;

	pgs_renderer_flush_submit(r, 0);
	PROFILE_ZONE_END(ZONE_GS_VS_MERGE, zone);
	return result;
}
