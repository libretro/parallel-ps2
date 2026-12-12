/* Exact Korean retail FPS hooks, checked before choosing cadence. */
#ifndef TTT_FPS_BOOT_FINGERPRINTS_H
#define TTT_FPS_BOOT_FINGERPRINTS_H
#include "Elfheader.h"
static const elf_word_fingerprint ttt_korea_fps_boot_words[]={
 {0x00357E88u,0x0C0E6DD8u},
 {0x003581A4u,0x0C0E6616u},
 {0x003581ACu,0x0C0D62F2u},
 {0x003581B4u,0x0C0EFB56u},
 {0x003581BCu,0x0C0D7264u},
 {0x003581C4u,0x0C0EC760u},
 {0x003581CCu,0x87838B30u},
 {0x00358308u,0x0C0D5F34u},
 {0x00358344u,0x0C0DD89Au},
 {0x0035835Cu,0x0C0D7E46u},
 {0x003A0830u,0x27BDFFD0u},
 {0x003A0834u,0x3C031200u},
 {0x003A085Cu,0xDC620000u},
 {0x003A0860u,0x0002137Au},
};
static const elf_word_profile ttt_fps_boot_profiles[]={
 {0xD73A8856u,ttt_korea_fps_boot_words,sizeof(ttt_korea_fps_boot_words)/sizeof(ttt_korea_fps_boot_words[0])}
};
#endif
