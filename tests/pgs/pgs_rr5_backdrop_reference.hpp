/* SPDX-License-Identifier: LGPL-3.0+ */
/* Ridge Racer V's widened backdrop as GSInterface::drawing_kick_append
 * split it before pgs_rr5_backdrop.c (gs/gs_interface.cpp, cut from git),
 * the triangles it kicked recorded in order. tests/pgs/pgs_rr5_backdrop_equiv
 * holds the C to it. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "common.h"
#include "shaders/data_structures.h"

namespace RefRR5Backdrop
{
using namespace ParallelGS;
static float g_columns;
static int g_pal;
static float lrps2_rrv_backdrop_columns(void) { return g_columns; }
static int lrps2_rrv_backdrop_pal(void) { return g_pal; }

struct RR5BackdropVertex
{
	VertexPosition pos;
	VertexAttribute attr;
};



static RR5BackdropVertex rr5_backdrop_mix(const RR5BackdropVertex &a, const RR5BackdropVertex &b, float f)
{
	RR5BackdropVertex out = a;
	out.pos.pos.x = int(a.pos.pos.x + (b.pos.pos.x - a.pos.pos.x) * f + 0.5f);
	out.pos.pos.y = int(a.pos.pos.y + (b.pos.pos.y - a.pos.pos.y) * f + 0.5f);
	out.pos.z = uint32_t(double(a.pos.z) + (double(b.pos.z) - a.pos.z) * f);
	out.attr.q = a.attr.q + (b.attr.q - a.attr.q) * f;
	out.attr.st.x = a.attr.st.x + (b.attr.st.x - a.attr.st.x) * f;
	out.attr.st.y = a.attr.st.y + (b.attr.st.y - a.attr.st.y) * f;
	out.attr.rgba = 0;
	for (unsigned shift = 0; shift < 32; shift += 8)
	{
		float ac = (a.attr.rgba >> shift) & 255;
		float bc = (b.attr.rgba >> shift) & 255;
		out.attr.rgba |= uint32_t(ac + (bc - ac) * f + 0.5f) << shift;
	}
	return out;
}

struct Kicked { VertexPosition pos[3]; VertexAttribute attr[3]; };

static void split(const VertexPosition *pos, const VertexAttribute *attr, std::vector<Kicked> &out)
{
	auto emit = [&](const VertexPosition *vertices, const VertexAttribute *attributes) {
		Kicked k;
		memcpy(k.pos, vertices, sizeof(k.pos));
		memcpy(k.attr, attributes, sizeof(k.attr));
		out.push_back(k);
	};
	{
		const float columns = lrps2_rrv_backdrop_columns();
		const bool pal = lrps2_rrv_backdrop_pal();
		const unsigned span = pal ? 6 : (columns < 8.0f ? 7 : 8);
		const float scale = pal ? 1.0f : columns / 6.0f;
		const int boundaries[] = {-119, 2411, 4570, 6435, 8062, 9494, 10764, 11898, 12918};
		RR5BackdropVertex input[3];
		float min_phase = 100.0f, max_phase = -100.0f;
		for (unsigned i = 0; i < 3; i++)
		{
			input[i] = {pos[i], attr[i]};
			const float x = 5120.0f + (pos[i].pos.x - 5120.0f) * scale;
			unsigned column = 0;
			while (column + 1 < span && x >= boundaries[column + 1])
				column++;
			const float cell = column + (x - boundaries[column]) / (boundaries[column + 1] - boundaries[column]);
			const float phase = cell * columns / span;
			input[i].attr.st.y = phase * input[i].attr.q;
			input[i].pos.pos.x = -119 + int(10883 * (x - boundaries[0]) / (boundaries[span] - boundaries[0]) + 0.5f);
			min_phase = std::min(min_phase, phase);
			max_phase = std::max(max_phase, phase);
		}
		for (int tile = std::max(0, int(min_phase)); tile < columns && tile <= max_phase; tile++)
		{
			RR5BackdropVertex polygon[6], temp[6];
			unsigned length = 3;
			memcpy(polygon, input, sizeof(input));
			for (int side = 0; side < 2 && length; side++)
			{
				unsigned out_count = 0;
				for (unsigned i = 0; i < length; i++)
				{
					const RR5BackdropVertex &a = polygon[i], &b = polygon[(i + 1) % length];
					const float da = a.attr.st.y - (tile + side) * a.attr.q;
					const float db = b.attr.st.y - (tile + side) * b.attr.q;
					const bool inside_a = side ? da <= 0.0f : da >= 0.0f;
					const bool inside_b = side ? db <= 0.0f : db >= 0.0f;
					if (inside_a)
						temp[out_count++] = a;
					if (inside_a != inside_b)
						temp[out_count++] = rr5_backdrop_mix(a, b, da / (da - db));
				}
				length = out_count;
				memcpy(polygon, temp, length * sizeof(*polygon));
			}
			for (unsigned i = 0; i < length; i++)
				polygon[i].attr.st.y = 0.6f * (polygon[i].attr.st.y - tile * polygon[i].attr.q);
			for (unsigned i = 1; i + 1 < length; i++)
			{
				const VertexPosition vertices[] = {polygon[0].pos, polygon[i].pos, polygon[i + 1].pos};
				const int64_t ax = vertices[1].pos.x - vertices[0].pos.x;
				const int64_t ay = vertices[1].pos.y - vertices[0].pos.y;
				const int64_t bx = vertices[2].pos.x - vertices[0].pos.x;
				const int64_t by = vertices[2].pos.y - vertices[0].pos.y;
				if (ax * by == ay * bx)
					continue;
				const VertexAttribute attributes[] = {polygon[0].attr, polygon[i].attr, polygon[i + 1].attr};
				emit(vertices, attributes);
			}
		}
	}
}
}
