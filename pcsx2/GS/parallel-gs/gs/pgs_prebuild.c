/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The pipeline variants built ahead (pgs_prebuild.h). */

#include "pgs_prebuild.h"
#include "shaders/data_structures.h"
#include "shaders/swizzle_utils.h"

/* The common colour formats with depth or without (UINT32_MAX), and the
 * depth formats drawn as colour */
static const uint32_t pgs_prebuild_formats[13][2] = {
	{ PSMCT24, PSMZ24 }, { PSMCT32, PSMZ24 }, { PSMCT16S, PSMZ24 },
	{ PSMCT24, PSMZ16S }, { PSMCT32, PSMZ16S }, { PSMCT16S, PSMZ16S },
	{ PSMCT24, UINT32_MAX }, { PSMCT32, UINT32_MAX }, { PSMCT16S, UINT32_MAX },
	{ PSMZ24, UINT32_MAX }, { PSMZ32, UINT32_MAX }, { PSMZ16S, UINT32_MAX }, { PSMZ16, UINT32_MAX },
};

/* AA1, SCANMSK and feedback, on and off */
static const uint32_t pgs_prebuild_flags[8] = {
	0,
	VARIANT_FLAG_HAS_AA1_BIT,
	VARIANT_FLAG_HAS_SCANMSK_BIT,
	VARIANT_FLAG_HAS_AA1_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
	VARIANT_FLAG_FEEDBACK_BIT,
	VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_AA1_BIT,
	VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
	VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_AA1_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
};

/* The textures read back by feedback: PSM, and the palette's CPSM */
static const uint32_t pgs_prebuild_feedbacks[9][2] = {
	{ PSMCT32, 0 }, { PSMCT24, 0 }, { PSMCT16S, 0 },
	{ PSMT4HL, PSMCT32 }, { PSMT4HL, PSMCT16 }, { PSMT4HH, PSMCT32 }, { PSMT4HH, PSMCT16 },
	{ PSMT8H, PSMCT32 }, { PSMT8H, PSMCT16 },
};

/* One variant: the constants as they stand, the flags given */
static uint32_t pgs_prebuild_emit(pgs_ubershader_variant *out, uint32_t n, const uint32_t *spec, uint32_t flags,
	int small)
{
	unsigned i;
	for (i = 0; i < 8; i++)
		out[n].spec[i] = spec[i];
	out[n].spec[5] = flags;
	out[n].small = small;
	return n + 1;
}

uint32_t pgs_ubershader_variants(uint32_t sample_x_log2, uint32_t sample_y_log2, uint32_t vram_mask,
	int can_super_sample, pgs_ubershader_variant *out)
{
	uint32_t spec[8], n = 0, f, v, b;
	unsigned array;

	for (f = 0; f < 13; f++)
	{
		for (v = 0; v < 8; v++)
		{
			const uint32_t flags = pgs_prebuild_flags[v];
			const int small = flags == 0;
			for (b = 0; b < 9; b++)
			{
				uint32_t active;
				/* feedback from a format sharing the colour's swizzle; none
				 * without it */
				if ((flags & VARIANT_FLAG_FEEDBACK_BIT) != 0)
				{
					if (swizzle_compat_key(pgs_prebuild_feedbacks[b][0]) !=
					    swizzle_compat_key(pgs_prebuild_formats[f][0]))
						continue;
				}
				else if (pgs_prebuild_feedbacks[b][0] != 0 || pgs_prebuild_feedbacks[b][1] != 0)
					continue;

				spec[0] = sample_x_log2;
				spec[1] = sample_y_log2;
				spec[2] = pgs_prebuild_formats[f][0];
				spec[3] = pgs_prebuild_formats[f][1];
				spec[4] = vram_mask;
				spec[6] = pgs_prebuild_feedbacks[b][0];
				spec[7] = pgs_prebuild_feedbacks[b][1];

				active = flags | (sample_y_log2 ? VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT : 0);
				n = pgs_prebuild_emit(out, n, spec, active, small);

				if (sample_y_log2 != 0)
				{
					n = pgs_prebuild_emit(out, n, spec, active | VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT, small);
					/* the same pass's single-sample dispatch, at the native rate */
					spec[0] = 0;
					spec[1] = 0;
					for (array = 0; array < 2; array++)
						n = pgs_prebuild_emit(out, n, spec,
						                      flags | VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT |
						                      (array ? VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT : 0),
						                      small);
				}

				if (sample_x_log2 == 0 && sample_y_log2 == 0 && can_super_sample)
					n = pgs_prebuild_emit(out, n, spec, flags | VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT,
					                      small);
			}
		}
	}
	return n;
}

/* The copy shader's formats: workgroup size and format */
static const uint32_t pgs_prebuild_copy_formats[14][2] = {
	{ 64, PSMCT32 }, { 64, PSMCT24 }, { 64, PSMCT16 }, { 64, PSMCT16S },
	{ 64, PSMZ32 }, { 64, PSMZ24 }, { 64, PSMZ16 }, { 64, PSMZ16S },
	{ 64, PSMT8 }, { 64, PSMT8H }, { 64, PSMT4HH }, { 64, PSMT4HL },
	{ 32, PSMT4 }, { 64, PSMT4 },
};

static uint32_t pgs_prebuild_variant(pgs_pipeline_variant *out, uint32_t n, const uint32_t *spec, uint32_t program)
{
	unsigned i;
	for (i = 0; i < 8; i++)
		out[n].spec[i] = spec[i];
	out[n].program = program;
	return n + 1;
}

uint32_t pgs_copy_variants(uint32_t vram_mask, int super_sample, uint32_t dynamic_source, pgs_pipeline_variant *out)
{
	/* (each with the state its dispatch sets in full. A host transfer and
	 * a copy's first pass are keyed on the destination's format alone; a
	 * copy between two formats draws with the dynamic source while its
	 * own is built; a readback is no copy.) */
	static const uint32_t directions[2] = { HOST_TO_LOCAL, LOCAL_TO_LOCAL };
	uint32_t spec[8] = { 0 }, n = 0, d, f, prepare_only;
	spec[3] = vram_mask;
	spec[5] = super_sample ? 1u : 0u;
	for (d = 0; d < 2; d++)
	{
		spec[4] = directions[d];
		for (f = 0; f < 14; f++)
		{
			spec[0] = pgs_prebuild_copy_formats[f][0];
			spec[1] = pgs_prebuild_copy_formats[f][1];
			spec[2] = pgs_prebuild_copy_formats[f][1];
			for (prepare_only = 0; prepare_only < 2; prepare_only++)
			{
				spec[6] = prepare_only;
				n = pgs_prebuild_variant(out, n, spec, 0);
			}
			if (directions[d] == LOCAL_TO_LOCAL)
			{
				spec[1] = dynamic_source;
				spec[6] = 0;
				n = pgs_prebuild_variant(out, n, spec, 0);
			}
		}
	}
	return n;
}

/* The upload shader's formats: format and palette format */
static const uint32_t pgs_prebuild_upload_formats[18][2] = {
	{ PSMCT32, 0 }, { PSMCT24, 0 }, { PSMCT16, 0 }, { PSMCT16S, 0 },
	{ PSMZ32, 0 }, { PSMZ24, 0 }, { PSMZ16, 0 }, { PSMZ16S, 0 },
	{ PSMT8, PSMCT32 }, { PSMT8, PSMCT16 }, { PSMT8H, PSMCT32 }, { PSMT8H, PSMCT16 },
	{ PSMT4, PSMCT32 }, { PSMT4, PSMCT16 }, { PSMT4HH, PSMCT32 }, { PSMT4HH, PSMCT16 },
	{ PSMT4HL, PSMCT32 }, { PSMT4HL, PSMCT16 },
};

uint32_t pgs_upload_variants(uint32_t page_mask, uint32_t vram_mask, pgs_pipeline_variant *out)
{
	uint32_t spec[8] = { 0 }, n = 0, f, m, prog, indirection;
	for (f = 0; f < 18; f++)
	{
		spec[0] = pgs_prebuild_upload_formats[f][0];
		spec[2] = pgs_prebuild_upload_formats[f][1];
		for (m = 0; m < 2; m++)
		{
			spec[1] = m ? vram_mask : page_mask;
			for (prog = 0; prog < 2; prog++)
				for (indirection = 0; indirection < 2; indirection++)
				{
					spec[3] = indirection;
					n = pgs_prebuild_variant(out, n, spec, prog);
				}
		}
	}
	return n;
}

uint32_t pgs_binning_variants(pgs_pipeline_variant *out)
{
	uint32_t spec[8] = { 0 }, n = 0, hier, sampling, prim_size, feedback;
	for (hier = 1; hier <= 4; hier *= 2)
		for (sampling = 0; sampling < 2; sampling++)
			for (prim_size = 1; prim_size <= 64; prim_size *= 2)
			{
				/* the flat binner takes one shared size */
				if (prim_size != 1 && hier == 1)
					continue;
				spec[2] = sampling;
				spec[3] = hier;
				spec[4] = prim_size;
				for (feedback = 0; feedback < 2; feedback++)
				{
					spec[1] = feedback;
					n = pgs_prebuild_variant(out, n, spec, hier);
				}
			}
	return n;
}
