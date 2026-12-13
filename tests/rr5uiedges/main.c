/* SPDX-License-Identifier: GPL-3.0+ */
#include "../../patch_manager/ridge_racer_v/render.h"
#include <assert.h>
#include <stdio.h>
static unsigned sample(unsigned u0, unsigned u1, unsigned delta, unsigned span)
{
	return (unsigned)(((uint64_t)u0 * span + (uint64_t)delta * (u1 - u0)) / (span * 16u));
}
int main(void)
{
	unsigned ratio, phase, width, n, checked = 0;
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
