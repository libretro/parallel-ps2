#ifndef LRPS2_TTT_CACHE_LOADER_H
#define LRPS2_TTT_CACHE_LOADER_H
#include <stddef.h>
#include <stdint.h>
#define TTT_CACHE_LOADER_BREAK 0x00EEC10Du
#ifdef __cplusplus
extern "C" {
#endif
/* The EE CPU owns this callback; configuration happens while it is parked. */
extern void (*lrps2_ttt_cache_loader_hook)(uint32_t,uint32_t,uint32_t,uint32_t,unsigned char*,size_t);
void lrps2_ttt_cache_loader_configure(uint32_t crc,int enabled);
int lrps2_ttt_cache_loader_patch(uint32_t crc,uint32_t* address,uint32_t* value);
#ifdef __cplusplus
}
#endif
#endif
