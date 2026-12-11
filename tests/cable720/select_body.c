#include <assert.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
static unsigned char ram[0x00800000];
static unsigned writes;
static void put(uint32_t a,uint32_t v){assert(a<=sizeof(ram)-4u);memcpy(ram+a,&v,4);writes++;}
static uint32_t get(uint32_t a){uint32_t v;memcpy(&v,ram+a,4);return v;}
static void clear(uint32_t a,uint32_t n){assert(a<=sizeof(ram)-n);writes++;}
int main(void)
{
 static const uint32_t profiles[][6]={
 {0x67454C1Eu,0x003AF9A4u,0xAF8096D0u,0x005F5C20u,0x005F67C0u,0x0034D2ECu},
 {0xE84C9242u,0x003AF8ECu,0xAF8096D0u,0x005F5B20u,0x005F66C0u,0x0034D294u},
 {0x0DD8941Cu,0x003B0404u,0xAF8096C8u,0x005F9B20u,0x005FA6B8u,0x0034D2ECu},
 {0xD07E8F35u,0x003B0404u,0xAF8096C8u,0x005F9B20u,0x005FA6B8u,0x0034D2ECu},
 };
 unsigned p, output, enhancement, screen;
 for(p=0;p<4;p++)for(output=0;output<3;output++)for(enhancement=0;enhancement<=3;enhancement++)
 {
  const uint32_t* r=profiles[p];
  memset(ram,0,sizeof(ram));
  lrps2_patch_manager_display_profile(r[0]);
  lrps2_patch_manager_output_request((int)output);
  lrps2_patch_manager_display_latch(output?(int)enhancement:0);
  put(r[1],r[2]|0x20000u);writes=0;
  assert(lrps2_patch_manager_display_apply_boot(r[0],ram,sizeof(ram),put));
  if(!output||!enhancement){assert(!writes&&get(r[1])==(r[2]|0x20000u));continue;}
  assert(get(r[1])==r[2]);
  assert(get(r[5])==0x0000282Du);
  for(screen=0;screen<=16;screen++)
  {
   put(r[3],screen);put(r[4],1);
   assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)enhancement,ram,sizeof(ram),clear));
   assert(get(r[4])==(screen==5?0u:1u));
   writes=0;
   assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)enhancement,ram,sizeof(ram),clear));
   assert(!writes);
  }
  /* Old enhanced states migrate the instruction and its latched flag. */
  put(r[1],r[2]|0x20000u);put(r[3],5);put(r[4],1);
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)enhancement,ram,sizeof(ram),clear));
  assert(get(r[1])==r[2]&&!get(r[4]));
  put(r[4],0xdeadbeefu);writes=0;
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)enhancement,ram,sizeof(ram),clear));
  assert(!writes&&get(r[4])==0xdeadbeefu);
  put(r[1],0xdeadbeefu);writes=0;
  assert(!lrps2_patch_manager_display_resume(p==0?1:-1,(int)enhancement,ram,sizeof(ram),clear));
  assert(!writes);
 }
 return 0;
}
