#include <assert.h>
#include <string.h>
#define HAVE_NO_LANGEXTRA
#include "libretro/libretro_core_options.h"
int main(void)
{
 unsigned i, found=0;
 for(i=0;option_defs_us[i].key;i++)
 {
  if(!strcmp(option_defs_us[i].key,"pcsx2_patch_rr5_graphics"))
  {
   assert(!strstr(option_defs_us[i].info,"AA1"));
   assert(strstr(option_defs_us[i].info,"independently"));found++;
  }
  if(!strcmp(option_defs_us[i].key,"pcsx2_pgs_disable_mipmaps"))
  {
   assert(strstr(option_defs_us[i].info,"Ridge Racer V (Japan, US and PAL)"));found++;
  }
  if(!strcmp(option_defs_us[i].key,"pcsx2_patch_rr5_draw_distance"))
  {
   assert(!strcmp(option_defs_us[i].default_value,"disabled"));found++;
  }
 }
 assert(found==3);return 0;
}
