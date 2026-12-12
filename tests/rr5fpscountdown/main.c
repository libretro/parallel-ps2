#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "../../patch_manager/ridge_racer_v/fps_resume.h"
static unsigned char ram[0xfe40c];
static unsigned writes;
static void put(uint32_t address,uint32_t value)
{
 assert(address==0xfe3f4u && value==0);
 memcpy(ram+address,&value,4); writes++;
}
static void seed(uint32_t jump)
{
 static const uint32_t code[]={0x3c010010u,0x8c23e57cu,0x10600003u,0,0,0,0x03e00008u,0};
 memcpy(ram+0xfe3ec,code,sizeof(code));
 memcpy(ram+0xfe3fc,&jump,4); writes=0;
}
int main(void)
{
 static const uint32_t crc[]={0x4f9c7fcfu,0x06ad9ca0u,0x5bbc2f40u};
 static const uint32_t jump[]={0x08085a42u,0x08085a40u,0x08085a50u};
 unsigned i;
 for(i=0;i<3;i++)
 {
  seed(jump[i]);
  assert(lrps2_patch_manager_rr5_fps_resume(crc[i],i==2?60:120,ram,sizeof(ram),put));
  assert(writes==1);
  assert(lrps2_patch_manager_rr5_fps_resume(crc[i],i==2?60:120,ram,sizeof(ram),put));
  assert(writes==1);
  seed(jump[i]);ram[0xfe3fc]^=1;
  assert(!lrps2_patch_manager_rr5_fps_resume(crc[i],i==2?60:90,ram,sizeof(ram),put));
  assert(!writes);
 }
 seed(jump[0]);
 assert(lrps2_patch_manager_rr5_fps_resume(crc[0],60,ram,sizeof(ram),put));
 assert(lrps2_patch_manager_rr5_fps_resume(0,120,ram,sizeof(ram),put));
 assert(!writes);
 assert(!lrps2_patch_manager_rr5_fps_resume(crc[0],90,ram,sizeof(ram)-1,put));
 memset(ram,0,sizeof(ram));
 assert(lrps2_patch_manager_rr5_fps_resume(crc[0],120,ram,sizeof(ram),put));
 assert(!writes);
 return 0;
}
