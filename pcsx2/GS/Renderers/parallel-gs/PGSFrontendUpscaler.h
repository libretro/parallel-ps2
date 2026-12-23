/* SPDX-License-Identifier: LGPL-3.0+ */

/* The frontend's temporal upscaler (DLSS and the like,
 * RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE) under
 * paraLLEl-GS, on Vulkan and on D3D12: the size it asks for, as the
 * sample grid frames are drawn on and scanned out at, and the motion,
 * depth and jitter handed over with each frame. MSVC C89. */

#ifndef PGS_FRONTEND_UPSCALER_H_
#define PGS_FRONTEND_UPSCALER_H_

#include <stdint.h>
#include "pgs_gs.h"
#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

/* (pgs_frontend_upscaler_attach is in GSLibretroHooks.h) */
/* Whether the frontend may have one */
int pgs_frontend_upscaler_possible(void);

/* Between two frames: what the upscaler wants of the next. 1 with the
 * samples to draw it with (always the ordered grid) while it takes
 * frames; 0 without one, when the options say, or with *@samples 0 while
 * the pipelines it needs are built: frames are drawn on as they are.
 * (@loading, before the first frame: waits for them) */
int pgs_frontend_upscaler_begin(pgs_gs *gs, uint32_t *samples, int loading);
/* A vsync's @info for a frame drawn so, and what was shown of it */
void pgs_frontend_upscaler_scanout(pgs_vsync_info *info);
void pgs_frontend_upscaler_shown(const pgs_scanout_result *result);

/* The frontend went through its slots up to @index, and repeated the
 * last frame on those between (pgs_sync_ring_repeat) */
void pgs_frontend_upscaler_repeat(uint32_t slots, uint32_t index);
/* What goes with the frame about to be handed over on slot @index, before
 * its image is set; and after the video callback, its images kept until
 * the slot comes round. */
void pgs_frontend_upscaler_inputs(const pgs_scanout_result *result);
void pgs_frontend_upscaler_hand_over(uint32_t slots, uint32_t index, pgs_scanout_result *result);

/* A state loaded: nothing drawn before applies */
void pgs_frontend_upscaler_reset(void);
/* The images let go; and everything, when the renderer closes */
void pgs_frontend_upscaler_release_images(void);
void pgs_frontend_upscaler_close(pgs_gs *gs);

#ifdef __cplusplus
}
#endif

#endif
