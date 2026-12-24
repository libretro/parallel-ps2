/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_TEXTURE_DK_H
#define GS_TEXTURE_DK_H

#include <boolean.h>
#include <libretro_deko3d.h>

#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSTextureBase.h"
#include "GSDekoHeap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A deko3d texture: the common part, the image and its memory, its
 * descriptor, and when the GPU last had it */
typedef struct gs_texture_dk
{
	gs_texture base;
	DkImage image;
	gs_dk_alloc mem;
	u32 descriptor;
	bool unwritten;    /* a target of memory other images were in */
	u64 use_serial;    /* the last submission whose draws use it */
	u64 upload_serial; /* the last whose uploads write it */
	u32 drawn_epoch;   /* the epochs it was last drawn into */
	u32 read_epoch;    /* and sampled in, */
	u32 copied_epoch;  /* the copy epochs it was last copied into */
	u32 source_epoch;  /* and out of in, */
	u32 drawn_whole;   /* drawn into in, */
	u32 read_whole;    /* and sampled in */
	gs_texture_rect map_rect;
	u32 map_pitch;
	int map_layer;
} gs_texture_dk;

/* A readback buffer: memory the CPU reads, and the submission that last
 * wrote it */
typedef struct gs_download_texture_dk
{
	gs_download_texture base;
	gs_dk_alloc mem;
	DkGpuAddr gpu;
	u64 copy_serial;
} gs_download_texture_dk;

DkImageFormat gs_dk_image_format(unsigned format);

/* As every backend's (gs_device_ops): NULL when there is no room */
gs_texture* gs_texture_dk_create(unsigned type, int width, int height, int levels, unsigned format);
gs_download_texture* gs_download_texture_dk_create(u32 width, u32 height, unsigned format);

#ifdef __cplusplus
}
#endif

#endif
