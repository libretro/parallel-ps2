/* pgs_texture_region_page_rect and pgs_texture_level_page_rects
 * (pgs_util.c) against GSInterface::texture_page_rects_read_region and
 * update_texture_page_rects they replace (pgs_tex_pages_reference.hpp,
 * from git): random feedback regions (page sizes, strides, width biases,
 * safe pages around the box's), UV boxes, bases, and the dirty flag set
 * or not; random texture rects at one to seven levels with their bases,
 * strides and PSMs. What is marked read, and every level's rect, must
 * match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_tex_pages_reference.hpp"
#include "pgs_util.h"

static uint64_t s_rng = 0x9e3779b97f4a7c15ull ^ 0x9a6e;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	static const uint32_t psms[] = { 0x00, 0x01, 0x02, 0x0a, 0x13, 0x14, 0x1b, 0x24, 0x2c, 0x30, 0x31, 0x32, 0x3a };
	unsigned fails = 0;
	for (unsigned i = 0; i < n; i++)
	{
		static RefTexPages::Iface f;
		memset(&f, 0, sizeof(f));
		f.tracker.self = &f;
		f.registers.prim.bits = rnd64();
		const uint32_t c = f.registers.prim.desc.CTXT;
		f.ctx[c].tex0.bits = rnd64();
		f.ctx[c].tex0.desc.PSM = psms[rnd64() % 13];
		f.base = (uint32_t)(rnd64() % 16384);

		/* the region */
		pgs_potential_feedback &fb = f.render_pass.potential_feedback;
		f.render_pass.is_potential_feedback = true;
		f.state_tracker.tex.rect.levels = 1;
		fb.page_width_log2 = 6 + (uint32_t)(rnd64() % 2);
		fb.page_height_log2 = 5 + (uint32_t)(rnd64() % 3);
		fb.page_stride = 1 + (uint32_t)(rnd64() % 32);
		fb.width_bias = (uint32_t)(rnd64() % 2);
		fb.base_page = (uint32_t)rnd64();
		ivec4 uv = { 0, 0, (int32_t)(rnd64() % 2048), (int32_t)(rnd64() % 2048) };
		const uint32_t at = ((uint32_t)uv.z >> fb.page_width_log2) + ((uint32_t)uv.w >> fb.page_height_log2) * fb.page_stride;
		fb.max_safe_page = at + (uint32_t)(rnd64() % 5) - 2;
		f.dirty = (uint32_t)(rnd64() & 1);
		const int checked = f.dirty == 0;
		f.texture_page_rects_read_region(uv);
		pgs_page_rect r;
		memset(&r, 0, sizeof(r));
		const int marked = pgs_texture_region_page_rect(f.base, &uv, &fb, checked, &r);
		if ((marked != f.read_marked || (marked && memcmp(&r, &f.read, sizeof(r)))) && fails++ < 10)
			printf("FAIL %u: region\n", i);

		/* the levels */
		RefTexPages::TexRect &t = f.state_tracker.tex.rect;
		t.levels = 1 + (uint32_t)(rnd64() % 7);
		t.x = (uint32_t)(rnd64() % 1024);
		t.y = (uint32_t)(rnd64() % 1024);
		t.width = (uint32_t)(rnd64() % 1025);
		t.height = (uint32_t)(rnd64() % 1025);
		pgs_texture_level lv[7];
		for (unsigned l = 0; l < 7; l++)
		{
			lv[l].base = f.state_tracker.tex.levels[l].base = (uint32_t)(rnd64() % 16384);
			lv[l].stride = f.state_tracker.tex.levels[l].stride = (uint32_t)(rnd64() % 64);
		}
		f.update_texture_page_rects();
		pgs_page_rect out[7];
		memset(out, 0, sizeof(out));
		const uint32_t rect[4] = { t.x, t.y, t.width, t.height };
		pgs_texture_level_page_rects(rect, t.levels, lv, f.ctx[c].tex0.desc.PSM, out);
		if (memcmp(out, f.state_tracker.tex.page_rects, t.levels * sizeof(out[0])) && fails++ < 10)
			printf("FAIL %u: levels\n", i);
	}
	printf("%s: pgs_texture_region_page_rect and pgs_texture_level_page_rects, %u cases, %u differ\n",
	       fails ? "FAIL" : "PASS", n, fails);
	return fails != 0;
}
