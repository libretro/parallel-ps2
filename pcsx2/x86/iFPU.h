/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2010  PCSX2 Dev Team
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

#include "common/Pcsx2Types.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const u32 g_minvals[4];
extern const u32 g_maxvals[4];

/* The exact-arithmetic thunk (iFPUd.c): a stub in the dispatcher page
 * that keeps every register, the same discipline as microVU's exact
 * multiply thunk, and runs the ps2float model on fpu_exact_buf:
 * [0] Fs, [1] Ft, [2..3] the value in and out, [4] the op. */
enum { FPU_EXACT_MUL = 0, FPU_EXACT_DIV = 1, FPU_EXACT_SQRT = 2, FPU_EXACT_RSQRT = 3 };
extern u32 fpu_exact_buf[8];
extern const void* fpu_exact_stub;
const void* fpu_exact_stub_emit(void);


	void recMFC1(void);
	void recCFC1(void);
	void recMTC1(void);
	void recCTC1(void);
	void recCOP1_BC1(void);
	void recCOP1_S(void);
	void recCOP1_W(void);
	void recC_EQ(void);
	void recC_F(void);
	void recC_LT(void);
	void recC_LE(void);
	void recADD_S(void);
	void recSUB_S(void);
	void recMUL_S(void);
	void recDIV_S(void);
	void recSQRT_S(void);
	void recABS_S(void);
	void recMOV_S(void);
	void recNEG_S(void);
	void recRSQRT_S(void);
	void recADDA_S(void);
	void recSUBA_S(void);
	void recMULA_S(void);
	void recMADD_S(void);
	void recMSUB_S(void);
	void recMADDA_S(void);
	void recMSUBA_S(void);
	void recCVT_S(void);
	void recCVT_W(void);
	void recMAX_S(void);
	void recMIN_S(void);
	void recBC1F(void);
	void recBC1T(void);
	void recBC1FL(void);
	void recBC1TL(void);

#ifdef __cplusplus
}
#endif
