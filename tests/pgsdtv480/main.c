#include <assert.h>
#include <string.h>
#include "../../pcsx2/GS/parallel-gs/gs/pgs_crtc_mode.h"
int main(void)
{
 pgs_crtc_mode mode, before;
 unsigned cmod, lc, interlace, lines;
 for(cmod=0;cmod<4;cmod++)for(lc=0;lc<128;lc++)
  for(interlace=0;interlace<2;interlace++)for(lines=0;lines<2048;lines++)
  {
   int ok;
   memset(&mode,0xa5,sizeof(mode));before=mode;
   ok=pgs_crtc_dtv480_mode(cmod,lc,interlace,lines,&mode);
   assert(ok==(cmod==0 && lc==32 && !interlace && (lines==480 || lines==483)));
   if(ok) {
    assert(mode.width==720 && mode.height==480 && mode.divider==2);
    assert(mode.offset_x==116 && mode.offset_y==35);
    assert(232/mode.divider-(unsigned)mode.offset_x==0);
    assert(35-mode.offset_y==0);
    assert(1440/mode.divider==mode.width);
   } else assert(!memcmp(&mode,&before,sizeof(mode)));
  }
 for(cmod=0;cmod<4;cmod++)for(interlace=0;interlace<2;interlace++)for(lines=0;lines<2048;lines++)
 {
  unsigned enabled, circuit;
  for(enabled=0;enabled<2;enabled++)for(circuit=0;circuit<2;circuit++)
  {
   unsigned result = pgs_crtc_pal_movie_height(enabled,480,cmod,interlace,!circuit,lines,circuit,lines);
   assert(result == (enabled && !cmod && !interlace && lines == 511 ? 512u : 480u));
   assert(pgs_crtc_pal_movie_height(enabled,576,cmod,interlace,1,lines,1,lines)==576u);
  }
 }
 return 0;
}
