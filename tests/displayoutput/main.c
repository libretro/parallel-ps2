#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../../patch_manager/patch_manager.h"
int main(void)
{
 int mode;
 lrps2_patch_manager_display_profile(0x67454c1eu);
 assert(lrps2_patch_manager_output_mode(NULL)==LRPS2_DISPLAY_OUTPUT_VESA);
 assert(lrps2_patch_manager_output_mode("Stock")==LRPS2_DISPLAY_OUTPUT_STOCK);
 assert(lrps2_patch_manager_output_mode("Progressive (Cable)")==LRPS2_DISPLAY_OUTPUT_CABLE);
 assert(lrps2_patch_manager_output_mode("Progressive (VESA)")==LRPS2_DISPLAY_OUTPUT_VESA);
 assert(lrps2_patch_manager_output_mode("garbage")==LRPS2_DISPLAY_OUTPUT_STOCK);
 for(mode=1;mode<=3;mode++)
 {
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);
  lrps2_patch_manager_display_latch(mode);
  assert(lrps2_patch_manager_display_state_mode()==mode);
  assert(lrps2_patch_manager_display_output_word(0x398954u,0x2406001au)==0x2406001au);
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);
  assert(lrps2_patch_manager_output_active()==LRPS2_DISPLAY_OUTPUT_VESA);
  lrps2_patch_manager_display_latch(mode);
  assert(lrps2_patch_manager_display_state_mode()==(mode|24));
  assert(lrps2_patch_manager_display_output_word(0x398954u,0x2406001au)==0x24060050u);
  assert(lrps2_patch_manager_display_output_word(0x3f6b4cu,0x26450022u)==0x26450023u);
  assert(lrps2_patch_manager_display_output_word(0x3f6b74u,0x64e30114u)==0x64e300e8u);
  assert(lrps2_patch_manager_display_output_word(0x398ae0u,0x240701e0u)==0x240701e0u);
  lrps2_patch_manager_display_latch(0);
  assert(lrps2_patch_manager_display_state_mode()==0);
  assert(lrps2_patch_manager_output_active()==LRPS2_DISPLAY_OUTPUT_STOCK);
  assert(lrps2_patch_manager_display_output_word(0x398954u,0x24060002u)==0x24060002u);
 }
 lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);
 puts("displayoutput: Stock/Cable/VESA parsing, boot latch, CRT words and distinct state identities ok");
 return 0;
}
