/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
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

/* The hardware renderer's draw config for what the GS tests and writes
 * per pixel: depth, alpha. C89. */

#ifndef GS_HW_EMULATE_H
#define GS_HW_EMULATE_H

#include "GSRendererHWState.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The depth test and write (none without ds), and the clamp of depth to
 * what the Z format holds */
void gs_hw_emulate_zbuffer(gs_renderer_hw* r, const gs_tc_target* ds);
/* The alpha test as the shader does it, into *atst (PS_ATST) and *aref:
 * the test as set, or (pass_2) the pixels it fails */
void gs_hw_emulate_atst(const gs_renderer_hw* r, float* aref, u32* atst, bool pass_2);

#ifdef __cplusplus
}
#endif

#endif
