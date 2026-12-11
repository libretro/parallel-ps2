#include <assert.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#include "../../patch_manager/ttt/usa1_display_resume.h"
static unsigned char ram[0x00800000];
static unsigned writes;
static void put(uint32_t a,uint32_t v) { assert(a+4<=sizeof(ram));memcpy(ram+a,&v,4);writes++; }
static void clear(uint32_t a,uint32_t n) { assert(n==4 && a+n<=sizeof(ram));writes++; }
static uint32_t get(uint32_t a) { uint32_t v;memcpy(&v,ram+a,4);return v; }
int main(void)
{
 unsigned mode;size_t n,i;const lrps2_patch_write_t* words;
 assert(lrps2_patch_manager_display_supported("SLUS-20001",0xe84c9242u));
 assert(!lrps2_patch_manager_display_supported("SCES-50001",0xe84c9242u));
 lrps2_patch_manager_display_profile(0xe84c9242u);
 for(mode=1;mode<=3;mode++) {
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);lrps2_patch_manager_display_latch((int)mode);
  assert(!lrps2_patch_manager_display_crc_compatible(0x67454c1eu));
  memset(ram,0,sizeof(ram));writes=0;
  assert(!lrps2_patch_manager_display_apply_boot(0xe84c9242u,ram,0,put) && !writes);
  assert(lrps2_patch_manager_display_apply_boot(0xe84c9242u,ram,sizeof(ram),put) && writes);
  assert(get(0x3988ccu)==0x24060050u);
  assert(get(0x3f6aacu)==0x26450023u && get(0x3f6ad4u)==0x64e300e8u);
  if(mode==3)assert(get(0x46b0a0u)==0x0a0800d2u && get(0x356be0u)==0x34e71a40u);
  writes=0;assert(lrps2_patch_manager_display_apply_boot(0xe84c9242u,ram,sizeof(ram),put) && !writes);
  assert(lrps2_patch_manager_display_apply_periodic(0xe84c9242u,ram,sizeof(ram),put));
  put(0x50cfd4u,0x1234u);writes=0;
  assert(lrps2_patch_manager_display_apply_periodic(0xe84c9242u,ram,sizeof(ram),put) && !writes && get(0x50cfd4u)==0x1234u);
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);lrps2_patch_manager_display_latch((int)mode);
  assert(lrps2_patch_manager_display_apply_boot(0xe84c9242u,ram,sizeof(ram),put));assert(get(0x3988ccu)==0x2406001au);
  words=lrps2_patch_manager_display_boot(-1,(int)mode,&n);assert(words && n>=109);
  for(i=0;i<sizeof(ttt_usa1_display_resume_words)/sizeof(ttt_usa1_display_resume_words[0]);i++)put(ttt_usa1_display_resume_words[i].address,ttt_usa1_display_resume_words[i].original);
  writes=0;assert(lrps2_patch_manager_display_resume(-1,(int)mode,ram,sizeof(ram),clear) && writes);
  writes=0;assert(lrps2_patch_manager_display_resume(-1,(int)mode,ram,sizeof(ram),clear) && !writes);
  put(ttt_usa1_display_resume_words[0].address,0xdeadbeefu);writes=0;
  assert(!lrps2_patch_manager_display_resume(-1,(int)mode,ram,sizeof(ram),clear) && !writes);
 }
 lrps2_patch_manager_display_latch(0);writes=0;
 assert(lrps2_patch_manager_display_apply_boot(0xe84c9242u,0,0,0) && !writes);
 return 0;
}
