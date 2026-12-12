#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define HAVE_NO_LANGEXTRA
#include "libretro/libretro_core_options.h"
#include "patch_manager/patch_manager.h"
int main(void)
{
 static const uint32_t crcs[]={0x67454C1Eu,0xE84C9242u,0x0DD8941Cu,0xD07E8F35u,0x40DA9BB8u,0x844B58EEu,0x06979F19u,0xD73A8856u};
 unsigned i,found=0;
 for(i=0;i<sizeof(crcs)/sizeof(crcs[0]);i++)assert(lrps2_patch_manager_ttt_texture_detail_supported(crcs[i]));
 assert(!lrps2_patch_manager_ttt_texture_detail_supported(0));
 assert(!lrps2_patch_manager_ttt_texture_detail_supported(0x12345678u));
 for(i=0;option_defs_us[i].key;i++)
  if(!strcmp(option_defs_us[i].key,"pcsx2_patch_ttt_graphics"))
  {
   assert(!strcmp(option_defs_us[i].desc_categorized,"Graphics Enhancements"));
   assert(!strcmp(option_defs_us[i].default_value,"disabled"));
   assert(!strcmp(option_defs_us[i].values[0].value,"disabled"));
   assert(!strcmp(option_defs_us[i].values[1].value,"enabled"));
   assert(!option_defs_us[i].values[2].value);found++;
  }
 assert(found==1);
 puts("tttgraphicsoption: dedicated option metadata, eight exact CRCs and unknown-build rejection passed");return 0;
}
