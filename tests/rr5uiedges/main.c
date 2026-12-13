/* SPDX-License-Identifier: GPL-3.0+ */
#include "../../patch_manager/ridge_racer_v/render.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>
static unsigned sample(unsigned u0, unsigned u1, unsigned delta, unsigned span)
{
	return (unsigned)(((uint64_t)u0 * span + (uint64_t)delta * (u1 - u0)) / (span * 16u));
}
static void check_progressive_rows(void)
{
	rr5_field_ui_axis ui;
	unsigned phase, y, height, endphase, checked = 0;
	assert(rr5_render_field_ui_axis(72, 144, 2304, 2464, 256, &ui));
	assert(ui.p[0] == 160 && ui.p[1] == 288);
	assert(ui.uv[0] == 2304 && ui.uv[1] == 2432);
	assert(!rr5_render_field_ui_axis(73, 144, 2304, 2462, 256, &ui));
	assert(!rr5_render_field_ui_axis(72, 145, 2304, 2466, 256, &ui));
	assert(!rr5_render_field_ui_axis(144, 72, 2304, 2464, 256, &ui));
	assert(!rr5_render_field_ui_axis(-8, 144, 2304, 2624, 256, &ui));
	assert(!rr5_render_field_ui_axis(72, 144, 2305, 2465, 256, &ui));
	assert(!rr5_render_field_ui_axis(72, 144, 2304, 2464, 128, &ui));
	assert(!rr5_render_field_ui_axis(72, 144, 2304, 2448, 256, &ui));
	assert(!rr5_render_field_ui_axis(72, 144, 2304, 2464, 0, &ui));
	for (phase = 0; phase <= 8; phase += 8)
		for (endphase = 0; endphase <= 8; endphase += 8)
			for (y = 0; y < 224; y++)
				for (height = 1; y + height < 224; height++)
				{
					int y0 = (int)y * 16 + (int)phase;
					int y1 = (int)(y + height) * 16 + (int)endphase;
					unsigned first = (unsigned)(y0 + 15) / 16;
					unsigned last = (unsigned)(y1 + 15) / 16;
					unsigned v0 = 32 * 16, v1 = v0 + 2 * (unsigned)(y1 - y0) + 16;
					unsigned row;
					if (first == last)
					{
						assert(!rr5_render_field_ui_axis(y0, y1, v0, v1, 1024, &ui));
						continue;
					}
					assert(rr5_render_field_ui_axis(y0, y1, v0, v1, 1024, &ui));
					assert(!(ui.p[0] & 15) && !(ui.p[1] & 15));
					assert(ui.uv[0] == v0 && ui.uv[1] == v0 + (last - first) * 32);
					assert((unsigned)(ui.p[1] - ui.p[0]) == ui.uv[1] - ui.uv[0]);
					/* Each complete source row maps to exactly one progressive pixel;
						* no duplicate field rows or neighboring-cell texels appear. */
					for (row = 0; row < (last - first) * 2; row++)
					{
						unsigned actual = sample(ui.uv[0], ui.uv[1], row * 16,
							(unsigned)(ui.p[1] - ui.p[0]));
						assert(actual == v0 / 16 + row);
						checked++;
					}
				}
	printf("Progressive UI: %u glyph rows sampled once on an integer grid\n", checked);
}
int main(void)
{
	unsigned ratio, phase, width, n, checked = 0;
	const uint64_t button = ((uint64_t)0x20068446u << 32) | 0x21413380u;
	check_progressive_rows();
	{
		rr5_button_shape shape;
		unsigned mask, row;
		int xy[4], mirror[4];
		unsigned uv[2];
		for (mask = 0; mask < 2; mask++)
		{
			unsigned u0 = (128u + 64u * mask) * 16u;
			assert(rr5_render_button_shape(8432, 1016, 9456, 1528, u0, u0 + 1040, &shape));
			assert(4 * shape.ry + 2 <= 1024);
			assert(shape.u == u0 + 512 && shape.v == 112 * 16);
			rr5_render_button_piece(&shape, 0, xy, uv);
			assert(xy[0] == 8432 && xy[1] == 1016 && xy[2] == 9456 && xy[3] == 1528);
			assert(uv[0] == u0 && uv[1] == 80 * 16);
			for (row = 0; row < 2 * shape.ry; row++)
			{
				double y = ((double)row + 0.5 - shape.ry) / shape.ry;
				double expected = shape.rx * sqrt(1.0 - y * y);
				rr5_render_button_band(&shape, row, xy);
				rr5_render_button_band(&shape, 2 * shape.ry - 1 - row, mirror);
				assert(fabs((xy[2] - xy[0]) * 0.5 - expected) <= 0.500001);
				assert(xy[0] + xy[2] == 2 * shape.cx && xy[3] == xy[1] + 1);
				assert(xy[0] == mirror[0] && xy[2] == mirror[2]);
				assert(xy[1] + mirror[3] == 2 * shape.cy);
				rr5_render_button_piece(&shape, row + 1, mirror, uv);
				assert(mirror[0] == xy[0] && mirror[1] == xy[1] && mirror[2] == xy[2] && mirror[3] == xy[3]);
				assert(uv[0] == shape.u && uv[1] == shape.v);
			}
		}
		assert(!rr5_render_button_shape(0, 0, 1000, 512, 2048, 3088, &shape));
		assert(!rr5_render_button_shape(0, 512, 1024, 0, 2048, 3088, &shape));
	}
	assert(rr5_render_button_mask(button, 0, 0x356, 0x3140d, 0x44, 2048, 1280, 3088, 2320));
	assert(rr5_render_button_mask(button, 0, 0x356, 0x3140d, 0x44, 3072, 1280, 4096, 2304));
	assert(rr5_render_button_mask(button, 0, 0x356, 0x3140d, 0x44, 3088, 2320, 2048, 1280));
	assert(!rr5_render_button_mask(button, 0, 0x356, 0x3140d, 0x44, 2048, 1024, 3984, 1296));
	assert(!rr5_render_button_mask(button, 0x40, 0x356, 0x3140d, 0x44, 2048, 1280, 3088, 2320));
	assert(!rr5_render_button_mask(button ^ 64u, 0, 0x356, 0x3140d, 0x44, 2048, 1280, 3088, 2320));
	assert(!rr5_render_button_mask(button ^ ((uint64_t)8 << 37), 0, 0x356, 0x3140d, 0x44, 2048, 1280, 3088, 2320));
	assert(!rr5_render_button_mask(button, 0, 0x35c, 0x3140d, 0x44, 2048, 1280, 3088, 2320));
	assert(!rr5_render_button_mask(button, 0, 0x356, 0x3001d, 0x44, 2048, 1280, 3088, 2320));
	assert(!rr5_render_button_mask(button, 0, 0x356, 0x3140d, 0x64, 2048, 1280, 3088, 2320));
	for (ratio = 1; ratio <= 2; ratio++)
		for (phase = 0; phase <= (ratio == 2 ? 8u : 0u); phase += 8)
			for (width = 1; width <= 512; width++)
			{
				unsigned span = width * 16, u0 = 32 * 16;
				unsigned u1 = u0 + span * ratio + 16;
				unsigned end = rr5_render_sprite_uv_end((int)phase, (int)(phase + span), u0, u1, ratio);
				assert(end == u1 - 16);
				/* Independent nearest-sample oracle on the native GS grid. */
				for (n = 0; n < width; n++)
				{
					unsigned delta = n * 16 + (phase ? 16 - phase : 0);
					assert(sample(u0, u1, delta, span) == sample(u0, end, delta, span));
					checked++;
				}
				/* Every possible enlarged subpixel stays out of the next cell. */
				for (n = 0; n < span; n++)
					assert(sample(u0, end, n, span) < u0 / 16 + width * ratio);
			}
	assert(rr5_render_sprite_uv_end(0, 1024, 0, 1040, 1) == 1024);
	assert(rr5_render_sprite_uv_end(8, 520, 1280, 2320, 2) == 2304);
	assert(rr5_render_sprite_uv_end(1, 1025, 0, 1040, 1) == 1040);
	assert(rr5_render_sprite_uv_end(4, 516, 0, 1040, 2) == 1040);
	assert(rr5_render_sprite_uv_end(0, 1024, 8, 1048, 1) == 1048);
	assert(rr5_render_sprite_uv_end(0, 1024, 0, 1024, 1) == 1024);
	assert(rr5_render_sprite_uv_end(1024, 0, 0, 1040, 1) == 1040);
	assert(rr5_render_sprite_uv_end(0, 1024, 1040, 0, 1) == 0);
	assert(rr5_render_sprite_uv_end(0, 1023, 0, 1039, 1) == 1039);
	printf("RR5 UI endpoints: %u native nearest samples unchanged; enlarged edges stay inside atlas cells\n", checked);
	return 0;
}
