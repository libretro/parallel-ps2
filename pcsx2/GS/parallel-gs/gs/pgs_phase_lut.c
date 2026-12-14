/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The phase LUT a super-sampled resolve reads (pgs_phase_lut.h). Built
 * once, when the sampling rate is set, on the stack: nothing allocated. */

#include <limits.h>
#include <string.h>

#include "pgs_phase_lut.h"

#define PGS_PHASE_LUT_MAX_SAMPLES 32
/* (every sample, each with its 3x3 neighbourhood of texels) */
#define PGS_PHASE_LUT_MAX_RESULTS (PGS_PHASE_LUT_MAX_SAMPLES * 3 * 3)

typedef struct pgs_phase_point
{
	int x, y;
} pgs_phase_point;

typedef struct pgs_phase_result
{
	int sample_id;
	int texel_offset_x, texel_offset_y;
	int dist_x, dist_y;
	int max_dist;
} pgs_phase_result;

/* The ubershader's sample positions on the LUT's grid; nearest puts each
 * in the middle of its cell. */
static int pgs_phase_lut_sample_points(pgs_phase_point *points, uint32_t rate_x_log2, uint32_t rate_y_log2,
	int nearest)
{
	const int num_points = 1 << (rate_x_log2 + rate_y_log2);
	const int scale      = PGS_PHASE_LUT_GRID >> rate_y_log2;
	int i;

	if (rate_y_log2 - rate_x_log2 == 2)
	{
		/* the sparse grid */
		static const int sparse_offsets[4] = { 0, 2, 3, 1 };
		for (i = 0; i < num_points; i++)
		{
			points[i].x = (i / 8) * 4 + sparse_offsets[i % 4];
			points[i].y = i % 8;
		}
	}
	else
	{
		/* The ordered 4x8 grid has a third row bit and keeps its columns
		 * in line: its samples every other position across, like the
		 * checkerboards', but the same ones on every row. */
		const int ordered_4x8 = rate_x_log2 == 2 && rate_y_log2 == 3;
		for (i = 0; i < num_points; i++)
		{
			points[i].y = ((i >> 0) & 1) + ((i >> 2) & 1) * 2 + ((i >> 4) & 1) * 4;
			points[i].x = ((i >> 1) & 1) + ((i >> 3) & 1) * 2;
			/* checkerboards */
			if (rate_y_log2 - rate_x_log2 == 1)
			{
				points[i].x *= 2;
				if (!ordered_4x8)
					points[i].x += i % 2;
			}
		}
	}

	for (i = 0; i < num_points; i++)
	{
		points[i].x *= scale;
		points[i].y *= scale;
		if (nearest)
		{
			points[i].x += (scale - 1) >> 1;
			points[i].y += (scale - 1) >> 1;
		}
	}
	return num_points;
}

/* Nearer first: by the larger of the two distances, then by the vertical
 * one. */
static int pgs_phase_result_before(const pgs_phase_result *a, const pgs_phase_result *b)
{
	if (a->max_dist == b->max_dist)
		return a->dist_y < b->dist_y;
	return a->max_dist < b->max_dist;
}

/* The sort, step for step the one GCC's libstdc++ std::sort makes (an
 * introsort: median-of-three quicksort down to runs of 16 with a heap
 * sort past a depth of 2 log2 n, then an insertion sort over the
 * whole): samples equally near come out in the order that one gives,
 * so the table is the one GCC builds made, on every compiler. */
#define PGS_PHASE_SORT_THRESHOLD 16

static void pgs_phase_swap(pgs_phase_result *a, pgs_phase_result *b)
{
	const pgs_phase_result t = *a;
	*a = *b;
	*b = t;
}

static void pgs_phase_push_heap(pgs_phase_result *first, int hole, int top, pgs_phase_result value)
{
	int parent = (hole - 1) / 2;
	while (hole > top && pgs_phase_result_before(&first[parent], &value))
	{
		first[hole] = first[parent];
		hole        = parent;
		parent      = (hole - 1) / 2;
	}
	first[hole] = value;
}

static void pgs_phase_adjust_heap(pgs_phase_result *first, int hole, int len, pgs_phase_result value)
{
	const int top = hole;
	int child     = hole;
	while (child < (len - 1) / 2)
	{
		child = 2 * (child + 1);
		if (pgs_phase_result_before(&first[child], &first[child - 1]))
			child--;
		first[hole] = first[child];
		hole        = child;
	}
	if ((len & 1) == 0 && child == (len - 2) / 2)
	{
		child       = 2 * (child + 1);
		first[hole] = first[child - 1];
		hole        = child - 1;
	}
	pgs_phase_push_heap(first, hole, top, value);
}

static void pgs_phase_pop_heap(pgs_phase_result *first, int len, pgs_phase_result *result)
{
	const pgs_phase_result value = *result;
	*result = *first;
	pgs_phase_adjust_heap(first, 0, len, value);
}

/* (std::partial_sort over the whole run: a heap made, then taken apart) */
static void pgs_phase_heap_sort(pgs_phase_result *first, int len)
{
	if (len >= 2)
	{
		int parent = (len - 2) / 2;
		for (;;)
		{
			pgs_phase_adjust_heap(first, parent, len, first[parent]);
			if (parent == 0)
				break;
			parent--;
		}
	}
	while (len > 1)
	{
		len--;
		pgs_phase_pop_heap(first, len, &first[len]);
	}
}

static void pgs_phase_move_median_to_first(pgs_phase_result *result, pgs_phase_result *a, pgs_phase_result *b,
	pgs_phase_result *c)
{
	if (pgs_phase_result_before(a, b))
	{
		if (pgs_phase_result_before(b, c))
			pgs_phase_swap(result, b);
		else if (pgs_phase_result_before(a, c))
			pgs_phase_swap(result, c);
		else
			pgs_phase_swap(result, a);
	}
	else if (pgs_phase_result_before(a, c))
		pgs_phase_swap(result, a);
	else if (pgs_phase_result_before(b, c))
		pgs_phase_swap(result, c);
	else
		pgs_phase_swap(result, b);
}

static pgs_phase_result *pgs_phase_partition_pivot(pgs_phase_result *first, pgs_phase_result *last)
{
	pgs_phase_result *const mid   = first + (last - first) / 2;
	pgs_phase_result *const pivot = first;
	pgs_phase_move_median_to_first(first, first + 1, mid, last - 1);
	first++;
	for (;;)
	{
		while (pgs_phase_result_before(first, pivot))
			first++;
		last--;
		while (pgs_phase_result_before(pivot, last))
			last--;
		if (!(first < last))
			return first;
		pgs_phase_swap(first, last);
		first++;
	}
}

static void pgs_phase_introsort_loop(pgs_phase_result *first, pgs_phase_result *last, int depth_limit)
{
	while (last - first > PGS_PHASE_SORT_THRESHOLD)
	{
		pgs_phase_result *cut;
		if (depth_limit == 0)
		{
			pgs_phase_heap_sort(first, (int)(last - first));
			return;
		}
		depth_limit--;
		cut = pgs_phase_partition_pivot(first, last);
		pgs_phase_introsort_loop(cut, last, depth_limit);
		last = cut;
	}
}

/* (no element before first goes below it: first holds a run's least) */
static void pgs_phase_unguarded_linear_insert(pgs_phase_result *last)
{
	const pgs_phase_result value = *last;
	pgs_phase_result *next       = last - 1;
	while (pgs_phase_result_before(&value, next))
	{
		*last = *next;
		last  = next;
		next--;
	}
	*last = value;
}

static void pgs_phase_insertion_sort(pgs_phase_result *first, pgs_phase_result *last)
{
	pgs_phase_result *i;
	if (first == last)
		return;
	for (i = first + 1; i != last; i++)
	{
		if (pgs_phase_result_before(i, first))
		{
			const pgs_phase_result value = *i;
			memmove(first + 1, first, (size_t)(i - first) * sizeof(*first));
			*first = value;
		}
		else
			pgs_phase_unguarded_linear_insert(i);
	}
}

static void pgs_phase_results_sort(pgs_phase_result *results, int count)
{
	pgs_phase_result *const last = results + count;
	int lg = 0;
	if (count == 0)
		return;
	while ((count >> (lg + 1)) != 0)
		lg++;
	pgs_phase_introsort_loop(results, last, lg * 2);
	if (count > PGS_PHASE_SORT_THRESHOLD)
	{
		pgs_phase_result *i;
		pgs_phase_insertion_sort(results, results + PGS_PHASE_SORT_THRESHOLD);
		for (i = results + PGS_PHASE_SORT_THRESHOLD; i != last; i++)
			pgs_phase_unguarded_linear_insert(i);
	}
	else
		pgs_phase_insertion_sort(results, last);
}

/* Every sample's copies in the texels within texel_support of the one
 * holding (x, y), nearest to (x, y) first. */
static int pgs_phase_lut_samples(int x, int y, const pgs_phase_point *points, int num_points, int texel_support,
	pgs_phase_result *results)
{
	int num_results = 0;
	int i, tx, ty;
	for (i = 0; i < num_points; i++)
		for (ty = -texel_support; ty <= texel_support; ty++)
			for (tx = -texel_support; tx <= texel_support; tx++)
			{
				pgs_phase_result *const r = &results[num_results++];
				const int dx = points[i].x + PGS_PHASE_LUT_GRID * tx - x;
				const int dy = points[i].y + PGS_PHASE_LUT_GRID * ty - y;
				r->sample_id      = i;
				r->texel_offset_x = tx;
				r->texel_offset_y = ty;
				r->dist_x         = dx < 0 ? -dx : dx;
				r->dist_y         = dy < 0 ? -dy : dy;
				r->max_dist       = r->dist_x > r->dist_y ? r->dist_x : r->dist_y;
			}
	pgs_phase_results_sort(results, num_results);
	return num_results;
}

void pgs_phase_lut_build(uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,
	uint32_t lut[PGS_PHASE_LUT_GRID][PGS_PHASE_LUT_GRID][2],
	uint32_t nearest[PGS_PHASE_LUT_GRID / 2][PGS_PHASE_LUT_GRID / 2][2])
{
	pgs_phase_point points[PGS_PHASE_LUT_MAX_SAMPLES];
	pgs_phase_point points_nearest[PGS_PHASE_LUT_MAX_SAMPLES];
	pgs_phase_result results[PGS_PHASE_LUT_MAX_RESULTS];
	const int num_points = pgs_phase_lut_sample_points(points, sampling_rate_x_log2, sampling_rate_y_log2, 0);
	/* Past 16 samples an ID takes 5 bits: the four IDs fill the low 20
	 * bits and the three offsets that can be non-zero the high 12 (the
	 * first sample's offset is always zero). */
	const int wide_ids = num_points > 16;
	int falloff_dist = INT_MAX;
	int x, y, i;

	memset(lut, 0, sizeof(uint32_t) * PGS_PHASE_LUT_GRID * PGS_PHASE_LUT_GRID * 2);
	memset(nearest, 0, sizeof(uint32_t) * (PGS_PHASE_LUT_GRID / 2) * (PGS_PHASE_LUT_GRID / 2) * 2);
	pgs_phase_lut_sample_points(points_nearest, sampling_rate_x_log2, sampling_rate_y_log2, 1);

	/* How wide the filter kernel can be: narrow enough that only the
	 * nearest four samples have support. */
	for (y = 0; y < PGS_PHASE_LUT_GRID; y++)
		for (x = 0; x < PGS_PHASE_LUT_GRID; x++)
		{
			pgs_phase_lut_samples(x, y, points, num_points, 1, results);
			if (results[4].max_dist < falloff_dist)
				falloff_dist = results[4].max_dist;
		}

	for (y = 0; y < PGS_PHASE_LUT_GRID; y++)
		for (x = 0; x < PGS_PHASE_LUT_GRID; x++)
		{
			const int num_results = pgs_phase_lut_samples(x, y, points, num_points, 1, results);
			uint32_t *const texel = lut[y][x];
			float weights[4];
			float weight_sum = 0.0f;
			uint32_t unorm_sum = 0;

			/* the first sample at texel offset (0, 0) */
			if (results[0].texel_offset_x != 0 || results[0].texel_offset_y != 0)
				for (i = 1; i < num_results; i++)
					if (results[i].texel_offset_x == 0 && results[i].texel_offset_y == 0)
					{
						if (i < 4)
							pgs_phase_swap(&results[0], &results[i]);
						else
						{
							/* no in-bounds sample for this phase: the
							 * lowest weight out-of-bounds one goes */
							pgs_phase_swap(&results[3], &results[i]);
							pgs_phase_swap(&results[0], &results[3]);
						}
						break;
					}

			/* A kernel in 64 bits: .x the four sample IDs (low) and their
			 * i2x2 texel offsets (high), .y the weights in unorm8x4. */
			for (i = 0; i < 4; i++)
			{
				const uint32_t id = (uint32_t)results[i].sample_id;
				const uint32_t ox = (uint32_t)results[i].texel_offset_x & 3u;
				const uint32_t oy = (uint32_t)results[i].texel_offset_y & 3u;
				const float dx = (float)results[i].dist_x / (float)falloff_dist;
				const float dy = (float)results[i].dist_y / (float)falloff_dist;
				const float wx = 1.0f - dx > 0.0f ? 1.0f - dx : 0.0f;
				const float wy = 1.0f - dy > 0.0f ? 1.0f - dy : 0.0f;
				if (wide_ids)
				{
					texel[0] |= id << (5 * i);
					if (i > 0)
						texel[0] |= ox << (4 * (i - 1) + 20) | oy << (4 * (i - 1) + 22);
				}
				else
					texel[0] |= id << (4 * i) | ox << (4 * i + 16) | oy << (4 * i + 18);
				weights[i] = wx * wy;
				weight_sum += weights[i];
			}

			/* all four at the falloff's outer edge */
			if (weight_sum < 0.001f)
			{
				weights[0] = weights[1] = weights[2] = weights[3] = 1.0f;
				weight_sum = 4.0f;
			}

			/* three weights rounded, the fourth what makes 255 */
			for (i = 0; i < 3; i++)
			{
				uint32_t weight = (uint32_t)(weights[i] * 255.0f / weight_sum + 0.5f);
				if (weight > 255 - unorm_sum)
					weight = 255 - unorm_sum;
				unorm_sum += weight;
				texel[1] |= weight << (8 * i);
			}
			texel[1] |= (255 - unorm_sum) << 24;
		}

	for (y = 0; y < PGS_PHASE_LUT_GRID / 2; y++)
		for (x = 0; x < PGS_PHASE_LUT_GRID / 2; x++)
		{
			pgs_phase_lut_samples(2 * x, 2 * y, points_nearest, num_points, 0, results);
			nearest[y][x][0] = (uint32_t)results[0].sample_id;
		}
}
