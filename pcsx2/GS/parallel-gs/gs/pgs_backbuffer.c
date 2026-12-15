/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* Backbuffer promotion (pgs_backbuffer.h). */

#include "pgs_backbuffer.h"
#include "pgs_vertex_kernels.h"

static uint32_t pgs_bb_instance(uint32_t state)
{
	return (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) & ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1);
}

uint32_t pgs_backbuffer_blit_texture(const PrimitiveAttribute *prims, uint32_t num_prims,
	const StateVector *state_vectors, uint32_t instance, uint32_t num_textures)
{
	uint32_t texture = UINT32_MAX, i;
	for (i = 0; i < num_prims; i++)
	{
		const uint32_t state = prims[i].state;
		uint32_t tex_index;
		if (pgs_bb_instance(state) != instance)
			continue;
		if ((state & (1u << STATE_BIT_SPRITE)) == 0)
			return UINT32_MAX;
		if ((state_vectors[(state >> STATE_INDEX_BIT_OFFSET) & ((1u << STATE_INDEX_BIT_COUNT) - 1)].combiner &
		     COMBINER_TME_BIT) == 0)
			return UINT32_MAX;
		tex_index = (prims[i].tex >> TEX_TEXTURE_INDEX_OFFSET) & ((1u << TEX_TEXTURE_INDEX_BITS) - 1);
		/* texture feedback, or another texture */
		if (tex_index >= num_textures || (texture != UINT32_MAX && tex_index != texture))
			return UINT32_MAX;
		texture = tex_index;
	}
	return texture;
}

int pgs_backbuffer_blit_region(const PrimitiveAttribute *prims, const VertexAttribute *attrs, uint32_t num_prims,
	uint32_t instance, const float *size, int32_t *lo, int32_t *hi)
{
	const float rounding_epsilon = 1.0f / 1024.0f;
	uint32_t i;
	lo[0] = lo[1] = INT32_MAX;
	hi[0] = hi[1] = INT32_MIN;
	for (i = 0; i < num_prims; i++)
	{
		const VertexAttribute *a0 = &attrs[3 * i], *a1 = &attrs[3 * i + 1];
		int32_t uv[4];
		if (pgs_bb_instance(prims[i].state) != instance)
			continue;
		if ((prims[i].state & (1u << STATE_BIT_PERSPECTIVE)) != 0)
		{
			/* the region is read off these coordinates: a Q they
			 * cannot be computed from means no region */
			if (!pgs_q_is_usable(a0->q) || !pgs_q_is_usable(a1->q))
				return 0;
			uv[0] = pgs_f32_to_i32_sat((a0->st.x / a0->q) * size[0] + rounding_epsilon);
			uv[1] = pgs_f32_to_i32_sat((a0->st.y / a0->q) * size[1] + rounding_epsilon);
			uv[2] = pgs_f32_to_i32_sat((a1->st.x / a1->q) * size[0] + rounding_epsilon);
			uv[3] = pgs_f32_to_i32_sat((a1->st.y / a1->q) * size[1] + rounding_epsilon);
		}
		else
		{
			uv[0] = (int32_t)a0->uv.x >> PGS_SUBPIXEL_BITS;
			uv[1] = (int32_t)a0->uv.y >> PGS_SUBPIXEL_BITS;
			uv[2] = (int32_t)a1->uv.x >> PGS_SUBPIXEL_BITS;
			uv[3] = (int32_t)a1->uv.y >> PGS_SUBPIXEL_BITS;
		}
		pgs_pair_min2(lo, &uv[0], lo);
		pgs_pair_min2(lo, &uv[2], lo);
		pgs_pair_max2(hi, &uv[0], hi);
		pgs_pair_max2(hi, &uv[2], hi);
	}
	return 1;
}

int pgs_backbuffer_blit_snap(int32_t *lo, int32_t *hi, int32_t width, int32_t height)
{
	/* frame to field blits: assume heights close to the standard
	 * progressive ones are those */
	static const int32_t snapped_heights[] = { 224 * 2, 240 * 2, 256 * 2, 288 * 2 };
	unsigned i;

	if (lo[1] <= 2)
		lo[1] = 0;
	if (lo[1] == 0)
	{
		for (i = 0; i < 4; i++)
		{
			/* within two, written so no subtraction can overflow */
			if (hi[1] >= snapped_heights[i] - 2 && hi[1] <= snapped_heights[i] + 2)
			{
				hi[1] = snapped_heights[i];
				break;
			}
		}
	}

	/* both corners into the texture, [0, size] on each axis */
	for (i = 0; i < 2; i++)
	{
		const int32_t size = i ? height : width;
		lo[i] = lo[i] < 0 ? 0 : lo[i] > size ? size : lo[i];
		hi[i] = hi[i] < 0 ? 0 : hi[i] > size ? size : hi[i];
	}

	/* bottom-right rules round down: a pixel short beats one of garbage */
	return hi[0] - lo[0] > 0 && hi[1] - lo[1] > 0;
}

void pgs_shading_alias_scan(const PrimitiveAttribute *prims, uint32_t num_prims, uint32_t instance,
	pgs_alias_scan *scan)
{
	uint32_t i;
	scan->first_z_sensitive = UINT32_MAX;
	scan->last_z_sensitive = 0;
	scan->last_single_step = 0;
	scan->single_step = 0;
	for (i = 0; i < num_prims; i++)
	{
		const uint32_t state = prims[i].state;
		if (pgs_bb_instance(state) != instance)
			continue;
		if ((state & (1u << STATE_BIT_Z_WRITE)) != 0)
		{
			scan->single_step = 1;
			scan->last_single_step = i;
		}
		if ((state & ((1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE))) != 0)
		{
			if (scan->first_z_sensitive == UINT32_MAX)
				scan->first_z_sensitive = i;
			scan->last_z_sensitive = i;
		}
	}
}

uint32_t pgs_shading_variant_flags(int has_aa1, int has_scanmsk, int has_primitive_range, int feedback,
	int super_sample_reference, int texture_array)
{
	uint32_t flags = 0;
	if (has_aa1)
		flags |= VARIANT_FLAG_HAS_AA1_BIT;
	if (has_scanmsk)
		flags |= VARIANT_FLAG_HAS_SCANMSK_BIT;
	if (has_primitive_range)
		flags |= VARIANT_FLAG_HAS_PRIMITIVE_RANGE_BIT;
	if (feedback)
		flags |= VARIANT_FLAG_FEEDBACK_BIT | (feedback == 2 ? VARIANT_FLAG_FEEDBACK_DEPTH_BIT : 0);
	if (super_sample_reference)
		flags |= VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT;
	if (texture_array)
		flags |= VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT;
	return flags;
}

int pgs_instance_next_run(const PrimitiveAttribute *prims, uint32_t num_prims, const uint8_t *hazard_mask,
	uint32_t *cursor, uint32_t *base, uint32_t *count, uint32_t *active)
{
	uint32_t prim = *cursor, instances = 0, hazards = 0;
	if (prim >= num_prims)
		return 0;
	for (; prim < num_prims; prim++)
	{
		const uint32_t instance = pgs_bb_instance(prims[prim].state);
		if (hazards & (1u << instance))
			break;
		instances |= 1u << instance;
		hazards |= hazard_mask[instance];
	}
	*base = *cursor;
	*count = prim - *cursor;
	*active = instances;
	*cursor = prim;
	return 1;
}

void pgs_instance_ranges(const PrimitiveAttribute *prims, uint32_t num_prims, uint32_t num_instances, uint32_t *lo,
	uint32_t *hi)
{
	uint32_t i;
	for (i = 0; i < num_instances; i++)
	{
		lo[i] = UINT32_MAX;
		hi[i] = 0;
	}
	for (i = 0; i < num_prims; i++)
	{
		const uint32_t instance = pgs_bb_instance(prims[i].state);
		if (lo[instance] == UINT32_MAX)
			lo[instance] = i;
		hi[instance] = i;
	}
}
