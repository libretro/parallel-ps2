/* pgs_scanout_sampling_rate, pgs_scanout_adapt_width and
 * pgs_scanout_raw_circuit (pgs_scanout.c) against GSRenderer::vsync's code
 * they replace (pgs_scanout_width_reference.hpp, from git), on random
 * circuits: one, both or neither with an image, of equal widths or not,
 * every magnification and clock divider, beyond native or not, CRTC
 * rectangles off either edge, raw circuit cases opaque or not and within
 * the mode or not. The sampling rate, rectangles, mode width and raw
 * circuit chosen must match bit for bit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_scanout_width_reference.hpp"
#include "pgs_scanout.h"

using namespace RefScanoutWidth;

static uint64_t s_rng = 0x9159015a3070dd17ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, adapted = 0, raws = 0;
	for (unsigned i = 0; i < n; i++)
	{
		PrivRegisterState priv;
		uint64_t b1 = rnd64(), b2 = rnd64();
		memcpy(&priv.display1, &b1, 8);
		memcpy(&priv.display2, &b2, 8);
		VSyncInfo info;
		info.adapt_to_internal_horizontal_resolution = rnd_n(4) != 0;
		static const uint32_t dividers[] = { 1, 2, 4 };
		const uint32_t divider = dividers[rnd_n(3)];
		const bool interlaced = rnd_n(2);
		const uint32_t hr = rnd_n(3) ? 0 : 1 + rnd_n(2), sx = hr ? rnd_n(3) : rnd_n(2);
		static const uint32_t widths[] = { 256, 320, 512, 640, 704, 1280 };
		Image img1, img2;
		img1.w = widths[rnd_n(6)] << sx;
		img1.h = 224 + rnd_n(300);
		img2.w = rnd_n(2) ? img1.w : widths[rnd_n(6)] << sx;
		img2.h = rnd_n(2) ? img1.h : 224 + rnd_n(300);
		const Image *c1 = rnd_n(4) ? &img1 : nullptr, *c2 = rnd_n(3) ? &img2 : nullptr;
		VkRect2D rects[2];
		for (unsigned k = 0; k < 2; k++)
		{
			rects[k].offset.x = (int32_t)rnd_n(1400) - 700;
			rects[k].offset.y = (int32_t)rnd_n(100) - 50;
			rects[k].extent.width = rnd_n(1500);
			rects[k].extent.height = rnd_n(600);
		}
		const uint32_t mode_width = rnd_n(2) ? 640 : rnd_n(2000);
		const uint32_t mmod = rnd_n(2), alp = rnd_n(2) ? 0xff : rnd_n(256), slbg = rnd_n(2);
		const uint32_t emw = (rnd_n(2) ? 640u : rnd_n(1500)) << sx, emh = rnd_n(2) ? 448u : rnd_n(600);

		const Out ref = run(priv, info, c1, c2, divider, interlaced, hr, sx, mode_width, rects, mmod, alp, slbg, emw, emh);

		float mhz = pgs_scanout_sampling_rate(divider, interlaced);
		uint32_t mw = mode_width;
		pgs_crtc_rect nr[2];
		memcpy(nr, rects, sizeof(nr));
		if (info.adapt_to_internal_horizontal_resolution)
		{
			const uint32_t w[2] = { c1 ? c1->w >> (hr ? sx : 0) : 0, c2 ? c2->w >> (hr ? sx : 0) : 0 };
			const uint32_t magh[2] = { priv.display1.MAGH + 1u, priv.display2.MAGH + 1u };
			pgs_scanout_adapt_width(w, magh, divider, &mhz, nr, &mw);
		}
		const uint32_t fw[2] = { c1 ? c1->w : 0, c2 ? c2->w : 0 }, fh[2] = { c1 ? c1->h : 0, c2 ? c2->h : 0 };
		const int raw = pgs_scanout_raw_circuit(fw, fh, mmod, alp, slbg, emw, emh);

		adapted += ref.mode_width != mode_width;
		raws += ref.raw != 0;
		if (memcmp(&ref.sampling_rate_mhz, &mhz, sizeof(mhz)) || ref.mode_width != mw ||
		    memcmp(ref.crtc_rects, nr, sizeof(nr)) || ref.raw != raw)
		{
			if (fails++ < 5)
				printf("FAIL %u: mhz %a/%a mode %u/%u raw %d/%d x %d/%d w %u/%u\n", i, ref.sampling_rate_mhz, mhz,
				       ref.mode_width, mw, ref.raw, raw, ref.crtc_rects[0].offset.x, nr[0].x,
				       ref.crtc_rects[0].extent.width, nr[0].width);
		}
	}
	printf("%s: pgs_scanout_width, %u vsyncs (%u widths adapted, %u raw circuits), %u differ\n",
	       fails ? "FAIL" : "PASS", n, adapted, raws, fails);
	return fails ? 1 : 0;
}
