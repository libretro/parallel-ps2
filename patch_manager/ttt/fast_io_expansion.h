#ifndef LRPS2_TTT_FAST_IO_EXPANSION_H
#define LRPS2_TTT_FAST_IO_EXPANSION_H
#include "fast_io.h"

#define TTT_FASTIO_BANK_BYTES 0x80000u
#define TTT_FASTIO_EXTRA_BYTES 0x100000u
#define TTT_FASTIO_ORIGINAL_BLOCK 0x11cd00u
#define TTT_FASTIO_EXPANDED_BLOCK 0x21cd00u
#define TTT_FASTIO_WIDE_CHECK 0x2a020101u
#define TTT_FASTIO_WIDE_LIMIT 0x24100100u

TTT_FASTIO_FN uint64_t ttt_fastio_hash_words(const unsigned char* bytes, uint32_t size)
{
 uint32_t off;
 uint64_t hash = 14695981039346656037ULL;
 for (off = 0; off < size; off += 4)
  hash = (hash ^ ttt_fastio_word(bytes + off)) * 1099511628211ULL;
 return hash;
}

/* This first supported kernel profile is deliberately fixed-address.
 * Unknown versions/layouts keep the ordinary 144-sector path. Only links,
 * loader flags and resolved import J targets vary; ABI/ordinals stay hashed. */
TTT_FASTIO_FN uint64_t ttt_fastio_loader_hash(const unsigned char* code)
{
 uint32_t off, word, header = 0xffffffffu, stub = 0xffffffffu;
 uint64_t hash = 14695981039346656037ULL;
 for (off = 0; off < 0x18f0u; off += 4)
 {
  word = ttt_fastio_word(code + off);
  if (word == 0x41e00000u && off <= 0x18f0u - 20u)
  {
   header = off;
   stub = off + 20u;
  }
  if (off == header + 4u) word = 0;
  if (off == header + 8u) word &= 0xffffu;
  if (off == stub)
  {
   if (off + 8u <= 0x18f0u && (word >> 26 == 2 || word == 0x03e00008u) &&
    ttt_fastio_word(code + off + 4u) >> 16 == 0x2400u)
   {
    word = 0x03e00008u;
    stub += 8u;
   }
   else stub = 0xffffffffu;
  }
  hash = (hash ^ word) * 1099511628211ULL;
 }
 return hash;
}

TTT_FASTIO_FN int ttt_fastio_kernel_profile(const unsigned char* ram, uint32_t size)
{
 static const char name[] = "System_Memory_Manager";
 return size == 0x800000u &&
  ttt_fastio_word(ram + 0x804u) == 0x1470u &&
  !memcmp(ram + 0x1470u, name, sizeof(name)) &&
  (ttt_fastio_word(ram + 0x808u) & 0xffffu) == 0x101u &&
  ttt_fastio_word(ram + 0x818u) == 0x830u &&
  ttt_fastio_word(ram + 0x81cu) == 0xc40u &&
  ttt_fastio_word(ram + 0x820u) == 0x40u &&
  ttt_fastio_word(ram + 0x824u) == 0x10u &&
  ttt_fastio_word(ram + 0x14b0u) == 0x7fff00u &&
  ttt_fastio_word(ram + 0x14b4u) == 0x1500u &&
  ttt_fastio_hash_words(ram + 0x890u, 0xbe0u) == 0xce93d7d23e479fb7ULL;
}

/* Validate the complete recognized descriptor list before authorizing any
 * write. Nonempty extents must cover the heap in order; unused descriptors
 * are zero. The returned block is allocated by native SYSMEM, never inferred
 * from a gap or a supposedly unused upper RAM address. */
TTT_FASTIO_FN int ttt_fastio_heap_layout(const unsigned char* ram, uint32_t size,
 uint32_t owned_start, uint32_t owned_size, uint32_t* max_free)
{
 uint32_t node = 0x1504u, end = 0, visited = 0, largest = 0;
 int found = 0;
 if (size != 0x800000u) return 0;
 while (node)
 {
  uint32_t info, start, bytes;
  if ((node & 3u) || node > size - 8u || ++visited > 4096u) return 0;
  info = ttt_fastio_word(ram + node + 4u);
  start = ((info >> 1) & 0x7fffu) << 8;
  bytes = (info >> 17) << 8;
  if (bytes)
  {
   if (start != end || bytes > 0x7fff00u - end) return 0;
   end += bytes;
   if ((info & 1u) && start == owned_start && bytes == owned_size) found = 1;
   if (!(info & 1u) && bytes > largest) largest = bytes;
  }
  else if (info) return 0;
  node = ttt_fastio_word(ram + node);
 }
 if (end != 0x7fff00u) return 0;
 if (max_free) *max_free = largest;
 return owned_size ? found : 1;
}

TTT_FASTIO_FN int ttt_fastio_heap(const unsigned char* ram, uint32_t size,
 uint32_t owned_start, uint32_t owned_size, uint32_t* max_free)
{
 return ttt_fastio_kernel_profile(ram, size) &&
  ttt_fastio_heap_layout(ram, size, owned_start, owned_size, max_free);
}

TTT_FASTIO_FN uint32_t ttt_fastio_bank_word(unsigned index, uint32_t bank)
{
 unsigned part = index % 5u;
 if (part == 0u)
  return index < 5u ? 0x000234c0u : (index < 10u ? 0x00023cc0u : 0x000224c0u);
 if (part < 3u) return 0;
 if (part == 3u) return 0x3c020000u | ((bank + 0x8000u) >> 16);
 return 0x24420000u | (bank & 0xffffu);
}

TTT_FASTIO_FN int ttt_fastio_bank_geometry(const unsigned char* code, uint32_t bank)
{
 unsigned i;
 for (i = 0; i < 15u; i++)
  if (ttt_fastio_word(code + ttt_fastio_bank_offsets[i]) !=
   ttt_fastio_bank_word(i, bank)) return 0;
 return 1;
}

TTT_FASTIO_FN int ttt_fastio_expanded_geometry(const unsigned char* ram,
 uint32_t size, uint32_t base)
{
 uint32_t bank;
 if (base < 48u || base > size || TTT_FASTIO_MODULE_SIZE > size - base ||
  !ttt_fastio_heap(ram, size, base - 48u, TTT_FASTIO_EXPANDED_BLOCK, NULL))
  return 0;
 bank = base - 48u + TTT_FASTIO_ORIGINAL_BLOCK;
 return ttt_fastio_bank_geometry(ram + base, bank);
}
/* Only the verified game caller's relocatable module allocation is eligible.
 * FileInfo and the borrowed, native-owned input image remain unchanged so a
 * failed native allocation can take the game's ordinary retry/base path. */
TTT_FASTIO_FN int ttt_fastio_allocation_context_hash(const unsigned char* ram, uint32_t size,
 uint32_t image, uint32_t stack, uint64_t expected)
{
 static const uint32_t info[9] = {
  4u, 0u, 0x127e0u, 0u, 0x9af0u, 0xd00u, 0x112484u, 0x11cc74u, 0xa090u
 };
 static const char module_name[] = "Moldule_File_loader";
 uint32_t node = 0x800u, visited = 0, name, i, largest = 0;
 uint64_t hash = 14695981039346656037ULL;
 int linked = 0;
 if (!ttt_fastio_kernel_profile(ram, size) || stack > size - 0x34u ||
  image > size - 0x1021du || (image & 0xffu) ||
  !ttt_fastio_heap(ram, size, image, 0x10300u, &largest) ||
  largest < TTT_FASTIO_EXPANDED_BLOCK ||
  ttt_fastio_loader_hash(ram + 0x13e30u) != 0x4593d94bed06c90cULL ||
  ttt_fastio_word(ram + 0x154f4u) != 0x080002c7u ||
  ttt_fastio_word(ram + 0x154f8u) != 0x24000004u)
  return 0;
 while (node)
 {
  uint32_t text, text_size, data_size, bss_size;
  if ((node & 3u) || node > size - 48u || ++visited > 512u) return 0;
  text = ttt_fastio_word(ram + node + 24u);
  text_size = ttt_fastio_word(ram + node + 28u);
  data_size = ttt_fastio_word(ram + node + 32u);
  bss_size = ttt_fastio_word(ram + node + 36u);
  if ((text & 3u) || text >= size || text_size > size - text ||
   data_size > size - text - text_size || bss_size > size - text - text_size - data_size)
   return 0;
  if (node == 0x13e00u)
  {
   name = ttt_fastio_word(ram + node + 4u);
   if (name > size - sizeof(module_name) ||
    memcmp(ram + name, module_name, sizeof(module_name)) ||
    (ttt_fastio_word(ram + node + 8u) & 0xffffu) != 0x101u ||
    text != 0x13e30u || text_size != 0x18f0u || data_size != 0xe0u || bss_size != 0x1cu)
    return 0;
   linked = 1;
  }
  node = ttt_fastio_word(ram + node);
 }
 if (!linked) return 0;
 for (i = 0; i < 9u; i++)
  if (ttt_fastio_word(ram + stack + 0x10u + i * 4u) != info[i]) return 0;
 for (i = 0; i < 0x1021du; i++)
  hash = (hash ^ ram[image + i]) * 1099511628211ULL;
 return expected && hash == expected;
}
/* Preserve the USA reference entry for synthetic ownership tests. */
TTT_FASTIO_FN int ttt_fastio_allocation_context(const unsigned char* ram, uint32_t size,
 uint32_t image, uint32_t stack)
{
 return ttt_fastio_allocation_context_hash(ram, size, image, stack,
  0x5239d31cf048c450ULL);
}
#endif
