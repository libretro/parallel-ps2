/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_METAL_BANK_H
#define GS_METAL_BANK_H

/* The Metal renderer's functions as the core carries them: one Metal
 * library of AIR with all of GSMetalPrograms.h's, compressed, for macOS or
 * for iOS and tvOS (shaders/metal_bank.inc, made by
 * tools/metal/gen_metal_shaders.sh). */

#include "common/Pcsx2Defs.h"
#include "GSMetalPrograms.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The library, decompressed (the caller's to free): as the device is made,
 * never in play. NULL if memory ran out or it is not what it should be. */
u8* gs_mtl_bank_open(size_t* size);
/* Function program's name in it (vertex functions, then pixel ones from
 * GS_MTL_VS_COUNT) */
void gs_mtl_bank_name(u32 program, char name[8]);

#ifdef __cplusplus
}
#endif

#endif
