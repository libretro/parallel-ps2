/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include "ipu_csc.h"
#include "yuv2rgb.h"

void ipu_csc(const macroblock_8 *mb8, macroblock_rgb32 *rgb32, int sgn,
             const u16 *thresh)
{
	/* The thresholds and sign flip ride on the conversion's own byte
	 * vectors; see yuv2rgb.c. */
	yuv2rgb_csc(mb8, rgb32, sgn, thresh);
}

void ipu_csc16(const macroblock_8 *mb8, macroblock_rgb16 *rgb16, int sgn,
               const u16 *thresh, int dte)
{
	yuv2rgb_csc16(mb8, rgb16, sgn, thresh, dte);
}

static u8 closest_index(const macroblock_rgb16 *rgb16, const rgb16_t *clut,
                        int i, int j)
{
	u8 index = 0;
	int min_distance = 0x7fffffff;
	int k;

	for (k = 0; k < 16; k++)
	{
		const int dr = (int)rgb16->c[i][j].r - (int)clut[k].r;
		const int dg = (int)rgb16->c[i][j].g - (int)clut[k].g;
		const int db = (int)rgb16->c[i][j].b - (int)clut[k].b;
		const int distance = dr * dr + dg * dg + db * db;

		/* Ties: the manual (8.6.3) describes a sequential scan
		 * i=0..15 taking the minimum, so the lowest index wins -
		 * which the strict > below implements. */
		if (min_distance > distance)
		{
			index = (u8)k;
			min_distance = distance;
		}
	}

	return index;
}

void ipu_vq(const macroblock_rgb16 *rgb16, u8 *indx4, const rgb16_t *clut)
{
	int i, j;

	for (i = 0; i < 16; i++)
		for (j = 0; j < 8; j++)
			indx4[i * 8 + j] =
				(u8)((closest_index(rgb16, clut, i, 2 * j + 1) << 4)
				   |  closest_index(rgb16, clut, i, 2 * j));
}
