/* pgs_scanout_anti_blur and pgs_crtc_rects (pgs_scanout.c) against
 * GSRenderer::vsync's CRTC circuit code they replace
 * (pgs_crtc_reference.hpp, from git), on random PMODE, DISPFB and DISPLAY
 * words, often two circuits on one frame buffer one pixel, line or
 * field apart, with or without one difference that rules anti-blur out;
 * FIELD mode or not, interlaced or not, every clock divider,
 * modes the circuits span or not, aligned or not. The circuits enabled,
 * ALP, MMOD and SLBG, the anti-blur labels and both rectangles must
 * match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_crtc_reference.hpp"

using namespace RefCrtc;

static uint64_t s_rng = 0x629a292a367cd507ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }
template <typename T> static uint64_t bits_of(const T &reg) { uint64_t b; memcpy(&b, &reg, 8); return b; }
template <typename T> static void set_bits(T &reg, uint64_t b) { memcpy(&reg, &b, 8); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, blurred = 0;
	GSRenderer o;
	for (unsigned i = 0; i < n; i++)
	{
		PrivRegisterState priv;
		set_bits(priv.smode2, rnd64());
		set_bits(priv.pmode, rnd64());
		set_bits(priv.dispfb1, rnd64());
		set_bits(priv.display1, rnd64());
		if (rnd_n(2))
			priv.pmode.EN1 = priv.pmode.EN2 = 1;
		if (rnd_n(2))
		{
			/* circuit 2 on circuit 1's frame buffer, a pixel, line or field off */
			priv.dispfb2 = priv.dispfb1;
			priv.display2 = priv.display1;
			switch (rnd_n(4))
			{
			case 0: priv.display2.DX = priv.display1.DX + rnd_n(2 * (priv.display1.MAGH + 1) + 2) - 1; break;
			case 1: priv.display2.DY = priv.display1.DY + rnd_n(3) - 1; break;
			case 2: priv.dispfb2.DBY = priv.dispfb1.DBY + rnd_n(3) - 1; break;
			default: break;
			}
			/* and, a third of the time, one thing that rules anti-blur out */
			if (rnd_n(3) == 0)
			{
				switch (rnd_n(6))
				{
				case 0: priv.dispfb2.FBP = priv.dispfb1.FBP ^ (1 + rnd_n(511)); break;
				case 1: priv.dispfb2.PSM = priv.dispfb1.PSM ^ (1 + rnd_n(31)); break;
				case 2: priv.dispfb2.FBW = priv.dispfb1.FBW ^ (1 + rnd_n(63)); break;
				case 3: priv.dispfb2.DBX = priv.dispfb1.DBX ^ (1 + rnd_n(2047)); break;
				case 4: priv.display2.MAGH = priv.display1.MAGH ^ (1 + rnd_n(15)); break;
				default: priv.display2.MAGV = priv.display1.MAGV ^ (1 + rnd_n(3)); break;
				}
			}
			if (rnd_n(4) == 0)
				priv.pmode.MMOD = 1;
		}
		else
		{
			set_bits(priv.dispfb2, rnd64());
			set_bits(priv.display2, rnd64());
		}
		VSyncInfo info = {};
		info.overscan = rnd_n(2);
		info.crtc_offsets = rnd_n(2);
		const bool anti_blur = rnd_n(4) != 0, alternative = rnd_n(2), force_progressive = rnd_n(2);
		const bool interlaced = rnd_n(2);
		static const uint32_t dividers[] = { 1, 2, 4 };
		const uint32_t divider = dividers[rnd_n(3)], phase = rnd_n(2);
		const int sx = (int)rnd_n(400), sy = (int)rnd_n(60);
		/* modes the circuits span exactly, or not */
		const uint32_t mw = rnd_n(2) ? (priv.display1.DW + 1) / divider : 640;
		uint32_t mh = (priv.display1.DH + 1 + interlaced) >> interlaced;
		if (!interlaced)
			mh = (mh + 1) & ~1u;
		if (rnd_n(2))
			mh = 448;

		const Circuits ref = o.circuits(priv, info, anti_blur, alternative, phase, force_progressive, interlaced, divider,
		                                sx, sy, mw, mh);

		pgs_scanout_circuits c;
		pgs_scanout_anti_blur(bits_of(priv.pmode), bits_of(priv.dispfb1), bits_of(priv.dispfb2), bits_of(priv.display1),
		                      bits_of(priv.display2), anti_blur, alternative, o.vram_size, &c);
		std::vector<std::string> labels;
		if (c.anti_blur == PGS_ANTI_BLUR_LAYER0)
			labels.push_back("Anti-blur, force layer 0");
		else if (c.anti_blur == PGS_ANTI_BLUR_LAYER1)
			labels.push_back("Anti-blur, force layer 1");
		blurred += c.anti_blur != 0;

		const int enabled[2] = { c.en1, c.en2 };
		const uint64_t display[2] = { bits_of(priv.display1), bits_of(priv.display2) };
		uint32_t phase_offset[2] = {};
		for (unsigned k = 0; k < 2; k++)
			if (enabled[k])
				phase_offset[k] = GSRenderer::compute_circuit_rect(priv, phase, k ? priv.display2 : priv.display1,
				                                                   force_progressive, nullptr).phase_offset;
		pgs_crtc_rect rects[2];
		pgs_crtc_rects(enabled, display, phase_offset, divider, sx, sy, mw, mh, interlaced,
		               !info.overscan && !info.crtc_offsets, rects);

		if (ref.EN1 != (c.en1 != 0) || ref.EN2 != (c.en2 != 0) || ref.MMOD != c.mmod || ref.ALP != c.alp ||
		    ref.SLBG != c.slbg || ref.labels != labels || memcmp(ref.crtc_rects, rects, sizeof(rects)))
		{
			if (fails++ < 5)
				printf("FAIL %u: EN %d%d/%d%d rect0 %d %d %u %u / %d %d %u %u\n", i, ref.EN1, ref.EN2, c.en1, c.en2,
				       ref.crtc_rects[0].offset.x, ref.crtc_rects[0].offset.y, ref.crtc_rects[0].extent.width,
				       ref.crtc_rects[0].extent.height, rects[0].x, rects[0].y, rects[0].width, rects[0].height);
		}
	}
	printf("%s: pgs_crtc, %u vsyncs (%u anti-blurred), %u differ\n", fails ? "FAIL" : "PASS", n, blurred, fails);
	return fails ? 1 : 0;
}
