/* SLUS-20001: direct-mapped cache of 2048-byte data sectors.
 * Storage belongs to the guest: tags at 32MiB, payload after 128KiB.
 * The boot patch bounds the EE heap to retail RAM. The main thread's
 * stack also retains its retail bounds, below this cache.
 * A sector snapshot is required: the IOP reuses its DMA destination.
 * Metadata and payload therefore survive and rewind with EE RAM. */
#ifndef LRPS2_TTT_XRAM_H
#define LRPS2_TTT_XRAM_H
#include <stdint.h>
#include <string.h>
#include "memory_profiles.h"
#define TTT_XRAM_BEGIN 0x02000000u
#define TTT_XRAM_SLOTS 32768u
#define TTT_XRAM_DATA (TTT_XRAM_BEGIN + TTT_XRAM_SLOTS * 4u)
#define TTT_XRAM_END (TTT_XRAM_DATA + TTT_XRAM_SLOTS * 2048u)
/* Two counters after the payload: backend requests avoided and issued. */
#define TTT_XRAM_STATS TTT_XRAM_END
/* One bit per physical data sector, from the verified executable's file
 * table. Only files loaded to EE RAM are retained: movies, BGM streams
 * and filler must not evict the fighters and stages. The ISO filesystem
 * supplies the archive LBA; rebuilt discs need not place it at sector 24. */
#define TTT_XRAM_FILTER (TTT_XRAM_STATS + 0x1000u)
#define TTT_XRAM_SECTORS 0x80000u
#define TTT_XRAM_RESERVED_END (TTT_XRAM_FILTER + TTT_XRAM_SECTORS / 8u)
static int ttt_xram_eligible(const unsigned char* ram, uint32_t sector)
{
	return sector < TTT_XRAM_SECTORS &&
		   (ram[TTT_XRAM_FILTER + sector / 8u] & (1u << (sector & 7)));
}
static uint64_t ttt_xram_table_hash(const unsigned char* table, uint32_t records)
{
 uint32_t i, word;
 uint64_t hash = 14695981039346656037ULL;
 for (i = 0; i < records * 4u; i++)
 {
  memcpy(&word, table + i * 4u, 4);
  hash = (hash ^ word) * 1099511628211ULL;
 }
 return hash;
}
static int ttt_xram_profile_matches(const unsigned char* ram, uint32_t size,
 const TttMemoryProfile* profile)
{
 return ram && profile && size >= TTT_XRAM_RESERVED_END && profile->records &&
  profile->table < size && profile->records <= (size - profile->table) / 16u &&
  ttt_xram_table_hash(ram + profile->table, profile->records) == profile->table_hash;
}
static int ttt_xram_build_filter(unsigned char* ram, uint32_t backing_size,
 uint32_t archive, uint32_t sectors, const TttMemoryProfile* profile)
{
	uint32_t i, n, first, count, size, index, marked = 0;
	const unsigned char* table;
	if (archive >= TTT_XRAM_SECTORS || sectors > TTT_XRAM_SECTORS - archive ||
		!ttt_xram_profile_matches(ram, backing_size, profile))
		return 0;
	table = ram + profile->table;
	memset(ram + TTT_XRAM_FILTER, 0, TTT_XRAM_SECTORS / 8u);
	for (i = 0; i < profile->records; i++)
	{
		memcpy(&first, table + i * 16u, 4);
		memcpy(&size, table + i * 16u + 4, 4);
		memcpy(&index, table + i * 16u + 12, 4);
		if (index != i || size <= 0x350au || first < 0x4820u)
			continue;
		size -= 0x350au;
		first -= 0x4820u;
		count = size / 2048u + ((size & 2047u) != 0);
		if (first >= sectors || count > sectors - first)
			continue;
		first += archive;
		for (n = 0; n < count; n++)
			ram[TTT_XRAM_FILTER + (first + n) / 8u] |= (unsigned char)(1u << ((first + n) & 7));
		marked++;
	}
	return marked != 0;
}
static const unsigned char* ttt_xram_get(const unsigned char* ram, uint32_t sector)
{
	uint32_t tag;
	if (!ttt_xram_eligible(ram, sector))
		return NULL;
	memcpy(&tag, ram + TTT_XRAM_BEGIN + (sector & (TTT_XRAM_SLOTS - 1)) * 4u, 4);
	return tag == sector + 1 ? ram + TTT_XRAM_DATA + (sector & (TTT_XRAM_SLOTS - 1)) * 2048u : NULL;
}
static void ttt_xram_clear(unsigned char* ram)
{
	memset(ram + TTT_XRAM_BEGIN, 0, TTT_XRAM_SLOTS * 4u);
	memset(ram + TTT_XRAM_STATS, 0, 8);
}
static void ttt_xram_put(unsigned char* ram, uint32_t sector, const void* src)
{
	uint32_t tag = sector + 1;
	uint32_t slot = sector & (TTT_XRAM_SLOTS - 1);
	if (!tag || !ttt_xram_eligible(ram, sector))
		return;
	memcpy(ram + TTT_XRAM_DATA + slot * 2048u, src, 2048);
	memcpy(ram + TTT_XRAM_BEGIN + slot * 4u, &tag, 4);
}
#endif
