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

#ifdef __cplusplus
extern "C" {
#endif

/* One build; see the note beside ipu_dither in IPU_MultiISA.h. */
extern void yuv2rgb(const macroblock_8 *mb8, macroblock_rgb32 *rgb32);
/* The conversion with the CSC's alpha thresholds (9-bit TH0, TH1) and
 * sign flip applied on the way out, in one pass. */
extern void yuv2rgb_csc(const macroblock_8 *mb8, macroblock_rgb32 *rgb32,
                        int sgn, const u16 *thresh);

#ifdef __cplusplus
}
#endif
