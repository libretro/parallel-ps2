#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "../../patch_manager/ttt/early_pose/profile.h"
static uint32_t ram[0x900000/4];
#define U32(a) ram[(a)/4]
#define U16(a) (U32(a)&65535u)
#define SECONDARY_HISTORY 1
#define SECONDARY_LAST_ACTIVE active
static int active;
static void copy_words(uint32_t dst, uint32_t src, unsigned words)
{
 memcpy(&U32(dst),&U32(src),words*4u);
}
#include "../../patch_manager/ttt/early_pose/menu_shim.h"
int main(void)
{
 unsigned b,i,f;
 for(b=0;b<2;b++)for(f=0;f<=16;f++){
  uint32_t src=SECONDARY_BUFFER+b*0x30000u,dst=SECONDARY_BUFFER+(1u-b)*0x30000u;
  uint32_t table[]={src,0x71,SECONDARY_TEXTURE,0x2d6,SECONDARY_PALETTE,14,
    src+0x710,0x1b5,SECONDARY_TEXTURE,0x2d6,SECONDARY_PALETTE,14,src+0x2260};
  memset(ram,0,sizeof ram);
  U32(SECONDARY_READY)=1;U32(EARLY_MODE)=0x80004;U32(EARLY_HUD_BASE)=1;
  U32(SECONDARY_BANK)=b;U32(SECONDARY_COUNT)=6;
  U32(SECONDARY_TAIL)=src+0x2260;U32(SECONDARY_CURSOR)=src+0x6140;
  for(i=0;i<0x6140;i+=4)U32(src+i)=i+1;
  memcpy(&U32(SECONDARY_TABLE),table,sizeof table);
  if(f>=1 && f<=13)U32(SECONDARY_TABLE+4*(f-1))^=1;
  active=1;early_secondary_menu();
  assert(!!U32(SECONDARY_INFO)==(f==0 || f>13));
  U32(SECONDARY_BANK)=1-b;U32(SECONDARY_COUNT)=0;
  U32(SECONDARY_TAIL)=U32(SECONDARY_CURSOR)=U32(SECONDARY_TABLE)=dst;
  U32(SECONDARY_TABLE+4)=0;
  if(f==14)U32(src+0x613c)^=1;
  if(f==15)U32(EARLY_TICK)++;
  if(f==16)U32(SECONDARY_PALETTE)^=1;
  active=0;early_secondary_menu();
  assert(!U32(SECONDARY_INFO));
  if(f){
   assert(!U32(SECONDARY_COUNT) && U32(SECONDARY_CURSOR)==dst);
   for(i=0;i<0x6140;i+=4)assert(!U32(dst+i));
  }else{
   assert(U32(SECONDARY_COUNT)==6 && U32(SECONDARY_CURSOR)==dst+0x6140);
   assert(U32(SECONDARY_TAIL)==dst+0x2260);
   table[0]=dst;table[6]=dst+0x710;table[12]=dst+0x2260;
   assert(!memcmp(&U32(SECONDARY_TABLE),table,sizeof table));
   assert(!memcmp(&U32(dst),&U32(src),0x6140));
  }
 }
 return 0;
}
