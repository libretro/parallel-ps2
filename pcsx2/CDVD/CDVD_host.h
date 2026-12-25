/* What the drive asks of the emulator around it, from C: defined in the
 * C++ units named. C89. */
#pragma once

#include "../../common/Pcsx2Defs.h"
#include "../VMHost.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The fast-boot option (libretro/main.c). */
bool host_option_fast_boot(void);

/* What the console's clock is set to at a reset (libretro/main.c). */
enum host_clock
{
	HOST_CLOCK_NONE = 0, /* the frontend has none: the host's            */
	HOST_CLOCK_START,    /* *utc, the frontend's as the content was loaded */
	HOST_CLOCK_RUNNING   /* a later reset: it runs on                    */
};
int host_clock_at_reset(int64_t* utc);

#ifdef __cplusplus
}
#endif
