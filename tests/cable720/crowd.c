#include <assert.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
static unsigned char ram[0x02000000];
static unsigned writes;
static void put(uint32_t a, uint32_t v)
{
 assert(a <= sizeof(ram) - 4u);
 memcpy(ram + a, &v, 4); writes++;
}
static uint32_t get(uint32_t a)
{
 uint32_t v; memcpy(&v, ram + a, 4); return v;
}
static void clear(uint32_t a, uint32_t n)
{
 assert(a <= sizeof(ram) - n); writes++;
}
int main(void)
{
 static const uint32_t profiles[][4] = {
  {0x67454C1Eu, 0x454340u, 0x1FC0CC0u, 0x1FC2340u},
  {0xE84C9242u, 0x454240u, 0x1FC0BC0u, 0x1FC2240u},
  {0x0DD8941Cu, 0x4586F0u, 0x1FC4BC0u, 0x1FC6240u},
  {0xD07E8F35u, 0x4586F0u, 0x1FC4BC0u, 0x1FC6240u}
 };
 unsigned p, mode, output, j, k;
 uint32_t crc, a;
 for (p=0; p<4; p++) for(mode=1;mode<=3;mode++)
 for(output=0;output<=2;output++)
 {
  memset(ram,0,sizeof(ram)); crc=profiles[p][0];
  lrps2_patch_manager_display_profile(crc);
  lrps2_patch_manager_output_request((int)output);
  lrps2_patch_manager_display_latch((int)mode);
  for(j=1;j<4;j++)
  {
   a=profiles[p][j]; put(a,0x44D80000u);put(a+16u,0x45140000u);
   for(k=1;k<8;k++) if(k!=4)put(a+4u*k,0x76540000u+k);
  }
  assert(lrps2_patch_manager_display_apply_boot(crc,ram,sizeof(ram),put));
  assert(get(profiles[p][1])==(output==1?0x44D30000u:0x44D80000u));
  assert(get(profiles[p][1]+16u)==(output==1?0x45168000u:0x45140000u));
  if(output==0)continue;
  /* Simulate a previous core's saved template and already-live owners. */
  put(profiles[p][1],0x44D80000u);put(profiles[p][1]+16u,0x45140000u);
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)mode,ram,sizeof(ram),clear));
  for(j=1;j<4;j++)
  {
   a=profiles[p][j];
   assert(get(a)==(output==1?0x44D30000u:0x44D80000u));
   assert(get(a+16u)==(output==1?0x45168000u:0x45140000u));
   for(k=1;k<8;k++)if(k!=4)assert(get(a+4u*k)==0x76540000u+k);
  }
  writes=0;
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)mode,ram,sizeof(ram),clear));
  assert(!writes);
  /* An inactive or differently-owned record is not guessed or repaired. */
  a=profiles[p][2];put(a,0);put(a+16u,0);
  a=profiles[p][3];put(a,0xDEADBEEFu);put(a+16u,0x45140000u);
  writes=0;
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,(int)mode,ram,sizeof(ram),clear));
  assert(!writes && !get(profiles[p][2]) && get(profiles[p][3])==0xDEADBEEFu);
 }
 for(p=0;p<4;p++)
 {
  crc=profiles[p][0];lrps2_patch_manager_display_profile(crc);
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);
  lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_OFF);
  a=profiles[p][1];put(a,0x44D80000u);put(a+16u,0x45140000u);
  writes=0;
  assert(lrps2_patch_manager_display_apply_boot(crc,ram,sizeof(ram),put));
  assert(lrps2_patch_manager_display_resume(p==0?1:-1,LRPS2_PATCH_DISPLAY_OFF,ram,sizeof(ram),clear));
  assert(!writes && get(a)==0x44D80000u && get(a+16u)==0x45140000u);
 }
 return 0;
}
