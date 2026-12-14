/* pgs_forwarded_palette_lines (pgs_util.c) against the forwarded-palette
 * line test it replaces (pgs_palette_lines_reference.hpp): whether two
 * lines put a palette's sixteen entries on pixels 0 to 7 of rows 0 and 1
 * from one row of a 32-bit texture, and where.
 *
 * Each case starts as a pair that passes -- rows 0 and 1 from x = 0 to
 * past the seventh pixel, a scissor around them, one V, U spans that
 * step forward, backward and not at all, a texture of any size and wrap
 * mode with regions around the texels -- and then, most of the time, one
 * thing is pulled out of shape: a vertex, the scissor, a V, the format,
 * a U far enough to step below the texture or past 256 columns, a
 * region that leaves a texel out, every entry texel 0. The answer and,
 * when it is yes, the row, first column, width and the sixteen offsets
 * must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_palette_lines_reference.hpp"
#include "pgs_util.h"

using namespace pgs_palette_lines_reference;

static uint64_t s_rng = 0x2F0A5B9C3D1E7F61ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static uint64_t bits_of(const void *reg)
{
	uint64_t b;
	memcpy(&b, reg, sizeof(b));
	return b;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 300000;
	unsigned i, fails = 0, yes = 0;

	for (i = 0; i < n; i++)
	{
		VertexPosition pos[6];
		VertexAttribute attr[6];
		TextureSource source;
		ivec2 lo = { 0, 0 }, hi = { 7, 1 };
		ForwardedPalette f_old;
		pgs_forwarded_palette f_new;
		uint64_t tex0_bits = ((uint64_t)rnd() << 32) | rnd(), clamp_bits = ((uint64_t)rnd() << 32) | rnd();
		const uint32_t v = rnd_n(4) ? rnd_n(64 * 16) : rnd() & 0xffff;
		const uint32_t u_start = rnd_n(4) ? rnd_n(256 * 16) : rnd() & 0xffff;
		bool r_old;
		int r_new;
		unsigned k;

		memset(pos, 0, sizeof(pos));
		memset(attr, 0, sizeof(attr));
		memset(&f_old, 0, sizeof(f_old));
		memset(&f_new, 0, sizeof(f_new));

		/* (as recorded: [1] then [0] the first line, [4] then [3] the second) */
		pos[1].pos.x = 0; pos[1].pos.y = 0;
		pos[0].pos.x = 7 * 16 + 1 + (int32_t)rnd_n(rnd_n(2) ? 16 : 300); pos[0].pos.y = 0;
		pos[4].pos.x = 0; pos[4].pos.y = 16;
		pos[3].pos.x = rnd_n(2) ? pos[0].pos.x : 7 * 16 + 1 + (int32_t)rnd_n(40); pos[3].pos.y = 16;
		for (k = 0; k < 6; k++)
			attr[k].uv.y = (uint16_t)v;
		{
			/* U over a line: forward, backward or flat, a texel or so a pixel */
			const int32_t rate = rnd_n(3) ? 16 : (int32_t)rnd_n(64) - 32;
			const int32_t u_end = (int32_t)u_start + rate * (pos[0].pos.x >> 4);
			attr[1].uv.x = (uint16_t)u_start;
			attr[0].uv.x = (uint16_t)u_end;
			attr[4].uv.x = (uint16_t)(u_start + (rnd_n(2) ? 0 : 8 * 16));
			attr[3].uv.x = (uint16_t)(attr[4].uv.x + rate * (pos[3].pos.x >> 4));
		}
		if (rnd_n(2))
		{
			hi.x = 7 + (int32_t)rnd_n(3);
			hi.y = 1 + (int32_t)rnd_n(2);
		}

		/* a 32-bit texture, any size and wrap mode, regions about the texels */
		tex0_bits = (tex0_bits & ~((uint64_t)0x3f << 20)) | (uint64_t)PSMCT32 << 20;
		tex0_bits = (tex0_bits & ~((uint64_t)0xff << 26)) | (uint64_t)(rnd_n(8) ? 8 + rnd_n(3) : rnd_n(16)) << 26
		            | (uint64_t)(rnd_n(8) ? 6 + rnd_n(5) : rnd_n(16)) << 30;
		if (rnd_n(2))
		{
			const uint64_t minu = (u_start >> 4) > 8 ? (u_start >> 4) - rnd_n(8) : 0;
			const uint64_t maxu = (u_start >> 4) + 16 + rnd_n(32);
			const uint64_t minv = (v >> 4) > 2 ? (v >> 4) - rnd_n(3) : 0;
			const uint64_t maxv = (v >> 4) + rnd_n(3);
			clamp_bits = (clamp_bits & ~(((uint64_t)1 << 44) - 1)) | (uint64_t)rnd_n(4) | (uint64_t)rnd_n(4) << 2
			             | (minu & 1023) << 4 | (maxu & 1023) << 14 | (minv & 1023) << 24 | (maxv & 1023) << 34;
		}
		memcpy(&source.tex0, &tex0_bits, sizeof(tex0_bits));
		memcpy(&source.clamp, &clamp_bits, sizeof(clamp_bits));

		/* one thing pulled out of shape */
		switch (rnd_n(16))
		{
		case 0: pos[rnd_n(6)].pos.x += (int32_t)rnd_n(5) - 2; break;
		case 1: pos[rnd_n(6)].pos.y += (int32_t)rnd_n(5) - 2; break;
		case 2: pos[0].pos.x = 7 * 16 - (int32_t)rnd_n(3); break;
		case 3: lo.x = (int32_t)rnd_n(3) - 1; lo.y = (int32_t)rnd_n(3) - 1; break;
		case 4: hi.x = (int32_t)rnd_n(12); hi.y = (int32_t)rnd_n(3); break;
		case 5: attr[rnd_n(6)].uv.y ^= (uint16_t)(1u << rnd_n(16)); break;
		case 6:
		{
			const uint32_t psm = rnd_n(2) ? PSMCT24 : PSMT8;
			tex0_bits = (tex0_bits & ~((uint64_t)0x3f << 20)) | (uint64_t)psm << 20;
			memcpy(&source.tex0, &tex0_bits, sizeof(tex0_bits));
			break;
		}
		case 7: attr[rnd_n(6)].uv.x = (uint16_t)rnd(); break;
		case 8: attr[0].uv.x = (uint16_t)(attr[1].uv.x + 300 * 16); break;
		case 9:
			/* every entry texel 0 */
			for (k = 0; k < 6; k++)
				attr[k].uv.x = 0;
			break;
		default: break;
		}

		r_old = forwarded_palette_lines(pos, attr, &source, lo, hi, f_old);
		r_new = pgs_forwarded_palette_lines(pos, attr, bits_of(&source.tex0), bits_of(&source.clamp), &lo.x, &hi.x,
		                                    &f_new);
		yes += r_old;
		if (r_old != (r_new != 0) ||
		    (r_old && (f_old.row != f_new.row || f_old.bias != f_new.bias || f_old.width != f_new.width ||
		               memcmp(f_old.x_offsets, f_new.x_offsets, sizeof(f_new.x_offsets)) != 0)))
		{
			if (fails++ < 10)
				printf("FAIL %u: %d against %d (row %u/%u, bias %u/%u, width %u/%u)\n", i, (int)r_old, r_new,
				       f_old.row, f_new.row, f_old.bias, f_new.bias, f_old.width, f_new.width);
		}
	}
	printf("%s: pgs_forwarded_palette_lines, %u line pairs (%u read from their texture), %u differ\n",
	       fails ? "FAIL" : "PASS", n, yes, fails);
	return fails != 0;
}
