/* pgs_scanout_viewport and pgs_extwrite_setup (pgs_scanout.c) against
 * GSRenderer::vsync's code they replace (pgs_scanout_merge_reference.hpp,
 * from git): circuit rectangles empty or not, off either edge, at every
 * scanout scale, field-aware in either phase; and random EXTBUF and
 * EXTDATA words against scanouts of every size and clock divider. The
 * viewports and the push constants must match bit for bit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_scanout_merge_reference.hpp"
#include "pgs_scanout.h"

using namespace RefScanoutMerge;

static uint64_t s_rng = 0x152fecd8f70e5939ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, drawn = 0;
	for (unsigned i = 0; i < n; i++)
	{
		VkRect2D rects[2];
		rects[1].offset.x = (int32_t)rnd_n(2000) - 1000;
		rects[1].offset.y = (int32_t)rnd_n(400) - 200;
		rects[1].extent.width = rnd_n(4) ? rnd_n(1500) : 0;
		rects[1].extent.height = rnd_n(4) ? rnd_n(600) : 0;
		rects[0] = rects[1];
		const uint32_t hr = rnd_n(2), sx = rnd_n(4), sy = 1 + rnd_n(3);
		const bool field_aware = rnd_n(2);
		VSyncInfo info;
		info.phase = rnd_n(2);
		VkViewport ref = {}, got = {};
		const bool r = viewport(rects, hr, sx, sy, field_aware, info, ref);
		got.maxDepth = 1.0f;
		const int g = pgs_scanout_viewport(reinterpret_cast<const pgs_crtc_rect *>(&rects[1]), hr, sx, sy,
		                                   field_aware && !info.phase, &got.x);
		drawn += r;
		bool bad = r != (g != 0) || (r && memcmp(&ref, &got, sizeof(ref)));

		PrivRegisterState priv;
		const uint64_t eb = rnd64(), ed = rnd64();
		memcpy(&priv.extbuf, &eb, 8);
		memcpy(&priv.extdata, &ed, 8);
		static const uint32_t dividers[] = { 1, 2, 4 };
		const uint32_t sw = 1 + rnd_n(1500), sh = 1 + rnd_n(1100), div = dividers[rnd_n(3)];
		const Push p = extwrite(priv, sw, sh, div);
		pgs_extwrite_push q;
		pgs_extwrite_setup(eb, ed, sw, sh, div, &q);
		if (memcmp(&p, &q, sizeof(q)))
			bad = true;

		if (bad && fails++ < 5)
			printf("FAIL %u: viewport %d/%d res %u %u / %u %u\n", i, r, g, p.resolution[0], p.resolution[1],
			       q.resolution[0], q.resolution[1]);
	}
	printf("%s: pgs_scanout_merge, %u vsyncs (%u viewports), %u differ\n", fails ? "FAIL" : "PASS", n, drawn, fails);
	return fails ? 1 : 0;
}
