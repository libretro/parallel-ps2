/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DEVICE_DK_H
#define GS_DEVICE_DK_H

/* The deko3d device (gs_device_new_deko3d): GSdx on the Switch's deko3d
 * and the Switch 2's drako3d, on the frontend's DkDevice and a queue of
 * its own.
 *
 * Every program is built in (GSDekoPrograms.h, GSDekoBank.h) and made a
 * DkShader as the device is created; there is no compiler on the consoles
 * and nothing to warm up. So is all its memory taken then: images come
 * from a heap (GSDekoHeap.h), what the CPU writes goes through rings.
 *
 * Commands are recorded into one of GS_DK_SLOTS slots and submitted with
 * a fence each. Submissions are counted (serials); what a submission uses
 * is let go of once its serial has completed. A slot has two command
 * lists: uploads into textures the slot has not drawn with yet go into
 * the first, which runs before the second, so a frame's uploads share one
 * barrier rather than stopping its draws for one each.
 *
 * deko3d orders nothing by itself. Within a slot the device counts epochs:
 * a full barrier or a fragment barrier begins one, and a texture written
 * in the epoch it is about to be read in, or read in the one it is about
 * to be written in, takes a barrier first (dk_barrier). A fragment barrier
 * orders draws with draws alone: neither do they wait for the copy engine
 * then, nor it for them. So between draws and copies it is the copy epochs
 * that count, which only full barriers begin. Copies need nothing between
 * themselves: the engine finishes each before it begins the next (deko3d's
 * and drako3d's are all NonPipelined). */

#include <boolean.h>

#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSHWDrawConfig.h"
#include "GSDekoBank.h"
#include "GSDekoHeap.h"
#include "GSDekoLibrary.h"
#include "GSDekoPrograms.h"
#include "GSTextureDK.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Submissions in flight. The rings keep a mark of each. */
#define GS_DK_SLOTS 8
/* A slot's command memory, in chunks handed to its lists as they fill */
#define GS_DK_COMMAND_CHUNKS     6
#ifndef GS_DK_SMALL
#define GS_DK_COMMAND_CHUNK_SIZE (128 * 1024)
#else
#define GS_DK_COMMAND_CHUNK_SIZE (16 * 1024)
#endif

/* deko3d keeps a list's pieces, 16 bytes each, in memory of its own that it
 * takes by the kilobyte: room for 62, two of them a full barrier's.
 * dkCmdBufClear puts the last kilobyte back into use and loses the others
 * until the program ends (0.5.0's dk_cmdbuf.cpp). So a command buffer gets
 * no more full barriers than leave room for the rest, and the draws after
 * go on in the slot's next. */
#ifndef GS_DK_SMALL
#define GS_DK_DRAW_PARTS      8
#define GS_DK_PART_BARRIERS   22
#else
#define GS_DK_DRAW_PARTS      4
#define GS_DK_PART_BARRIERS   1
#endif
#define GS_DK_PART_SIZE       (GS_DK_COMMAND_CHUNK_SIZE / 4)
#define GS_DK_SLOT_COMMANDS   (GS_DK_COMMAND_CHUNKS * GS_DK_COMMAND_CHUNK_SIZE + (GS_DK_DRAW_PARTS - 1) * GS_DK_PART_SIZE)

/* The image descriptors: one for each texture there can be
 * (GS_TEXTURE_OBJECTS) and as many for those let go of that the GPU is
 * not done with */
#define GS_DK_IMAGE_DESCRIPTORS   8192
#define GS_DK_SAMPLER_DESCRIPTORS 256

/* The uniform blocks' bindings: tfx_fs.glsl's and tfx_vs.glsl's, and the
 * utility passes' (tools/deko3d/dk_glsl.h) */
#define GS_DK_PS_CB    0
#define GS_DK_VS_CB    1
#define GS_DK_KEY_CB   2
#define GS_DK_UTIL_CB  3
#define GS_DK_VS_SSBO  2
#define GS_DK_TEXTURES 4

/* The last sync indices a frontend can count, one an image handed over */
#define GS_DK_SYNC_INDICES 32

typedef struct gs_dk_slot
{
	DkCmdBuf uploads; /* runs first */
	DkCmdBuf draws[GS_DK_DRAW_PARTS]; /* in turn */
	u32 part;                         /* the one recorded into */
	u32 part_barriers;                /* full ones in it */
	DkFence fence;
	u32 chunks_used;
	bool has_uploads;
} gs_dk_slot;

/* A texture let go of, its memory and descriptor kept for the GPU */
typedef struct gs_dk_retired
{
	gs_dk_alloc mem;
	u32 descriptor;
	u64 serial;
} gs_dk_retired;

/* What the queue has bound, compared in deko3d's own structs. It outlives
 * a submission, as the queue's state does. */
typedef struct gs_dk_state
{
	u32 vs, ps;
	gs_texture_dk *rt, *ds;
	u32 viewport_w, viewport_h;
	gs_recti scissor;
	DkColorState color;
	DkColorWriteState write;
	DkBlendState blend;
	DkDepthStencilState depth;
	u32 blend_constant;
	DkResHandle textures[GS_DK_TEXTURES];
	float line_width;
	bool targets_valid, blend_valid, state_valid;
} gs_dk_state;

typedef struct gs_device_dk
{
	gs_device base;

	const struct retro_hw_render_interface_deko3d* iface;
	DkDevice device;
	DkQueue queue;

	/* the programs' code, and the shaders of it */
	gs_dk_block code;
	DkShader shaders[GS_DK_PROGRAMS];

	/* command memory, descriptors, the rings and the fixed indices: one
	 * block the CPU writes and the GPU reads */
	gs_dk_block host;
	u32 command_offset;
	u32 image_descriptors;   /* where they are in host */
	u32 sampler_descriptors;
	gs_dk_stream vertex_stream;
	gs_dk_stream index_stream; /* the expansion's indices follow it */
	gs_dk_stream uniform_stream;
	gs_dk_stream upload_stream;

	gs_dk_heap image_heap;
	gs_dk_heap download_heap;

	gs_dk_slot slots[GS_DK_SLOTS];
	u32 slot;
	u64 serial;    /* of the submission being recorded, from 1 */
	u64 completed; /* the last one the GPU has finished */
	bool open;     /* the slot's lists are being recorded */
	bool lost;

	u32 epoch;
	bool copied;    /* in the draws' list, since a full barrier */
	u32 copy_epoch; /* moved on by the barriers that wait for copies too */

	u16* free_descriptors;
	u32 free_descriptor_count;
	gs_dk_retired* retired; /* a ring, oldest first */
	u32 retired_first;
	u32 retired_count;

	gs_texture* null_texture; /* what a binding nothing is bound to reads */

	gs_dk_state bound;
	gs_hw_vs_cb vs_cb;
	gs_hw_ps_cb ps_cb;
	u32 key[8];
	bool vs_cb_valid, ps_cb_valid, key_valid;
	bool targets_fresh; /* nothing drawn or cleared since the targets were bound */

	/* The images handed to the frontend, by sync index */
	gs_texture* presented[GS_DK_SYNC_INDICES];
	bool present_submitted;

	/* counted for tests/dkdevice */
	u32 submissions;
	u32 waits;
} gs_device_dk;

/* --- what the textures ask of the device ----------------------------------- */

gs_device_dk* gs_dk_device(void);
/* An image, memory for it and a descriptor of the view it is sampled by;
 * false when there is no room to be made */
bool gs_dk_image_create(gs_device_dk* dev, gs_texture_dk* t, const DkImageLayoutMaker* layout,
	const DkImageSwizzle swizzle[4]);
/* Both kept until the GPU is done with them */
void gs_dk_image_release(gs_device_dk* dev, gs_texture_dk* t);
bool gs_dk_download_alloc(gs_device_dk* dev, u32 size, gs_dk_alloc* a, u8** cpu, DkGpuAddr* gpu);

/* Room in a ring, submitting and waiting for it if there is none; NULL
 * only for more than the ring holds. What a pass writes into the rings is
 * read by commands recorded after it, so nothing between the two may
 * submit: this may, and so may gs_dk_begin_copy, and nothing else that a
 * pass calls after its first write does. A pass that writes more than
 * once makes sure of all its room first (dk_make_sure, GSDeviceDK.c). */
u8* gs_dk_reserve(gs_device_dk* dev, gs_dk_stream* s, u32 size, u32 align);
/* Submits what is recorded, and begins the next slot */
void gs_dk_submit(gs_device_dk* dev);
/* Until submission serial has completed, submitting it if it is the one
 * being recorded */
void gs_dk_wait(gs_device_dk* dev, u64 serial);

/* The list to upload into t with, the barriers it needs before recorded:
 * the slot's first if the slot has not used t */
DkCmdBuf gs_dk_begin_upload(gs_device_dk* dev, gs_texture_dk* t);
/* The list a copy from src and into dst (dst may be NULL) goes into,
 * likewise; both are the slot's from then on */
DkCmdBuf gs_dk_begin_copy(gs_device_dk* dev, gs_texture_dk* src, gs_texture_dk* dst);
/* A clear t was left with, done */
void gs_dk_commit_clear(gs_device_dk* dev, gs_texture_dk* t);

#ifdef __cplusplus
}
#endif

#endif
