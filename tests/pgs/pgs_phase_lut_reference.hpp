// The phase LUT as gs_renderer.cpp built it at 76193db87: compute_sample_points,
// compute_phase_lut_samples and init_phase_lut, filling two arrays where
// it made the image (its 1x1 stand-in for no super-sampling left out).
// The reference pgs_phase_lut_equiv checks pgs_phase_lut.c against.
#pragma once
#include <stdint.h>
#include <limits.h>
#include <assert.h>
#include <stdlib.h>
#include <algorithm>
#include <utility>
#include "common.h"

namespace pgs_phase_lut_reference
{
struct uvec2 { uint32_t x, y; };
struct vec2 { float x, y; };

static constexpr int MaxSamples = 32;
static constexpr int PhaseLUTGridSize = 64;
static constexpr int MaxPhaseLUTResults = MaxSamples * 3 * 3;

struct PhaseLUTResult
{
	int sample_id;
	ivec2 texel_offset;
	ivec2 dist;
	int max_dist;
};

static int compute_sample_points(
	ivec2 *sample_points, uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2, bool nearest)
{
	int num_sample_points = 1 << (sampling_rate_x_log2 + sampling_rate_y_log2);

	// Generate the same sampling patterns as ubershader.
	// Sparse sampling grid.
	if (sampling_rate_y_log2 - sampling_rate_x_log2 == 2)
	{
		for (int i = 0; i < num_sample_points; i++)
		{
			constexpr int sparse_offsets[4] = {0, 2, 3, 1};
			sample_points[i] = ivec2{ i / 8, i % 8 };
			sample_points[i].x *= 4;
			sample_points[i].x += sparse_offsets[i % 4];
		}
	}
	else
	{
		// The ordered 4x8 grid has a third row bit and keeps its columns
		// in line: its samples sit at every other position across, like
		// the checkerboards' do, but the same ones on every row.
		const bool ordered_4x8 = sampling_rate_x_log2 == 2 && sampling_rate_y_log2 == 3;

		for (int i = 0; i < num_sample_points; i++)
		{
			sample_points[i].y = (i >> 0) & 1;
			sample_points[i].x = (i >> 1) & 1;
			sample_points[i].y += ((i >> 2) & 1) * 2;
			sample_points[i].x += ((i >> 3) & 1) * 2;
			sample_points[i].y += ((i >> 4) & 1) * 4;

			// Checkerboards
			if (sampling_rate_y_log2 - sampling_rate_x_log2 == 1)
			{
				sample_points[i].x *= 2;
				if (!ordered_4x8)
					sample_points[i].x += i % 2;
			}
		}
	}

	// Rescale sampling points to grid.
	for (int i = 0; i < num_sample_points; i++)
	{
		int scale_factor = PhaseLUTGridSize >> sampling_rate_y_log2;
		sample_points[i].x *= scale_factor;
		sample_points[i].y *= scale_factor;
		if (nearest)
		{
			sample_points[i].x += (scale_factor - 1) >> 1;
			sample_points[i].y += (scale_factor - 1) >> 1;
		}
	}

	return num_sample_points;
}

static int compute_phase_lut_samples(
	int x, int y,
	const ivec2 *sample_points, int num_sample_points,
	int texel_support,
	PhaseLUTResult *results)
{
	int num_results = 0;

	for (int i = 0; i < num_sample_points; i++)
	{
		for (int texel_y = -texel_support; texel_y <= texel_support; texel_y++)
		{
			for (int texel_x = -texel_support; texel_x <= texel_support; texel_x++)
			{
				int dist_x = (sample_points[i].x + PhaseLUTGridSize * texel_x) - x;
				int dist_y = (sample_points[i].y + PhaseLUTGridSize * texel_y) - y;

				PhaseLUTResult &result = results[num_results++];
				result.sample_id = i;
				result.texel_offset = ivec2{ texel_x, texel_y };
				result.dist = ivec2{ std::abs(dist_x), std::abs(dist_y) };
				result.max_dist = std::max(result.dist.x, result.dist.y);
			}
		}
	}

	std::sort(results, results + num_results, [](const PhaseLUTResult &a, const PhaseLUTResult &b)
	{
		if (a.max_dist == b.max_dist)
			return a.dist.y < b.dist.y;
		else
			return a.max_dist < b.max_dist;
	});

	return num_results;
}

static void init_phase_lut(uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,
                           uvec2 (&samples)[PhaseLUTGridSize][PhaseLUTGridSize],
                           uvec2 (&samples_nearest)[PhaseLUTGridSize / 2][PhaseLUTGridSize / 2])
{
	ivec2 sample_points[MaxSamples];
	ivec2 sample_points_nearest[MaxSamples];
	int num_sample_points = compute_sample_points(sample_points, sampling_rate_x_log2, sampling_rate_y_log2, false);
	compute_sample_points(sample_points_nearest, sampling_rate_x_log2, sampling_rate_y_log2, true);
	PhaseLUTResult results[MaxPhaseLUTResults];

	int falloff_dist = INT_MAX;

	// Figure out how wide the filter kernel can be. The window must be small enough that
	// only the nearest 4 samples have kernel support.
	for (int y = 0; y < PhaseLUTGridSize; y++)
	{
		for (int x = 0; x < PhaseLUTGridSize; x++)
		{
			compute_phase_lut_samples(x, y, sample_points, num_sample_points, 1, results);
			falloff_dist = std::min<int>(falloff_dist, results[4].max_dist);
		}
	}

	for (int y = 0; y < PhaseLUTGridSize; y++)
	{
		for (int x = 0; x < PhaseLUTGridSize; x++)
		{
			int num_results = compute_phase_lut_samples(x, y, sample_points, num_sample_points, 1, results);

			if (results[0].texel_offset.x != 0 || results[0].texel_offset.y != 0)
			{
				for (int i = 1; i < num_results; i++)
				{
					// Ensure that the first sample has texel offset (0, 0).
					if (results[i].texel_offset.x == 0 && results[i].texel_offset.y == 0)
					{
						if (i < 4)
						{
							// Found candidate in-bounds.
							std::swap(results[0], results[i]);
						}
						else
						{
							// There were no in-bounds samples for this phase.
							// Throw away the lowest weight OOB sample.
							std::swap(results[3], results[i]);
							std::swap(results[0], results[3]);
						}

						break;
					}
				}
			}

			assert(results[0].texel_offset.x == 0 && results[0].texel_offset.y == 0);

			float weights[4];
			float weight_sum = 0.0f;

			// Encode a filter kernel in 64-bit.
			// .x: lower 16 bits encode 4 sample IDs.
			// .x: higher 16 bits encode 4 i2x2 texel offsets.
			// .y: Kernel weights in unorm8x4.
			// Past 16 samples an ID takes 5 bits: the four IDs fill the
			// low 20 bits and the three offsets that can be non-zero the
			// high 12 (the first sample's offset is always zero).
			const bool wide_ids = num_sample_points > 16;
			for (int i = 0; i < 4; i++)
			{
				int sample_id = results[i].sample_id;
				ivec2 &texel_offset = results[i].texel_offset;
				if (wide_ids)
				{
					samples[y][x].x |= sample_id << (5 * i);
					if (i > 0)
					{
						samples[y][x].x |= (texel_offset.x & 3u) << (4 * (i - 1) + 20 + 0);
						samples[y][x].x |= (texel_offset.y & 3u) << (4 * (i - 1) + 20 + 2);
					}
				}
				else
				{
					samples[y][x].x |= sample_id << (4 * i);
					samples[y][x].x |= (texel_offset.x & 3u) << (4 * i + 16 + 0);
					samples[y][x].x |= (texel_offset.y & 3u) << (4 * i + 16 + 2);
				}
				vec2 dist = vec2{ float(results[i].dist.x) / float(falloff_dist),
				                  float(results[i].dist.y) / float(falloff_dist) };
				weights[i] = std::max(0.0f, 1.0f - dist.x) * std::max(0.0f, 1.0f - dist.y);
				weight_sum += weights[i];
			}

			// Safe-guard against a case where all samples end up at the falloff outer edge.
			if (weight_sum < 0.001f)
			{
				for (float &w : weights)
					w = 1.0f;
				weight_sum = 4.0f;
			}

			uint32_t unorm_sum = 0;

			for (int i = 0; i < 3; i++)
			{
				uint32_t weight = uint32_t(weights[i] * 255.0f / weight_sum + 0.5f);
				weight = std::min<uint32_t>(weight, 255 - unorm_sum);
				unorm_sum += weight;
				samples[y][x].y |= weight << (8 * i);
			}

			// Error redistribution. Ensure that the sum in unorm8 space is 255.
			assert(unorm_sum <= 255);
			samples[y][x].y |= (255 - unorm_sum) << 24;
		}
	}

	for (int y = 0; y < PhaseLUTGridSize / 2; y++)
	{
		for (int x = 0; x < PhaseLUTGridSize / 2; x++)
		{
			compute_phase_lut_samples(2 * x, 2 * y, sample_points_nearest, num_sample_points, 0, results);
			samples_nearest[y][x].x = results[0].sample_id;
		}
	}

}

}
