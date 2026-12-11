#ifndef LRPS2_TTT_POSE_NATIVE_H
#define LRPS2_TTT_POSE_NATIVE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C"
{
#endif
   /* The ordinary CPU owns this nullable hook; standalone CPU tests need no
    * libretro implementation. Installed only for a supported active FPS patch.
    */
   extern void (*lrps2_ttt_pose_write_range)(uint32_t, uint32_t);
   extern uint32_t (*lrps2_ttt_pose_break_hook)(uint32_t, uint32_t,
                                                unsigned char *, size_t);
   /* Configure while the EE is quiescent; the EE owns all calls during play. */
   void lrps2_ttt_pose_profile(uint32_t crc);
   void lrps2_ttt_pose_configure(int supported, int enabled);
   uint32_t lrps2_ttt_pose_patch_word(uint32_t address, uint32_t word);
   /* pc is the advanced EE PC, as passed to intBREAK. Zero means normal BREAK.
    */
   uint32_t lrps2_ttt_pose_service(uint32_t pc, uint32_t code,
                                   unsigned char *ram, size_t size);
#ifdef __cplusplus
}
#endif
#endif
