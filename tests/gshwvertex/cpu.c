/* cpu_features_get for this harness: the SSE2 build of GSRendererHWVertex.c
 * asks it whether SSSE3's byte shuffle may expand line indices. It says yes
 * unless GSHWVERTEX_NO_SSSE3 is set, so the same build runs both the SSSE3
 * shuffle and SSE2's word shuffles against the reference. */
#include <stdlib.h>
#include <stdint.h>
#include <libretro.h>

uint64_t cpu_features_get(void)
{
	return getenv("GSHWVERTEX_NO_SSSE3") ? (uint64_t)RETRO_SIMD_SSE2
	                                     : (uint64_t)(RETRO_SIMD_SSE2 | RETRO_SIMD_SSSE3);
}
