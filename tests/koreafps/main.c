#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "patch_manager/patch_manager.h"
#include "patch_manager/ttt/korea_fps_patches.h"
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))
#define CRC 0xD73A8856u
static unsigned char *ram;
static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
 printf("koreafps line %d: %s\n",__LINE__,#c); } } while (0)
static uint32_t read_word(uint32_t a)
{ uint32_t w; memcpy(&w,ram+a,4u); return w; }
static void put(uint32_t a,uint32_t w) { memcpy(ram+a,&w,4u); }
static int valid(unsigned fps)
{ return lrps2_patch_manager_ttt_fps_state_preflight(CRC,fps,ram,0x2000000u); }
static void install(const lrps2_patch_write_t *p,size_t n,int native)
{
 size_t i;
 memset(ram,0,0x2000000u);
 for(i=0;i<n;i++)put(p[i].address,p[i].value);
 if(native)
 {
  put(0x357E88u,0x0C03E902u);
  put(0xF84D8u,0x0803E903u);
  put(0xF8D80u,0x0803E903u);
 }
}
static void corrupt_every_word(const lrps2_patch_write_t *p,size_t n,unsigned fps)
{
 size_t i;
 uint32_t old;
 for(i=0;i<n;i++)
 {
  old=read_word(p[i].address);
  put(p[i].address,old^0x80000000u);
  CHECK(!valid(fps));
  put(p[i].address,old);
 }
}
int main(void)
{
 size_t i,j;
 static const uint32_t first[]={0xDC620000u,0x3C020010u,0x8E020018u};
 static const uint32_t second[]={0x0002137Au,0x8C42FF38u,0};
 uint32_t old;
 ram=(unsigned char*)malloc(0x2000000u);
 if(!ram)return 2;
 CHECK(lrps2_patch_manager_ttt_fps_state_preflight(0,120,NULL,0));
 CHECK(!lrps2_patch_manager_ttt_fps_state_preflight(CRC,120,NULL,0));
 lrps2_patch_manager_ttt_fps_boot_profile(0);
 CHECK(!lrps2_patch_manager_ttt_fps_boot_verified(CRC));
 CHECK(lrps2_patch_manager_ttt_fps_boot_verified(0x67454C1Eu));
 install(ttt_korea_off,COUNT(ttt_korea_off),0);
 CHECK(valid(0)); /* Stock state remains usable with independent features. */
 lrps2_patch_manager_ttt_fps_boot_profile(CRC);
 CHECK(lrps2_patch_manager_ttt_fps_boot_verified(CRC));
 CHECK(valid(120));
 put(0xFFF00u,60u);CHECK(!valid(120));put(0xFFF00u,0);
 put(0xFC4E0u,1u);CHECK(!valid(120));put(0xFC4E0u,0);
 put(0xFFF84u,1u);CHECK(!valid(120));put(0xFFF84u,0);
 corrupt_every_word(ttt_korea_120,COUNT(ttt_korea_120),120);
 install(ttt_korea_90,COUNT(ttt_korea_90),0);
 CHECK(!valid(0)); CHECK(valid(90)); CHECK(!valid(120));
 corrupt_every_word(ttt_korea_90,COUNT(ttt_korea_90),90);
 CHECK(lrps2_patch_manager_ttt_fps_boot_preflight(CRC,0,ram,0x2000000u));
 /* Legacy checkpoints must match every immutable word of that image. */
 for(i=0;i<COUNT(ttt_korea_90);i++)
  put(ttt_korea_90[i].address,lrps2_patch_manager_korea_legacy_fps_word(
      ttt_korea_90[i].address,ttt_korea_90[i].value));
 CHECK(valid(90));CHECK(!valid(120));CHECK(!valid(0));
 CHECK(lrps2_patch_manager_korea_legacy_fps_state(CRC,90,ram,0x2000000u));
 corrupt_every_word(ttt_korea_90,COUNT(ttt_korea_90),90);
 put(0xF898Cu,0xC4634200u);CHECK(!valid(90));put(0xF898Cu,0xC463CC00u);
 put(0xFFF84u,0x1560E2EFu);CHECK(!valid(90));put(0xFFF84u,0);
 /* 120 Hz legacy restores must use the exact old camera and branch words. */
 install(ttt_korea_120,COUNT(ttt_korea_120),0);
 for(i=0;i<COUNT(ttt_korea_120);i++)
  put(ttt_korea_120[i].address,lrps2_patch_manager_korea_legacy_fps_word(
      ttt_korea_120[i].address,ttt_korea_120[i].value));
 CHECK(valid(120));CHECK(!valid(90));CHECK(!valid(0));
 CHECK(lrps2_patch_manager_korea_legacy_fps_state(CRC,120,ram,0x2000000u));
 CHECK(!lrps2_patch_manager_korea_legacy_fps_state(CRC,90,ram,0x2000000u));
 CHECK(lrps2_patch_manager_ttt_fps_boot_preflight(CRC,0,ram,0x2000000u));
 corrupt_every_word(ttt_korea_120,COUNT(ttt_korea_120),120);
 put(0xF898Cu,0xC4634200u);CHECK(!valid(120));put(0xF898Cu,0xC463CC00u);
 put(0xF8B24u,0x0803FFE1u);CHECK(!valid(120));put(0xF8B24u,0x15600007u);
 put(0xFFF84u,0x1560E2EFu);CHECK(!valid(120));put(0xFFF84u,0);
 CHECK(valid(120));
 install(ttt_korea_120,COUNT(ttt_korea_120),1);
 CHECK(!valid(0)); CHECK(!valid(90)); CHECK(valid(120));
 CHECK(!lrps2_patch_manager_korea_legacy_fps_state(CRC,120,ram,0x2000000u));
 for(i=0;i<COUNT(ttt_korea_120);i++)
  for(j=0;j<i;j++)CHECK(ttt_korea_120[i].address!=ttt_korea_120[j].address);
 old=read_word(0xFFF84u);put(0xFFF84u,1u);CHECK(!valid(120));put(0xFFF84u,old);
 corrupt_every_word(ttt_korea_120,COUNT(ttt_korea_120),120);
 CHECK(!lrps2_patch_manager_ttt_fps_state_preflight(CRC,120,ram,0x1FFFFFFu));
 lrps2_patch_manager_ttt_fps_boot_profile(0);
 CHECK(!valid(120)); /* Active hooks cannot run at an unverified stock cadence. */
 lrps2_patch_manager_ttt_fps_boot_profile(CRC);
 lrps2_patch_manager_display_profile(CRC);
 lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);
 lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO);
 for(i=0;i<3;i++)for(j=0;j<3;j++)if(i!=j)
 {put(0x3A085Cu,first[i]);put(0x3A0860u,second[j]);CHECK(!valid(120));}
 put(0x3A085Cu,0x8E020018u); put(0x3A0860u,0);
 CHECK(valid(120)); /* Native448 display owns the complete parity pair. */
 lrps2_patch_manager_display_latch(0);CHECK(!valid(120));
 lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO);CHECK(valid(120));
 old=read_word(0xF84D8u); put(0xF84D8u,0x0803E943u);
 CHECK(!valid(120)); put(0xF84D8u,old);
 put(0xFC4E0u,0xDEADBEEFu); put(0xFFF00u,60u);
 CHECK(valid(120)); /* Valid mutable progress is not immutable identity. */
 put(0xFFF00u,180u);CHECK(valid(120));
 put(0xFFF00u,210u);CHECK(!valid(120));
 put(0xFFF00u,123u);CHECK(!valid(120));put(0xFFF00u,60u);
 put(0xFFF04u,2u);CHECK(!valid(120));put(0xFFF04u,1u);
 for(i=0;i<COUNT(ttt_korea_off);i++)
  put(ttt_korea_off[i].address,ttt_korea_off[i].value);
 CHECK(!valid(0)); CHECK(valid(120)); /* No unproved owned-state rate migration. */
 put(0xFFF40u,read_word(0xFFF40u)^1u); CHECK(!valid(0));

 lrps2_patch_manager_display_latch(0);
 {
  const lrps2_patch_write_t *versions[2]={ttt_korea_90,ttt_korea_120};
  const size_t counts[2]={COUNT(ttt_korea_90),COUNT(ttt_korea_120)};
  const unsigned rates[2]={90,120};
  size_t rate,legacy,k;
  for(rate=0;rate<2;rate++)
  {
   const lrps2_patch_write_t *rows=versions[rate];
   install(rows,counts[rate],0);
   CHECK(valid(rates[rate]));
   CHECK(!lrps2_patch_manager_korea_unguarded_fps_state(CRC,rates[rate],ram,0x2000000u));
   for(legacy=0;legacy<2;legacy++)
   {
    install(rows,counts[rate],0);
    for(k=0;k<counts[rate];k++)
    {
     uint32_t word=lrps2_patch_manager_korea_prior_selector_word(rows[k].address,rows[k].value);
     if(legacy)word=lrps2_patch_manager_korea_unguarded_fps_word(rows[k].address,word);
     put(rows[k].address,word);
    }
    CHECK(valid(rates[rate]));
    CHECK(!valid(rates[1-rate]));
    CHECK(lrps2_patch_manager_korea_prior_selector_state(CRC,rates[rate],ram,0x2000000u));
    CHECK(lrps2_patch_manager_korea_unguarded_fps_state(CRC,rates[rate],ram,0x2000000u)==(int)legacy);
    CHECK(lrps2_patch_manager_ttt_fps_boot_preflight(CRC,0,ram,0x2000000u));
    CHECK(read_word(0xFFF8Cu)==0x1060E2EDu);
    CHECK(read_word(0xFFF94u)==0x0803E2CBu);
    for(k=0xFFF9Cu;k<0xFFFB0u;k+=4u)
    {
     CHECK(read_word(k)==0);
     put(k,1);CHECK(!valid(rates[rate]));put(k,0);
    }
    put(0xFFF90u,0x3C03005Fu);CHECK(!valid(rates[rate]));
   }
   for(legacy=0;legacy<2;legacy++)
   {
    install(rows,counts[rate],0);
    for(k=0;k<counts[rate];k++)
    {
     uint32_t word=rows[k].value;
     if(legacy)word=lrps2_patch_manager_korea_legacy_fps_word(rows[k].address,word);
     put(rows[k].address,lrps2_patch_manager_korea_unguarded_fps_word(rows[k].address,word));
    }
    CHECK(valid(rates[rate]));
    CHECK(!valid(rates[1-rate]));
    CHECK(lrps2_patch_manager_korea_unguarded_fps_state(CRC,rates[rate],ram,0x2000000u));
    CHECK(lrps2_patch_manager_korea_legacy_fps_state(CRC,rates[rate],ram,0x2000000u)==(int)legacy);
    CHECK(lrps2_patch_manager_ttt_fps_boot_preflight(CRC,0,ram,0x2000000u));
    /* A partial guard or a third instruction image must fail closed. */
    put(0xFEC00u,0x27BDFFF0u); CHECK(!valid(rates[rate])); put(0xFEC00u,0);
    old=read_word(0xF81BCu);
    put(0xF81BCu,0x0803FB00u); CHECK(!valid(rates[rate])); put(0xF81BCu,old);
    put(0xF825Cu,0); CHECK(!valid(rates[rate]));
   }
  }
 }
 free(ram);
 printf("koreafps: %u checks, %u failures\n",checks,failures);
 return failures?1:0;
}
