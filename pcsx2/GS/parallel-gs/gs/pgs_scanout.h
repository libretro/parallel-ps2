/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a vsync scans out (pgs_scanout.c, was the head of
 * GSRenderer::vsync and its helpers): how far beyond native resolution,
 * the video mode's raster and where it starts, each CRTC circuit's
 * sampling rectangle, and whether a render pass instance is a blur.
 * MSVC C89. */

#ifndef PGS_SCANOUT_H_
#define PGS_SCANOUT_H_

#include <stdint.h>
#include "shaders/data_structures.h"
#include "pgs_crtc_mode.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* The video modes told apart (for the debug label, and HDTV's). */
enum
{
	PGS_SCANOUT_UNKNOWN = 0,
	PGS_SCANOUT_DTV480,
	PGS_SCANOUT_NTSC,
	PGS_SCANOUT_NTSC_PROGRESSIVE,
	PGS_SCANOUT_PAL,
	PGS_SCANOUT_HDTV_1080I,
	PGS_SCANOUT_HDTV_720P,
	PGS_SCANOUT_VGA,
	PGS_SCANOUT_UNDOCUMENTED_29
};

typedef struct pgs_scanout_request
{
	uint32_t cmod, lc;            /* SMODE1 */
	uint32_t interlaced, ffmd;    /* SMODE2 INT, FFMD */
	uint32_t vdp;                 /* SYNCV */
	uint32_t extwrite;            /* EXTWRITE WRITE */
	uint32_t sampling_x_log2, sampling_y_log2;
	uint32_t high_resolution;     /* the scanout factor asked for (log2) */
	int force_progressive;        /* FIELD mode sampled as a progressive frame */
	int overscan;                 /* the overscan area included */
	int full_field;               /* the field-aware scanout up to 8x tall */
	int filtered;                 /* the tent reconstruction asked for */
} pgs_scanout_request;

typedef struct pgs_scanout_plan
{
	int kind;                     /* PGS_SCANOUT_*; UNKNOWN: nothing to scan out */
	pgs_crtc_mode mode;           /* the raster, its clock divider and its start */
	uint32_t high_resolution;     /* the factor scanned out (log2), 0 native */
	uint32_t scale_x_log2, scale_y_log2;
	uint32_t promoted_layers;     /* layers a promoted image needs to be used */
	uint32_t super_samples;       /* samples scanned out (1 for HDTV) */
	int interlaced;               /* fields scanned out */
	int alternative_sampling;     /* FIELD mode */
	int double_strike;            /* 240p: twice the height for the aspect */
	int force_deinterlace;        /* FRAME mode on an interlaced analog mode */
	int field_aware;              /* one field at the frame's height */
	int filtered;                 /* the tent reconstruction */
} pgs_scanout_plan;

/* The plan for @req. */
void pgs_scanout_setup(const pgs_scanout_request *req, pgs_scanout_plan *plan);

/* A CRTC circuit's sampling rectangle: what of its DISPLAY (@display;
 * or of a @promoted_width x @promoted_height image when not 0) is read
 * at field @phase. Laid out as GSRenderer::SamplingRect. */
typedef struct pgs_sampling_rect
{
	uint32_t valid_width, valid_height;
	uint32_t image_width, image_height;
	uint32_t phase_offset, phase_stride;
} pgs_sampling_rect;

void pgs_circuit_rect(uint32_t interlaced, uint32_t ffmd, int force_progressive, uint32_t phase, uint64_t display,
	uint32_t promoted_width, uint32_t promoted_height, pgs_sampling_rect *rect);

/* Whether render pass instance @instance (of @num_prims primitives
 * @prims, @pos and @attr three vertices each) looks like a blur kernel:
 * a crude heuristic, primitives sampling one per-sample texture at more
 * than one offset from where they draw. */
int pgs_instance_is_deduced_blur(const PrimitiveAttribute *prims, const VertexPosition *pos,
	const VertexAttribute *attr, uint32_t num_prims, uint32_t instance);

#ifdef __cplusplus
}
}
#endif

#endif
