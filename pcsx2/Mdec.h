/*  Pcsx2 - Pc Ps2 Emulator
 *  Copyright (C) 2002-2008  Pcsx2 Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 */

#pragma once

#include "common/Pcsx2Types.h"

#ifdef __cplusplus
extern "C" {
#endif
extern void mdecInit(void);
extern void mdecWrite0(u32 data);
extern void mdecWrite1(u32 data);
extern u32  mdecRead0(void);
extern u32  mdecRead1(void);
extern void psxDma0(u32 madr, u32 bcr, u32 chcr);
extern void psxDma1(u32 madr, u32 bcr, u32 chcr);

/* What a savestate keeps of the decoder: its registers, the quantisation
 * tables a game loads once and decodes a whole movie with, and the
 * run-length stream of the frame being decoded, which psxDma0 took and
 * psxDma1 reads a strip at a time. A fixed size; a stream longer than
 * MDEC_STATE_STREAM_WORDS is kept that far. */
#define MDEC_STATE_STREAM_WORDS 32768u
#define MDEC_STATE_WORDS        16u
#define MDEC_STATE_QUANT        128u
#define MDEC_STATE_SIZE         (MDEC_STATE_WORDS * 4u + MDEC_STATE_QUANT + MDEC_STATE_STREAM_WORDS * 4u)
/* Writes MDEC_STATE_SIZE bytes at dst. */
extern void mdecStateSave(u8* dst);
/* Takes what mdecStateSave wrote. */
extern void mdecStateLoad(const u8* src);
#ifdef __cplusplus
}
#endif
