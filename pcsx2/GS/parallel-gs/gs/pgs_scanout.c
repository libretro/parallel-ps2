/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a vsync scans out (pgs_scanout.h). */

#include "pgs_scanout.h"
#include "../../GSDepthAddress.h"
#include <math.h>

#define PGS_CMOD_PROGRESSIVE 0u
#define PGS_CMOD_NTSC 2u
#define PGS_CMOD_PAL 3u
#define PGS_LC_ANALOG 32u
#define PGS_LC_HDTV 22u
#define PGS_LC_VGA 15u
#define PGS_LC_UNKNOWN_29 29u
#define PGS_CLOCK_DIVIDER_COMPOSITE 4u
#define PGS_CLOCK_DIVIDER_COMPONENT 2u
#define PGS_CLOCK_DIVIDER_HDTV 1u

static void pgs_scanout_mode(pgs_crtc_mode *m, unsigned width, unsigned height, int x, int y, unsigned divider)
{
	m->width = width;
	m->height = height;
	m->offset_x = x;
	m->offset_y = y;
	m->divider = divider;
}

void pgs_scanout_setup(const pgs_scanout_request *req, pgs_scanout_plan *plan)
{
	const uint32_t sx = req->sampling_x_log2, sy = req->sampling_y_log2;
	const int progressive = req->cmod == PGS_CMOD_PROGRESSIVE;
	uint32_t high_res = req->high_resolution, x_log2, y_log2;
	int full_height;

	plan->alternative_sampling = req->interlaced && !req->ffmd;
	plan->interlaced = req->interlaced && !(plan->alternative_sampling && req->force_progressive);
	plan->force_deinterlace = !high_res && req->ffmd && req->interlaced && !progressive;
	plan->double_strike = !req->interlaced && !progressive;

	/* tightly packed fields, or upscaling breaks */
	if (!req->force_progressive || req->extwrite || !sx || !sy || plan->force_deinterlace)
		high_res = 0;

	/* never beyond what the sampling grid resolves per axis (2x needs one
	 * position bit more, 4x two), and Y no taller than X: clamped, so a
	 * low grid degrades to native */
	x_log2 = high_res;
	y_log2 = high_res;
	if (high_res)
	{
		if (x_log2 > sx)
			x_log2 = sx;
		if (y_log2 > sy)
			y_log2 = sy;
		if (y_log2 > x_log2)
			y_log2 = x_log2;
		high_res = x_log2 > y_log2 ? x_log2 : y_log2;
	}

	/* One field at the frame's height: a field line is two frame lines,
	 * so Y is a step above X over the field, as many as the grid has
	 * rows (2x the frame at native height, 4x twice, 8x - the full field
	 * from the 4x8 grid - four times); the sparse grid's vertical samples
	 * are not rows and keep 2x. */
	plan->field_aware = high_res && sy && req->ffmd && req->interlaced && !progressive;
	if (plan->field_aware)
	{
		uint32_t field_y_log2 = x_log2 + 1;
		const uint32_t cap = req->full_field ? 3u : 2u;
		if (field_y_log2 > sy)
			field_y_log2 = sy;
		if (field_y_log2 > cap)
			field_y_log2 = cap;
		if (sy - sx == 2)
			field_y_log2 = 1;
		y_log2 = field_y_log2;
		high_res = x_log2 > y_log2 ? x_log2 : y_log2;
	}

	/* the tent only where the grid is spent on resolution: symmetric 4x,
	 * and the 4x8 grid at 4x */
	plan->filtered = req->filtered && x_log2 == 2 && (y_log2 == 2 || y_log2 == 3);
	plan->super_samples = high_res ? 1u << (sx + sy) : 1u;
	plan->promoted_layers = plan->super_samples;

	full_height = !plan->interlaced && !plan->double_strike && !plan->force_deinterlace;
	plan->kind = PGS_SCANOUT_UNKNOWN;
	if (pgs_crtc_dtv480_mode(req->cmod, req->lc, req->interlaced, req->vdp, &plan->mode))
		plan->kind = PGS_SCANOUT_DTV480;
	else if ((req->cmod == PGS_CMOD_NTSC || (progressive && !req->interlaced)) && req->lc == PGS_LC_ANALOG)
	{
		const unsigned divider = progressive ? PGS_CLOCK_DIVIDER_COMPONENT : PGS_CLOCK_DIVIDER_COMPOSITE;
		if (req->overscan)
			pgs_scanout_mode(&plan->mode, 712, 240, 123, 17, divider);
		else
			pgs_scanout_mode(&plan->mode, 640, 224, 159, 25, divider);
		plan->kind = progressive ? PGS_SCANOUT_NTSC_PROGRESSIVE : PGS_SCANOUT_NTSC;
	}
	else if (req->cmod == PGS_CMOD_PAL && req->lc == PGS_LC_ANALOG)
	{
		if (req->overscan)
			pgs_scanout_mode(&plan->mode, 712, 288, 133, 21, PGS_CLOCK_DIVIDER_COMPOSITE);
		else
			pgs_scanout_mode(&plan->mode, 640, 256, 169, 36, PGS_CLOCK_DIVIDER_COMPOSITE);
		plan->kind = PGS_SCANOUT_PAL;
	}
	else if (progressive && req->lc == PGS_LC_HDTV)
	{
		/* (offsets fiddled with until it looked about right) */
		if (req->interlaced)
		{
			pgs_scanout_mode(&plan->mode, 1920, 540, 236, 0, PGS_CLOCK_DIVIDER_HDTV);
			plan->kind = PGS_SCANOUT_HDTV_1080I;
		}
		else
		{
			pgs_scanout_mode(&plan->mode, 1280, 720, 300, 0, PGS_CLOCK_DIVIDER_HDTV);
			plan->kind = PGS_SCANOUT_HDTV_720P;
		}
		/* scanning these out beyond native is bogus */
		high_res = 0;
		x_log2 = 0;
		y_log2 = 0;
		plan->field_aware = 0;
		plan->super_samples = 1;
	}
	else if (progressive && req->lc == PGS_LC_VGA)
	{
		/* (no overscan: matches the known content using VGA) */
		if (req->overscan)
			pgs_scanout_mode(&plan->mode, 714, 520, 101, 14, PGS_CLOCK_DIVIDER_COMPONENT);
		else
			pgs_scanout_mode(&plan->mode, 640, 480, 138, 34, PGS_CLOCK_DIVIDER_COMPONENT);
		plan->kind = PGS_SCANOUT_VGA;
	}
	else if (req->lc == PGS_LC_UNKNOWN_29)
	{
		/* a dump used it */
		pgs_scanout_mode(&plan->mode, 640, 480, 318, 50, PGS_CLOCK_DIVIDER_COMPOSITE);
		plan->kind = PGS_SCANOUT_UNDOCUMENTED_29;
	}

	if (full_height && (plan->kind == PGS_SCANOUT_NTSC || plan->kind == PGS_SCANOUT_NTSC_PROGRESSIVE ||
	                    plan->kind == PGS_SCANOUT_PAL || plan->kind == PGS_SCANOUT_HDTV_1080I ||
	                    plan->kind == PGS_SCANOUT_HDTV_720P))
	{
		plan->mode.height *= 2;
		plan->mode.offset_y *= 2;
	}

	plan->high_resolution = high_res;
	plan->scale_x_log2 = x_log2;
	plan->scale_y_log2 = y_log2;
}

void pgs_circuit_rect(uint32_t interlaced, uint32_t ffmd, int force_progressive, uint32_t phase, uint64_t display,
	uint32_t promoted_width, uint32_t promoted_height, pgs_sampling_rect *rect)
{
	/* DISPLAY: DY 12:11, MAGH 23:4, MAGV 27:2, DW 32:12, DH 44:11 */
	const uint32_t dy = (uint32_t)(display >> 12) & 0x7ffu;
	const uint32_t magh = ((uint32_t)(display >> 23) & 15u) + 1;
	const uint32_t magv = ((uint32_t)(display >> 27) & 3u) + 1;
	uint32_t dw = ((uint32_t)(display >> 32) & 0xfffu) + 1;
	uint32_t dh = ((uint32_t)(display >> 44) & 0x7ffu) + 1;
	const int alternative_sampling = interlaced && !ffmd;
	const int is_interlaced = interlaced && !(alternative_sampling && force_progressive);

	if (promoted_width)
	{
		dw = promoted_width * magh;
		dh = promoted_height * magv;
	}
	rect->image_width = dw / magh;
	rect->image_height = dh / magv;
	rect->valid_width = rect->image_width;

	if (is_interlaced)
	{
		/* FIELD mode reads every other line, starting where DY meets the
		 * field (as DY 0 and 1 in EN1 and EN2 do); FRAME mode the field
		 * as is. Half height either way, and no further than the game
		 * expects. */
		rect->phase_offset = alternative_sampling ? ((dy ^ phase) & 1u) : 0;
		rect->phase_stride = alternative_sampling ? 2 : 1;
		rect->valid_height = (rect->image_height - rect->phase_offset + 1) >> 1;
		rect->image_height = (rect->image_height + 1) >> 1;
	}
	else
	{
		rect->phase_offset = 0;
		rect->phase_stride = 1;
		rect->valid_height = rect->image_height;
		/* even: some games have an odd number of valid lines */
		rect->image_height = (rect->image_height + 1) & ~1u;
	}
}

int pgs_instance_is_deduced_blur(const PrimitiveAttribute *prims, const VertexPosition *pos,
	const VertexAttribute *attr, uint32_t num_prims, uint32_t instance)
{
	uint32_t last_tex_index = UINT32_MAX, i;
	int32_t offset[2] = { 0, 0 };

	if (num_prims > 64)
		return 0;

	for (i = 0; i < num_prims; i++)
	{
		const uint32_t state = prims[i].state;
		uint32_t tex_index;
		int32_t phase[2];
		if (((state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) & ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1)) !=
		        instance ||
		    (prims[i].tex & TEX_PER_SAMPLE_BIT) == 0)
			continue;
		if ((state & (1u << STATE_BIT_PERSPECTIVE)) != 0)
			return 0;

		tex_index = (prims[i].tex >> TEX_TEXTURE_INDEX_OFFSET) & ((1u << TEX_TEXTURE_INDEX_BITS) - 1);
		phase[0] = (int32_t)attr[3 * i].uv.x - pos[3 * i].pos.x;
		phase[1] = (int32_t)attr[3 * i].uv.y - pos[3 * i].pos.y;
		if (last_tex_index == tex_index)
		{
			if (offset[0] != phase[0] || offset[1] != phase[1])
				return 1;
		}
		else
		{
			offset[0] = phase[0];
			offset[1] = phase[1];
		}
		/* a blur samples one texture */
		last_tex_index = tex_index;
	}
	return 0;
}

/* DISPFB: DBX 32:11, DBY 43:11; DISPLAY: DX 0:12, DY 12:11, MAGH 23:4, MAGV 27:2 */
#define PGS_DISPFB_PSM(r) ((uint32_t)((r) >> 15) & 31u)
#define PGS_DISPFB_FBW(r) ((uint32_t)((r) >> 9) & 63u)
#define PGS_DISPFB_DBX(r) ((uint32_t)((r) >> 32) & 0x7ffu)
#define PGS_DISPFB_DBY(r) ((uint32_t)((r) >> 43) & 0x7ffu)
#define PGS_DISPLAY_DX(r) ((uint32_t)(r) & 0xfffu)
#define PGS_DISPLAY_DY(r) ((uint32_t)((r) >> 12) & 0x7ffu)
#define PGS_DISPLAY_MAGH(r) ((uint32_t)((r) >> 23) & 15u)
#define PGS_DISPLAY_MAGV(r) ((uint32_t)((r) >> 27) & 3u)
#define PGS_DISPLAY_DW(r) ((uint32_t)((r) >> 32) & 0xfffu)
#define PGS_DISPLAY_DH(r) ((uint32_t)((r) >> 44) & 0x7ffu)
#define PGS_MMOD_ALPHA_ALP 1u
#define PGS_SLBG_ALPHA_BLEND_CIRCUIT2 0u

void pgs_scanout_anti_blur(uint64_t pmode, uint64_t dispfb1, uint64_t dispfb2, uint64_t display1, uint64_t display2,
	int anti_blur, int alternative_sampling, uint32_t vram_size, pgs_scanout_circuits *out)
{
	out->en1 = (int)(pmode & 1u);
	out->en2 = (int)((pmode >> 1) & 1u);
	out->mmod = (uint32_t)(pmode >> 5) & 1u;
	out->slbg = (uint32_t)(pmode >> 7) & 1u;
	out->alp = (uint32_t)(pmode >> 8) & 0xffu;
	out->anti_blur = PGS_ANTI_BLUR_NONE;

	if (!out->en1 || !out->en2 || !anti_blur)
		return;
	if (gs_display_page_decode((uint32_t)dispfb1, vram_size) != gs_display_page_decode((uint32_t)dispfb2, vram_size) ||
	    PGS_DISPFB_PSM(dispfb1) != PGS_DISPFB_PSM(dispfb2) || PGS_DISPFB_FBW(dispfb1) != PGS_DISPFB_FBW(dispfb2) ||
	    PGS_DISPFB_DBX(dispfb1) != PGS_DISPFB_DBX(dispfb2) ||
	    PGS_DISPLAY_MAGH(display1) != PGS_DISPLAY_MAGH(display2) ||
	    PGS_DISPLAY_MAGV(display1) != PGS_DISPLAY_MAGV(display2))
		return;

	{
		const uint32_t dy1 = PGS_DISPLAY_DY(display1), dy2 = PGS_DISPLAY_DY(display2);
		const uint32_t dby1 = PGS_DISPFB_DBY(dispfb1), dby2 = PGS_DISPFB_DBY(dispfb2);
		const int dx1 = (int)PGS_DISPLAY_DX(display1), dx2 = (int)PGS_DISPLAY_DX(display2);
		const int dx_apart = dx1 > dx2 ? dx1 - dx2 : dx2 - dx1;

		/* blurring in X, for no good reason */
		if (out->mmod == PGS_MMOD_ALPHA_ALP && dy1 == dy2 && dby1 == dby2 && dx1 != dx2 &&
		    dx_apart < (int)(2 * (PGS_DISPLAY_MAGH(display1) + 1)))
			out->anti_blur = PGS_ANTI_BLUR_LAYER0;
		/* fields one line apart, in DBY or in DY */
		else if (alternative_sampling && dy1 == dy2)
		{
			if (dby1 + 1 == dby2)
				out->anti_blur = PGS_ANTI_BLUR_LAYER0;
			else if (dby1 == dby2 + 1)
				out->anti_blur = PGS_ANTI_BLUR_LAYER1;
		}
		else if (alternative_sampling && dby1 == dby2)
		{
			if (dy1 + 1 == dy2)
				out->anti_blur = PGS_ANTI_BLUR_LAYER0;
			else if (dy1 == dy2 + 1)
				out->anti_blur = PGS_ANTI_BLUR_LAYER1;
		}
	}

	if (out->anti_blur == PGS_ANTI_BLUR_LAYER0)
	{
		out->en2 = 0;
		out->alp = 0xff;
		out->mmod = PGS_MMOD_ALPHA_ALP;
	}
	else if (out->anti_blur == PGS_ANTI_BLUR_LAYER1)
	{
		out->en1 = 0;
		out->slbg = PGS_SLBG_ALPHA_BLEND_CIRCUIT2;
	}
}

void pgs_crtc_rects(const int *enabled, const uint64_t *display, const uint32_t *phase_offset, uint32_t divider,
	int32_t scan_x, int32_t scan_y, uint32_t mode_width, uint32_t mode_height, int interlaced, int align,
	pgs_crtc_rect *rects)
{
	int32_t shift_x = INT32_MAX, shift_y = INT32_MAX;
	int skip_x = 0, skip_y = 0;
	const int field = interlaced ? 1 : 0;
	unsigned i;

	for (i = 0; i < 2; i++)
	{
		const uint64_t d = display[i];
		int32_t off_x, off_y;
		uint32_t height;
		rects[i].x = rects[i].y = 0;
		rects[i].width = rects[i].height = 0;
		if (!enabled[i])
			continue;

		/* (subpixel clocks would be needed for de-flicker filters'
		 * subpixel shifts) */
		off_x = (int32_t)(PGS_DISPLAY_DX(d) + divider / 2) / (int32_t)divider - scan_x;
		off_y = ((int32_t)(PGS_DISPLAY_DY(d) + phase_offset[i]) >> field) - scan_y;
		height = (PGS_DISPLAY_DH(d) + 1 + (uint32_t)field) >> field;
		if (!field)
			height = (height + 1) & ~1u;

		rects[i].x = off_x;
		rects[i].y = off_y;
		rects[i].width = (PGS_DISPLAY_DW(d) + 1) / divider;
		rects[i].height = height;

		/* not 1:1 with the mode: offsets mean something */
		if (rects[i].width != mode_width)
			skip_x = 1;
		if (height != mode_height)
			skip_y = 1;
		if (off_x < shift_x)
			shift_x = off_x;
		if (off_y < shift_y)
			shift_y = off_y;
	}

	if (!align)
		return;
	for (i = 0; i < 2; i++)
	{
		if (!skip_x)
			rects[i].x -= shift_x;
		if (!skip_y)
			rects[i].y -= shift_y;
	}
}

float pgs_scanout_sampling_rate(uint32_t divider, int interlaced)
{
	float mhz = 54.0f / (float)divider;
	if (divider == PGS_CLOCK_DIVIDER_COMPOSITE && !interlaced)
		mhz *= 2.0f;
	return mhz;
}

/* roundf, in C89: halves away from zero, exactly (the double
 * arithmetic on a float is) */
static float pgs_scanout_round(float x)
{
	const double a = fabs((double)x);
	double t = floor(a);
	if (a - t >= 0.5)
		t += 1.0;
	return (float)(x < 0.0f ? -t : t);
}

void pgs_scanout_adapt_width(const uint32_t *width, const uint32_t *magh, uint32_t divider, float *sampling_rate_mhz,
	pgs_crtc_rect *rects, uint32_t *mode_width)
{
	uint32_t w0 = width[0], w1 = width[1], m1 = magh[0];
	float scale;
	unsigned i;

	/* one circuit: as both */
	if (w0 == 0)
	{
		w0 = w1;
		m1 = magh[1];
	}
	if (w1 == 0)
		w1 = w0;
	if (!w0 || w0 != w1)
		return;

	scale = (float)divider / (float)m1;
	*sampling_rate_mhz *= scale;
	for (i = 0; i < 2; i++)
	{
		rects[i].x = (int32_t)pgs_scanout_round((float)rects[i].x * scale);
		rects[i].width = (uint32_t)pgs_scanout_round((float)rects[i].width * scale);
	}
	*mode_width = (uint32_t)pgs_scanout_round((float)*mode_width * scale);
}

int pgs_scanout_raw_circuit(const uint32_t *width, const uint32_t *height, uint32_t mmod, uint32_t alp, uint32_t slbg,
	uint32_t mode_width, uint32_t mode_height)
{
	if (width[0] && !width[1] && mmod == PGS_MMOD_ALPHA_ALP && alp == 0xff && width[0] <= mode_width &&
	    height[0] <= mode_height)
		return 1;
	if (width[1] && !width[0] && slbg == PGS_SLBG_ALPHA_BLEND_CIRCUIT2 && width[1] <= mode_width &&
	    height[1] <= mode_height)
		return 2;
	return 0;
}

int pgs_scanout_viewport(const pgs_crtc_rect *rect, int high_resolution, uint32_t scale_x_log2, uint32_t scale_y_log2,
	int field_aware_phase0, float *viewport)
{
	if (!rect->width || !rect->height)
		return 0;
	viewport[0] = (float)rect->x;
	viewport[1] = (float)rect->y;
	viewport[2] = (float)rect->width;
	viewport[3] = (float)rect->height;
	if (high_resolution)
	{
		const float sx = (float)(1u << scale_x_log2), sy = (float)(1u << scale_y_log2);
		viewport[0] *= sx;
		viewport[1] *= sy;
		viewport[2] *= sx;
		viewport[3] *= sy;
		/* the offset between the two fields */
		if (field_aware_phase0)
			viewport[1] -= (float)(1u << (scale_y_log2 - 1));
	}
	return 1;
}

void pgs_extwrite_setup(uint64_t extbuf, uint64_t extdata, uint32_t scanout_width, uint32_t scanout_height,
	uint32_t divider, pgs_extwrite_push *push)
{
	/* EXTBUF: EXBP 0:14, EXBW 14:6, WFFMD 22, EMODA 23:2, EMODC 25:2,
	 * WDX 32:11, WDY 43:11; EXTDATA: SMPH 23:4, SMPV 27:2, WW 32:12,
	 * WH 44:11 */
	const uint32_t smph = (uint32_t)(extdata >> 23) & 15u, smpv = (uint32_t)(extdata >> 27) & 3u;
	const uint32_t max_width = (scanout_width * divider + smph) / (smph + 1);
	const uint32_t max_height = (scanout_height + smpv) / (smpv + 1);

	/* (not by the clock divider, it seems) */
	push->resolution[0] = ((uint32_t)(extdata >> 32) & 0xfffu) + 1;
	push->resolution[1] = ((uint32_t)(extdata >> 44) & 0x7ffu) + 1;
	push->wdx = (uint32_t)(extbuf >> 32) & 0x7ffu;
	push->wdy = (uint32_t)(extbuf >> 43) & 0x7ffu;
	push->exbp = (uint32_t)extbuf & 0x3fffu;
	push->exbw = (uint32_t)(extbuf >> 14) & 63u;
	push->wffmd = (uint32_t)(extbuf >> 22) & 1u;
	push->emoda = (uint32_t)(extbuf >> 23) & 3u;
	push->emodc = (uint32_t)(extbuf >> 25) & 3u;

	/* WFFMD 0: WH lines written interlaced; doubling fills the blanks */
	if (!push->wffmd)
		push->resolution[1] *= 2;

	if (push->resolution[0] > max_width)
		push->resolution[0] = max_width;
	if (push->resolution[1] > max_height)
		push->resolution[1] = max_height;

	/* (SX and SY not taken into account) */
	push->uv_base[0] = 0.5f / (float)push->resolution[0];
	push->uv_base[1] = 0.5f / (float)push->resolution[1];
	push->uv_scale[0] = (float)(smph + 1) / (float)(scanout_width * divider);
	push->uv_scale[1] = (float)(smpv + 1) / (float)scanout_height;
}
