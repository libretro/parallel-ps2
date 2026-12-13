#include "../../pcsx2/GS/Renderers/HW/GSHWLowBankSprites.h"
#include <assert.h>
#include <stdio.h>

static int eligible(uint64_t f, uint64_t p, uint64_t t, uint64_t z,
 uint64_t scan, int x0, int y0, int x1, int y1)
{
 return gs_hw_low_bank_sprite_bounds(8388608u, f, p, t, z, scan, x0, y0, x1, y1);
}
int main(void)
{
 const uint64_t f = ((uint64_t)0x100d4u), p = ((uint64_t)0x206u);
 const uint64_t z = (((uint64_t)1u << 32) | 0x3100008cu);
 unsigned page, height, accepted = 0;
 assert(eligible(f,p,0x20000,z,0,0,0,64,1104));
 assert(!eligible(f,p|16,0,z,0,0,0,64,1104)); /* textured */
 assert(!eligible(f,p|64,0,z,0,0,0,64,1104)); /* blended */
 assert(!eligible(f|((uint64_t)1u << 32),p,0,z,0,0,0,64,32)); /* masked */
 assert(!eligible(f,p,1,z,0,0,0,64,32)); /* alpha test */
 assert(!eligible(f,p,0x4000,z,0,0,0,64,32)); /* destination alpha */
 assert(!eligible(f,p,0x10000,z,0,0,0,64,32)); /* depth test */
 assert(eligible(f,p,0x30000,z,0,0,0,64,32)); /* enabled but always passes */
 assert(!eligible(f,p,0x50000,z,0,0,0,64,32)); /* actual depth read */
 assert(eligible(f,p,0,0,0,0,0,64,32)); /* ZTE off disables depth writes */
 assert(!eligible(f,p,0x30000,0,0,0,0,64,32)); /* depth write */
 assert(!eligible(f,p,0,z,1,0,0,64,32)); /* scanmask */
 assert(!eligible(f,p,0,z,0,-1,0,64,32));
 assert(!eligible(f,p,0,z,0,0,0,129,32));
 assert(!eligible(f,p,0,z,0,0,0,64,2049));
 assert(!eligible(f,p,0,z,0,0,32,64,32));
 assert(!eligible((f & ~((uint64_t)0x3ffu))|512,p,0,z,0,0,0,64,1));
 assert(eligible(((uint64_t)0x101ffu),p,0,z,0,0,0,64,32));
 assert(!eligible(((uint64_t)0x101ffu),p,0,z,0,0,0,64,33));
 assert(!eligible(((uint64_t)0x101ffu),p,0,z,0,0,0,65,1));
 assert(!gs_hw_low_bank_sprite_bounds(4194304u,f,p,0,z,0,0,0,64,32));
 for(page=0;page<1024;page++) for(height=1;height<=2048;height++)
 {
  if(eligible(((uint64_t)0x10000u)|page,p,0,z,0,0,0,64,(int)height))
  {
   /* Last potentially touched PSMCT32 page, including its whole 8 KiB:
    * the legacy rasterizer's four-MiB wrap must be unreachable. */
   const uint64_t last_byte=((uint64_t)page+(height-1)/32)*8192+8191;
   assert(last_byte < 4194304u);
   accepted++;
  }
 }
 printf("low-bank sprite guard: %u bounded footprints checked\n",accepted);
 return 0;
}
