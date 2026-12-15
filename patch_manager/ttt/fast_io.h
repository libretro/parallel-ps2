#ifndef LRPS2_TTT_FAST_IO_H
#define LRPS2_TTT_FAST_IO_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct TttFastIOProfile
{
 uint32_t size, imports_begin, imports_end;
 uint64_t hash;
 const uint32_t* hi;
 size_t nhi;
 const uint16_t *lo;
 size_t nlo;
 const uint16_t *j26;
 size_t nj26;
 const uint16_t *r32;
 size_t nr32;
 const uint16_t *imports;
 size_t nimports;
 const uint16_t *stubs;
 size_t nstubs;
} TttFastIOProfile;

/* The helpers below are defined in this header, and a unit that includes
 * it uses only some of them: marked so that is not a warning (GCC/clang
 * -Wunused-function; MSVC does not warn at its default level). */
#if defined(__GNUC__) || defined(__clang__)
#define TTT_FASTIO_FN static __attribute__((unused))
#else
#define TTT_FASTIO_FN static
#endif

#define TTT_FASTIO_CHECK 0x2104u
#define TTT_FASTIO_LIMIT 0x2110u
#define TTT_FASTIO_MODULE_SIZE 0x11cc74u
#define TTT_FASTIO_OLD_CHECK 0x2a020081u
#define TTT_FASTIO_NEW_CHECK 0x2a020091u
#define TTT_FASTIO_OLD_LIMIT 0x24100080u
#define TTT_FASTIO_NEW_LIMIT 0x24100090u

TTT_FASTIO_FN uint32_t ttt_fastio_word(const unsigned char* p)
{
 uint32_t value;
 memcpy(&value, p, sizeof(value));
 return value;
}

static const uint16_t ttt_fastio_bank_offsets[15] = {
 0x2134, 0x2138, 0x213c, 0x2140, 0x2144,
 0x221c, 0x2220, 0x2224, 0x2228, 0x222c,
 0x2284, 0x2288, 0x228c, 0x2290, 0x2294
};
static const uint32_t ttt_fastio_old_bank_words[15] = {
 0x000230c0u, 0x00c23021u, 0x000633c0u, 0x3c020009u, 0x2442b160u,
 0x000238c0u, 0x00e23821u, 0x00073bc0u, 0x3c020009u, 0x2442b160u,
 0x000220c0u, 0x00822021u, 0x000423c0u, 0x3c020009u, 0x2442b160u
};

/* The caller bounds the complete profile before borrowing guest RAM.
 * Inverse IRX relocation, without keeping any copy of guest instructions.
 * HI16 must use its paired signed LO16, including carry across bit15. */
TTT_FASTIO_FN uint64_t ttt_fastio_fingerprint_geometry_words(const unsigned char* code,
 uint32_t base, const TttFastIOProfile* profile, int expanded, uint32_t check_off, uint32_t limit_off, uint32_t canonical_check, uint32_t canonical_limit)
{
 uint32_t off, word, low, address;
 size_t hi = 0, lo = 0, j26 = 0, r32 = 0, imports = 0, stubs = 0;
 uint64_t hash = 14695981039346656037ULL;
 for (off = 0; off < profile->size; off += 4)
 {
  word = ttt_fastio_word(code + off);
  if (hi < profile->nhi && off == (profile->hi[hi] >> 16))
  {
   low = ttt_fastio_word(code + (profile->hi[hi] & 0xffffu));
   address = ((word & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)low - base;
   word = (word & 0xffff0000u) | (((address + 0x8000u) >> 16) & 0xffffu);
   hi++;
  }
  if (lo < profile->nlo && off == profile->lo[lo])
  {
   word = (word & 0xffff0000u) | ((word - base) & 0xffffu);
   lo++;
  }
  if (j26 < profile->nj26 && off == profile->j26[j26])
  {
   address = (((base + off + 4) & 0xf0000000u) | ((word & 0x03ffffffu) << 2)) - base;
   word = (word & 0xfc000000u) | ((address >> 2) & 0x03ffffffu);
   j26++;
  }
  if (r32 < profile->nr32 && off == profile->r32[r32])
  {
   word -= base;
   r32++;
  }
  /* Preserve import names, low ABI version, ordinal delay slots and
   * terminators. Only the loader-owned link/flags and resolved J vary. */
  if (imports < profile->nimports)
  {
   if (off == (uint32_t)profile->imports[imports] + 4)
    word = 0;
   if (off == (uint32_t)profile->imports[imports] + 8)
   {
    word &= 0xffffu;
    imports++;
   }
  }
  if (stubs < profile->nstubs && off == profile->stubs[stubs])
  {
   if (word != 0x03e00008u && word >> 26 != 2)
    return 0;
   word = 0x03e00008u;
   stubs++;
  }
  if (off == check_off)
   word = canonical_check;
  if (off == limit_off)
   word = canonical_limit;
  if (expanded)
  {
   unsigned bank_word;
   for (bank_word = 0; bank_word < 15u; bank_word++)
    if (off == ttt_fastio_bank_offsets[bank_word])
     word = ttt_fastio_old_bank_words[bank_word];
  }
  hash = (hash ^ word) * 1099511628211ULL;
 }
 return hash;
}

TTT_FASTIO_FN uint64_t ttt_fastio_fingerprint_geometry_at(const unsigned char* code,
 uint32_t base,const TttFastIOProfile* profile,int expanded,uint32_t check_off,uint32_t limit_off)
{
 return ttt_fastio_fingerprint_geometry_words(code,base,profile,expanded,check_off,limit_off,TTT_FASTIO_OLD_CHECK,TTT_FASTIO_OLD_LIMIT);
}

TTT_FASTIO_FN int ttt_fastio_matches_hash_words(const unsigned char* code,uint32_t base,
 const TttFastIOProfile* profile,uint64_t expected,uint32_t check_off,uint32_t limit_off,
 uint32_t canonical_check,uint32_t canonical_limit)
{
 uint32_t check=ttt_fastio_word(code+check_off),limit=ttt_fastio_word(code+limit_off);
 if(!((check==canonical_check && limit==canonical_limit) ||
      (check==canonical_check+16u && limit==canonical_limit+16u)))return 0;
 return expected && ttt_fastio_fingerprint_geometry_words(code,base,profile,0,check_off,limit_off,canonical_check,canonical_limit)==expected;
}

TTT_FASTIO_FN uint64_t ttt_fastio_fingerprint_geometry(const unsigned char* code,
 uint32_t base, const TttFastIOProfile* profile, int expanded)
{
 return ttt_fastio_fingerprint_geometry_at(code,base,profile,expanded,TTT_FASTIO_CHECK,TTT_FASTIO_LIMIT);
}

TTT_FASTIO_FN uint64_t ttt_fastio_fingerprint(const unsigned char* code,
 uint32_t base, const TttFastIOProfile* profile)
{
 return ttt_fastio_fingerprint_geometry(code, base, profile, 0);
}

TTT_FASTIO_FN int ttt_fastio_matches_hash_at(const unsigned char* code, uint32_t base,
 const TttFastIOProfile* profile, uint64_t expected, uint32_t check_off, uint32_t limit_off)
{
 uint32_t check = ttt_fastio_word(code + check_off);
 uint32_t limit = ttt_fastio_word(code + limit_off);
 if (!((check == TTT_FASTIO_OLD_CHECK && limit == TTT_FASTIO_OLD_LIMIT) ||
       (check == TTT_FASTIO_NEW_CHECK && limit == TTT_FASTIO_NEW_LIMIT)))
  return 0;
 return expected && ttt_fastio_fingerprint_geometry_at(code,base,profile,0,check_off,limit_off) == expected;
}

TTT_FASTIO_FN int ttt_fastio_matches_hash(const unsigned char* code, uint32_t base,
 const TttFastIOProfile* profile, uint64_t expected)
{
 return ttt_fastio_matches_hash_at(code,base,profile,expected,TTT_FASTIO_CHECK,TTT_FASTIO_LIMIT);
}

TTT_FASTIO_FN int ttt_fastio_matches(const unsigned char* code, uint32_t base,
 const TttFastIOProfile* profile)
{
 return ttt_fastio_matches_hash(code, base, profile, profile->hash);
}

#define TTT_FASTIO_MAX_MODULES 8
/* Only a recognized kernel ModuleInfo chain authorizes buffer ownership.
 * Collect first, mutate later: malformed/cyclic/oversized lists authorize
 * no writes, and unlinked copies in free RAM are never considered. */
TTT_FASTIO_FN unsigned ttt_fastio_owned_modules_layout(const unsigned char* ram, uint32_t size,
 uint32_t bases[TTT_FASTIO_MAX_MODULES],uint32_t expected_text,uint32_t expected_data,uint32_t expected_bss)
{
 static const char head_name[] = "System_Memory_Manager";
 static const char driver_name[] = "ZsRspu2Driver";
 uint32_t node = 0x800u, name, text, count = 0, visited = 0;
 if (size < 0x830u)
  return 0;
 name = ttt_fastio_word(ram + node + 4);
 if (name >= size || sizeof(head_name) > size - name ||
  memcmp(ram + name, head_name, sizeof(head_name)) ||
  (ttt_fastio_word(ram + node + 8) & 0xffffu) != 0x101u ||
  ttt_fastio_word(ram + node + 24) != 0x830u)
  return 0;
 while (node)
 {
  uint32_t text_size, data_size, bss_size;
  if ((node & 3) || node > size - 48u || ++visited > 512u)
   return 0;
  text = ttt_fastio_word(ram + node + 24);
  text_size = ttt_fastio_word(ram + node + 28);
  data_size = ttt_fastio_word(ram + node + 32);
  bss_size = ttt_fastio_word(ram + node + 36);
  if ((text & 3) || text >= size || text_size > size - text ||
   data_size > size - text - text_size || bss_size > size - text - text_size - data_size)
   return 0;
  name = ttt_fastio_word(ram + node + 4);
  if (name < size && sizeof(driver_name) <= size - name &&
   !memcmp(ram + name, driver_name, sizeof(driver_name)) &&
   (ttt_fastio_word(ram + node + 8) & 0xffffu) == 0x101u &&
   ttt_fastio_word(ram + node + 16) == text &&
   text_size == expected_text && data_size == expected_data && bss_size == expected_bss)
  {
   if (count == TTT_FASTIO_MAX_MODULES)
    return 0;
   bases[count++] = text;
  }
  node = ttt_fastio_word(ram + node);
 }
 return count;
}
TTT_FASTIO_FN unsigned ttt_fastio_owned_modules(const unsigned char* ram,uint32_t size,
 uint32_t bases[TTT_FASTIO_MAX_MODULES])
{
 return ttt_fastio_owned_modules_layout(ram,size,bases,0x9af0u,0xd00u,0x112484u);
}
#endif
