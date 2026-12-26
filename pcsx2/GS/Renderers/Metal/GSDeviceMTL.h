/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DEVICE_MTL_H
#define GS_DEVICE_MTL_H

/* The Metal device (gs_device_new_metal): GSdx on macOS, iOS and tvOS, on
 * the frontend's MTLDevice and its command queue (libretro_metal.h).
 *
 * The shaders are AIR built into the core (GSMetalPrograms.h,
 * GSMetalBank.h); every pipeline state a draw can need is made before the
 * device is handed over, and faster ones by worker threads
 * (GSMetalPipelines.h).
 *
 * What is recorded is a submission: two command buffers, of which the
 * first has the uploads into textures the submission has not used yet, so
 * that they stop no pass, and the second everything else in its order. A
 * pass goes on for as long as its targets stay the same: on a GPU that
 * draws in tiles each one begun is the target read back in. Metal keeps
 * track of who writes a texture and of what a command buffer uses, so
 * there are no barriers between passes here and nothing is retired by
 * hand.
 *
 * What the CPU writes goes through rings (GSMetalStream.h), of which a
 * submission's part is written again once its command buffer says it has
 * completed: asked, not waited for. It is waited for only where there is
 * nothing else to do: for a read back, and when the GPU is GS_MTL_SLOTS
 * submissions behind or a whole ring, which a frontend that holds back for
 * its display does not let it be.
 *
 * A draw that reads the target it draws into does so in one of three ways,
 * settled as the device is made:
 *  - as the colour attachment, on Apple's GPUs: the pixel as it is before
 *    the fragment, in the order of the primitives, with nothing to wait
 *    for. No system that has it was at hand when this was written, so the
 *    device draws with it first and looks at what came of it (test_fetch);
 *  - as a texture behind a texture barrier, on the other GPUs of Macs
 *    (macOS 10.14 and later);
 *  - as a copy of the part it draws, made before the draw, as on Direct3D.
 *
 * Where the system has no AIR 2.0, or a pipeline state that blends by a
 * second colour is refused, the functions with one colour are taken and
 * what needs a second one is blended in the shader, by those ways to read
 * the target. */

#include <boolean.h>

#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSHWDrawConfig.h"
#include "GSMetalObjC.h"
#include "GSMetalPipelines.h"
#include "GSMetalPrograms.h"
#include "GSMetalStream.h"
#include "GSTextureMTL.h"

#ifdef __cplusplus
extern "C" {
#endif

struct retro_hw_render_interface_metal;

/* Submissions in flight */
#define GS_MTL_SLOTS 8
/* The last sync indices a frontend can count, one an image handed over */
#define GS_MTL_SYNC_INDICES 32
/* By gs_hw_depth_selector, then the utility passes' */
#define GS_MTL_DEPTH_STATES 34

typedef struct gs_mtl_slot
{
	id uploads; /* committed first; NULL while there are none */
	id draws;   /* NULL until something is recorded; kept until it has completed */
} gs_mtl_slot;

/* What the encoder has set, so that nothing is set twice. It goes with the
 * encoder. */
typedef struct gs_mtl_state
{
	id pipeline;
	id depth;
	id textures[GS_MTL_TEXTURES];
	id sampler;
	u32 vertex_offset;
	gs_recti scissor;
	u32 blend_constant;
	bool vertices_set, vs_cb_valid, ps_cb_valid, key_valid, blend_constant_set, stencil_ref_set;
} gs_mtl_state;

typedef struct gs_device_mtl
{
	gs_device base;

	const struct retro_hw_render_interface_metal* iface;
	id device;
	id queue;

	id functions[GS_MTL_PROGRAMS];
	gs_mtl_pipelines pipelines;
	bool pipelines_made;
	id depth_states[GS_MTL_DEPTH_STATES];
	id samplers[256];
	u8 read;       /* GS_MTL_READ_FETCH or _TEXTURE */
	bool barriers; /* the target itself is read as a texture */
	bool two_colours; /* a second one to blend by; without it the shader blends */

	gs_mtl_stream vertex_stream;
	gs_mtl_stream index_stream;
	gs_mtl_stream upload_stream;
	id expand_indices;

	gs_mtl_slot slots[GS_MTL_SLOTS];
	u32 slot;
	u64 serial;    /* of the submission being recorded, from 1 */
	u64 completed; /* the last one the GPU has finished */
	bool lost;

	/* what is being encoded: a pass, or copies in either command buffer */
	id pass;
	gs_texture_mtl* pass_rt;
	gs_texture_mtl* pass_ds;
	bool pass_stencil; /* its stencil is kept */
	id blit;
	id upload_blit;
	gs_mtl_state bound;
	gs_hw_vs_cb vs_cb;
	gs_hw_ps_cb ps_cb;
	u32 key[8];

	gs_texture* null_texture; /* what a binding nothing is bound to reads */

	/* The textures handed to the frontend, by sync index */
	gs_texture* presented[GS_MTL_SYNC_INDICES];
	bool present_submitted;

	/* counted for tests/mtlrender (logged as the device goes) */
	u32 submissions;
	u32 waits;       /* for the GPU, that were not for a read back */
	u32 passes;
	u32 draws;
	u32 draws_covered; /* with the cover's pipeline, their own not there yet */
	u32 draws_copied;  /* and through a copy, for the mask */
	u8 test_mode;      /* MTL_TEST_* */
} gs_device_mtl;

/* --- what the textures ask of the device ----------------------------------- */

gs_device_mtl* gs_mtl_device(void);

/* Room in a ring, submitting and waiting for it if there is none; NULL
 * only for more than the ring holds */
u8* gs_mtl_reserve(gs_device_mtl* dev, gs_mtl_stream* s, u32 size, u32 align);
/* Commits what is recorded, and begins the next submission */
void gs_mtl_submit(gs_device_mtl* dev);
/* Until submission serial has completed, committing it if it is the one
 * being recorded: a read back's */
void gs_mtl_finish(gs_device_mtl* dev, u64 serial);
/* The blit encoder to upload into t with: ahead of the submission's draws
 * if none of them uses t */
id gs_mtl_begin_upload(gs_device_mtl* dev, gs_texture_mtl* t);
/* The one for a copy from and into textures of the submission's */
id gs_mtl_begin_copy(gs_device_mtl* dev, gs_texture_mtl* src, gs_texture_mtl* dst);
/* A clear t was left with, done */
void gs_mtl_commit_clear(gs_device_mtl* dev, gs_texture_mtl* t);
/* t is going: no pass may be open on it */
void gs_mtl_forget(gs_device_mtl* dev, gs_texture_mtl* t);

#ifdef __cplusplus
}
#endif

#endif
