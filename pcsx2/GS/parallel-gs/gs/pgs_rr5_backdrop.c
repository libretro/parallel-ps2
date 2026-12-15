/* SPDX-License-Identifier: LGPL-3.0+ */

/* Ridge Racer V's widened backdrop (pgs_rr5_backdrop.h). */

#include "pgs_rr5_backdrop.h"

/* where the game's columns start, in subpixels */
static const int pgs_rr5_boundaries[] = { -119, 2411, 4570, 6435, 8062, 9494, 10764, 11898, 12918 };

/* The point @f of the way from @a to @b. */
static void pgs_rr5_mix(const VertexPosition *ap, const VertexAttribute *aa, const VertexPosition *bp,
	const VertexAttribute *ba, float f, VertexPosition *op, VertexAttribute *oa)
{
	unsigned shift;
	*op = *ap;
	*oa = *aa;
	op->pos.x = (int)(ap->pos.x + (bp->pos.x - ap->pos.x) * f + 0.5f);
	op->pos.y = (int)(ap->pos.y + (bp->pos.y - ap->pos.y) * f + 0.5f);
	op->z = (uint32_t)((double)ap->z + ((double)bp->z - ap->z) * f);
	oa->q = aa->q + (ba->q - aa->q) * f;
	oa->st.x = aa->st.x + (ba->st.x - aa->st.x) * f;
	oa->st.y = aa->st.y + (ba->st.y - aa->st.y) * f;
	oa->rgba = 0;
	for (shift = 0; shift < 32; shift += 8)
	{
		const float ac = (float)((aa->rgba >> shift) & 255);
		const float bc = (float)((ba->rgba >> shift) & 255);
		oa->rgba |= (uint32_t)(ac + (bc - ac) * f + 0.5f) << shift;
	}
}

void pgs_rr5_backdrop_prepare(const VertexPosition *pos, const VertexAttribute *attr, float columns, int pal,
	pgs_rr5_backdrop *bd)
{
	const unsigned span = pal ? 6 : (columns < 8.0f ? 7 : 8);
	const float scale = pal ? 1.0f : columns / 6.0f;
	float min_phase = 100.0f, max_phase = -100.0f;
	unsigned i;

	for (i = 0; i < 3; i++)
	{
		const float x = 5120.0f + (pos[i].pos.x - 5120.0f) * scale;
		unsigned column = 0;
		float cell, phase;
		while (column + 1 < span && x >= pgs_rr5_boundaries[column + 1])
			column++;
		cell = column + (x - pgs_rr5_boundaries[column]) /
		                (pgs_rr5_boundaries[column + 1] - pgs_rr5_boundaries[column]);
		phase = cell * columns / span;

		bd->pos[i] = pos[i];
		bd->attr[i] = attr[i];
		bd->attr[i].st.y = phase * attr[i].q;
		bd->pos[i].pos.x = -119 + (int)(10883 * (x - pgs_rr5_boundaries[0]) /
		                                 (pgs_rr5_boundaries[span] - pgs_rr5_boundaries[0]) + 0.5f);
		if (phase < min_phase)
			min_phase = phase;
		if (phase > max_phase)
			max_phase = phase;
	}

	bd->columns = columns;
	bd->max_phase = max_phase;
	bd->first_tile = (int)min_phase > 0 ? (int)min_phase : 0;
}

unsigned pgs_rr5_backdrop_tile(const pgs_rr5_backdrop *bd, int tile, VertexPosition *pos, VertexAttribute *attr)
{
	/* the polygon, cut at the column's left edge then its right, ping-pong
	 * between two buffers */
	VertexPosition poly_pos[2][6];
	VertexAttribute poly_attr[2][6];
	unsigned length = 3, cur = 0, i, triangles = 0;
	int side;

	for (i = 0; i < 3; i++)
	{
		poly_pos[0][i] = bd->pos[i];
		poly_attr[0][i] = bd->attr[i];
	}

	for (side = 0; side < 2 && length; side++)
	{
		const VertexPosition *src_pos = poly_pos[cur];
		const VertexAttribute *src_attr = poly_attr[cur];
		VertexPosition *dst_pos = poly_pos[cur ^ 1];
		VertexAttribute *dst_attr = poly_attr[cur ^ 1];
		unsigned out_count = 0;
		for (i = 0; i < length; i++)
		{
			const unsigned j = (i + 1) % length;
			const float da = src_attr[i].st.y - (tile + side) * src_attr[i].q;
			const float db = src_attr[j].st.y - (tile + side) * src_attr[j].q;
			const int inside_a = side ? da <= 0.0f : da >= 0.0f;
			const int inside_b = side ? db <= 0.0f : db >= 0.0f;
			if (inside_a)
			{
				dst_pos[out_count] = src_pos[i];
				dst_attr[out_count++] = src_attr[i];
			}
			if (inside_a != inside_b)
			{
				pgs_rr5_mix(&src_pos[i], &src_attr[i], &src_pos[j], &src_attr[j], da / (da - db),
					&dst_pos[out_count], &dst_attr[out_count]);
				out_count++;
			}
		}
		length = out_count;
		cur ^= 1;
	}

	/* T back into the texture's repeat */
	for (i = 0; i < length; i++)
		poly_attr[cur][i].st.y = 0.6f * (poly_attr[cur][i].st.y - tile * poly_attr[cur][i].q);

	/* a fan, without the pieces of no area */
	for (i = 1; i + 1 < length; i++)
	{
		const VertexPosition *v0 = &poly_pos[cur][0], *v1 = &poly_pos[cur][i], *v2 = &poly_pos[cur][i + 1];
		const int64_t ax = v1->pos.x - v0->pos.x, ay = v1->pos.y - v0->pos.y;
		const int64_t bx = v2->pos.x - v0->pos.x, by = v2->pos.y - v0->pos.y;
		if (ax * by == ay * bx)
			continue;
		pos[3 * triangles + 0] = *v0;
		pos[3 * triangles + 1] = *v1;
		pos[3 * triangles + 2] = *v2;
		attr[3 * triangles + 0] = poly_attr[cur][0];
		attr[3 * triangles + 1] = poly_attr[cur][i];
		attr[3 * triangles + 2] = poly_attr[cur][i + 1];
		triangles++;
	}
	return triangles;
}
