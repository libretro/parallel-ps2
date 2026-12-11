/* Immutable identities for the six verified 748-record EE file tables.
 * Offsets are game addresses; hashes cover every table word, not a few
 * suggestive entries. Other engine layouts have no cache profile. */
#ifndef LRPS2_TTT_MEMORY_PROFILES_H
#define LRPS2_TTT_MEMORY_PROFILES_H
#include <stddef.h>
#include <stdint.h>
typedef struct TttMemoryProfile
{
 uint32_t crc, entry, heap, table, records, get_memory;
 uint64_t table_hash;
} TttMemoryProfile;
static const TttMemoryProfile ttt_memory_profiles[] = {
 {0x67454C1Eu,0x003572A0u,0x00032110u,0x00509E40u,748u,0x00400640u,0xBBF7CAC259351BE9ULL},
 {0xE84C9242u,0x00357248u,0x00032210u,0x00509D40u,748u,0x00400580u,0xFE872F03F7CAE229ULL},
 {0x0DD8941Cu,0x003572A0u,0x0002E210u,0x0050E1C0u,748u,0x004017C0u,0x4087FBD086D91DF7ULL},
 {0xD07E8F35u,0x003572A0u,0x0002E210u,0x0050E1C0u,748u,0x004017C0u,0x4087FBD086D91DF7ULL},
 {0x06979F19u,0x00357208u,0x0010E450u,0x004F9F10u,748u,0x003FEF00u,0x490D3A3253086547ULL},
 {0xD73A8856u,0x003578A0u,0x00035618u,0x00506640u,748u,0x00404A80u,0xBBF7CAC259351BE9ULL},
};
static const TttMemoryProfile* ttt_memory_profile(uint32_t crc)
{
 size_t i;
 for (i = 0; i < sizeof(ttt_memory_profiles)/sizeof(ttt_memory_profiles[0]); i++)
  if (ttt_memory_profiles[i].crc == crc) return &ttt_memory_profiles[i];
 return NULL;
}
#endif
