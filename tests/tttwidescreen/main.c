/* Independent retail-site fixtures and execution of the emitted MIPS
 * projection instructions. No disc images are required by the test. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../../patch_manager/patch_manager.h"

typedef struct fixture { const char* serial; uint32_t crc, site; } fixture;
static const fixture builds[] = {
 {"SLUS-20001",0xE84C9242u,0x34AFBCu},
 {"SLUS-20001",0x67454C1Eu,0x34B014u},
 {"SCES-50001",0x0DD8941Cu,0x34B014u},
 {"SCES-50001",0xD07E8F35u,0x34B014u},
 {"SLPS-20015",0x40DA9BB8u,0x40AF4Cu},
 {"SLPS-20015",0x844B58EEu,0x40AF4Cu},
 {"SLPS-20015",0x06979F19u,0x34B004u},
 {"SCPS-56002",0xD73A8856u,0x34B56Cu}
};
static const uint32_t retail[] = {
 0x46006E06u,0x460075C6u,0x46007E86u,0,0,
 0x4613AD43u,0,0,0x4613A503u
};
static const uint32_t usa1_tail[] = {
 0x0200202Du,0xE7B80000u,0xE7B70014u,0x03A0282Du,0xE7B50028u,
 0x0080302Du,0xE7BA0030u,0xE7B90034u,0x0C0D29E0u,0xE7B40038u
};
static unsigned char* ram;
static unsigned writes;
static int failures;
#define SIZE 0x500000u
static void check(int ok, const char* message)
{
 if (!ok) { fprintf(stderr,"FAIL %s\n",message); failures++; }
}
static uint32_t rd(uint32_t address)
{
 uint32_t word;
 memcpy(&word,ram+address,4);
 return word;
}
static void wr(uint32_t address, uint32_t value)
{
 check(address+4u<=SIZE,"write within RAM");
 memcpy(ram+address,&value,4); writes++;
}
static void seed(const fixture* f)
{
 memset(ram,0,SIZE);
 memcpy(ram+f->site-12u,retail,sizeof(retail));
 if(f->crc==0xE84C9242u) memcpy(ram+0x34B008u,usa1_tail,sizeof(usa1_tail));
 writes=0;
}
static int apply(const fixture* f)
{
 return lrps2_patch_manager_ttt_widescreen_apply(f->crc,ram,SIZE,wr);
}
/* Execute the three emitted instructions with their real effective
 * address and FP register operands. The untouched DIV in the scheduling
 * gap is covered by the retail byte comparison below. */
static void projection(const fixture* f, unsigned aspect)
{
 static const double ratios[]={16.0/9.0,16.0/10.0,21.0/9.0,32.0/9.0};
 uint32_t gpr[32],word,bits,address;
 float fp[32];
 unsigned i,op,rs,rt,fs,ft,fd;
 for(i=0;i<32;i++) { gpr[i]=0x12340000u+i; fp[i]=(float)i+1.25f; }
 fp[24]=2.0f;
 for(i=0;i<3;i++)
 {
  word=rd(f->site+(i==2?12u:i*4u));
  op=word>>26; rs=(word>>21)&31u; rt=(word>>16)&31u;
  if(op==15) gpr[rt]=(word&65535u)<<16;
  else if(op==49)
  {
   address=gpr[rs]+((word&65535u)^32768u)-32768u;
   check(address==0xFDE80u,"actual LWC1 address");
   bits=rd(address); memcpy(&fp[rt],&bits,4);
  }
  else if(op==17 && (word&63u)==2)
  {
   ft=rt; fs=(word>>11)&31u; fd=(word>>6)&31u;
   fp[fd]=fp[fs]*fp[ft];
  }
  else check(0,"supported production opcode");
 }
 check(fabs((double)fp[24]*ratios[aspect-1u]-2.0*4.0/3.0)<0.000001,
       "projection preserves horizontal object proportions at target aspect");
 check(fp[23]==24.25f,"vertical projection unchanged");
 for(i=1;i<32;i++)
  if(i!=24) check(fp[i]==(float)i+1.25f,"other FP registers preserved");
 for(i=0;i<32;i++)
  if(i!=1) check(gpr[i]==0x12340000u+i,"other GPRs preserved");
}
int main(void)
{
 size_t b,i;
 unsigned aspect,n;
 const fixture* f;
 ram=(unsigned char*)malloc(SIZE);
 if(!ram) return 2;
 check(lrps2_patch_manager_ttt_widescreen_find(NULL,0)<0,"null serial");
 for(b=0;b<sizeof(builds)/sizeof(builds[0]);b++)
 {
  f=&builds[b];
  check(lrps2_patch_manager_ttt_widescreen_find(f->serial,f->crc)>=0,"all eight exact builds");
  check(lrps2_patch_manager_ttt_widescreen_find(f->serial,f->crc^1u)<0,"unknown CRC rejected");
  check(lrps2_patch_manager_ttt_widescreen_find("WRONG",f->crc)<0,"wrong serial rejected");
  check(lrps2_patch_manager_ttt_widescreen_title(f->serial),"known title serial");
  for(aspect=0;aspect<=5;aspect++)
  {
   static const char* values[]={"disabled","16:9","16:10","21:9","32:9"};
   unsigned v;
   check(lrps2_patch_manager_ttt_widescreen_aspect(f->serial,f->crc,"auto",aspect)==(aspect<=4?aspect:0),"Auto follows only supported hint");
   check(!lrps2_patch_manager_ttt_widescreen_aspect(f->serial,f->crc^1u,"auto",aspect),"unimplemented build Auto is stock");
   for(v=0;v<=4;v++)
   {
    check(lrps2_patch_manager_ttt_widescreen_aspect(f->serial,f->crc,values[v],aspect)==v,"explicit aspect and OFF override hint");
    check(!lrps2_patch_manager_ttt_widescreen_aspect(f->serial,f->crc^1u,values[v],aspect),"unimplemented explicit aspect is stock");
   }
  }
  check(!lrps2_patch_manager_ttt_widescreen_aspect(f->serial,f->crc,"unsupported",1),"unknown aspect is stock");
  for(aspect=1;aspect<=4;aspect++)
  {
   seed(f);
   lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,aspect);
   check(apply(f),"retail patch applies");
   check(writes==4,"exactly three instructions and one factor");
   projection(f,aspect);
   for(i=0;i<9;i++)
    if(i!=3 && i!=4 && i!=6)
     check(rd(f->site-12u+(uint32_t)i*4u)==retail[i],"scheduling and DIV instructions unchanged");
   writes=0; check(apply(f) && !writes,"idempotent no-write vblank");
   lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,0);
   check(apply(f) && writes==3,"OFF restores three NOPs");
   check(!memcmp(ram+f->site-12u,retail,sizeof(retail)),"OFF exact retail instructions");
   writes=0; check(apply(f) && !writes,"OFF is neutral on retail code");
  }
  /* Unknown immutable words, partial hooks, short RAM, and CRC changes
   * must never leave a partially updated instruction group or factor. */
  for(i=0;i<9;i++)
  {
   seed(f); wr(f->site-12u+(uint32_t)i*4u,retail[i]^1u); writes=0;
   lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,1);
   check(!apply(f) && !writes,"bad fingerprint is all-or-nothing");
  }
  seed(f); lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,4);
  check(!lrps2_patch_manager_ttt_widescreen_apply(f->crc,ram,f->site+20u,wr) && !writes,"short RAM");
  check(lrps2_patch_manager_ttt_widescreen_apply(f->crc^1u,ram,SIZE,wr) && !writes,"other loaded ELF");
  check(!lrps2_patch_manager_ttt_widescreen_apply(f->crc,ram,SIZE,NULL) && !writes,"missing writer");
  for(n=0;n<2;n++)
  {
   seed(f); wr(f->site,0x3C013F40u);wr(f->site+4u,0x44810000u);wr(f->site+12u,0x4600C602u);
   writes=0;lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,n?0:2);
   check(apply(f),"legacy patch state recognized");
   if(!n) projection(f,2);
   else check(!memcmp(ram+f->site-12u,retail,sizeof(retail)),"legacy state restored when OFF");
  }
  if(f->crc==0xE84C9242u)
  {
   for(n=0;n<2;n++)
   {
    seed(f);wr(0x34B014u,0x3C013F40u);wr(0x34B018u,0x44810000u);wr(0x34B020u,0x4600C602u);
    writes=0;lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,n?0:4);
    check(apply(f),"USA v1 erroneous legacy site recognized");
    check(!memcmp(ram+0x34B008u,usa1_tail,sizeof(usa1_tail)),"USA v1 real instructions recovered");
    if(!n) projection(f,4);
   }
   for(i=0;i<10;i++)
   {
    seed(f);wr(0x34B008u+(uint32_t)i*4u,usa1_tail[i]^1u);writes=0;
    lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,1);
    check(!apply(f) && !writes,"USA v1 repair rejects unknown tail");
   }
  }
  if(f->crc==0x06979F19u)
  {
   seed(f);wr(f->site,0x3C013F4Eu);wr(f->site+4u,0x44810000u);wr(f->site+12u,0x4600C602u);
   lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,1);
   check(apply(f),"Japanese legacy factor recognized");projection(f,1);
  }
 }
 /* Cable pixel-aspect correction composes with every widescreen setting,
  * including stock 4:3. Re-latching output refreshes the cached factor. */
 for(b=0;b<4;b++) for(aspect=0;aspect<=4;aspect++)
 {
  static const uint32_t cable[] = {0x3f900000u,0x3f580000u,0x3f700000u,0x3f249249u,0x3ed80000u};
  f=&builds[b];seed(f);
  lrps2_patch_manager_display_profile(f->crc);
  lrps2_patch_manager_ttt_widescreen_configure(f->serial,f->crc,aspect);
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);
  lrps2_patch_manager_display_latch(1);
  check(apply(f),"Cable projection accepted");
  check(rd(0xfde80u)==cable[aspect],"Cable corrected aspect factor");
  check(rd(f->site)==0x3c010010u,"Cable 4:3 also installs pixel correction");
  writes=0;check(apply(f) && !writes,"Cable projection idempotent");
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);
  lrps2_patch_manager_display_latch(1);
  check(apply(f),"VESA cache refresh accepted");
  if(aspect) projection(f,aspect);
  else check(!rd(f->site) && !rd(f->site+4u) && !rd(f->site+12u),"VESA OFF restores original projection");
 }
 lrps2_patch_manager_display_latch(0);
 lrps2_patch_manager_display_profile(0);
 seed(&builds[0]);lrps2_patch_manager_ttt_widescreen_configure("UNKNOWN",0,1);
 check(apply(&builds[0]) && !writes,"unknown profile neutral");
 free(ram);
 if(failures) return 1;
 puts("tttwidescreen: eight builds, four aspects, restore and validation ok");
 return 0;
}
