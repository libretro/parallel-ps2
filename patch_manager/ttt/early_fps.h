#ifndef LRPS2_TTT_EARLY_FPS_H
#define LRPS2_TTT_EARLY_FPS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int lrps2_ttt_early_fps_supported(uint32_t crc);
int lrps2_ttt_early_fps_state_preflight(uint32_t crc,unsigned fps,const void *ram,size_t size);
int lrps2_ttt_early_fps_boot_preflight(uint32_t crc,unsigned fps,const void *ram,size_t size);
int lrps2_ttt_early_fps_apply(uint32_t crc,unsigned fps,const unsigned char *ram,size_t size,
 void (*write_word)(uint32_t address,uint32_t value),int boot);
#ifdef __cplusplus
}
#endif
#endif
