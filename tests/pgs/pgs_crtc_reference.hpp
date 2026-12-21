/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::vsync's CRTC circuits as they were before
 * pgs_scanout_anti_blur and pgs_crtc_rects (gs/gs_renderer.cpp, cut
 * from git): anti-blur and where each circuit lands, on stand-ins for the
 * registers, the scanout images and the device; the circuit rectangle is
 * pgs_circuit_rect's (held to the old one by pgs_scanout_equiv).
 * tests/pgs/pgs_crtc_equiv holds the C to it. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "pgs_scanout.h"
#define PROFILE_SCOPE(x)

namespace RefCrtc
{
using namespace ParallelGS;
struct VkOffset2D { int32_t x, y; };
struct VkExtent2D { uint32_t width, height; };
struct VkRect2D { VkOffset2D offset; VkExtent2D extent; };
namespace Vulkan
{
struct Image {};
struct ImageHandle { bool set = false; Image img; Image &operator*() { return img; } explicit operator bool() const { return set; } };
struct ImageCreateInfo { uint32_t width, height; };
struct CommandBuffer {};
}
struct Device { bool consumes_debug_markers() const { return false; } void set_name(const Vulkan::Image &, const char *) {} };
struct PrivRegisterState
{
	SMODE2Bits smode2;
	PMODEBits pmode;
	DISPFBBits dispfb1, dispfb2;
	DISPLAYBits display1, display2;
};
struct VSyncInfo { bool overscan, crtc_offsets; void *recycle; };
struct Circuits
{
	bool EN1, EN2;
	uint32_t MMOD, ALP, SLBG;
	std::vector<std::string> labels;
	VkRect2D crtc_rects[2];
};
struct GSRenderer
{
	struct SamplingRect { VkExtent2D valid_extent, image_extent; uint32_t phase_offset, phase_stride; };
	Device dev;
	Device *device = &dev;
	uint32_t vram_size = 4u << 20;
	Vulkan::ImageHandle scanout_circuits[2];
	std::vector<std::string> labels;

	void insert_label(Vulkan::CommandBuffer &, const char *fmt, ...) { labels.push_back(fmt); }
	Vulkan::ImageHandle acquire_scanout_image(Vulkan::ImageHandle &, const Vulkan::ImageCreateInfo &, void *)
	{
		Vulkan::ImageHandle h;
		h.set = true;
		return h;
	}
	void sample_crtc_circuit(Vulkan::CommandBuffer &, Vulkan::Image &, const DISPFBBits &, const SamplingRect &,
	                         uint32_t, uint32_t, uint32_t, bool, const Vulkan::Image *) {}
	static SamplingRect compute_circuit_rect(const PrivRegisterState &priv, uint32_t phase, const DISPLAYBits &display,
	                                         bool force_progressive, const Vulkan::Image *)
	{
		SamplingRect rect;
		uint64_t bits;
		memcpy(&bits, &display, sizeof(bits));
		pgs_circuit_rect(priv.smode2.INT, priv.smode2.FFMD, force_progressive, phase, bits, 0, 0,
		                 reinterpret_cast<pgs_sampling_rect *>(&rect));
		return rect;
	}
	static const char *psm_to_str(uint32_t) { return ""; }

	Circuits circuits(const PrivRegisterState &priv, const VSyncInfo &info, bool anti_blur, bool alternative_sampling,
	                  uint32_t phase, bool force_progressive, bool is_interlaced, uint32_t clock_divider,
	                  int scan_offset_x, int scan_offset_y, uint32_t mode_width, uint32_t mode_height)
	{
		Vulkan::CommandBuffer cmd;
		Vulkan::ImageCreateInfo image_info = {};
		Vulkan::ImageHandle circuit1, circuit2;
		const Vulkan::Image *promoted1 = nullptr, *promoted2 = nullptr;
		const uint32_t high_resolution_scanout = 0, scanout_scale_x_log2 = 0, scanout_scale_y_log2 = 0,
		               super_samples = 1;
		const bool scanout_filtered = false;
		labels.clear();
	bool EN1 = priv.pmode.EN1;
		bool EN2 = priv.pmode.EN2;
		uint32_t MMOD = priv.pmode.MMOD;
		uint32_t ALP = priv.pmode.ALP;
		uint32_t SLBG = priv.pmode.SLBG;
		VkOffset2D crtc_shift = { INT32_MAX, INT32_MAX };
		VkRect2D crtc_rects[2] = {};
		bool skip_shift_x = false;
		bool skip_shift_y = false;

		if (EN1 && EN2 && anti_blur)
		{
			if (priv.dispfb1.page(vram_size) == priv.dispfb2.page(vram_size) &&
			    priv.dispfb1.PSM == priv.dispfb2.PSM &&
			    priv.dispfb1.FBW == priv.dispfb2.FBW &&
			    priv.dispfb1.DBX == priv.dispfb2.DBX &&
			    priv.display1.MAGH == priv.display2.MAGH &&
			    priv.display1.MAGV == priv.display2.MAGV)
			{
				// Games tend to either offset DY by 1, or DBY by one. Detect various cases and disable.
				if (MMOD == PMODEBits::MMOD_ALPHA_ALP &&
					priv.display1.DY == priv.display2.DY &&
					priv.dispfb1.DBY == priv.dispfb2.DBY &&
					priv.dispfb1.DBX == priv.dispfb2.DBX &&
					priv.display1.DX != priv.display2.DX &&
					std::abs(int(priv.display1.DX) - int(priv.display2.DX)) < 2 * (priv.display1.MAGH + 1))
				{
					// Odd-ball case where game is blurring in X direction for no good reason.
					EN2 = false;
					ALP = 0xff;
					MMOD = PMODEBits::MMOD_ALPHA_ALP;
					insert_label(cmd, "Anti-blur, force layer 0");
				}
				else if (alternative_sampling && priv.display1.DY == priv.display2.DY)
				{
					if (priv.dispfb1.DBY + 1 == priv.dispfb2.DBY)
					{
						EN2 = false;
						ALP = 0xff;
						MMOD = PMODEBits::MMOD_ALPHA_ALP;
						insert_label(cmd, "Anti-blur, force layer 0");
					}
					else if (priv.dispfb1.DBY == priv.dispfb2.DBY + 1)
					{
						EN1 = false;
						SLBG = PMODEBits::SLBG_ALPHA_BLEND_CIRCUIT2;
						insert_label(cmd, "Anti-blur, force layer 1");
					}
				}
				else if (alternative_sampling && priv.dispfb1.DBY == priv.dispfb2.DBY)
				{
					if (priv.display1.DY + 1 == priv.display2.DY)
					{
						EN2 = false;
						ALP = 0xff;
						MMOD = PMODEBits::MMOD_ALPHA_ALP;
						insert_label(cmd, "Anti-blur, force layer 0");
					}
					else if (priv.display1.DY == priv.display2.DY + 1)
					{
						EN1 = false;
						SLBG = PMODEBits::SLBG_ALPHA_BLEND_CIRCUIT2;
						insert_label(cmd, "Anti-blur, force layer 1");
					}
				}
			}
		}

		if (EN1)
		{
			if (device->consumes_debug_markers())
			{
				insert_label(cmd,
				             "EN1: 0x%x - %s - stride %u - DBX/Y %u, %u - DX/Y %u, %u - DW/H %u, %u - MAGH/V %u, %u",
				             priv.dispfb1.page(vram_size) * PGS_PAGE_ALIGNMENT_BYTES,
				             psm_to_str(priv.dispfb1.PSM),
				             priv.dispfb1.FBW * PGS_BUFFER_WIDTH_SCALE,
				             priv.dispfb1.DBX, priv.dispfb1.DBY,
				             priv.display1.DX, priv.display1.DY,
				             priv.display1.DW, priv.display1.DH,
				             priv.display1.MAGH, priv.display1.MAGV);
			}

			SamplingRect rect = compute_circuit_rect(priv, phase, priv.display1, force_progressive, promoted1);
			image_info.width = rect.image_extent.width;
			image_info.height = rect.image_extent.height;

			if (image_info.width && image_info.height)
			{
				if (high_resolution_scanout)
				{
					image_info.width <<= scanout_scale_x_log2;
					image_info.height <<= scanout_scale_y_log2;
				}
				{ PROFILE_SCOPE(ZONE_GS_VS_CIRC); circuit1 = acquire_scanout_image(scanout_circuits[0], image_info, info.recycle); }
				sample_crtc_circuit(cmd, *circuit1, priv.dispfb1, rect, super_samples,
				                    scanout_scale_x_log2, scanout_scale_y_log2, scanout_filtered, promoted1);
				device->set_name(*circuit1, "Circuit1");
			}

			// TODO: Need subpixel clock shenanigans here I think ...
			// Seen some cases where de-flicker filters shift horizontal axis by subpixels.
			int off_x = int(priv.display1.DX + clock_divider / 2) / int(clock_divider) - scan_offset_x;

			int off_y = int(priv.display1.DY + rect.phase_offset) >> int(is_interlaced);
			off_y -= scan_offset_y;

			uint32_t width = (priv.display1.DW + 1) / clock_divider;
			uint32_t height = (priv.display1.DH + 1 + int(is_interlaced)) >> int(is_interlaced);

			if (!is_interlaced)
				height = (height + 1) & ~1;

			crtc_rects[0] = {{ off_x, off_y }, { width, height }};

			// If game is not using 1:1 regions, we'll need to consider CRTC offsets.
			// We could try to center it ourselves, but it would likely break in some cases.
			if (width != mode_width)
				skip_shift_x = true;
			if (height != mode_height)
				skip_shift_y = true;

			crtc_shift.x = std::min<int32_t>(off_x, crtc_shift.x);
			crtc_shift.y = std::min<int32_t>(off_y, crtc_shift.y);
		}

		if (EN2)
		{
			if (device->consumes_debug_markers())
			{
				insert_label(cmd,
				             "EN2: 0x%x - %s - stride %u - DBX/Y %u, %u - DX/Y %u, %u - DW/H %u, %u - MAGH/V %u, %u",
				             priv.dispfb2.page(vram_size) * PGS_PAGE_ALIGNMENT_BYTES,
				             psm_to_str(priv.dispfb2.PSM),
				             priv.dispfb2.FBW * PGS_BUFFER_WIDTH_SCALE,
				             priv.dispfb2.DBX, priv.dispfb2.DBY,
				             priv.display2.DX, priv.display2.DY,
				             priv.display2.DW, priv.display2.DH,
				             priv.display2.MAGH, priv.display2.MAGV);
			}

			SamplingRect rect = compute_circuit_rect(priv, phase, priv.display2, force_progressive, promoted2);

			image_info.width = rect.image_extent.width;
			image_info.height = rect.image_extent.height;

			if (image_info.width && image_info.height)
			{
				if (high_resolution_scanout)
				{
					image_info.width <<= scanout_scale_x_log2;
					image_info.height <<= scanout_scale_y_log2;
				}
				{ PROFILE_SCOPE(ZONE_GS_VS_CIRC); circuit2 = acquire_scanout_image(scanout_circuits[1], image_info, info.recycle); }
				sample_crtc_circuit(cmd, *circuit2, priv.dispfb2, rect, super_samples,
				                    scanout_scale_x_log2, scanout_scale_y_log2, scanout_filtered, promoted2);
				device->set_name(*circuit2, "Circuit2");
			}

			// Need subpixel clock shenanigans here I think ...
			int off_x = int(priv.display2.DX + clock_divider / 2) / int(clock_divider) - scan_offset_x;

			int off_y = int(priv.display2.DY + rect.phase_offset) >> int(is_interlaced);
			off_y -= scan_offset_y;

			uint32_t width = (priv.display2.DW + 1) / clock_divider;
			uint32_t height = (priv.display2.DH + 1 + int(is_interlaced)) >> int(is_interlaced);

			if (!is_interlaced)
				height = (height + 1) & ~1;

			crtc_rects[1] = {{ off_x, off_y }, { width, height }};

			// If game is not using 1:1 regions, we'll need to consider CRTC offsets.
			// We could try to center it ourselves, but it would likely break in some cases.
			if (width != mode_width)
				skip_shift_x = true;
			if (height != mode_height)
				skip_shift_y = true;

			crtc_shift.x = std::min<int32_t>(off_x, crtc_shift.x);
			crtc_shift.y = std::min<int32_t>(off_y, crtc_shift.y);
		}

		if (!info.overscan && !info.crtc_offsets)
		{
			if (!skip_shift_x)
			{
				crtc_rects[0].offset.x -= crtc_shift.x;
				crtc_rects[1].offset.x -= crtc_shift.x;
			}

			if (!skip_shift_y)
			{
				crtc_rects[0].offset.y -= crtc_shift.y;
				crtc_rects[1].offset.y -= crtc_shift.y;
			}
		}


		Circuits out;
		out.EN1 = EN1; out.EN2 = EN2; out.MMOD = MMOD; out.ALP = ALP; out.SLBG = SLBG;
		out.labels = labels;
		out.crtc_rects[0] = crtc_rects[0];
		out.crtc_rects[1] = crtc_rects[1];
		return out;
	}
};
}
