static unsigned test_game_bias, test_sdata_bias, test_region;
#define POSE_GAME_ADDR(a) ((a)==0x4334C0u ? (test_region==4?0x43BEC0u:test_region==3?0x432110u:test_region==2?0x4377E0u:0x4334C0u-test_game_bias) : ((a)==0x5F5C18u || (a)==0x5F5C20u) ? (a)-test_sdata_bias : (a)-test_game_bias)
#define POSE_EXTRA_HZ(hz) (test_region == 2 && (hz) == 60)
/* Reuse the synthetic pose fixture; never a disc/BIOS/asset capture. */
#define main pose_fixture_main
#include "../tttpose/main.c"
#undef main
#include "../../patch_manager/ttt/pose/generated.h"
#include "../../patch_manager/ttt/native_pose.h"
#include <stddef.h>
#include "../../patch_manager/ttt/pose/generated_usa1.h"
#include "../../patch_manager/ttt/pose/generated_pal.h"
#include "../../patch_manager/ttt/pose/generated_jp3.h"
#include "../../patch_manager/ttt/pose/generated_korea.h"
static const uint32_t usa2_entry_marker = TTT_POSE_BREAK_ENTRY;
static const uint32_t usa2_post_marker = TTT_POSE_BREAK_POST;
#undef TTT_POSE_BREAK_ENTRY
#undef TTT_POSE_BREAK_POST
#define TTT_POSE_BREAK_ENTRY (test_region == 4 ? TTT_KOREA_POSE_BREAK_ENTRY : test_region == 3 ? TTT_JP3_POSE_BREAK_ENTRY : test_region == 2 ? TTT_PAL_POSE_BREAK_ENTRY : test_region == 1 ? TTT_USA1_POSE_BREAK_ENTRY : usa2_entry_marker)
#define TTT_POSE_BREAK_POST (test_region == 4 ? TTT_KOREA_POSE_BREAK_POST : test_region == 3 ? TTT_JP3_POSE_BREAK_POST : test_region == 2 ? TTT_PAL_POSE_BREAK_POST : test_region == 1 ? TTT_USA1_POSE_BREAK_POST : usa2_post_marker)

void (*lrps2_ttt_pose_write_range)(uint32_t, uint32_t);
static unsigned unprotect_calls;
static void unprotect_test(uint32_t a, uint32_t n)
{
   assert(a < 0x2000000u && n <= 0x2000000u - a);
   assert(!(a & 0xFFFu) && !(n & 0xFFFu));
   unprotect_calls++;
}
uint32_t (*lrps2_ttt_pose_break_hook)(uint32_t, uint32_t, unsigned char *,
                                      size_t);
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
static unsigned test_round;
#endif
static unsigned char expected_pose[2][0x8800];
static unsigned char prepared[sizeof(pose_cache)];
static void install(void)
{
   U32(TTT_POSE_NATIVE_ENTRY) = TTT_POSE_BREAK_ENTRY;
   U32(TTT_POSE_NATIVE_POST) = TTT_POSE_BREAK_POST;
   U32(0xF8424u) = 0x3C040009u;
}
static void run_native(unsigned hz, unsigned phase)
{
   unsigned s, j, k;
   unsigned char *initial;
   uint32_t next;
#if defined(__SSE2__) || defined(_M_X64)
   unsigned saved_csr, call_csr;
#endif
   setup(hz, phase);
   install();
   initial = (unsigned char *)malloc(0x2000000);
   assert(initial);
   memcpy(initial, pose_test_ram, 0x2000000);
   ttt_pose_prepare();
   memcpy(prepared, &cache, sizeof(cache));
   baseline(hz, phase);
   ttt_pose_apply();
   for (s = 0; s < 2; s++)
      memcpy(expected_pose[s], MEM(fighter(s)), sizeof(expected_pose[s]));
   memcpy(pose_test_ram, initial, 0x2000000);
   free(initial);
   lrps2_ttt_pose_configure(1, 1);
#if defined(__SSE2__) || defined(_M_X64)
   saved_csr = _mm_getcsr();
   call_csr = (saved_csr & ~0x6000u) | (test_round << 13) | 0x20u;
   _mm_setcsr(call_csr);
#endif
   next =
       lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 4, TTT_POSE_BREAK_ENTRY,
                              pose_test_ram, 0x2000000);
#if defined(__SSE2__) || defined(_M_X64)
   assert(_mm_getcsr() == call_csr);
#endif
   assert(next == 0xF8410u);
   assert(!memcmp(prepared, MEM(TTT_POSE_CACHE_BEGIN), sizeof(cache)));
#if defined(__SSE2__) || defined(_M_X64)
   _mm_setcsr(saved_csr);
#endif
   baseline(hz, phase);
#if defined(__SSE2__) || defined(_M_X64)
   _mm_setcsr(call_csr);
#endif
#if defined(__SSE2__) || defined(_M_X64)
   call_csr = _mm_getcsr();
#endif
   next = lrps2_ttt_pose_service(TTT_POSE_NATIVE_POST + 4, TTT_POSE_BREAK_POST,
                                 pose_test_ram, 0x2000000);
#if defined(__SSE2__) || defined(_M_X64)
   assert(_mm_getcsr() == call_csr);
   _mm_setcsr(saved_csr);
#endif
   assert(next == (test_region == 4 ? 0x39B760u : test_region == 3 ? 0x357B38u : test_region == 1 ? 0x357B78u : 0x357BD0u));
   for (s = 0; s < 2; s++)
   {
      assert(
          !memcmp(expected_pose[s], MEM(fighter(s)), sizeof(expected_pose[s])));
      assert(U32(TTT_POSE_FLAGS + s * 4) == MAGIC);
      /* Model the existing assembly restore, which consumes these same flags.
       */
      for (j = 0; j <= NODES; j++)
      {
         unsigned off = j == ROOT ? 0x560u : 0xDB0u + j * 0xC0u,
                  count = j == ROOT ? 16u : 44u;
         for (k = 0; k < count; k++)
            U32(fighter(s) + off + k * 4) = U32(previous(s) + off + k * 4);
      }
      assert(!memcmp(before[s], MEM(fighter(s)), sizeof(before[s])));
   }
}
int main(void)
{
   unsigned region;
   uint32_t test_crc;
   lrps2_ttt_pose_write_range = unprotect_test;
   pose_test_ram = (unsigned char *)calloc(1, 0x2000000);
   assert(pose_test_ram);
   for (region = 0; region < 6; region++)
   {
   test_region = region == 5 ? 4u : region == 4 ? 3u : region >= 2 ? 2u : region;
   test_game_bias = test_region == 4 ? 0x3800u : test_region == 3 ? 0xDC300u : test_region == 2 ? 0u - 0x3F00u : test_region == 1 ? 0x100u : 0u;
   test_sdata_bias = test_region == 3 ? 0x10100u : test_game_bias;
   test_crc = region == 5 ? 0xD73A8856u : region == 4 ? 0x06979F19u : region == 0 ? 0x67454C1Eu : region == 1 ? 0xE84C9242u : region == 2 ? 0x0DD8941Cu : 0xD07E8F35u;
   lrps2_ttt_pose_profile(test_crc);
#if defined(__SSE2__) || defined(_M_X64)
   for (test_round = 0; test_round < 4; test_round++)
#endif
   {
      if(test_region == 2) {run_native(60,10);run_native(60,50);}
      run_native(120, 60);
      run_native(90, 30);
      run_native(90, 60);
   }
   lrps2_ttt_pose_configure(0, 1);
   assert(lrps2_ttt_pose_patch_word((test_region == 4 ? 0x357E88u : test_region == 3 ? 0x357770u : test_region == 1 ? 0x3577B0u : 0x357808u), TTT_POSE_ENTRY_CALL) ==
          TTT_POSE_ENTRY_CALL);
   assert(!lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 4,
                                  TTT_POSE_BREAK_ENTRY, pose_test_ram,
                                  0x2000000));
   lrps2_ttt_pose_configure(1, 0);
   assert(lrps2_ttt_pose_patch_word((test_region == 4 ? 0x357E88u : test_region == 3 ? 0x357770u : test_region == 1 ? 0x3577B0u : 0x357808u), TTT_POSE_ENTRY_CALL) ==
          TTT_POSE_ENTRY_CALL);
   assert(lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 4,
                                 TTT_POSE_BREAK_ENTRY, pose_test_ram,
                                 0x2000000) == TTT_POSE_ENTRY);
   lrps2_ttt_pose_configure(1, 1);
   assert(lrps2_ttt_pose_patch_word((test_region == 4 ? 0x357E88u : test_region == 3 ? 0x357770u : test_region == 1 ? 0x3577B0u : 0x357808u), TTT_POSE_ENTRY_CALL) ==
          (0x0C000000u | (TTT_POSE_NATIVE_ENTRY >> 2)));
   assert(lrps2_ttt_pose_patch_word(0xF84D8, TTT_POSE_POST_JUMP) ==
          (0x08000000u | (TTT_POSE_NATIVE_POST >> 2)));
   assert(!lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 8,
                                  TTT_POSE_BREAK_ENTRY, pose_test_ram,
                                  0x2000000));
   assert(!lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 4,
                                  TTT_POSE_BREAK_ENTRY, pose_test_ram,
                                  0x1FFFFFF));
   assert(!lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 4, 0, pose_test_ram,
                                  0x2000000));
   setup(120, 60);
   install();
   lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 4, TTT_POSE_BREAK_ENTRY,
                          pose_test_ram, 0x2000000);
   baseline(120, 60);
   MEM(TTT_POSE_CACHE_BEGIN)[offsetof(pose_cache, next)] = 0;
   assert(lrps2_ttt_pose_service(TTT_POSE_NATIVE_POST + 4, TTT_POSE_BREAK_POST,
                                 pose_test_ram, 0x2000000) == (test_region == 4 ? 0x39B760u : test_region == 3 ? 0x357B38u : test_region == 1 ? 0x357B78u : 0x357BD0u));
   assert(!U32(TTT_POSE_CACHE_BEGIN + offsetof(pose_cache, magic)) &&
          !U32(TTT_POSE_FLAGS));
   U32(TTT_POSE_NATIVE_ENTRY) ^= 64;
   assert(!lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY + 4,
                                  TTT_POSE_BREAK_ENTRY, pose_test_ram,
                                  0x2000000));
   assert(unprotect_calls);
   setup(120,60);install();
   lrps2_ttt_pose_profile(region ? 0x67454C1Eu : 0xE84C9242u);
   assert(!lrps2_ttt_pose_service(TTT_POSE_NATIVE_ENTRY+4,TTT_POSE_BREAK_ENTRY,pose_test_ram,0x2000000));
   lrps2_ttt_pose_profile(test_crc);

   }
   free(pose_test_ram);
   puts("tttnativepose: scalar/SIMD pose equivalence, guest-RAM state, "
        "protocol gates, fallback and corrupt adjacency passed");
   return 0;
}
