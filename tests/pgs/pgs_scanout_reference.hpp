/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer's scanout setup as it was before pgs_scanout.c
 * (gs/gs_renderer.cpp, cut from git): the head of vsync (scanout factor,
 * mode raster, its labels), scanout_is_interlaced, compute_circuit_rect
 * and render_pass_instance_is_deduced_blur, on stand-ins for the
 * registers, images and buffers they read. tests/pgs/pgs_scanout_equiv
 * holds the C to them. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"
#include "pgs_vertex_kernels.h"
#include "pgs_crtc_mode.h"

namespace RefScanout
{
using namespace ParallelGS;
struct VkExtent2D { uint32_t width, height; };
namespace Vulkan
{
struct ImageCreateInfo { uint32_t layers; };
struct Image
{
	uint32_t width, height;
	ImageCreateInfo info;
	uint32_t get_width() const { return width; }
	uint32_t get_height() const { return height; }
	const ImageCreateInfo &get_create_info() const { return info; }
};
struct CommandBuffer {};
}
struct PrivRegisterState
{
	SMODE1Bits smode1;
	SMODE2Bits smode2;
	SYNCVBits syncv;
	EXTWRITEBits extwrite;
};
struct VSyncInfo
{
	uint32_t phase;
	bool force_progressive, overscan, anti_blur;
	uint32_t high_resolution_scanout;
	bool high_res_scanout_full_field, high_res_scanout_filtered;
};
struct RenderPass { uint32_t num_primitives; };
struct Head
{
	bool unknown;
	std::vector<std::string> labels;
	uint32_t high_resolution_scanout, scanout_scale_x_log2, scanout_scale_y_log2, super_samples;
	bool is_interlaced, force_deinterlace, alternative_sampling, double_strike, field_aware_rendering, scanout_filtered;
	uint32_t clock_divider, mode_width, mode_height;
	int scan_offset_x, scan_offset_y;
	const Vulkan::Image *promoted1, *promoted2;
};
struct GSRenderer
{
	struct SamplingRect
	{
		VkExtent2D valid_extent;
		VkExtent2D image_extent;
		uint32_t phase_offset;
		uint32_t phase_stride;
	};
	struct { PrimitiveAttribute *prim; VertexPosition *pos; VertexAttribute *attr; } buffers;
	Head out;

	void insert_label(Vulkan::CommandBuffer &, const char *fmt, ...) { out.labels.push_back(fmt); }
	bool scanout_is_interlaced(const PrivRegisterState &priv, const VSyncInfo &info) const;
	bool render_pass_instance_is_deduced_blur(const RenderPass &rp, uint32_t instance) const;
	static SamplingRect compute_circuit_rect(const PrivRegisterState &priv, uint32_t phase,
	                                         const DISPLAYBits &display, bool force_progressive,
	                                         const Vulkan::Image *promoted);

	Head head(const PrivRegisterState &priv, const VSyncInfo &info, uint32_t sampling_rate_x_log2,
	          uint32_t sampling_rate_y_log2, const Vulkan::Image *promoted1, const Vulkan::Image *promoted2)
	{
		Vulkan::CommandBuffer cmd;
		out = Head();
	const bool force_progressive = info.force_progressive;
		// True to include the overscan area.
		const bool overscan = info.overscan;
		// Tries to counteract field blending. It's just a blur that is overkill.
		const bool anti_blur = info.anti_blur;
		uint32_t high_resolution_scanout = info.high_resolution_scanout;
		bool is_interlaced = scanout_is_interlaced(priv, info);
		bool force_deinterlace = !high_resolution_scanout &&
		                         (priv.smode2.FFMD && priv.smode2.INT && priv.smode1.CMOD != SMODE1Bits::CMOD_PROGRESSIVE);

		// FIELD mode.
		bool alternative_sampling = priv.smode2.INT && !priv.smode2.FFMD;

		// Signals a very rare 240p mode which almost never happens.
		// For aspect ratio purposes, the height should be doubled.
		bool double_strike = !priv.smode2.INT && priv.smode1.CMOD != SMODE1Bits::CMOD_PROGRESSIVE;

		// We have to scan out tightly packed fields or upscaling breaks.
		if (!force_progressive || priv.extwrite.WRITE ||
		    !sampling_rate_x_log2 || !sampling_rate_y_log2 ||
		    force_deinterlace)
		{
			high_resolution_scanout = 0;
		}

		// The scanout upsample factor can never exceed what the sampling grid
		// resolves per axis: 2x needs one extra position bit per axis (4x SSAA
		// ordered and up), 4x needs two (16x SSAA ordered). Clamp rather than
		// reject so a too-low grid degrades to the old behavior.
		uint32_t scanout_scale_x_log2 = high_resolution_scanout;
		uint32_t scanout_scale_y_log2 = high_resolution_scanout;
		if (high_resolution_scanout)
		{
			if (scanout_scale_x_log2 > sampling_rate_x_log2)
				scanout_scale_x_log2 = sampling_rate_x_log2;
			if (scanout_scale_y_log2 > sampling_rate_y_log2)
				scanout_scale_y_log2 = sampling_rate_y_log2;
			// A taller Y than X never helps a square output pixel, so outside
			// the field-aware case keep Y capped to X even on sparse grids
			// where the Y axis has more position bits.
			if (scanout_scale_y_log2 > scanout_scale_x_log2)
				scanout_scale_y_log2 = scanout_scale_x_log2;
			high_resolution_scanout = scanout_scale_x_log2 > scanout_scale_y_log2 ?
			                          scanout_scale_x_log2 : scanout_scale_y_log2;
		}

		bool field_aware_rendering = high_resolution_scanout &&
		                             sampling_rate_y_log2 &&
		                             priv.smode2.FFMD &&
		                             priv.smode2.INT &&
		                             priv.smode1.CMOD != SMODE1Bits::CMOD_PROGRESSIVE;

		// The field-aware path scans out one field at the frame's height: a
		// field line spans two frame lines, so the vertical factor over the
		// field is one step above the frame's, and the field's own vertical
		// samples fill it (field rendering lays them at half-line steps). It
		// takes as many as the grid has, one to an output row: 2x over the
		// field is the frame at native height, 4x is the frame at twice its
		// height, and 8x, which the full-field scanout asks for from the
		// ordered 4x8 grid, the frame at four times its height. The sparse
		// grid's vertical samples are not rows and keep 2x.
		if (field_aware_rendering)
		{
			uint32_t field_y_log2 = scanout_scale_x_log2 + 1;
			if (field_y_log2 > sampling_rate_y_log2)
				field_y_log2 = sampling_rate_y_log2;
			if (field_y_log2 > (info.high_res_scanout_full_field ? 3u : 2u))
				field_y_log2 = info.high_res_scanout_full_field ? 3u : 2u;
			if (sampling_rate_y_log2 - sampling_rate_x_log2 == 2)
				field_y_log2 = 1;
			scanout_scale_y_log2 = field_y_log2;
			high_resolution_scanout = scanout_scale_x_log2 > scanout_scale_y_log2 ?
			                          scanout_scale_x_log2 : scanout_scale_y_log2;
		}

		// The tent reconstruction only makes sense where the grid is fully
		// spent on resolution: the symmetric 4x case, and the 4x8 grid at
		// 4x, with or without the full field height.
		bool scanout_filtered = info.high_res_scanout_filtered &&
		                        scanout_scale_x_log2 == 2 &&
		                        (scanout_scale_y_log2 == 2 || scanout_scale_y_log2 == 3);

		uint32_t super_samples = 1;
		if (high_resolution_scanout)
			super_samples = 1 << (sampling_rate_x_log2 + sampling_rate_y_log2);

		if (promoted1 && promoted1->get_create_info().layers < super_samples)
			promoted1 = nullptr;
		if (promoted2 && promoted2->get_create_info().layers < super_samples)
			promoted2 = nullptr;

		uint32_t phase = 0;
		uint32_t clock_divider = 1;
		int scan_offset_x = 0;
		int scan_offset_y = 0;
		uint32_t mode_width = 0;
		uint32_t mode_height = 0;
		pgs_crtc_mode component_mode;

		if (pgs_crtc_dtv480_mode(priv.smode1.CMOD, priv.smode1.LC,
		                       priv.smode2.INT, priv.syncv.VDP, &component_mode))
		{
			mode_width = component_mode.width;
			mode_height = component_mode.height;
			clock_divider = component_mode.divider;
			scan_offset_x = component_mode.offset_x;
			scan_offset_y = component_mode.offset_y;
			insert_label(cmd, "DTV 720x480 progressive");
		}
		else if ((priv.smode1.CMOD == SMODE1Bits::CMOD_NTSC ||
		     (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE && !priv.smode2.INT)) &&
		    priv.smode1.LC == SMODE1Bits::LC_ANALOG)
		{
			if (overscan)
			{
				mode_width = 712;
				mode_height = 240;
				scan_offset_x = 123;
				scan_offset_y = 17;
			}
			else
			{
				mode_width = 640;
				mode_height = 224;
				scan_offset_x = 159;
				scan_offset_y = 25;
			}

			if (!is_interlaced && !double_strike && !force_deinterlace)
			{
				mode_height *= 2;
				scan_offset_y *= 2;
			}

			clock_divider = priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE ?
			                SMODE1Bits::CLOCK_DIVIDER_COMPONENT : SMODE1Bits::CLOCK_DIVIDER_COMPOSITE;
			insert_label(cmd, "NTSC, field %u", info.phase);
			if (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE)
				insert_label(cmd, "Progressive scan", info.phase);
		}
		else if (priv.smode1.CMOD == SMODE1Bits::CMOD_PAL && priv.smode1.LC == SMODE1Bits::LC_ANALOG)
		{
			// TODO: Does PAL output support progressive scan? I seem to recall PAL PS2s would output NTSC progressive
			// back in the day, but most TVs supported it ...
			if (overscan)
			{
				mode_width = 712;
				mode_height = 288;
				scan_offset_x = 133;
				scan_offset_y = 21;
			}
			else
			{
				mode_width = 640;
				mode_height = 256;
				scan_offset_x = 169;
				scan_offset_y = 36;
			}

			if (!is_interlaced && !double_strike && !force_deinterlace)
			{
				mode_height *= 2;
				scan_offset_y *= 2;
			}

			clock_divider = SMODE1Bits::CLOCK_DIVIDER_COMPOSITE;
			insert_label(cmd, "PAL, field %u", info.phase);
		}
		else if (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE && priv.smode1.LC == SMODE1Bits::LC_HDTV)
		{
			if (priv.smode2.INT)
			{
				mode_width = 1920;
				mode_height = 540;
				// These numbers are probably very wrong.
				// Just fiddled with it until it looked kinda ok.
				scan_offset_x = 236;
				scan_offset_y = 0;
				insert_label(cmd, "HDTV 1080i, field %u", info.phase);
			}
			else
			{
				mode_width = 1280;
				mode_height = 720;
				// These numbers are probably very wrong.
				// Just fiddled with it until it looked kinda ok.
				scan_offset_x = 300;
				scan_offset_y = 0;
				insert_label(cmd, "HDTV 720p", info.phase);
			}

			if (!is_interlaced && !double_strike && !force_deinterlace)
			{
				mode_height *= 2;
				scan_offset_y *= 2;
			}

			clock_divider = SMODE1Bits::CLOCK_DIVIDER_HDTV;

			// Scanning out high-res with these resolutions is somewhat bogus.
			high_resolution_scanout = 0;
			scanout_scale_x_log2 = 0;
			scanout_scale_y_log2 = 0;
			field_aware_rendering = false;
			super_samples = 1;
		}
		else if (priv.smode1.CMOD == SMODE1Bits::CMOD_PROGRESSIVE && priv.smode1.LC == SMODE1Bits::LC_VGA)
		{
			if (overscan)
			{
				mode_width = 714;
				mode_height = 520;
				scan_offset_x = 101;
				scan_offset_y = 14;
			}
			else
			{
				mode_width = 640;
				mode_height = 480;
				// Matches the known content that uses VGA.
				scan_offset_x = 138;
				scan_offset_y = 34;
			}

			insert_label(cmd, "VGA 640x480");
			clock_divider = SMODE1Bits::CLOCK_DIVIDER_COMPONENT;
		}
		else if (priv.smode1.LC == SMODE1Bits::LC_UNKNOWN_29)
		{
			// A random dump used this and I have no idea ...
			mode_width = 640;
			mode_height = 480;
			scan_offset_x = 318;
			scan_offset_y = 50;
			insert_label(cmd, "Weird undocumented 640x480");
			clock_divider = SMODE1Bits::CLOCK_DIVIDER_COMPOSITE;
		}
		else
		{
			out.unknown = true;
			return out;
		}


		(void)anti_blur; (void)phase;
		out.high_resolution_scanout = high_resolution_scanout;
		out.scanout_scale_x_log2 = scanout_scale_x_log2;
		out.scanout_scale_y_log2 = scanout_scale_y_log2;
		out.super_samples = super_samples;
		out.is_interlaced = is_interlaced;
		out.force_deinterlace = force_deinterlace;
		out.alternative_sampling = alternative_sampling;
		out.double_strike = double_strike;
		out.field_aware_rendering = field_aware_rendering;
		out.scanout_filtered = scanout_filtered;
		out.clock_divider = clock_divider;
		out.mode_width = mode_width;
		out.mode_height = mode_height;
		out.scan_offset_x = scan_offset_x;
		out.scan_offset_y = scan_offset_y;
		out.promoted1 = promoted1;
		out.promoted2 = promoted2;
		return out;
	}
};

bool GSRenderer::scanout_is_interlaced(const PrivRegisterState &priv, const VSyncInfo &info) const
{
	bool force_progressive = info.force_progressive;
	bool is_interlaced = priv.smode2.INT;
	bool alternative_sampling = is_interlaced && !priv.smode2.FFMD;
	if (alternative_sampling && force_progressive)
		is_interlaced = false;
	return is_interlaced;
}

GSRenderer::SamplingRect GSRenderer::compute_circuit_rect(const PrivRegisterState &priv, uint32_t phase,
                                                          const DISPLAYBits &display, bool force_progressive,
                                                          const Vulkan::Image *promoted)
{
	SamplingRect rect = {};

	bool is_interlaced = priv.smode2.INT;
	bool alternative_sampling = is_interlaced && !priv.smode2.FFMD;

	if (alternative_sampling && force_progressive)
		is_interlaced = false;

	uint32_t DW = display.DW + 1;
	uint32_t DH = display.DH + 1;
	uint32_t MAGH = display.MAGH + 1;
	uint32_t MAGV = display.MAGV + 1;

	if (promoted)
	{
		DW = promoted->get_width() * MAGH;
		DH = promoted->get_height() * MAGV;
	}

	rect.image_extent.width = DW / MAGH;
	rect.image_extent.height = DH / MAGV;

	rect.valid_extent.width = rect.image_extent.width;

	if (is_interlaced)
	{
		// No idea if this makes sense. Seems to create same effect as using DY 0/1 in EN1 and EN2.
		// In FFMD mode, just sample the field as-is.
		// If DY aligns with the interlacing face, we start sampling it right away.
		rect.phase_offset = alternative_sampling ? ((display.DY ^ phase) & 1) : 0;
		rect.phase_stride = alternative_sampling ? 2 : 1;
	}
	else
	{
		// Read as-is.
		rect.phase_offset = 0;
		rect.phase_stride = 1;
	}

	if (is_interlaced)
	{
		// Half-height render. Either we read every other line, or every line, but half height (FFMD).
		// Avoid sampling beyond what the game expects us to sample.
		rect.valid_extent.height = (rect.image_extent.height - rect.phase_offset + 1) >> 1;
		rect.image_extent.height = (rect.image_extent.height + 1) >> 1;
	}
	else
	{
		rect.valid_extent.height = rect.image_extent.height;
		// Round up to nearest even number since some games have an odd number of valid lines here.
		rect.image_extent.height = (rect.image_extent.height + 1) & ~1u;
	}

	return rect;
}

bool GSRenderer::render_pass_instance_is_deduced_blur(const RenderPass &rp, uint32_t instance) const
{
	// Crude heuristic to figure out if a render pass instance attempts a blur kernel.
	if (rp.num_primitives > 64)
		return false;

	uint32_t last_tex_index = UINT32_MAX;
	ivec2 phase_offset = {};

	for (uint32_t i = 0; i < rp.num_primitives; i++)
	{
		uint32_t prim_instance = (buffers.prim[i].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
		                         ((1 << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1);

		if (prim_instance != instance || (buffers.prim[i].tex & TEX_PER_SAMPLE_BIT) == 0)
			continue;
		if ((buffers.prim[i].state & (1 << STATE_BIT_PERSPECTIVE)) != 0)
			return false;

		uint32_t tex_index = (buffers.prim[i].tex >> TEX_TEXTURE_INDEX_OFFSET) &
		                     ((1 << TEX_TEXTURE_INDEX_BITS) - 1);

		ivec2 phase = ivec2{ int32_t(buffers.attr[3 * i].uv.x) - buffers.pos[3 * i].pos.x,
		                     int32_t(buffers.attr[3 * i].uv.y) - buffers.pos[3 * i].pos.y };

		if (last_tex_index == tex_index)
		{
			if (!pgs_ivec2_eq(&phase_offset, &phase))
				return true;
		}
		else
			phase_offset = phase;

		// When blurring, assume we're only using one texture.
		last_tex_index = tex_index;
	}

	return false;
}
}
