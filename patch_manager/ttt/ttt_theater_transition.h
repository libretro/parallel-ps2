#ifndef TTT_THEATER_TRANSITION_H
#define TTT_THEATER_TRANSITION_H
#include <stdint.h>
#include <string.h>

typedef struct {
 uint32_t crc, pc, label, screen, phase, clear_timer, original[29];
} TttTheaterProfile;

static const TttTheaterProfile ttt_theater_profiles[] = {
#include "ttt_theater_profiles.inc"
};

/* Only the ending setup and stream priming phases, never playback.
 * The immediate loaded just before the retail phase store is the
 * setup phase for this exact revision. */
static inline int ttt_theater_loading(uint32_t crc, const unsigned char *ram, size_t size)
{
 size_t i;
 if (!ram || size < 0x02000000u) return 0;
 for (i=0;i<sizeof(ttt_theater_profiles)/sizeof(ttt_theater_profiles[0]);i++) {
  const TttTheaterProfile *p=ttt_theater_profiles+i;
  uint32_t screen;
  uint16_t phase, setup;
  if (crc!=p->crc) continue;
  memcpy(&screen,ram+p->screen,4);
  memcpy(&phase,ram+p->phase,2);
  setup=(uint16_t)p->original[26];
  return screen==13 && (phase==setup || phase==setup+1) &&
   !memcmp(ram+p->pc-48,p->original,sizeof(p->original)) &&
   !memcmp(ram+p->label,"%F%S%H%V%cLOADING...",21);
 }
 return 0;
}

/* Called only with EE execution stopped. Never replace a live branch pair. */
static int ttt_theater_transition(uint32_t crc, const unsigned char *ram, size_t size,
 int enabled, uint32_t pc, uint32_t epc, void (*write_word)(uint32_t,uint32_t))
{
 size_t i;
 uint32_t screen, pair[2];
 uint16_t phase;
 const TttTheaterProfile *p;
 int active, want;
 if (!ram || size < 0x02000000u || !write_word) return 0;
 for (i=0;i<sizeof(ttt_theater_profiles)/sizeof(ttt_theater_profiles[0]);i++)
  if (ttt_theater_profiles[i].crc==crc) break;
 if (i==sizeof(ttt_theater_profiles)/sizeof(ttt_theater_profiles[0])) return 0;
 p=&ttt_theater_profiles[i];
 memcpy(pair,ram+p->pc,sizeof(pair));
 active=pair[0]==0x10000007u && pair[1]==p->clear_timer;
 memcpy(&screen,ram+p->screen,4);
 memcpy(&phase,ram+p->phase,2);
 want=enabled && screen==13 && phase==1;
 if (active==want || (!active && memcmp(pair,p->original+12,8)) ||
     memcmp(ram+p->pc-48,p->original,48) ||
     memcmp(ram+p->pc+8,p->original+14,60) ||
     memcmp(ram+p->label,"%F%S%H%V%cLOADING...",21)) return 0;
 if ((pc&0x1fffffffu)-p->pc<8u || (epc&0x1fffffffu)-p->pc<8u) return 0;
 /* Branch to the retail timer read. The delay slot sets the timer to
    zero so the native decrement, callback and next phase run once. */
 write_word(p->pc+4,want?p->clear_timer:p->original[13]);
 write_word(p->pc,want?0x10000007u:p->original[12]);
 return want?1:-1;
}
#endif
