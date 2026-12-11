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
 static const uint32_t crcs[]={0x67454c1eu,0xe84c9242u,0x0dd8941cu,0xd07e8f35u};
 static const uint32_t bases[]={0x3bdc08u,0x3bdb78u,0x3bed58u,0x3bed58u};
 static const uint32_t oldxy[]={0x2406013bu,0x240701a1u};
 static const uint32_t newxy[]={0x2406014bu,0x240701b1u};
 unsigned p,o,m,i;
 for(p=0;p<4;p++)for(o=0;o<3;o++)for(m=0;m<4;m++) {
  memset(ram,0,sizeof(ram));lrps2_patch_manager_display_profile(crcs[p]);
  lrps2_patch_manager_output_request((int)o);lrps2_patch_manager_display_latch(o?(int)m:0);
  for(i=0;i<2;i++){put(bases[p]+8*i,oldxy[i]);put(bases[p]+8*i+4,0xfff0u);}
  writes=0;assert(lrps2_patch_manager_display_apply_boot(crcs[p],ram,sizeof(ram),put));
  for(i=0;i<2;i++)assert(get(bases[p]+8*i)==(o&&m?newxy[i]:oldxy[i]));
  if(!o||!m){assert(!writes);continue;}
  for(i=0;i<2;i++)put(bases[p]+8*i,oldxy[i]);
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)m,ram,sizeof(ram),clear));
  for(i=0;i<2;i++){assert(get(bases[p]+8*i)==newxy[i]);assert(get(bases[p]+8*i+4)==0xfff0u);}
  writes=0;assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)m,ram,sizeof(ram),clear));assert(!writes);
  put(bases[p],oldxy[0]);put(bases[p]+8,0xdeadbeefu);writes=0;
  assert(!lrps2_patch_manager_display_resume(p==0?1:-1,(int)m,ram,sizeof(ram),clear));
  assert(!writes&&get(bases[p])==oldxy[0]);
 }
 return 0;
}
