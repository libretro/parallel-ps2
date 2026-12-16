/* pgs_compute_buffer_page_rect (pgs_util.c) against the
 * GSInterface::compute_fb_rect and compute_z_rect it replaces
 * (pgs_buffer_rect_reference.hpp, from git), on random FRAME and ZBUF
 * words (8 and 4 MiB of memory) and bounding boxes within one page, a few
 * pages and the whole buffer, over every page size; the page rect must
 * match field for field. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_buffer_rect_reference.hpp"
#include "pgs_util.h"

static uint64_t s_rng = 0x9e3779b97f4a7c15ull ^ 0xb0b;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0;
	for (unsigned i = 0; i < n; i++)
	{
		RefBufferRect::RenderPassState rp;
		RefBufferRect::RenderPassState::Instance &inst = rp.instances[0];
		const uint32_t vram_size = (rnd64() & 1) ? 4u << 20 : 8u << 20;
		rp.current_instance = 0;
		inst.frame.bits = rnd64();
		inst.zbuf.bits = rnd64();
		inst.fb_page_width_log2 = 6 + (uint32_t)(rnd64() % 2);
		inst.fb_page_height_log2 = 5 + (uint32_t)(rnd64() % 3);
		inst.z_page_width_log2 = 6 + (uint32_t)(rnd64() % 2);
		inst.z_page_height_log2 = 5 + (uint32_t)(rnd64() % 3);
		const uint32_t k = (uint32_t)(rnd64() % 3);
		const int32_t span = k == 0 ? 32 : k == 1 ? 256 : 2048;
		inst.bb.x = (int32_t)(rnd64() % 2048);
		inst.bb.y = (int32_t)(rnd64() % 2048);
		inst.bb.z = inst.bb.x + (int32_t)(rnd64() % (uint64_t)span);
		inst.bb.w = inst.bb.y + (int32_t)(rnd64() % (uint64_t)span);
		if (k == 0)
		{
			/* within one page of either buffer, often */
			inst.bb.x &= ~31;
			inst.bb.y &= ~31;
			inst.bb.z = inst.bb.x + (int32_t)(rnd64() % 32);
			inst.bb.w = inst.bb.y + (int32_t)(rnd64() % 32);
		}

		const pgs_page_rect a = RefBufferRect::compute_fb_rect(rp, vram_size);
		const pgs_page_rect b = pgs_compute_buffer_page_rect(inst.frame.desc.page(vram_size), &inst.bb,
			inst.fb_page_width_log2, inst.fb_page_height_log2, inst.frame.desc.FBW, inst.frame.desc.PSM,
			inst.frame.desc.PSM);
		const pgs_page_rect c = RefBufferRect::compute_z_rect(rp, vram_size);
		const pgs_page_rect d = pgs_compute_buffer_page_rect(inst.zbuf.desc.page(vram_size), &inst.bb,
			inst.z_page_width_log2, inst.z_page_height_log2, inst.frame.desc.FBW,
			inst.zbuf.desc.PSM | ParallelGS::ZBUFBits::PSM_MSB, inst.zbuf.desc.PSM);
		if ((memcmp(&a, &b, sizeof(a)) || memcmp(&c, &d, sizeof(c))) && fails++ < 10)
			printf("FAIL %u: frame %016llx zbuf %016llx bb %d,%d %d,%d\n", i, (unsigned long long)inst.frame.bits,
			       (unsigned long long)inst.zbuf.bits, inst.bb.x, inst.bb.y, inst.bb.z, inst.bb.w);
	}
	printf("%s: pgs_compute_buffer_page_rect, %u boxes, %u differ\n", fails ? "FAIL" : "PASS", n, fails);
	return fails != 0;
}
