#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
typedef struct fixture {const char* serial;uint32_t crc,entry,heap,words[23];} fixture;
static const fixture builds[]={
 {"SCES-50001",0x0DD8941Cu,0x3572a0u,0x2e210u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fdu,0x3c080035u,0x24840ff0u,0x24a5ffffu,0x24c60000u,0x24e7a2c0u,0x25087350u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x24841df0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SCES-50001",0xD07E8F35u,0x3572a0u,0x2e210u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fdu,0x3c080035u,0x24840ff0u,0x24a5ffffu,0x24c60000u,0x24e7a2c0u,0x25087350u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x24841df0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLPS-20015",0x40DA9BB8u,0x416f58u,0x748d0u,{0x00000000u,0x1420fffau,0x24420010u,0x3c04006au,0x3c050000u,0x3c060010u,0x3c0701f8u,0x3c080041u,0x2484ef70u,0x24a5ffffu,0x24c60000u,0x24e74500u,0x25087008u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401f9u,0x3c050000u,0x2484b730u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLPS-20015",0x844B58EEu,0x416f58u,0x743d0u,{0x00000000u,0x1420fffau,0x24420010u,0x3c04006au,0x3c050000u,0x3c060010u,0x3c0701f8u,0x3c080041u,0x2484f470u,0x24a5ffffu,0x24c60000u,0x24e74a00u,0x25087008u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401f9u,0x3c050000u,0x2484bc30u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLPS-20015",0x06979F19u,0x357208u,0x10e450u,{0x00000000u,0x1420fffau,0x24420010u,0x3c04005fu,0x3c050000u,0x3c060010u,0x3c0701efu,0x3c080035u,0x2484cff0u,0x24a5ffffu,0x24c60000u,0x24e7a080u,0x250872b8u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401efu,0x3c050000u,0x24841bb0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SCPS-56002",0xD73A8856u,0x3578a0u,0x35618u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fcu,0x3c080035u,0x248498f0u,0x24a5ffffu,0x24c60000u,0x24e72b80u,0x25087958u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x2484a9e8u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLUS-20001",0xE84C9242u,0x357248u,0x32210u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fcu,0x3c080035u,0x2484cff0u,0x24a5ffffu,0x24c60000u,0x24e762c0u,0x250872f8u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x2484ddf0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLUS-20001",0x67454C1Eu,0x3572a0u,0x32110u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fcu,0x3c080035u,0x2484d0f0u,0x24a5ffffu,0x24c60000u,0x24e763c0u,0x25087350u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x2484def0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
};
static unsigned char* ram;
static unsigned writes;
static int failures;
#define SIZE 0x08000000u
static void check(int ok,const char* what)
{
 if(!ok){fprintf(stderr,"FAIL %s\n",what);failures++;}
}
static uint32_t rd(uint32_t address){uint32_t value;memcpy(&value,ram+address,4);return value;}
static void wr(uint32_t address,uint32_t value){check(address+4u<=SIZE,"bounded write");memcpy(ram+address,&value,4);writes++;}
static void seed(const fixture* f){memcpy(ram+f->entry+0x20u,f->words,sizeof(f->words));writes=0;}
static int apply(const fixture* f){return lrps2_patch_manager_ttt_retail_stack_apply(f->crc,ram,SIZE,wr);}
int main(void)
{
 size_t b,i;
 const fixture* f;
 uint32_t sp;
 ram=(unsigned char*)calloc(1,SIZE);if(!ram)return 2;
 for(b=0;b<sizeof(builds)/sizeof(builds[0]);b++)
 {
  f=&builds[b];seed(f);
  lrps2_patch_manager_ttt_retail_stack_configure(f->serial,f->crc,0);
  check(apply(f)&&!writes,"retail/off neutral");
  check(lrps2_patch_manager_ttt_retail_stack_apply(f->crc,NULL,0,NULL),"off borrows no RAM");
  lrps2_patch_manager_ttt_retail_stack_configure(f->serial,f->crc,1);
  check(apply(f)&&writes==2,"all eight TOOL profiles");
  sp=(rd(f->entry+0x30u)&65535u)<<16;
  sp+=(uint32_t)(int32_t)(int16_t)rd(f->entry+0x44u);
  check(sp==0x01f00000u,"execute SetupThread argument instructions");
  for(i=0;i<23;i++)
   if(i!=4&&i!=9)check(rd(f->entry+0x20u+(uint32_t)i*4u)==f->words[i],"other crt0 words unchanged");
  writes=0;check(apply(f)&&!writes,"same-cap state no writes");
  seed(f);wr(f->entry+0x68u,0x3c050000u|(f->heap>>16));wr(f->entry+0x70u,0x34a50000u|(f->heap&65535u));writes=0;
  check(apply(f)&&writes==2,"coexists with bounded EE cache heap");
  check(rd(f->entry+0x68u)==(0x3c050000u|(f->heap>>16)),"heap policy retained");
  for(i=0;i<23;i++)
  {
   seed(f);wr(f->entry+0x20u+(uint32_t)i*4u,f->words[i]^1u);writes=0;
   check(!apply(f)&&!writes,"modified startup rejected before either write");
  }
  seed(f);wr(f->entry+0x30u,0x3c0501f0u);writes=0;
  check(!apply(f)&&!writes,"partial stack patch rejected");
  seed(f);wr(f->entry+0x68u,0x3c050000u|(f->heap>>16));writes=0;
  check(!apply(f)&&!writes,"partial heap patch rejected");
  seed(f);check(!lrps2_patch_manager_ttt_retail_stack_apply(f->crc,ram,0x02000000u,wr)&&!writes,"actual TOOL backing required");
  check(!lrps2_patch_manager_ttt_retail_stack_apply(f->crc,NULL,SIZE,wr)&&!writes,"null RAM rejected");
  check(!lrps2_patch_manager_ttt_retail_stack_apply(f->crc,ram,SIZE,NULL)&&!writes,"missing writer rejected");
  lrps2_patch_manager_ttt_retail_stack_configure("WRONG",f->crc,1);
  check(apply(f)&&!writes,"wrong serial neutral");
  lrps2_patch_manager_ttt_retail_stack_configure(f->serial,f->crc^1u,1);
  check(apply(f)&&!writes,"unknown executable neutral");
 }
 free(ram);if(failures)return 1;
 puts("tttretailstack: eight SDK profiles, TOOL bounds, cache composition and atomic validation passed");return 0;
}
