/* Exact executable/driver identities. These five drivers have identical
 * text, relocation tables and buffer geometry. Their build strings differ,
 * so keep each complete normalized-code and raw-input hash independently.
 * The Korean driver has a separate relocation and geometry profile.
 * Early Japanese layouts are deliberately absent. */
#ifndef LRPS2_TTT_FAST_IO_BUILDS_H
#define LRPS2_TTT_FAST_IO_BUILDS_H
#include <stdint.h>
#include <stddef.h>
typedef struct TttFastIOIdentity
{
 uint32_t crc;
 uint64_t code_hash, image_hash;
} TttFastIOIdentity;
static const TttFastIOIdentity ttt_fastio_identities[] = {
 {0xD73A8856u, 0x898108495f67e336ULL, 0x9ea363b28065d7dULL},
 {0x67454C1Eu, 0xfc3b59f784f293a9ULL, 0x5239d31cf048c450ULL},
 {0xE84C9242u, 0x43523ec4e2f8a7baULL, 0x99e6a27582106c21ULL},
 {0x0DD8941Cu, 0x6b40be5a8f7813a9ULL, 0x6e36b4f09ce803ccULL},
 {0xD07E8F35u, 0xd5fa0422c0f074eeULL, 0xf586ed170cf869e8ULL},
 {0x06979F19u, 0x1d1d5f00c91af2a9ULL, 0xa1099210b9b110abULL},
};
static const TttFastIOIdentity* ttt_fastio_identity(uint32_t crc)
{
 size_t i;
 for (i = 0; i < sizeof(ttt_fastio_identities) / sizeof(ttt_fastio_identities[0]); i++)
  if (ttt_fastio_identities[i].crc == crc) return &ttt_fastio_identities[i];
 return NULL;
}
#endif
