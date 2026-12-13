/* cpu_features_get() for tests/isatiers: libretro-common's answer with
 * the bits LRPS2_TEST_SIMD_MASK clears taken away, so one build of the
 * core can be made to choose each multi-ISA tier (and each of the
 * recompilers' ISA paths) in turn. Linked into a test copy of the core
 * only; libretro-common's own function is renamed cpu_features_get_host
 * in that copy's features_cpu.o. */
#include <stdint.h>
#include <stdlib.h>

uint64_t cpu_features_get_host(void);

uint64_t cpu_features_get(void)
{
   static uint64_t mask;
   static int done;
   if (!done)
   {
      const char *s = getenv("LRPS2_TEST_SIMD_MASK");
      mask = cpu_features_get_host();
      if (s)
         mask &= (uint64_t)strtoul(s, NULL, 0);
      done = 1;
   }
   return mask;
}
