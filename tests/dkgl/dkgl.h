/* deko3d on a desktop OpenGL, for the tests: dkgl.c. */
#ifndef DKGL_H
#define DKGL_H

#include <stdint.h>
#include <libretro_deko3d.h>

/* The GL context is current on this thread, and gives its entry points by
 * get_proc; 0 if the context will not do. */
typedef void (*dkgl_proc_t)(void);
int dkgl_open(dkgl_proc_t (*get_proc)(const char*));
void dkgl_close(void);

/* The frontend's half of libretro_deko3d.h, on the device above, with
 * three sync indices */
struct retro_hw_render_interface_deko3d* dkgl_interface(void);
/* As RetroArch does before the context is destroyed: every image it was
 * given is let go of, and it draws nothing more */
void dkgl_frontend_idle(void);
/* The image it was last given: its size, and its rows top first as RGBA8
 * into rows (malloc'd), or 0 with none */
int dkgl_read_frame(unsigned* w, unsigned* h, unsigned char** rows);

/* What was wrong so far, each thing printed as it is found, and what the
 * device was asked for */
extern unsigned dkgl_failures;
extern unsigned dkgl_draws, dkgl_submissions, dkgl_barriers, dkgl_full_barriers, dkgl_waits;
/* Called with a program (its place in the bank) each time a draw uses it */
extern unsigned char dkgl_program_used[1024];
/* Once set, making a memory block is a failure (the core is playing) */
extern int dkgl_playing;

#endif
