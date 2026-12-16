// PGSHandover.c against the GSRendererPGS::VSync code it replaces
// (reference.hpp): the scanout options for every Deinterlacing and
// High-Res Scanout value, Ridge Racer V's widened display over random
// register contents, the sync slots for every mask shape and the
// aspect ratio, bit for bit; and the super-sampling option's samples and
// grid for every setting.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reference.hpp"
#include "PGSHandover.h"

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint32_t next()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (uint32_t)(rng >> 16);
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

int main(int argc, char **argv)
{
	int iters = argc > 1 ? atoi(argv[1]) : 200000;
	static_assert(sizeof(ref::DISPLAYBits) == 8, "DISPLAY is a 64-bit register");

	for (uint32_t field = 0; field < 4; field++)
		for (int mode = 0; mode < GS_INTERLACE_COUNT; mode++)
			for (uint32_t hr = 0; hr < 8; hr++)
			{
				ref::Config cfg = {};
				cfg.InterlaceMode = GSInterlaceMode(mode);
				cfg.PGSHighResScanout = hr;
				ref::VSyncInfo info = {};
				ref::options(cfg, field, info);
				pgs_scanout_options o;
				memset(&o, 0xa5, sizeof(o));
				pgs_handover_scanout_options(field, mode, hr, &o);
				CHECK(info.phase == o.phase && info.skip_deinterlace == (o.skip_deinterlace != 0) &&
				          uint32_t(info.deinterlace) == o.deinterlace &&
				          info.high_resolution_scanout == o.high_resolution &&
				          info.high_res_scanout_filtered == (o.high_res_filtered != 0) &&
				          info.high_res_scanout_full_field == (o.high_res_full_field != 0) &&
				          (o.skip_deinterlace == 0 || o.skip_deinterlace == 1) &&
				          (o.high_res_filtered == 0 || o.high_res_filtered == 1) &&
				          (o.high_res_full_field == 0 || o.high_res_full_field == 1),
				      "options field %u mode %d hr %u", field, mode, hr);
			}

	for (unsigned setting = 0; setting < 256; setting++)
	{
		const ref::ParsedSuperSampling want = ref::parse_super_sampling_options(ref::u8(setting));
		int ordered = -1;
		const uint32_t got = pgs_handover_super_sampling(setting, &ordered);
		CHECK(uint32_t(want.super_sampling) == got && want.ordered == (ordered != 0) && (ordered == 0 || ordered == 1),
		      "super sampling %u", setting);
	}

	static const unsigned widths[] = { 720, 800, 854, 960, 1280, 2047, 2048, 4095 };
	for (int i = 0; i < iters; i++)
	{
		ref::Config cfg = {};
		cfg.RR5DisplayWidth = (i & 1) ? widths[next() % 8] : 720 + next() % 4000;
		ref::Scanout s;
		uint64_t d1 = (uint64_t)next() << 32 | next(), d2 = (uint64_t)next() << 32 | next();
		memcpy(&s.display1, &d1, 8);
		memcpy(&s.display2, &d2, 8);
		ref::display(cfg, s);
		pgs_handover_rr5_display(cfg.RR5DisplayWidth, &d1, &d2);
		CHECK(!memcmp(&s.display1, &d1, 8) && !memcmp(&s.display2, &d2, 8), "display width %u", cfg.RR5DisplayWidth);

		uint32_t mask;
		switch (i % 4)
		{
		case 0: mask = 0; break;
		case 1: mask = (next() % 33) == 32 ? 0xffffffffu : (1u << (next() % 32)) - 1u; break;
		case 2: mask = 1u << (next() % 32); break;
		default: mask = next(); break;
		}
		uint32_t index = (i & 8) ? next() : next() % 40, index2 = index;
		uint32_t slots = ref::slots(mask, index);
		uint32_t slots2 = pgs_handover_sync_slots(mask, &index2);
		CHECK(slots == slots2 && index == index2, "slots mask %08x", mask);

		ref::VSync v;
		v.internal_width = 1 + next() % 8192;
		v.mode_width = 1 + next() % 4096;
		v.internal_height = 1 + next() % 8192;
		v.mode_height = 1 + next() % 2048;
		int ws = int(next() % 8) - 1;
		float a = ref::aspect(ws, v);
		float b = pgs_handover_aspect(ws, v.internal_width, v.mode_width, v.internal_height, v.mode_height);
		CHECK(!memcmp(&a, &b, sizeof(a)), "aspect ws %d %u/%u %u/%u: %.9g vs %.9g", ws, v.internal_width, v.mode_width,
		      v.internal_height, v.mode_height, a, b);
	}
	printf("pgshandover: %s (%d)\n", fails ? "FAIL" : "ok", fails);
	return fails != 0;
}
