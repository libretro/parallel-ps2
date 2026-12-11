#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
static unsigned char ram[0xc00000];
static unsigned writes;
static void put(uint32_t a,uint32_t v){assert(a<=sizeof(ram)-4u);memcpy(ram+a,&v,4);writes++;}
static uint32_t get(uint32_t a){uint32_t v;memcpy(&v,ram+a,4);return v;}
#ifndef TTT_FMV_CONSTRUCTOR_ONLY
static void clear(uint32_t a,uint32_t n){assert(a<=sizeof(ram)-n);writes++;}
#endif
static const uint32_t setup[28]={0x8006,0x10000000,14,0,1,0,26,0,
 0x010a0000,0,76,0,0,0,71,0,0x02cf0000,0x01c00000,64,0,0,0,24,0,5,0,8,0};
int main(void)
{
 static const uint32_t profiles[][4]={
 {0x67454c1eu,0x39d494u,0x8bf040u,0x5f5c20u},
 {0xe84c9242u,0x39d40cu,0x8bef40u,0x5f5b20u},
 {0x0dd8941cu,0x39df24u,0x8c2f40u,0x5f9b20u},
 {0xd07e8f35u,0x39df24u,0x8c2f40u,0x5f9b20u}};
 unsigned p,o,m;
#ifndef TTT_FMV_CONSTRUCTOR_ONLY
 unsigned k;
 const unsigned char* packet;
 unsigned char before[112],expected[112];
#endif
 for(p=0;p<4;p++)for(o=0;o<3;o++)for(m=0;m<4;m++) {
  const uint32_t* r=profiles[p];
  memset(ram,0,sizeof(ram));put(r[1],0x00063183u);put(r[3],2u);
  memcpy(ram+r[2],setup,sizeof(setup));
  lrps2_patch_manager_display_profile(r[0]);lrps2_patch_manager_output_request((int)o);
  lrps2_patch_manager_display_latch(o?(int)m:0);writes=0;
  assert(lrps2_patch_manager_display_apply_boot(r[0],ram,sizeof(ram),put));
  assert(get(r[1])==(o==LRPS2_DISPLAY_OUTPUT_CABLE&&m?0x2406000cu:0x00063183u));
#ifndef TTT_FMV_CONSTRUCTOR_ONLY
  if(o!=LRPS2_DISPLAY_OUTPUT_CABLE||!m) {
   assert(get(r[1])==0x00063183u);
   writes=0;assert(!lrps2_patch_manager_display_movie_resume(ram,sizeof(ram),1,clear));assert(!writes);continue;
  }
  assert(get(r[1])==0x2406000cu);
  /* An old complete Cable code prefix upgrades its one known original
   * instruction; unknown code rejects before even that first repair. */
  put(r[1],0xdeadbeefu);writes=0;
  assert(!lrps2_patch_manager_display_resume(p==0?1:-1,(int)m,ram,sizeof(ram),clear));assert(!writes);
  put(r[1],0x00063183u);writes=0;
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)m,ram,sizeof(ram),clear));
  assert(get(r[1])==0x2406000cu&&writes==1);
  writes=0;assert(!lrps2_patch_manager_display_movie_resume(ram,sizeof(ram),0,clear));assert(!writes);
  assert(!lrps2_patch_manager_display_movie_resume(ram,r[2]+111u,1,clear));assert(!writes);
  put(r[3],5);writes=0;assert(!lrps2_patch_manager_display_movie_resume(ram,sizeof(ram),1,clear));assert(!writes);put(r[3],2);
  /* Exact packet signature, including register addresses and controls.
   * Y is independently bounded and preserved. */
  for(k=0;k<28;k++) {
   memcpy(ram+r[2],setup,sizeof(setup));put(r[2]+4*k,setup[k]^1u);
   memcpy(before,ram+r[2],sizeof(before));writes=0;
   assert(!lrps2_patch_manager_display_movie_resume(ram,sizeof(ram),1,clear));
   assert(!writes&&!memcmp(before,ram+r[2],sizeof(before)));
  }
  memcpy(ram+r[2],setup,sizeof(setup));memcpy(expected,setup,sizeof(expected));
  {uint32_t pitch=0x010c0000u;memcpy(expected+32,&pitch,4);}
  writes=0;packet=lrps2_patch_manager_display_movie_resume(ram,sizeof(ram),1,clear);
  assert(packet==ram+r[2]&&writes==1&&!memcmp(packet,expected,sizeof(expected)));
  writes=0;assert(!lrps2_patch_manager_display_movie_resume(ram,sizeof(ram),1,clear));assert(!writes);
#endif
 }
 return 0;
}
