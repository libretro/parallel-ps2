#include <assert.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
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
 uint32_t crc, data, dx, direct, panel, original;
 for (c = 0; c < 4; c++)
 {
 crc = crcs[c];
 data = c == 1 ? 0x100u : 0;
 dx = c >= 2 ? 0x3f7d24u : c == 1 ? 0x3f6ad4u : 0x3f6b74u;
 direct = c >= 2 ? 0x3dcc68u : c == 1 ? 0x3dbaa8u : 0x3dbb48u;
 panel = c >= 2 ? 0x3dd854u : c == 1 ? 0x3dc694u : 0x3dc734u;
 original = c >= 2 ? 0x080e6838u : c == 1 ? 0x080e6572u : 0x080e6594u;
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
  assert(get(panel) == 0x0803f7f8u);
  /* The exact previous 720 layout upgrades without changing its state tag.
   * A damaged helper must fail before any repair or resume write. */
  put(0xfdf38u, 0x8d2c0008u);put(0xfdf3cu, 0x8d2d000cu);put(panel, original);
  put(0xfdf40u, 0xdeadbeefu);writes = 0;
  assert(!lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(!writes && get(0xfdf38u) == 0x8d2c0008u && get(panel) == original);
  put(0xfdf40u, 0x01800825u);
  assert(lrps2_patch_manager_display_resume(c == 0 ? 1 : -1, (int)mode, ram, sizeof(ram), clear));
  assert(get(0xfdf38u) == 0xdd2c0008u && !get(0xfdf3cu) && get(panel) == 0x0803f7f8u);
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
