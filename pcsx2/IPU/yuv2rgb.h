/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2016  PCSX2 Dev Team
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

#pragma once

#include "ipu_macroblock.h"
#include "../../common/CpuFeatures.h"

/* Built once per multi-ISA tier with IPU_MultiISA.c, which calls its own
 * tier's copy: SSSE3 and SSE4.1 where the tier has them, with no check at
 * run time. (Outside a multi-ISA build: one copy.) */
#define yuv2rgb       MULTI_ISA_NAME(yuv2rgb)
#define yuv2rgb_csc   MULTI_ISA_NAME(yuv2rgb_csc)
#define yuv2rgb_csc16 MULTI_ISA_NAME(yuv2rgb_csc16)

#ifdef __cplusplus
extern "C" {
#endif

extern void yuv2rgb(const macroblock_8 *mb8, macroblock_rgb32 *rgb32);
/* The conversion with the CSC's alpha thresholds (9-bit TH0, TH1) and
 * sign flip applied on the way out, in one pass. */
extern void yuv2rgb_csc(const macroblock_8 *mb8, macroblock_rgb32 *rgb32,
                        int sgn, const u16 *thresh);
/* The same, dithered (dte) and packed straight to RGB16, with no RGB32
 * macroblock in between. */
extern void yuv2rgb_csc16(const macroblock_8 *mb8, macroblock_rgb16 *rgb16,
                          int sgn, const u16 *thresh, int dte);

#ifdef __cplusplus
}
#endif
