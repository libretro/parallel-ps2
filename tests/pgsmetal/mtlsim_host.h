#ifndef MTLSIM_HOST_H
#define MTLSIM_HOST_H

/* What a host has of the stand-in for Metal (mtlsim.h) */
#include <objc/message.h>

id mtlsim_device(void);
/* false: not a texture a frontend could show */
int mtlsim_texture_size(id texture, unsigned *w, unsigned *h);
/* objects nobody let go of */
unsigned mtlsim_alive(void);
/* rules broken, and what was done */
extern unsigned mtlsim_errors, mtlsim_waits, mtlsim_passes, mtlsim_draws, mtlsim_pipelines;

#endif
