/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_METAL_BANK_H
#define GS_METAL_BANK_H

/* The Metal renderer's functions as the core carries them: two Metal
 * libraries of AIR, compressed, for macOS or for iOS and tvOS
 * (shaders/metal_bank.inc, made by tools/metal/gen_metal_shaders.sh). One
 * has the programs with a second colour (GSMetalPrograms.h), in AIR 2.0,
 * and the other everything else, in AIR 1.8: a system that does not take
 * the first can do with the second. */

#include "common/Pcsx2Defs.h"
#include "GSMetalPrograms.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A library, that of the second colour or the other, decompressed (the caller's to free): as the device is made,
 * never in play. NULL if memory ran out or it is not what it should be. */
u8* gs_mtl_bank_open(bool two_colours, size_t* size);
/* A function's name in it (vertex functions, then pixel ones from
 * GS_MTL_VS_COUNT, then those of one colour from GS_MTL_PROGRAMS) */
void gs_mtl_bank_name(u32 function, char name[8]);

#ifdef __cplusplus
}
#endif

#endif
