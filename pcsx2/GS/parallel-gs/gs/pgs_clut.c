/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a TEX0 write does to the CLUT (pgs_clut.h). */

#include "pgs_clut.h"
#include "pgs_util.h"
#include "shaders/swizzle_utils.h"
#include "../../GSDepthAddress.h"

/* TEX0's fields */
#define PGS_CLUT_TEX0_FIELD(bits, shift, width) ((uint32_t)(((bits) >> (shift)) & ((1u << (width)) - 1u)))
#define PGS_CLUT_PSM(r)  PGS_CLUT_TEX0_FIELD(r, 20, 6)
#define PGS_CLUT_CBP(r)  PGS_CLUT_TEX0_FIELD(r, 37, 14)
#define PGS_CLUT_CPSM(r) PGS_CLUT_TEX0_FIELD(r, 51, 4)
#define PGS_CLUT_CSM(r)  PGS_CLUT_TEX0_FIELD(r, 55, 1)
#define PGS_CLUT_CSA(r)  PGS_CLUT_TEX0_FIELD(r, 56, 5)
#define PGS_CLUT_CLD(r)  PGS_CLUT_TEX0_FIELD(r, 61, 3)

/* the fields a palette reads: PSM, CBP, CPSM, CSM and CSA */
#define PGS_CLUT_TEX0_KEPT ((((uint64_t)0x3f) << 20) | (((uint64_t)0x3fff) << 37) | (((uint64_t)0xf) << 51) | \
                            (((uint64_t)1) << 55))

static uint64_t pgs_clut_set(uint64_t bits, unsigned shift, unsigned width, uint32_t value)
{
	const uint64_t mask = (((uint64_t)1 << width) - 1u) << shift;
	return (bits & ~mask) | (((uint64_t)value << shift) & mask);
}

int pgs_clut_load_check(uint64_t tex0, uint32_t cached_cbp[2], pgs_clut_load *load)
{
	const uint32_t psm = PGS_CLUT_PSM(tex0);
	const uint32_t cbp = PGS_CLUT_CBP(tex0);
	const uint32_t cld = PGS_CLUT_CLD(tex0);
	uint32_t cpsm = PGS_CLUT_CPSM(tex0);
	uint32_t csa = PGS_CLUT_CSA(tex0);
	int loads = 0;

	/* PSMCT24 is no CLUT format: taken as PSMCT32 */
	if (cpsm == PSMCT24)
		cpsm = PSMCT32;

	if (!is_palette_format(psm))
		return 0;

	switch (cld)
	{
	case 1: /* load */
		loads = 1;
		break;
	case 2: /* load, CBP0 = CBP */
	case 3: /* load, CBP1 = CBP */
		loads = 1;
		cached_cbp[cld & 1] = cbp;
		break;
	case 4: /* load if CBP differs from CBP0, which becomes CBP */
	case 5:
		loads = cached_cbp[cld & 1] != cbp;
		cached_cbp[cld & 1] = cbp;
		break;
	default:
		break;
	}
	if (!loads)
		return 0;

	/* 32-bit colour: the lower bank (and the upper with it, below) */
	if (cpsm == PSMCT32)
		csa &= 15;

	if (psm == PSMT8 || psm == PSMT8H)
	{
		load->width = PGS_CLUT_CSM(tex0) ? 256 : 16;
		load->height = PGS_CLUT_CSM(tex0) ? 1 : 16;
		load->csa_mask = 0xffffu << csa;
	}
	else
	{
		load->width = PGS_CLUT_CSM(tex0) ? 16 : 8;
		load->height = PGS_CLUT_CSM(tex0) ? 1 : 4;
		load->csa_mask = 1u << csa;
	}
	if (cpsm == PSMCT32)
		load->csa_mask |= load->csa_mask << 16;

	load->tex0 = pgs_clut_set(pgs_clut_set(tex0 & PGS_CLUT_TEX0_KEPT, 51, 4, cpsm), 56, 5, csa);
	return 1;
}

int pgs_clut_forward(const pgs_clut_forward_state *state, pgs_palette_upload *upload, uint32_t *width,
	uint32_t *height, uint32_t *forwarded_lines)
{
	const uint32_t frame_base = gs_frame_page_decode((uint32_t)state->frame, state->vram_size) * PGS_BLOCKS_PER_PAGE;
	const uint32_t instance = state->current_instance;
	PrimitiveAttribute *prim_a, *prim_b;
	const StateVector *sv;
	const uint64_t *source;
	pgs_forwarded_palette lines;
	uint32_t a_index, tex_index, i, prev;

	if (PGS_CLUT_CBP(state->tex0) != frame_base || ((uint32_t)(state->frame >> 24) & 0x3f) != PSMCT32 ||
	    PGS_CLUT_CSM(state->tex0) != 0 || state->color_write_mask != 0xffffff || state->primitive_count < 2 ||
	    PGS_CLUT_CPSM(state->tex0) != PSMCT32 || PGS_CLUT_PSM(state->tex0) != PSMT4)
		return 0;

	a_index = state->primitive_count - 2;
	prim_a = &state->prims[a_index];
	prim_b = &state->prims[a_index + 1];
	if (prim_a->state != prim_b->state || prim_a->tex != prim_b->tex)
		return 0;
	if (!(prim_a->state & (1u << STATE_BIT_LINE)))
		return 0;
	if (prim_a->state & ((1u << STATE_BIT_PERSPECTIVE) | (1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE)))
		return 0;
	/* the lines draw into the current frame */
	if ((prim_a->state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) != instance)
		return 0;
	/* point sampled, at level 0 */
	if (prim_a->tex & (TEX_SAMPLER_MAG_LINEAR_BIT | TEX_SAMPLER_MIN_LINEAR_BIT | TEX_SAMPLER_MIPMAP_LINEAR_BIT |
	                   (((1u << TEX_MAX_MIP_LEVEL_BITS) - 1u) << TEX_MAX_MIP_LEVEL_OFFSET)))
		return 0;
	{
		/* MMAG nearest; MMIN not LINEAR, LINEAR_MIPMAP_NEAREST or
		 * LINEAR_MIPMAP_LINEAR */
		const uint32_t mmag = (uint32_t)(state->draw_tex1 >> 5) & 1u;
		const uint32_t mmin = (uint32_t)(state->draw_tex1 >> 6) & 7u;
		if (mmag != 0 || mmin == 1 || mmin == 4 || mmin == 5)
			return 0;
	}

	sv = &state->state_vectors[prim_a->state & ((1u << STATE_INDEX_BIT_COUNT) - 1u)];
	if ((sv->combiner & (COMBINER_TME_BIT | COMBINER_FOG_BIT)) != COMBINER_TME_BIT)
		return 0;
	if (((sv->combiner >> COMBINER_MODE_OFFSET) & ((1u << COMBINER_MODE_BITS) - 1u)) != COMBINER_DECAL)
		return 0;
	if (sv->blend_mode & (BLEND_MODE_ABE_BIT | BLEND_MODE_DATE_BIT | BLEND_MODE_DATM_BIT))
		return 0;
	/* every pixel's RGB written: the test passes, or fails onto RGB with
	 * alpha masked either way */
	if (sv->blend_mode & BLEND_MODE_ATE_BIT)
	{
		const uint32_t atst = (sv->blend_mode >> BLEND_MODE_ATE_MODE_OFFSET) & ((1u << BLEND_MODE_ATE_MODE_BITS) - 1u);
		const uint32_t afail = (sv->blend_mode >> BLEND_MODE_AFAIL_MODE_OFFSET) & ((1u << BLEND_MODE_AFAIL_MODE_BITS) - 1u);
		if (atst != ATST_ALWAYS && !(atst == ATST_NEVER && (afail == AFAIL_FB_ONLY || afail == AFAIL_RGB_ONLY)))
			return 0;
	}

	tex_index = prim_a->tex & ((1u << TEX_TEXTURE_INDEX_BITS) - 1u);
	if (tex_index >= state->num_tex_sources)
		return 0;
	source = &state->tex_sources[2 * tex_index];
	if (!pgs_forwarded_palette_lines(state->positions + 3 * a_index, state->attributes + 3 * a_index, source[0],
	                                 source[1], state->scissor_lo, state->scissor_hi, &lines))
		return 0;

	/* read as a line from the texture: CSM2 at its base and width, the
	 * lines' row; alpha is masked, so it stays the frame page's own */
	upload->tex0 = pgs_clut_set(pgs_clut_set(upload->tex0, 55, 1, 1), 37, 14, (uint32_t)source[0] & 0x3fffu);
	upload->texclut = pgs_clut_set(pgs_clut_set(pgs_clut_set(upload->texclut, 0, 6, (uint32_t)(source[0] >> 14) & 0x3fu),
	                                            6, 6, 0), 12, 10, lines.row);
	upload->csm2_x_bias = lines.bias;
	for (i = 0; i < 4; i++)
		upload->csm2_x_offsets[i] = lines.x_offsets[i];
	upload->csm1_reference_base = frame_base;
	upload->csm1_mask = 0xff000000u;
	*width = lines.width;
	*height = 1;

	/* These lines replace every pixel the previous pair wrote, so that
	 * pair need not be drawn, unless something of the same frame was
	 * drawn in between: only the last pair reaches memory. */
	prev = *forwarded_lines;
	if (prev != UINT32_MAX && a_index - prev <= 256 &&
	    (state->prims[prev].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) == instance)
	{
		for (i = prev + 2; i < a_index; i++)
			if ((state->prims[i].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) == instance)
				break;
		if (i == a_index)
		{
			PGS_I16VEC4 empty;
			empty.x = 0;
			empty.y = 0;
			empty.z = -1;
			empty.w = -1;
			state->prims[prev].bb = empty;
			state->prims[prev + 1].bb = empty;
		}
	}
	*forwarded_lines = a_index;
	return 1;
}

void pgs_clut_descriptors(const pgs_palette_upload *uploads, uint32_t count, uint32_t first_instance,
	uint32_t instances, CLUTDescriptor *desc)
{
	uint32_t i, instance = first_instance % instances;
	for (i = 0; i < count; i++, desc++)
	{
		const pgs_palette_upload *u = &uploads[i];
		const uint64_t tex0 = u->tex0;
		const uint32_t texclut = (uint32_t)u->texclut;
		desc->tex_format = PGS_CLUT_PSM(tex0);
		desc->format = PGS_CLUT_CPSM(tex0);
		desc->base_pointer = PGS_CLUT_CBP(tex0);
		desc->instance = instance;
		desc->csm = PGS_CLUT_CSM(tex0);
		/* TEXCLUT: CBW 0:6, COU 6:6, COV 12:10; CSM1 reads neither */
		desc->co_uv = desc->csm ? ((texclut >> 6) & 63u) | (((texclut >> 12) & 0x3ffu) << 16) : 0;
		desc->cbw = desc->csm ? texclut & 63u : 0;
		desc->csa = PGS_CLUT_CSA(tex0);
		desc->csm2_x_bias = u->csm2_x_bias;
		desc->csm1_reference_base = u->csm1_reference_base;
		desc->csm1_mask = u->csm1_mask;
		desc->padding = 0;
		desc->csm2_x_offsets.x = u->csm2_x_offsets[0];
		desc->csm2_x_offsets.y = u->csm2_x_offsets[1];
		desc->csm2_x_offsets.z = u->csm2_x_offsets[2];
		desc->csm2_x_offsets.w = u->csm2_x_offsets[3];
		instance = (instance + 1) % instances;
	}
}

/* Upload @i: whether it replaces the whole CLUT (an 8-bit palette's
 * 32-bit colours from bank 0), and whether it reads an instance other
 * than the one before its own. */
static int pgs_clut_full(const pgs_palette_upload *u)
{
	return PGS_CLUT_CSA(u->tex0) == 0 && PGS_CLUT_CPSM(u->tex0) == PSMCT32 &&
	       get_bits_per_pixel(PGS_CLUT_PSM(u->tex0)) == 8;
}

static int pgs_clut_out_of_order(const pgs_palette_upload *u, uint32_t i, uint32_t first_instance, uint32_t instances)
{
	return (u->incoming_clut_instance + 1) % instances != (first_instance + i) % instances;
}

/* What a batch starting at @i reads first */
static void pgs_clut_batch_start(pgs_clut_batch_cursor *cursor, const pgs_palette_upload *uploads, uint32_t i,
	uint32_t first_instance, uint32_t instances)
{
	cursor->begin = i;
	cursor->hazard = 0;
	if (pgs_clut_full(&uploads[i]))
		cursor->read_index = UINT32_MAX;
	else if (pgs_clut_out_of_order(&uploads[i], i, first_instance, instances))
	{
		cursor->read_index = uploads[i].incoming_clut_instance;
		cursor->hazard = 1;
	}
}

void pgs_clut_batches_begin(pgs_clut_batch_cursor *cursor, const pgs_palette_upload *uploads, uint32_t first_instance,
	uint32_t instances)
{
	cursor->read_index = uploads[0].incoming_clut_instance;
	pgs_clut_batch_start(cursor, uploads, 0, first_instance, instances);
}

int pgs_clut_next_batch(pgs_clut_batch_cursor *cursor, const pgs_palette_upload *uploads, uint32_t count,
	uint32_t first_instance, uint32_t instances, pgs_clut_batch *batch)
{
	uint32_t j;
	int out_of_order = 0;
	if (cursor->begin >= count)
		return 0;
	for (j = cursor->begin + 1; j < count; j++)
	{
		out_of_order = pgs_clut_out_of_order(&uploads[j], j, first_instance, instances);
		if (out_of_order || pgs_clut_full(&uploads[j]))
			break;
	}
	batch->count = j - cursor->begin;
	batch->read_index = cursor->read_index;
	batch->wg_offset = cursor->begin;
	batch->hazard = cursor->hazard;
	/* the last waits for nothing after it here, but its readers do */
	batch->barrier_after = j == count ? 1 : out_of_order;
	if (j < count)
		pgs_clut_batch_start(cursor, uploads, j, first_instance, instances);
	else
		cursor->begin = count;
	return 1;
}

/* (TEX0's PSM, CPSM and CSA) */
int pgs_palette_upload_replaces(const pgs_palette_upload *upload, const pgs_palette_upload *old)
{
	const uint32_t psm = (uint32_t)(upload->tex0 >> 20) & 63u, old_psm = (uint32_t)(old->tex0 >> 20) & 63u;
	const int is_8bit = psm == (uint32_t)PSMT8 || psm == (uint32_t)PSMT8H;
	const int old_is_8bit = old_psm == (uint32_t)PSMT8 || old_psm == (uint32_t)PSMT8H;

	/* (that the new write covers all of the old one's footprint would do,
	 * but an equal check is enough) */
	return ((uint32_t)(old->tex0 >> 51) & 15u) == ((uint32_t)(upload->tex0 >> 51) & 15u) &&
	       ((uint32_t)(old->tex0 >> 56) & 31u) == ((uint32_t)(upload->tex0 >> 56) & 31u) &&
	       is_8bit == old_is_8bit;
}
