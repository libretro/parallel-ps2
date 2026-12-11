#include <assert.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#include "../../patch_manager/ttt/ui_draw_patches.h"
static unsigned char ram[0x00800000];
static unsigned writes;
static void clear(uint32_t a, uint32_t n) { assert(a + n <= sizeof(ram)); writes++; }
static void put(uint32_t a, uint32_t v)
{
 assert(a <= sizeof(ram) - 4u);
 memcpy(ram + a, &v, 4);
 writes++;
}
static uint32_t get(uint32_t a)
{
 uint32_t v;
 memcpy(&v, ram + a, 4);
 return v;
}
int main(void)
{
 static const uint32_t crcs[] = {0x67454c1eu, 0xe84c9242u, 0x0dd8941cu, 0xd07e8f35u};
 unsigned mode, c;
 uint32_t crc, data, dx, direct, panel, original, commit;
 for (c = 0; c < 4; c++)
 {
 crc = crcs[c];
 data = c == 1 ? 0x100u : 0;
 dx = c >= 2 ? 0x3f7d24u : c == 1 ? 0x3f6ad4u : 0x3f6b74u;
 direct = c >= 2 ? 0x3dcc68u : c == 1 ? 0x3dbaa8u : 0x3dbb48u;
 panel = c >= 2 ? 0x3dd854u : c == 1 ? 0x3dc694u : 0x3dc734u;
 original = c >= 2 ? 0x080e6838u : c == 1 ? 0x080e6572u : 0x080e6594u;
 commit = c >= 2 ? 0x39a0e0u : c == 1 ? 0x3995c8u : 0x399650u;
 lrps2_patch_manager_display_profile(crc);
 for (mode = 1; mode <= 3; mode++)
 {
  memset(ram, 0, sizeof(ram));
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);
  lrps2_patch_manager_display_latch((int)mode);
  writes = 0;
  /* Reject a truncated guest RAM view before invoking the writer. */
  assert(!lrps2_patch_manager_display_apply_boot(crc, ram, 0, put));
  assert(!writes);
  assert(lrps2_patch_manager_display_apply_boot(crc, ram, sizeof(ram), put));
  assert(writes);
  assert(get(0x50cfe0u - data + (c >= 2 ? 0x4380u : 0u)) == 0x010c0000u);
  assert(get(0x518c00u - data + (c >= 2 ? 0x4380u : 0u)) == 0x6980u);
  assert(get(0x518c08u - data + (c >= 2 ? 0x4380u : 0u)) == 0x02cf0000u);
  assert(get(dx) == (c >= 2 ? 0x64e300d8u : 0x64e300e8u));
  assert(lrps2_patch_manager_display_state_mode() == (int)(mode | 24u));
  writes = 0;
  assert(lrps2_patch_manager_display_apply_boot(crc, ram, sizeof(ram), put));
  assert(!writes);
  assert(lrps2_patch_manager_display_apply_periodic(crc, ram, sizeof(ram), put));
  put(0x50cfe0u - data + (c >= 2 ? 0x4380u : 0u), 0x1234u);
  writes = 0;
  assert(lrps2_patch_manager_display_apply_periodic(crc, ram, sizeof(ram), put));
  assert(!writes && get(0x50cfe0u - data + (c >= 2 ? 0x4380u : 0u)) == 0x1234u);
  assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(get(panel) == original);
  /* Upgrade only an exact previous UI helper; a damaged old installation
   * must not be accepted as either version or mutate any guest code. */
  {
   const ttt_ui_profile* up=&ttt_ui_profiles[c];
   size_t k;
   for(k=0;k<up->legacy_count;k++)put(up->legacy_words[k].address,up->legacy_words[k].value);
   put(up->legacy_words[0].address,0xdeadbeefu);writes=0;
   assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
   assert(!writes);
   put(up->legacy_words[0].address,up->legacy_words[0].value);
   assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
   for(k=0;k<up->count;k++)assert(get(up->words[k].address)==up->words[k].value);
  }

  /* The immediately previous saturated-Z helper is also a complete,
   * separately validated state format. Reject corruption atomically. */
  {
   const ttt_ui_profile* up=&ttt_ui_profiles[c];
   size_t k;
   for(k=0;k<up->previous_count;k++)put(up->previous_words[k].address,up->previous_words[k].value);
   put(up->previous_words[0].address,0xdeadbeefu);writes=0;
   assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
   assert(!writes);
   put(up->previous_words[0].address,up->previous_words[0].value);
   assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
   for(k=0;k<up->count;k++)assert(get(up->words[k].address)==up->words[k].value);
  }

  /* A legacy command list upgrades all linked geometry and scrolling words;
   * reject unknown code before repairing even one of them. */
  {
   uint32_t shift = c >= 2 ? 0x1138u : c == 1 ? (uint32_t)-0xa0 : 0u;
   uint32_t row = 0x3dcc18u + shift, height = 0x3dd02cu + shift;
   assert(get(row) == 0x24040050u && get(height) == 0x2407016au);
   put(0x3dccdcu+shift,0x27d10140u);put(0x3dcd04u+shift,0x27d10140u);
   put(0x3dcd90u+shift,0x03c0302du);
   assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
   assert(get(0x3dccdcu+shift)==0x27d10150u && get(0x3dcd04u+shift)==0x27d10150u);
   assert(get(0x3dcd90u+shift)==0x27c60010u);

   put(row, 0x24040048u);put(height, 0xdeadbeefu);writes = 0;
   assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
   assert(!writes && get(row) == 0x24040048u);
   put(height, 0x2407014au);
   assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
   assert(get(row) == 0x24040050u && get(height) == 0x2407016au);
  }

  /* The exact previous 720 layout upgrades without changing its state tag.
   * A damaged helper must fail before any repair or resume write. */
  put(0xfdf38u, 0x8d2c0008u);put(0xfdf3cu, 0x8d2d000cu);put(panel, original);
  put(0xfdf40u, 0xdeadbeefu);writes = 0;
  assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(!writes && get(0xfdf38u) == 0x8d2c0008u && get(panel) == original);
  put(0xfdf40u, 0x01800825u);
  assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(get(0xfdf38u) == 0xdd2c0008u && !get(0xfdf3cu) && get(panel) == original);
  /* A modern helper is checked in full, including its feature flags. */
  put(0xf7800u, 0xdeadbeefu);writes = 0;
  assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(!writes);
  put(0xf7800u, 0x0004402bu);
  put(0xfde88u, 0x1234u);writes = 0;
  assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(!writes);
  put(0xfde88u, mode == 1 ? 1u : 3u);
  /* A real pre-fix state has the original central entry and no new cave. */
  put(0xfde90u, 0x0004402bu);put(0xfde94u, 0x000840c0u);
  put(commit, 0x27bdffa0u);put(commit+4u, 0xffb40040u);
  {
   static const uint32_t offset[] = {0,0x180,0x324,0x608,0xbec};
   unsigned k;
   uint32_t common = c >= 2 ? 0x3ce970u : c == 1 ? 0x3cd7b0u : 0x3cd850u;
   put(common, 0x0803f7a4u);put(common+4u, 0);
   for(k=0;k<5;k++)put(direct+offset[k],0x0803f7f8u);
  }
  put(0xf7800u, 0xa5a5a5a5u);put(0xfde88u, 0);
  assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(get(0xf7800u) == 0x0004402bu && get(commit) == 0x0803dff0u);
  assert(get(0xfde88u) == (mode == 1 ? 1u : 3u));
  put(direct, 0xdeadbeefu);
  writes = 0;
  assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(!writes);
  lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);
  lrps2_patch_manager_display_latch((int)mode);
  assert(lrps2_patch_manager_display_state_mode() == (int)mode);
  assert(lrps2_patch_manager_display_output_word(dx, 0x1234u) == 0x1234u);
 }
 }
 lrps2_patch_manager_display_latch(0);
 assert(lrps2_patch_manager_display_apply_boot(crc, 0, 0, 0));
 return 0;
}
