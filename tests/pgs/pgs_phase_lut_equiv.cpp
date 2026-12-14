/* pgs_phase_lut_build (pgs_phase_lut.c) against the init_phase_lut it
 * replaces (pgs_phase_lut_reference.hpp), for every super-sampling
 * setting the interface has (2x to 32x, ordered and sparse grids): both
 * levels of the LUT, every texel, must be the same. The old one sorted
 * with std::sort, whose order among equally near samples is each C++
 * library's own (libc++ and MSVC's give other tables); the C makes the
 * sort libstdc++ makes, step for step, so this test is built against
 * libstdc++ (g++, or clang++ by default on Linux). */
#include <stdio.h>
#include <string.h>
#include "pgs_phase_lut_reference.hpp"
#include "pgs_phase_lut.h"

int main(void)
{
	static const uint32_t rates[][2] = {
		{ 0, 1 }, { 1, 1 }, { 0, 2 }, { 1, 2 }, { 2, 2 }, { 1, 3 }, { 2, 3 },
	};
	static pgs_phase_lut_reference::uvec2 old_lut[64][64], old_nearest[32][32];
	static uint32_t new_lut[64][64][2], new_nearest[32][32][2];
	unsigned r, fails = 0;

	for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
	{
		unsigned x, y, differ = 0;
		memset(old_lut, 0, sizeof(old_lut));
		memset(old_nearest, 0, sizeof(old_nearest));
		memset(new_lut, 0xcd, sizeof(new_lut));
		memset(new_nearest, 0xcd, sizeof(new_nearest));
		pgs_phase_lut_reference::init_phase_lut(rates[r][0], rates[r][1], old_lut, old_nearest);
		pgs_phase_lut_build(rates[r][0], rates[r][1], new_lut, new_nearest);
		for (y = 0; y < 64; y++)
			for (x = 0; x < 64; x++)
			{
				differ += old_lut[y][x].x != new_lut[y][x][0] || old_lut[y][x].y != new_lut[y][x][1];
				if (x < 32 && y < 32)
					differ += old_nearest[y][x].x != new_nearest[y][x][0] ||
					          old_nearest[y][x].y != new_nearest[y][x][1];
			}
		if (differ)
		{
			fails++;
			printf("FAIL rates %u,%u: %u texels differ\n", rates[r][0], rates[r][1], differ);
		}
	}
	printf("%s: pgs_phase_lut, %u super-sampling settings, %u differ\n", fails ? "FAIL" : "PASS",
	       (unsigned)(sizeof(rates) / sizeof(rates[0])), fails);
	return fails != 0;
}
