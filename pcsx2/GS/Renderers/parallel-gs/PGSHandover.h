/* SPDX-License-Identifier: LGPL-3.0+ */

/* What the vsync (GSRendererPGS.c) works out before and around handing a frame
 * over (PGSHandover.c): the scanout options from the core's, Ridge Racer
 * V's widened display, the frontend's sync slots and the frame's aspect
 * ratio. MSVC C89. */

#ifndef PGS_HANDOVER_H_
#define PGS_HANDOVER_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The scanout as the options ask: the field shown (@phase), whether it
 * is handed over as it is (@skip_deinterlace) or deinterlaced by
 * @deinterlace (DeinterlaceMethod: FastMAD 0, Weave 1, Bob 2, Blend 3),
 * and the high-resolution scanout's factor (log2), tent filter and full
 * field height. */
typedef struct pgs_scanout_options
{
	uint32_t phase;
	int skip_deinterlace;
	uint32_t deinterlace;
	uint32_t high_resolution;
	int high_res_filtered;
	int high_res_full_field;
} pgs_scanout_options;

/* For field @field, the Deinterlacing option @interlace_mode
 * (GSInterlaceMode) and the High-Res Scanout option @high_res (0 off,
 * 1 2x, 2 4x, 3 4x filtered, 4 4x at the full field height, 5 both). */
void pgs_handover_scanout_options(uint32_t field, int interlace_mode, uint32_t high_res, pgs_scanout_options *out);

/* Ridge Racer V's display at its widened @width (720 or wider): both
 * circuits' DISPLAY @display1 @display2 scan the full derived raster
 * (the game still writes its native rectangle after the flip hook). */
void pgs_handover_rr5_display(uint32_t width, uint64_t *display1, uint64_t *display2);

/* The frontend's sync slots for its index mask @mask (bit i: index i can
 * come back; one past the highest bit, at least one), with *@index
 * outside them taken as 0. */
uint32_t pgs_handover_sync_slots(uint32_t mask, uint32_t *index);

/* The frame's aspect ratio: the widescreen hint's (1 16:9, 2 16:10,
 * 3 21:9, 4 32:9, else 4:3), by how much of the mode's raster the
 * internal image is, horizontally over vertically. */
float pgs_handover_aspect(int widescreen, uint32_t internal_width, uint32_t mode_width, uint32_t internal_height,
	uint32_t mode_height);

/* The super-sampling the option @setting (0..7, past 7 taken as 7) asks
 * for: its samples a pixel (1 to 32), in *@ordered whether on the
 * ordered grid. 0 to 2 are 1x to 4x, 3 the ordered 4x, 4 and 5 8x and
 * 16x; 6 is the ordered 16x grid, the one layout that resolves two
 * position bits an axis, which the 4x high-res scanout needs, and 7 the
 * ordered 4x8, with a third row bit for the full-field-height scanout of
 * field-rendered games. */
uint32_t pgs_handover_super_sampling(uint32_t setting, int *ordered);

#ifdef __cplusplus
}
#endif

#endif
