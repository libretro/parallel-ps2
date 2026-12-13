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
 rr5_field_ui_axis ui = {{0, 0}, {0, 0}}, next = {{0, 0}, {0, 0}};
 unsigned phase, y, height, checked = 0;
 assert(rr5_render_field_ui_axis(72, 144, 2304, 2464, 256, &ui));
 assert(ui.p[0] == rr5_render_scale(72, 480, 224));
 assert(ui.p[1] == rr5_render_scale(144, 480, 224));
 assert(ui.uv[0] == 2304 && ui.uv[1] == 2432);
 assert(!rr5_render_field_ui_axis(-8, 144, 2304, 2464, 256, &ui));
 assert(!rr5_render_field_ui_axis(72, 144, 2304, 2464, 128, &ui));
 assert(!rr5_render_field_ui_axis(72, 144, 2305, 2465, 256, &ui));
 for (phase = 0; phase <= 8; phase += 8)
  for (y = 0; y < 224; y++)
   for (height = 1; y + height + 1 < 224; height++)
   {
    int y0 = (int)y * 16 + (int)phase;
    int y1 = y0 + (int)height * 16;
    unsigned span, pixel;
    assert(rr5_render_field_ui_axis(y0, y1, 512, 512 + height * 32 + 16, 1024, &ui));
    assert(rr5_render_field_ui_axis(y1, y1 + 16, 512, 560, 1024, &next));
    assert(ui.p[1] == next.p[0]);
    assert(ui.uv[1] == 512 + height * 32);
    span = (unsigned)(ui.p[1] - ui.p[0]);
    for (pixel = 0; pixel < span; pixel++)
    {
     unsigned texel = sample(ui.uv[0], ui.uv[1], pixel, span);
     assert(texel >= 32 && texel < 32 + height * 2);
     checked++;
    }
   }
 printf("Progressive UI: %u subpixel samples within cells; shared tile edges preserved\n", checked);
}
static void check_centred_cells(void)
{
	rr5_field_ui_axis axis;
	unsigned edges[2], phase, start, rows, tested = 0;
	assert(rr5_render_field_ui_axis(3144, 3272, 14856, 15112, 1024, &axis));
	assert(axis.uv[0] == 14848 && axis.uv[1] == 15104);
	assert(rr5_render_field_ui_axis(3368, 3496, 4360, 4616, 512, &axis));
	assert(axis.uv[0] == 4352 && axis.uv[1] == 4608);
	assert(rr5_render_ui_texel_edges(4616, 4864, 512, edges));
	assert(edges[0] == 4608 && edges[1] == 4864);
	assert(rr5_render_ui_texel_edges(8, 264, 512, edges));
	assert(edges[0] == 0 && edges[1] == 256);
	assert(!rr5_render_ui_texel_edges(1, 256, 512, edges));
	assert(!rr5_render_ui_texel_edges(256, 8, 512, edges));
	assert(!rr5_render_ui_texel_edges(8, 264, 8, edges));
	assert(!rr5_render_field_ui_axis(72, 144, 2312, 2456, 256, &axis));
	for (phase = 0; phase <= 8; phase += 8)
		for (start = 0; start < 224; start++)
			for (rows = 1; start + rows < 224; rows++)
			{
				unsigned cell;
				int y0 = (int)start * 16 + (int)phase, y1 = y0 + (int)rows * 16;
				for (cell = 0; cell <= 8; cell += 8)
				{
					unsigned first = 32 * 16 + cell;
					unsigned end = first + rows * 32;
					unsigned row;
					assert(rr5_render_field_ui_axis(y0, y1, first, end, 1024, &axis));
					for (row = 0; row < rows * 2; row++)
					{
						assert(sample(axis.uv[0], axis.uv[1],
                            (unsigned)(((uint64_t)row * (unsigned)(axis.p[1] - axis.p[0]) + rows * 2 - 1) / (rows * 2)),
                            (unsigned)(axis.p[1] - axis.p[0])) == 32 + row);
						tested++;
					}
				}
			}
	printf("Centred/edge atlas cells: %u complete source rows, no neighboring cell sampled\n", tested);
}
static void check_linear_frame_copy(void)
{
	uint64_t texture = (((uint64_t)6 << 32) | 0x28028000u);
	int x, y;
	for (x = -16; x <= 16; x += 16)
		for (y = -16; y <= 16; y += 16)
			assert(rr5_render_linear_frame_copy(texture, 0x40, 5, 0xa0046, 0x56,
				x, y, x + 10240, y + 3584, 0, 0, 1, 0.625f, 0.875f, 1));
	assert(!rr5_render_linear_frame_copy(texture, 0, 5, 0xa0046, 0x56,
		0, 0, 10240, 3584, 0, 0, 1, 0.625f, 0.875f, 1));
	assert(!rr5_render_linear_frame_copy(texture, (((uint64_t)1 << 32) | 0x40u), 5, 0xa0046, 0x56,
		0, 0, 10240, 3584, 0, 0, 1, 0.625f, 0.875f, 1));
	assert(!rr5_render_linear_frame_copy(texture, 0x40, 5, 0xa0046, 0x156,
		0, 0, 10240, 3584, 0, 0, 1, 0.625f, 0.875f, 1));
	assert(!rr5_render_linear_frame_copy(texture, 0x40, 5, 0xa0046, 0x56,
		0, 0, 10000, 3584, 0, 0, 1, 0.625f, 0.875f, 1));
	assert(!rr5_render_linear_frame_copy(texture, 0x40, 5, 0xa0046, 0x56,
		0, 0, 10240, 3584, 0, 0, 1, 0.5f, 0.875f, 1));
	assert(!rr5_render_linear_frame_copy(texture, 0x40, 5, 0xa0046, 0x56,
		0, 0, 10240, 3584, 0, 0, 1, 0.625f, 0.875f, 2));
}
int main(void)
{
	unsigned ratio, phase, width, n, checked = 0;
	const uint64_t button = ((uint64_t)0x20068446u << 32) | 0x21413380u;
 {
  unsigned i;
  for (i = 0; i < 224; i++)
  {
   int x = (i & 1u) ? 10240 : 0, y = (222 - (int)(i / 2) * 2) * 16;
   assert(rr5_render_field_line_vertex(i, x, y, 0x20408700u));
   assert(!rr5_render_field_line_vertex(i, x + 1, y, 0x20408700u));
   assert(!rr5_render_field_line_vertex(i, x, y + 1, 0x20408700u));
   assert(!rr5_render_field_line_vertex(i, x, y, 0x21408700u));
  }
  assert(!rr5_render_field_line_vertex(224, 0, -32, 0x20408700u));
  assert(rr5_render_field_line_alpha(0x44));
  assert(rr5_render_field_line_alpha(((uint64_t)128 << 32) | 0x44u));
  assert(!rr5_render_field_line_alpha(0x45));
  for (i = 0; i < 223; i++)
  {
   int x0 = (i & 1u) ? 10240 : 0, y0 = (222 - (int)(i / 2) * 2) * 16;
   int x1 = ((i + 1) & 1u) ? 10240 : 0, y1 = (222 - (int)((i + 1) / 2) * 2) * 16;
   assert(rr5_render_field_line_segment(x0, y0, x1, y1, 0x20408700u));
   assert(rr5_render_field_line_segment(x1, y1, x0, y0, 0x20408700u));
   assert(!rr5_render_field_line_segment(x0, y0 + 1, x1, y1, 0x20408700u));
  }

 }
 {
  const uint64_t panel = ((uint64_t)5 << 32) | 0xe5419a80u;
  const uint64_t font = ((uint64_t)6 << 32) | 0x65421a80u;
  unsigned aspect;
  static const float scale[4] = {0.75f, 5.0f / 6.0f, 4.0f / 7.0f, 0.375f};
  assert(rr5_render_qualify_piece(panel, 0x356, 1268, 2744, 5876, 3576, 0, 0, 6128, 1664));
  assert(rr5_render_qualify_piece(font, 0x356, 2060, 3008, 2300, 3168, 328, 5128, 624, 5448));
  assert(!rr5_render_qualify_piece(font, 0x356, 1164, 3240, 1404, 3400, 648, 5128, 944, 5448));
  assert(!rr5_render_qualify_piece(panel, 0x356, 1268, 2744, 5876, 3576, 0, 0, 6128, 1680));
  assert(rr5_render_qualify_shift(6144, 6144, 1.0f) == 0);
  assert(rr5_render_qualify_shift(6144, 6144, 0.75f) == 0);
  assert(rr5_render_qualify_shift(6144, 4608, 0.75f) == 1280);
  assert(rr5_render_qualify_panel_offset(6144) == 8);
  assert(rr5_render_qualify_panel_offset(320) == 0);
  assert(rr5_render_scale(3576 + rr5_render_qualify_panel_offset(6144), 480, 224) == 480 * 16);
  for (aspect = 0; aspect < 4; aspect++)
  {
   int centred = rr5_render_foreground_x(0, scale[aspect]);
   int left = centred - rr5_render_qualify_shift(6144, (int)(6144 * scale[aspect]), scale[aspect]);
   assert(left >= -1 && left <= 1);
  }
 }
	check_progressive_rows();
	check_centred_cells();
	check_linear_frame_copy();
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
