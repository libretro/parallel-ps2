#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
static unsigned char ram[0x00800000];
static unsigned writes;
static void write_word(uint32_t a,uint32_t v) { assert(a+4<=sizeof(ram));memcpy(ram+a,&v,4);writes++; }
static void clear_code(uint32_t a,uint32_t n) { assert(a+n<=sizeof(ram));writes++; }
static uint32_t read_word(uint32_t a) { uint32_t v;memcpy(&v,ram+a,4);return v; }
static uint32_t find(const lrps2_patch_write_t* p,size_t n,uint32_t a)
{
 size_t i;for(i=0;i<n;i++)if(p[i].address==a)return p[i].value;
 assert(0);return 0;
}
int main(void)
{
 static const uint32_t crc[2]={0x0dd8941cu,0xd07e8f35u};unsigned c,mode;size_t n;
 const lrps2_patch_write_t* p;
 assert(!lrps2_patch_manager_display_supported("SCES-50001",0x67454c1eu));
 assert(!lrps2_patch_manager_display_supported("SLUS-20001",crc[0]));
 for(c=0;c<2;c++) {
  assert(lrps2_patch_manager_display_supported("SCES-50001",crc[c]));
  lrps2_patch_manager_display_profile(crc[c]);
  for(mode=1;mode<=3;mode++) {
   lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);lrps2_patch_manager_display_latch((int)mode);
   assert(lrps2_patch_manager_display_pal_movie_rows());
   assert(lrps2_patch_manager_display_crc_compatible(crc[c]));
   assert(!lrps2_patch_manager_display_crc_compatible(crc[1-c]));
   assert(!lrps2_patch_manager_display_crc_compatible(0x67454c1eu));

   p=lrps2_patch_manager_display_boot(-1,(int)mode,&n);assert(p && n>=109);
   {size_t j;int found=0;for(j=0;j<n;j++)if(p[j].address==0x0039DE30u){assert(p[j].value==0x24070200u);found++;}assert(found==1);}
   assert(find(p,n,0x3993bcu)==0x0000282du);
   assert(lrps2_patch_manager_display_output_word(0x3993c4u,find(p,n,0x3993c4u))==0x24060050u);
   assert(lrps2_patch_manager_display_output_word(0x3f7cfcu,find(p,n,0x3f7cfcu))==0x26450023u);
   assert(lrps2_patch_manager_display_output_word(0x3f7d24u,find(p,n,0x3f7d24u))==0x64e300d8u);
   assert(find(p,n,0x399550u)==0x240701e0u);
   assert(find(p,n,0x399580u)==0x240701e0u);
   assert(find(p,n,0x3995a8u)==0x240701e0u);
   if(mode==3) {
    uint32_t frame=find(p,n,0x46f550u),tex=find(p,n,0x356c38u);
    assert((frame&511u)==220u);
    assert((tex&16383u)==(frame&511u)*32u);
    assert(tex==0x34e71b80u);
   }
   p=lrps2_patch_manager_display_periodic(-1,(int)mode,&n);assert(p && n==16);
   lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);lrps2_patch_manager_display_latch((int)mode);
   assert(lrps2_patch_manager_display_pal_movie_rows());
   assert(lrps2_patch_manager_display_output_word(0x3993c4u,0x2406001au)==0x2406001au);
  }
  lrps2_patch_manager_display_latch(3);
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);lrps2_patch_manager_display_latch(3);
  memset(ram,0,sizeof(ram));writes=0;
  assert(!lrps2_patch_manager_display_apply_boot(crc[c],ram,0,write_word));assert(!writes);
  assert(lrps2_patch_manager_display_apply_boot(crc[c],ram,sizeof(ram),write_word));assert(writes);
  assert(read_word(0x3993c4u)==0x24060050u && read_word(0x356c38u)==0x34e71b80u);
  writes=0;assert(lrps2_patch_manager_display_apply_boot(crc[c],ram,sizeof(ram),write_word));assert(!writes);
  assert(lrps2_patch_manager_display_apply_periodic(crc[c],ram,sizeof(ram),write_word));
  writes=0;assert(lrps2_patch_manager_display_apply_periodic(crc[c],ram,sizeof(ram),write_word));assert(!writes);
  write_word(0x511454u,0x1234u);writes=0;
  assert(lrps2_patch_manager_display_apply_periodic(crc[c],ram,sizeof(ram),write_word));assert(!writes && read_word(0x511454u)==0x1234u);
  assert(lrps2_patch_manager_display_resume(-1,3,ram,sizeof(ram),clear_code));
  write_word(0x0039DE30u,0x240701E0u);writes=0;
  assert(!lrps2_patch_manager_display_resume(-1,3,ram,sizeof(ram),clear_code));
  assert(!writes && read_word(0x0039DE30u)==0x240701E0u);
  write_word(0x0039DE30u,0x24070200u);
  lrps2_patch_manager_display_latch(0);
  assert(!lrps2_patch_manager_display_pal_movie_rows());
  assert(lrps2_patch_manager_display_apply_boot(crc[c],NULL,0,NULL));
  assert(lrps2_patch_manager_display_apply_periodic(crc[c],NULL,0,NULL));
  assert(!lrps2_patch_manager_display_boot(-1,0,&n) && !n);
 }
 lrps2_patch_manager_display_profile(0);lrps2_patch_manager_display_latch(0);
  assert(!lrps2_patch_manager_display_pal_movie_rows());
 assert(!lrps2_patch_manager_display_boot(-1,1,&n) && !n);
 lrps2_patch_manager_display_profile(0x67454c1eu);lrps2_patch_manager_display_latch(3);
 assert(!lrps2_patch_manager_display_pal_movie_rows());
 lrps2_patch_manager_display_profile(0);lrps2_patch_manager_display_latch(3);
 assert(!lrps2_patch_manager_display_pal_movie_rows());
 puts("paldisplay: per-build display tables, full height, CRT selection, shadow placement and OFF policy ok");
 return 0;
}
