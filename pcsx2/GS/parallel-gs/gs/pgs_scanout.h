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

/* The CRTC circuits a vsync reads, after anti-blur: with both read from
 * the same frame buffer at the same magnification, games blur by
 * blending them one pixel or line apart (DX within a pixel, or in FIELD
 * mode DY or DBY one apart); that is undone by showing one layer. */
enum
{
	PGS_ANTI_BLUR_NONE = 0,
	PGS_ANTI_BLUR_LAYER0,         /* circuit 2 off, circuit 1 opaque */
	PGS_ANTI_BLUR_LAYER1          /* circuit 1 off, circuit 2 on the background */
};

typedef struct pgs_scanout_circuits
{
	int en1, en2;
	uint32_t alp, mmod, slbg;     /* PMODE's, as changed */
	int anti_blur;                /* PGS_ANTI_BLUR_* */
} pgs_scanout_circuits;

/* For PMODE @pmode, DISPFB1/2 @dispfb1 @dispfb2 and DISPLAY1/2 @display1
 * @display2 in @vram_size bytes of local memory; @anti_blur the option,
 * @alternative_sampling FIELD mode. */
void pgs_scanout_anti_blur(uint64_t pmode, uint64_t dispfb1, uint64_t dispfb2, uint64_t display1, uint64_t display2,
	int anti_blur, int alternative_sampling, uint32_t vram_size, pgs_scanout_circuits *out);

/* Where each circuit lands in the mode's raster, laid out as VkRect2D. */
typedef struct pgs_crtc_rect
{
	int32_t x, y;
	uint32_t width, height;
} pgs_crtc_rect;

/* The rectangles of the circuits @enabled (DISPLAY @display, their
 * sampling rectangles' @phase_offset) in a mode of @divider, starting
 * at @scan_x @scan_y, @mode_width x @mode_height; the circuits not
 * enabled zero. Where @align (neither overscan nor the CRTC offsets
 * kept), both move by the circuits' smallest offset on each axis whose
 * circuits all span the mode (1:1 regions; others are left where they
 * are rather than centred). */
void pgs_crtc_rects(const int *enabled, const uint64_t *display, const uint32_t *phase_offset, uint32_t divider,
	int32_t scan_x, int32_t scan_y, uint32_t mode_width, uint32_t mode_height, int interlaced, int align,
	pgs_crtc_rect *rects);

/* The rate a mode of clock @divider samples at, in MHz (composite
 * progressive twice its divider's). */
float pgs_scanout_sampling_rate(uint32_t divider, int interlaced);

/* Scanning out at the circuits' own horizontal resolution: where both
 * circuits read (or the one that does) are @width wide (single sampled;
 * 0 for none), magnified @magh (DISPLAY's MAGH + 1 each), the sampling
 * rate, the circuits' X and widths and the mode's width scale by the
 * divider over the magnification. */
void pgs_scanout_adapt_width(const uint32_t *width, const uint32_t *magh, uint32_t divider, float *sampling_rate_mhz,
	pgs_crtc_rect *rects, uint32_t *mode_width);

/* Which circuit (1 or 2; 0 neither) can be handed out as it is, as the
 * only one read, opaque, and within the mode (@mode_width x
 * @mode_height, at the scanout's resolution): @width @height its image's
 * (0 for none), PMODE's @mmod @alp @slbg as anti-blur left them. */
int pgs_scanout_raw_circuit(const uint32_t *width, const uint32_t *height, uint32_t mmod, uint32_t alp, uint32_t slbg,
	uint32_t mode_width, uint32_t mode_height);

/* Where circuit rectangle @rect is drawn in the merged image, as
 * VkViewport's x, y, width and height in @viewport: at the scanout's
 * scale (2^@scale_x_log2 by 2^@scale_y_log2) beyond native, half a field
 * line up for the first field of field-aware rendering
 * (@field_aware_phase0). Returns zero for an empty rectangle. */
int pgs_scanout_viewport(const pgs_crtc_rect *rect, int high_resolution, uint32_t scale_x_log2, uint32_t scale_y_log2,
	int field_aware_phase0, float *viewport);

/* The EXTWRITE pass's push constants (laid out as the extwrite shader's
 * registers): EXTBUF @extbuf's and EXTDATA @extdata's write-back window
 * of a @scanout_width x @scanout_height scanout of clock @divider, its
 * size clamped to what the scanout's sampling can feed (games give WW
 * and WH with and without the divider: the hardware most likely stops
 * writing back when the scanout ends). */
typedef struct pgs_extwrite_push
{
	uint32_t resolution[2];
	uint32_t wdx, wdy;
	float uv_base[2];
	float uv_scale[2];
	uint32_t exbp, exbw, wffmd, emoda, emodc;
} pgs_extwrite_push;

void pgs_extwrite_setup(uint64_t extbuf, uint64_t extdata, uint32_t scanout_width, uint32_t scanout_height,
	uint32_t divider, pgs_extwrite_push *push);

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
