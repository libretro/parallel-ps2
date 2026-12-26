/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_TEXTURE_MTL_H
#define GS_TEXTURE_MTL_H

#include <boolean.h>

#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSTextureBase.h"
#include "GSMetalObjC.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A Metal texture: the common part, the MTLTexture, and when a submission
 * last had it. Metal keeps what a command buffer uses, so one let go of is
 * released at once. */
typedef struct gs_texture_mtl
{
	gs_texture base;
	id tex;
	u64 use_serial;    /* the last submission whose draws or copies use it */
	gs_texture_rect map_rect;
	u32 map_pitch;
	int map_layer;
} gs_texture_mtl;

/* A readback buffer: memory the CPU reads, and the submission that last
 * wrote it */
typedef struct gs_download_texture_mtl
{
	gs_download_texture base;
	id buffer;
	u64 copy_serial;
} gs_download_texture_mtl;

/* As every backend's (gs_device_ops): NULL when there is no room */
gs_texture* gs_texture_mtl_create(unsigned type, int width, int height, int levels, unsigned format);
gs_download_texture* gs_download_texture_mtl_create(u32 width, u32 height, unsigned format);

#ifdef __cplusplus
}
#endif

#endif
