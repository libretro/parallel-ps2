/* libounce has no <sys/mman.h>: a Switch 2 unit that reaches for it does
 * not build there, and does not build here. */
#error "<sys/mman.h> is not in libounce; gate it, or go through libretro-common's memmap.h"
