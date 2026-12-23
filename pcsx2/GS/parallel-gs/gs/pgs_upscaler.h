/* SPDX-License-Identifier: LGPL-3.0+ */

/* The geometry side of a frontend's temporal upscaler (DLSS, FSR, XeSS:
 * RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE): the jitter each
 * frame is drawn under, and the motion and depth of what it drew.
 *
 * The GS gets screen-space primitives and no camera. The primitives
 * drawn into a frame buffer that is shown are kept, before their jitter,
 * and matched with those of the frame shown before: the same texture
 * coordinates under the same state, in the order they were drawn. A game
 * that draws in one buffer and copies it to the one that is shown is
 * followed through the copy (the copy's own sprites are not jittered:
 * what they copy is).
 *
 * Jittered are triangles and lines; sprites (text, menus, copies) stay
 * on their pixels, as does what reads a frame buffer as its texture. A
 * pass on another buffer that tests the depth of a jittered one is
 * jittered with it.
 *
 * On the thread that draws. All its memory is taken when it is made.
 * MSVC C89, no Vulkan. */

#ifndef PGS_UPSCALER_H_
#define PGS_UPSCALER_H_

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pgs_upscaler pgs_upscaler;

/* The registers a primitive is drawn with, as the GS has them */
typedef struct pgs_upscaler_state
{
	uint64_t frame, zbuf, test, alpha, tex0, scissor;
	uint32_t prim;
} pgs_upscaler_state;

/* A vertex: its position in the frame buffer in 1/16 pixels, its depth,
 * its texture coordinates in texels, and Q (1 where there is none) */
typedef struct pgs_upscaler_vertex
{
	int32_t x, y;
	uint32_t z;
	float u, v, q;
} pgs_upscaler_vertex;

enum
{
	PGS_UPSCALER_TRIANGLE = 0,
	PGS_UPSCALER_SPRITE,       /* two corners */
	PGS_UPSCALER_LINE          /* jittered, not kept: a pixel wide */
};

/* A triangle of the motion pass, as shaders/upscaler_motion.vert reads
 * it, in pixels of the picture: where its corners are with their jitter
 * and their depth (0 far, 1 near), where each was the frame before times
 * a weight, and the weight, over which that is straight on the screen
 * (perspective); and PGS_UPSCALER_TRI_*. */
typedef struct pgs_upscaler_triangle
{
	float pos[3][3];
	float prev[3][3];
	uint32_t flags;
	uint32_t pad;
} pgs_upscaler_triangle;

#define PGS_UPSCALER_TRI_DEPTH_WRITE 1u  /* its depth is kept */
#define PGS_UPSCALER_TRI_DEPTH_TEST  2u  /* hidden by what is nearer */
#define PGS_UPSCALER_TRI_MOTION      4u  /* its colour shows: its motion is written */
#define PGS_UPSCALER_TRI_TRANSLUCENT 8u  /* blended over what is behind, with no depth of its own */

/* The most triangles a frame's motion pass has */
#define PGS_UPSCALER_MAX_TRIANGLES 49152u

/* Where the picture's pixels are in a circuit's frame buffer: picture
 * pixel = frame buffer pixel * scale + offset */
typedef struct pgs_upscaler_map
{
	uint32_t fbp;              /* the frame buffer, in pages */
	float scale_x, scale_y;
	float offset_x, offset_y;
	uint32_t width, height;    /* the picture */
} pgs_upscaler_map;

typedef struct pgs_upscaler_frame
{
	uint32_t triangles;
	uint32_t depth_writes;     /* of them, those that keep a depth */
	uint32_t translucent;
	/* what the frame's triangles were moved by, in the picture's pixels */
	float jitter_x, jitter_y;
	/* nothing of the frames before applies */
	int reset;
} pgs_upscaler_frame;

/* NULL without the memory (about 14 MB) */
pgs_upscaler *pgs_upscaler_new(void);
void pgs_upscaler_free(pgs_upscaler *u);

/* The grid frames are drawn on (samples to a pixel each way, log2: the
 * picture's pixels) and how many frames the jitter's sequence is long.
 * For the frames begun from here on. */
void pgs_upscaler_configure(pgs_upscaler *u, uint32_t scale_x_log2, uint32_t scale_y_log2, uint32_t phases);
/* A state loaded, a cut: nothing drawn before applies */
void pgs_upscaler_reset(pgs_upscaler *u);

/* A primitive of @kind about to be drawn: kept where it is of a frame
 * that is shown. What to move it by, in 1/16 pixels, in @jitter. */
void pgs_upscaler_draw(pgs_upscaler *u, const pgs_upscaler_state *state, const pgs_upscaler_vertex *v,
	unsigned kind, int32_t *jitter);

/* A vsync shows the @count circuits of @maps, nearest first: the motion
 * pass of what was drawn there, written to @out (room for
 * PGS_UPSCALER_MAX_TRIANGLES, written once and in order: it may be the
 * GPU's memory), and what it is in @frame. 0: nothing drawn there is
 * known (a movie, a frame buffer first seen here). */
int pgs_upscaler_show(pgs_upscaler *u, const pgs_upscaler_map *maps, unsigned count, pgs_upscaler_triangle *out,
	pgs_upscaler_frame *frame);

/* The LOD bias, in 1/16 levels, that textures drawn at native size's LOD
 * are to have when the upscaler wants @mip_bias of frames @render_width
 * wide and the game's are @native_width: what makes them as sharp as the
 * upscaler's picture can show. */
int pgs_upscaler_lod_bias(float mip_bias, uint32_t render_width, uint32_t native_width);
/* A primitive's TEX2 word (pgs_prim_state.h) with its LOD so biased;
 * @tex its texture's. A LOD the game fixes stands, and that of a texture
 * magnified without filtering, which nearer its largest level would show
 * its texels. */
uint32_t pgs_upscaler_lod(uint32_t tex, uint32_t tex2, int bias);

/* What the frontend's upscaler asks of a frame, in render pixels */
typedef struct pgs_upscaler_range
{
	uint32_t want_width;
	uint32_t min_width, min_height, max_width, max_height;
} pgs_upscaler_range;

/* The factor (log2, 0 to @max_log2) to draw frames of @width x @height
 * at: of those that fit the one nearest the width wanted, the larger of
 * two as near; @current stands while it fits. -1: none fits. */
int pgs_upscaler_factor(const pgs_upscaler_range *range, uint32_t width, uint32_t height, int max_log2, int current);

#ifdef __cplusplus
}
#endif

#endif
