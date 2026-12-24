/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DEKO_BANK_H
#define GS_DEKO_BANK_H

/* The deko3d renderer's programs as the core carries them: every DKSH in
 * one compressed block, one block per console (shaders/), made by
 * tools/deko3d/gen_deko3d_shaders.sh.
 *
 * Decompressed: GS_DK_BANK_HEADER_WORDS words (the magic, the programs'
 * number, where the code starts, its size, the most scratch memory a
 * program takes, zero), two words a program (its control section from the
 * start, its code from the code's), the control sections, the code. Every
 * section is a multiple of 256 bytes, so the code is copied as it is into
 * a code memory block. */

#include <boolean.h>

#include "common/Pcsx2Defs.h"
#include "GSDekoPrograms.h"

#define GS_DK_DKSH_MAGIC        0x48534B44u /* "DKSH" */
#define GS_DK_BANK_MAGIC        0x4B424B44u /* "DKBK" */
#define GS_DK_BANK_HEADER_WORDS 6

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gs_dk_bank
{
	u8* bytes; /* the block, decompressed */
	const u8* code;
	u32 code_size;
	u32 scratch_size;
} gs_dk_bank;

/* Decompresses this build's bank: as the device is made, never in play.
 * False if memory ran out or the bank is not one of these programs. */
bool gs_dk_bank_open(gs_dk_bank* b);
void gs_dk_bank_close(gs_dk_bank* b);
/* A program's control section, and its code from the code's start
 * (vertex programs, then pixel ones from GS_DK_VS_COUNT) */
const void* gs_dk_bank_control(const gs_dk_bank* b, u32 program);
u32 gs_dk_bank_code_offset(const gs_dk_bank* b, u32 program);

#ifdef __cplusplus
}
#endif

#endif
