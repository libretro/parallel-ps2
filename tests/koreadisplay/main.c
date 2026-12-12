#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#include "../../patch_manager/ttt/korea_display_native448.h"
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))
static unsigned char ram[0x400000];
static unsigned writes;
static void write_word(uint32_t address,uint32_t value){assert(address+4u<=sizeof(ram));memcpy(ram+address,&value,4);writes++;}
static void clear_word(uint32_t address,uint32_t bytes){assert(address+bytes<=sizeof(ram));}
static void seed(void){size_t i;memset(ram,0xa5,sizeof(ram));for(i=0;i<COUNT(ttt_korea_display_native448_off);i++){const lrps2_patch_write_t*p=&ttt_korea_display_native448_off[i];memcpy(ram+p->address,&p->value,4);}writes=0;}
int main(void){size_t i,n;int output,mode;uint32_t value;const lrps2_patch_write_t*p;
 assert(lrps2_patch_manager_display_supported("SCPS-56002",0xd73a8856u));
 assert(!lrps2_patch_manager_display_supported("SLUS-20001",0xd73a8856u));
 assert(!lrps2_patch_manager_display_supported("SCPS-56002",0x67454c1eu));
 assert(lrps2_patch_manager_find("SCPS-56002",0xd73a8856u)>=0);
 lrps2_patch_manager_display_profile(0xd73a8856u);
 assert(COUNT(ttt_korea_display_native448_on)==19u);
 for(output=LRPS2_DISPLAY_OUTPUT_CABLE;output<=LRPS2_DISPLAY_OUTPUT_VESA;output++)for(mode=1;mode<=3;mode++){
  lrps2_patch_manager_output_request(output);lrps2_patch_manager_display_latch(mode);
  assert(lrps2_patch_manager_display_select(mode,1,1,1)==LRPS2_PATCH_DISPLAY_AUTO);
  assert(lrps2_patch_manager_display_active()==LRPS2_PATCH_DISPLAY_AUTO);
  assert(lrps2_patch_manager_output_active()==output);
  seed();assert(lrps2_patch_manager_display_apply_boot(0xd73a8856u,ram,sizeof(ram),write_word));assert(writes==19u);
  for(i=0;i<19u;i++){p=&ttt_korea_display_native448_on[i];memcpy(&value,ram+p->address,4);assert(value==lrps2_patch_manager_display_output_word(p->address,p->value));}
  assert(lrps2_patch_manager_display_resume(-1,1,ram,sizeof(ram),clear_word));
  writes=0;assert(lrps2_patch_manager_display_apply_boot(0xd73a8856u,ram,sizeof(ram),write_word));assert(!writes);
  assert(lrps2_patch_manager_display_apply_periodic(0xd73a8856u,ram,sizeof(ram),write_word));assert(!writes);
  assert(!lrps2_patch_manager_display_periodic(-1,mode,&n)&&!n);
  for(i=0;i<19u;i++){
   p=&ttt_korea_display_native448_on[i];ram[p->address]^=1;writes=0;
   assert(!lrps2_patch_manager_display_resume(-1,1,ram,sizeof(ram),clear_word));
   assert(!lrps2_patch_manager_display_apply_boot(0xd73a8856u,ram,sizeof(ram),write_word));assert(!writes);ram[p->address]^=1;
  }
  seed();p=&ttt_korea_display_native448_on[0];value=lrps2_patch_manager_display_output_word(p->address,p->value);memcpy(ram+p->address,&value,4);
  assert(!lrps2_patch_manager_display_apply_boot(0xd73a8856u,ram,sizeof(ram),write_word));assert(!writes);
  seed();assert(!lrps2_patch_manager_display_apply_boot(0xd73a8856u,ram,0x3fa9fbu,write_word));assert(!writes);
 }
 lrps2_patch_manager_display_latch(0);seed();assert(lrps2_patch_manager_display_apply_boot(0xd73a8856u,ram,sizeof(ram),write_word));assert(!writes);
 puts("Korean display: identity, native448 tier fallback, VESA/Cable, complete-install guards and strict resume passed");return 0;}
