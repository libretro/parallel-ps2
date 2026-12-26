/* mtlsim.h: a stand-in for Metal and the Objective-C runtime, for
 * tests/mtlrender.
 *
 * There is no Mac here. mtlsim.c takes the messages the Metal renderer
 * (pcsx2/GS/Renderers/Metal) sends, holds them to what Metal asks of its
 * caller - who owns an object and for how long, what a pass, a pipeline
 * state and a draw have to agree on, what has to be bound, what a copy may
 * span, what a texture may be while it is drawn into - and does what comes
 * of them in software, by running the shaders: air_native.py turns the AIR
 * of the renderer's bank, the very bytes the core hands to
 * newLibraryWithData:, into this machine's code. Whether Apple's Metal
 * takes that AIR only shows on a Mac.
 *
 * Command buffers run in the order they were committed, as late as the
 * frontend says or somebody waits: what one reads is read when it runs.
 * The GPU played is one of Apple's, which draws in tiles and has the colour
 * attachment to read, or another, which has texture barriers. Pipeline
 * states may be made on any thread; the rest is one thread's at a time.
 * x86-64 only. */
#ifndef MTLSIM_H
#define MTLSIM_H

#include <stddef.h>
#include <objc/runtime.h>

id MTLCreateSystemDefaultDevice(void);

/* a rule was broken: said once, counted, and the run fails */
void mtlsim_error(const char* fmt, ...);
extern unsigned mtlsim_errors;
/* the GPU gets to all but the newest `lag` command buffers */
void mtlsim_advance(id queue, unsigned lag);
/* objects made and not yet let go of, by anyone */
unsigned mtlsim_alive(void);
/* times a command buffer was waited for; passes and draws run; pipeline
 * states made, and those of them made while mtlsim_playing is set, by the
 * thread that set it */
extern unsigned mtlsim_waits, mtlsim_passes, mtlsim_draws, mtlsim_pipelines, mtlsim_pipelines_playing;
void mtlsim_play(int playing);
/* What the GPU is: 1 of Apple's (as it is to begin with), 0 another */
extern int mtlsim_apple;
extern int mtlsim_old, mtlsim_one_colour; /* no AIR 2.0; pipeline states with a second colour refused */
/* The colour attachment as a fragment reads it: 0 as it should, 1 its
 * functions refused, 2 as it was when the pass began */
extern int mtlsim_fetch;
/* The other GPU's texture barriers are there (they are) */
extern int mtlsim_barriers;
/* A texture's first level, RGBA8, copied by rows: 0 if it is not one. The
 * queue has to have been advanced. */
int mtlsim_texture_read(id texture, unsigned* w, unsigned* h, unsigned char** rgba);
/* what a frame handed over has to be: 1 when it is */
int mtlsim_shown_ok(id texture);

/* --- what air_native.py makes of the shaders (air_native.c) ------------ */
enum
{
	MTLSIM_VARYING = 1,  /* name; comps; flags */
	MTLSIM_POSITION,
	MTLSIM_POINT_SIZE,
	MTLSIM_VERTEX_ID,
	MTLSIM_BUFFER,       /* index */
	MTLSIM_TEXTURE,      /* index */
	MTLSIM_SAMPLER,      /* index */
	MTLSIM_TARGET,       /* index: which of the two colours; flags. An argument: the attachment read */
	MTLSIM_DEPTH
};
enum
{
	MTLSIM_INTEGER = 1,
	MTLSIM_FLAT = 2
};

typedef struct mtlsim_arg
{
	int kind, index, comps, flags;
	const char* name;
} mtlsim_arg_t;

typedef struct mtlsim_function
{
	const char* name;
	int fragment;
	/* values 16 bytes apart, the resources' pointers, the results 16
	 * bytes apart */
	void (*run)(const float* in, void* const* res, float* out);
	const mtlsim_arg_t *args, *outs;
	unsigned num_args, num_outs;
	unsigned library;
} mtlsim_function_t;

extern const mtlsim_function_t mtlsim_functions[];
extern const unsigned mtlsim_num_functions;
/* the libraries they are in, as the core hands them over */
typedef struct mtlsim_library
{
	unsigned size, hash;
} mtlsim_library_t;
extern const mtlsim_library_t mtlsim_libraries[];
extern const unsigned mtlsim_num_libraries;

/* called by the shaders */
void mtlsim_sample(const void* texture, const void* sampler, float u, float v, int given, float level, float* out);
void mtlsim_read(const void* texture, int x, int y, int level, float* out);
int mtlsim_size(const void* texture, int side, int level);
void mtlsim_derivative(int down, float x, float y, float* out);
void mtlsim_discard(void);

#endif
