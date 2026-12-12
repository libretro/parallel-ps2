#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#include "../../patch_manager/ttt/ground_lod.h"
static unsigned char ram[0x410000];
static unsigned writes;
static void put(uint32_t a, uint32_t v) { memcpy(ram+a,&v,4); writes++; }
int main(void)
{
 size_t i, j;
 for(i=0;i<sizeof(ttt_ground_lod_profiles)/sizeof(ttt_ground_lod_profiles[0]);i++)
 {
  const struct ttt_ground_lod_profile* p=&ttt_ground_lod_profiles[i];
  memset(ram,0,sizeof(ram)); memcpy(ram+p->address,p->words,sizeof(p->words));
  writes=0; assert(lrps2_patch_manager_ttt_ground_lod(p->crc,0,ram,sizeof(ram),put)); assert(!writes);
  assert(lrps2_patch_manager_ttt_ground_lod(p->crc,1,ram,sizeof(ram),put)); assert(writes==2);
  assert(lrps2_patch_manager_ttt_ground_lod(p->crc,1,ram,sizeof(ram),put)); assert(writes==2);
  assert(lrps2_patch_manager_ttt_ground_lod(p->crc,0,ram,sizeof(ram),put)); assert(writes==4);
  assert(!memcmp(ram+p->address,p->words,sizeof(p->words)));
  for(j=0;j<72;j++)
  {
   ram[p->address+4*j]^=1; writes=0;
   assert(!lrps2_patch_manager_ttt_ground_lod(p->crc,1,ram,sizeof(ram),put)); assert(!writes);
   ram[p->address+4*j]^=1;
  }
  writes=0; assert(!lrps2_patch_manager_ttt_ground_lod(0,1,ram,sizeof(ram),put)); assert(!writes);
  assert(!lrps2_patch_manager_ttt_ground_lod(p->crc,1,ram,p->address+287,put)); assert(!writes);
 }
 return 0;
}
