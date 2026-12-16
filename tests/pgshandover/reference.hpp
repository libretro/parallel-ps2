// Cut from git (GSRendererPGS::VSync before PGSHandover.c): the code
// the C module replaces, with stand-ins for the config and registers.
#pragma once
#include <stdint.h>
#include "../../pcsx2/GS/GSOptionEnums.h"

namespace ref {
enum class DeinterlaceMethod : uint32_t { FastMAD = 0, Weave = 1, Bob = 2, Blend = 3 };
struct DISPLAYBits { uint32_t DX:12, DY:11, MAGH:4, MAGV:2, pad0:3, DW:12, DH:11, pad1:9; };
struct Scanout { DISPLAYBits display1, display2; };
struct Config { unsigned RR5DisplayWidth; GSInterlaceMode InterlaceMode; uint32_t PGSHighResScanout; };
struct VSyncInfo { uint32_t phase; bool skip_deinterlace; DeinterlaceMethod deinterlace;
	uint32_t high_resolution_scanout; bool high_res_scanout_filtered; bool high_res_scanout_full_field; };
struct Geom { float aspect_ratio; };
struct VSync { uint32_t internal_width, mode_width, internal_height, mode_height; };

static inline void display(const Config &GSConfig, Scanout &scanout)
{
		scanout.display1.DX = scanout.display2.DX = GSConfig.RR5DisplayWidth == 720 ? 232 : 280;
		scanout.display1.DY = scanout.display2.DY = GSConfig.RR5DisplayWidth == 720 ? 35 : 18;
		scanout.display1.MAGH = scanout.display2.MAGH = 1;
		scanout.display1.MAGV = scanout.display2.MAGV = 0;
		scanout.display1.DW = scanout.display2.DW = GSConfig.RR5DisplayWidth * 2 - 1;
		scanout.display1.DH = scanout.display2.DH = 479;
}

static inline void options(const Config &GSConfig, uint32_t field, VSyncInfo &info)
{
	info.phase = field;

	// Apparently this is needed for game-fixes.
	if (GSConfig.InterlaceMode != GS_INTERLACE_AUTOMATIC)
		info.phase ^= (static_cast<int>(GSConfig.InterlaceMode) - 2) & 1;

	/* The Deinterlacing option: Off hands over the field as it is, the
	 * other methods are the shader's, and Automatic and Adaptive are its
	 * motion-adaptive FastMAD. */
	switch (GSConfig.InterlaceMode)
	{
		case GS_INTERLACE_OFF:
			info.skip_deinterlace = true;
			break;
		case GS_INTERLACE_WEAVE_TFF:
		case GS_INTERLACE_WEAVE_BFF:
			info.deinterlace = DeinterlaceMethod::Weave;
			break;
		case GS_INTERLACE_BOB_TFF:
		case GS_INTERLACE_BOB_BFF:
			info.deinterlace = DeinterlaceMethod::Bob;
			break;
		case GS_INTERLACE_BLEND_TFF:
		case GS_INTERLACE_BLEND_BFF:
			info.deinterlace = DeinterlaceMethod::Blend;
			break;
		default:
			info.deinterlace = DeinterlaceMethod::FastMAD;
			break;
	}

	info.high_resolution_scanout                 = GSConfig.PGSHighResScanout >= 3 ? 2 : GSConfig.PGSHighResScanout;
	info.high_res_scanout_filtered               = GSConfig.PGSHighResScanout == 3 || GSConfig.PGSHighResScanout == 5;
	info.high_res_scanout_full_field             = GSConfig.PGSHighResScanout >= 4;
}

static inline uint32_t slots(uint32_t sync_mask, uint32_t &sync_index)
{
			uint32_t sync_slots = 0;
			while (sync_mask)
			{
				sync_slots++;
				sync_mask >>= 1;
			}
			if (sync_slots < 1)
				sync_slots = 1;
			if (sync_index >= sync_slots)
				sync_index = 0;
	return sync_slots;
}

static inline float aspect(int setting_hint_widescreen, const VSync &vsync)
{
	Geom geom;
			switch (setting_hint_widescreen)
			{
				case 1:
					geom.aspect_ratio = 16.0f / 9.0f;
					break;
				case 2:
					geom.aspect_ratio = 16.0f / 10.0f;
					break;
				case 3:
					geom.aspect_ratio = 21.0f / 9.0f;
					break;
				case 4:
					geom.aspect_ratio = 32.0f / 9.0f;
					break;
				case 0:
				default:
					geom.aspect_ratio = 4.0f / 3.0f;
					break;
			}
			float horizontal_scanout_ratio = float(vsync.internal_width) / float(vsync.mode_width);
			float vertical_scanout_ratio = float(vsync.internal_height) / float(vsync.mode_height);
			geom.aspect_ratio *= horizontal_scanout_ratio / vertical_scanout_ratio;
	return geom.aspect_ratio;
}

/* (parse_super_sampling_options, cut from git too) */
enum class SuperSampling { X1 = 1, X2 = 2, X4 = 4, X8 = 8, X16 = 16, X32 = 32 };
typedef uint8_t u8;
struct ParsedSuperSampling
{
	SuperSampling super_sampling;
	bool ordered;
};

static ParsedSuperSampling parse_super_sampling_options(u8 super_sampling)
{
	ParsedSuperSampling parsed = {};

	if (super_sampling > 7)
		super_sampling = 7;

	// Setting 6 is the ordered 16x grid: the only layout that resolves
	// two position bits per axis, which the 4x high-res scanout needs.
	// Setting 7 is the ordered 4x8 grid, with a third row bit for the
	// full-field-height scanout of field-rendered games.
	if (super_sampling >= 6)
	{
		parsed.ordered = true;
		parsed.super_sampling = super_sampling == 7 ? SuperSampling::X32 : SuperSampling::X16;
		return parsed;
	}

	parsed.ordered = super_sampling == 3;

	if (super_sampling >= 3)
		super_sampling--;
	parsed.super_sampling = SuperSampling(1u << super_sampling);

	return parsed;
}
}
