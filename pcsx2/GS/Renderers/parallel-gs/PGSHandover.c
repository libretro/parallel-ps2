/* SPDX-License-Identifier: LGPL-3.0+ */

/* What the vsync (GSRendererPGS.c) works out around a handover
 * (PGSHandover.h). */

#include "PGSHandover.h"
#include "../../GSOptionEnums.h"

void pgs_handover_scanout_options(uint32_t field, int interlace_mode, uint32_t high_res, pgs_scanout_options *out)
{
	out->phase = field;
	/* (game fixes need the fixed modes' field order) */
	if (interlace_mode != GS_INTERLACE_AUTOMATIC)
		out->phase ^= (uint32_t)(interlace_mode - 2) & 1u;

	/* Off hands the field over as it is; Automatic and Adaptive are the
	 * motion-adaptive FastMAD */
	out->skip_deinterlace = 0;
	switch (interlace_mode)
	{
	case GS_INTERLACE_OFF:
		out->skip_deinterlace = 1;
		out->deinterlace = 0;
		break;
	case GS_INTERLACE_WEAVE_TFF:
	case GS_INTERLACE_WEAVE_BFF:
		out->deinterlace = 1;
		break;
	case GS_INTERLACE_BOB_TFF:
	case GS_INTERLACE_BOB_BFF:
		out->deinterlace = 2;
		break;
	case GS_INTERLACE_BLEND_TFF:
	case GS_INTERLACE_BLEND_BFF:
		out->deinterlace = 3;
		break;
	default:
		out->deinterlace = 0;
		break;
	}

	out->high_resolution = high_res >= 3 ? 2 : high_res;
	out->high_res_filtered = high_res == 3 || high_res == 5;
	out->high_res_full_field = high_res >= 4;
}

uint32_t pgs_handover_super_sampling(uint32_t setting, int *ordered)
{
	if (setting >= 6)
	{
		*ordered = 1;
		return setting == 6 ? 16u : 32u;
	}
	*ordered = setting == 3;
	return 1u << (setting >= 3 ? setting - 1 : setting);
}

void pgs_handover_rr5_display(uint32_t width, uint64_t *display1, uint64_t *display2)
{
	/* DISPLAY: DX 0:12, DY 12:11, MAGH 23:4, MAGV 27:2, DW 32:12, DH 44:11 */
	const uint64_t keep = ~(((uint64_t)0xfff) | ((uint64_t)0x7ff << 12) | ((uint64_t)15 << 23) | ((uint64_t)3 << 27) |
	                        ((uint64_t)0xfff << 32) | ((uint64_t)0x7ff << 44));
	const uint64_t dx = width == 720 ? 232 : 280, dy = width == 720 ? 35 : 18;
	const uint64_t set = dx | dy << 12 | (uint64_t)1 << 23 | (((uint64_t)width * 2 - 1) & 0xfff) << 32 |
	                     (uint64_t)479 << 44;
	*display1 = (*display1 & keep) | set;
	*display2 = (*display2 & keep) | set;
}

uint32_t pgs_handover_sync_slots(uint32_t mask, uint32_t *index)
{
	uint32_t slots = 0;
	while (mask)
	{
		slots++;
		mask >>= 1;
	}
	if (slots < 1)
		slots = 1;
	if (*index >= slots)
		*index = 0;
	return slots;
}

float pgs_handover_aspect(int widescreen, uint32_t internal_width, uint32_t mode_width, uint32_t internal_height,
	uint32_t mode_height)
{
	float aspect;
	switch (widescreen)
	{
	case 1: aspect = 16.0f / 9.0f; break;
	case 2: aspect = 16.0f / 10.0f; break;
	case 3: aspect = 21.0f / 9.0f; break;
	case 4: aspect = 32.0f / 9.0f; break;
	default: aspect = 4.0f / 3.0f; break;
	}
	return aspect * (((float)internal_width / (float)mode_width) / ((float)internal_height / (float)mode_height));
}
