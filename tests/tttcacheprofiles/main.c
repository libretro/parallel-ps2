#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
typedef struct fixture {const char* serial;uint32_t crc,entry,heap,mem,words[23];} fixture;
static const fixture builds[]={
 {"SLUS-20001",0x67454C1Eu,0x3572a0u,0x32110u,0x400640u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fcu,0x3c080035u,0x2484d0f0u,0x24a5ffffu,0x24c60000u,0x24e763c0u,0x25087350u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x2484def0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLUS-20001",0xE84C9242u,0x357248u,0x32210u,0x400580u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fcu,0x3c080035u,0x2484cff0u,0x24a5ffffu,0x24c60000u,0x24e762c0u,0x250872f8u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x2484ddf0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SCES-50001",0x0DD8941Cu,0x3572a0u,0x2e210u,0x4017c0u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fdu,0x3c080035u,0x24840ff0u,0x24a5ffffu,0x24c60000u,0x24e7a2c0u,0x25087350u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x24841df0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SCES-50001",0xD07E8F35u,0x3572a0u,0x2e210u,0x4017c0u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fdu,0x3c080035u,0x24840ff0u,0x24a5ffffu,0x24c60000u,0x24e7a2c0u,0x25087350u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x24841df0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLPS-20015",0x06979F19u,0x357208u,0x10e450u,0x3fef00u,{0x00000000u,0x1420fffau,0x24420010u,0x3c04005fu,0x3c050000u,0x3c060010u,0x3c0701efu,0x3c080035u,0x2484cff0u,0x24a5ffffu,0x24c60000u,0x24e7a080u,0x250872b8u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401efu,0x3c050000u,0x24841bb0u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SCPS-56002",0xD73A8856u,0x3578a0u,0x35618u,0x404a80u,{0x00000000u,0x1420fffau,0x24420010u,0x3c040060u,0x3c050000u,0x3c060010u,0x3c0701fcu,0x3c080035u,0x248498f0u,0x24a5ffffu,0x24c60000u,0x24e72b80u,0x25087958u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401fdu,0x3c050000u,0x2484a9e8u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLPS-20015",0x40DA9BB8u,0x416f58u,0x748d0u,0x4bd720u,{0x00000000u,0x1420fffau,0x24420010u,0x3c04006au,0x3c050000u,0x3c060010u,0x3c0701f8u,0x3c080041u,0x2484ef70u,0x24a5ffffu,0x24c60000u,0x24e74500u,0x25087008u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401f9u,0x3c050000u,0x2484b730u,0x24a5ffffu,0x2403003du,0x0000000cu}},
 {"SLPS-20015",0x844B58EEu,0x416f58u,0x743d0u,0x4bdbe0u,{0x00000000u,0x1420fffau,0x24420010u,0x3c04006au,0x3c050000u,0x3c060010u,0x3c0701f8u,0x3c080041u,0x2484f470u,0x24a5ffffu,0x24c60000u,0x24e74a00u,0x25087008u,0x0080e02du,0x2403003cu,0x0000000cu,0x0040e82du,0x3c0401f9u,0x3c050000u,0x2484bc30u,0x24a5ffffu,0x2403003du,0x0000000cu}},
};
static unsigned char* ram;
static unsigned writes;
#define SIZE 0x08000000u
static void put(uint32_t a,uint32_t v){memcpy(ram+a,&v,4);}
static uint32_t get(uint32_t a){uint32_t v;memcpy(&v,ram+a,4);return v;}
static void wr(uint32_t a,uint32_t v){assert(a+4<=SIZE);put(a,v);writes++;}
static void seed(const fixture* p)
{
 static const uint32_t original_mem[]={0x2403007fu,0xcu,0x03e00008u,0};
 memcpy(ram+p->entry+0x20,p->words,sizeof(p->words));
 memcpy(ram+p->mem,original_mem,sizeof(original_mem));writes=0;
}
static int apply(const fixture* p){return lrps2_patch_manager_ttt_heap_apply(p->crc,ram,SIZE,wr);}
int main(void)
{
 size_t b,i;
 const fixture* p;
 ram=(unsigned char*)calloc(1,SIZE);assert(ram);
 for(b=0;b<sizeof(builds)/sizeof(builds[0]);b++)
 {
  p=&builds[b];seed(p);
  assert(lrps2_patch_manager_ttt_expansion_supported(p->serial,p->crc));
  assert(lrps2_patch_manager_ttt_expansion(p->serial,p->crc,"Auto",SIZE,0x800000));
  assert(!lrps2_patch_manager_ttt_expansion(p->serial,p->crc,"Off",SIZE,0x800000));
  assert(!lrps2_patch_manager_ttt_expansion(p->serial,p->crc,"Auto",0x2000000,0x800000));
  assert(!lrps2_patch_manager_ttt_expansion(p->serial,p->crc,"Auto",SIZE,0x200000));
  assert(!lrps2_patch_manager_ttt_expansion("WRONG",p->crc,"Auto",SIZE,0x800000));
  assert(!lrps2_patch_manager_ttt_expansion(p->serial,p->crc^1u,"Auto",SIZE,0x800000));
  lrps2_patch_manager_ttt_heap_configure(p->serial,p->crc,0);
  assert(apply(p)&&!writes);
  assert(lrps2_patch_manager_ttt_heap_apply(p->crc,NULL,0,NULL));
  lrps2_patch_manager_ttt_heap_configure(p->serial,p->crc,1);
  assert(apply(p)&&writes==4);
  assert(get(p->entry+0x68)==(0x3c050000u|(p->heap>>16)));
  assert(get(p->entry+0x70)==(0x34a50000u|(p->heap&65535)));
  assert(get(p->mem)==0x3c020200u && !get(p->mem+4));
  assert(get(p->mem+8)==0x03e00008u && !get(p->mem+12));
  for(i=0;i<23;i++)if(i!=18&&i!=20)assert(get(p->entry+0x20+(uint32_t)i*4)==p->words[i]);
  writes=0;assert(apply(p)&&!writes);
  for(i=0;i<23;i++)
  {
   seed(p);put(p->entry+0x20+(uint32_t)i*4,p->words[i]^1u);
   assert(!apply(p)&&!writes);
  }
  for(i=0;i<4;i++)
  {
   seed(p);put(p->mem+(uint32_t)i*4,get(p->mem+(uint32_t)i*4)^1u);
   assert(!apply(p)&&!writes);
  }
  seed(p);put(p->entry+0x30,0x3c0501f0u);put(p->entry+0x44,0x24a50000u);
  assert(apply(p)&&writes==4);assert(get(p->entry+0x30)==0x3c0501f0u);
  seed(p);put(p->entry+0x68,0x3c050000u|(p->heap>>16));
  assert(!apply(p)&&!writes);
  seed(p);put(p->mem,0x3c020200u);assert(!apply(p)&&!writes);
  seed(p);assert(!lrps2_patch_manager_ttt_heap_apply(p->crc,ram,0x2000000,wr)&&!writes);
  assert(!lrps2_patch_manager_ttt_heap_apply(p->crc,NULL,SIZE,wr)&&!writes);
  assert(!lrps2_patch_manager_ttt_heap_apply(p->crc,ram,SIZE,NULL)&&!writes);
  lrps2_patch_manager_ttt_heap_configure("WRONG",p->crc,1);assert(apply(p)&&!writes);
 }
 assert(lrps2_patch_manager_ttt_expansion_supported("SLPS-20015",0x40da9bb8u));
 assert(lrps2_patch_manager_ttt_expansion_supported("SLPS-20015",0x844b58eeu));
 free(ram);puts("tttcacheprofiles: eight exact builds, guarded heap/memory-size composition and stock fallback passed");return 0;
}
