#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/ttt/fast_io_early_jp.h"
static unsigned char image[0x11edd4];
static void put(uint32_t off,uint32_t v){memcpy(image+off,&v,4);}
int main(void)
{
 unsigned i;uint32_t check,limit;TttEarlyJpFastIO layout;TttFastIOProfile profile;
 assert(!ttt_early_jp_fastio_layout(0x06979f19u));
 for(i=0;i<2;i++){
  layout=ttt_early_jp_fastio_layouts[i];profile=*layout.profile;layout.profile=&profile;
  memset(image,0,sizeof(image));profile.nhi=profile.nlo=profile.nj26=profile.nr32=profile.nimports=profile.nstubs=0;
  put(layout.check,0x28430081u);put(layout.limit,0x24020080u);
  profile.hash=ttt_fastio_fingerprint_geometry_words(image,0,&profile,0,layout.check,layout.limit,0x28430081u,0x24020080u);
  assert(ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,1,&check,&limit));
  assert(check==(i?0x28430091u:0x28430089u) && limit==(i?0x24020090u:0x24020088u) && ttt_fastio_word(image+layout.check)==0x28430081u);
  put(layout.check,check);put(layout.limit,limit);
  assert(ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,0,&check,&limit));assert(check==0x28430081u && limit==0x24020080u);
  image[layout.mode]=1;assert(ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,1,&check,&limit));assert(check==0x28430081u);
  image[layout.mode]=0;put(layout.limit,0x24020080u);assert(!ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,1,&check,&limit));
  put(layout.limit,0x24020090u);image[16]^=1;assert(!ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,0,&check,&limit));image[16]^=1;
  put(layout.check,0x28430091u);put(layout.limit,0x24020090u);
  assert(ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,1,&check,&limit));
  assert(limit==(i?0x24020090u:0x24020088u));
  put(layout.check,0x28430089u);
  assert(!ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,0,&check,&limit));
  put(layout.limit,0x24020088u);
  assert(ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,0,&check,&limit)==(i==0));
  image[16]^=1;
  assert(!ttt_early_jp_fastio_plan(image,0,sizeof(image),&layout,0,&check,&limit));
  image[16]^=1;
  assert(!ttt_early_jp_fastio_plan(image,0,layout.module_size-1,&layout,1,&check,&limit));
  assert(!ttt_early_jp_fastio_plan(NULL,0,sizeof(image),&layout,1,&check,&limit));
 }
 puts("earlyjpfastio: independent layouts, canonical registers, full fingerprint, partial patches, mode and bounds passed");return 0;
}
