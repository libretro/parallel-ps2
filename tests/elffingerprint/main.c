#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>
#include "Elfheader.h"
#include "CDVD/IsoFS/iso9660.h"
#include "patch_manager/ttt/display_fingerprints.h"
static u8 image[2048], original[2048];
static unsigned checks, failures, short_word;
static u32 bytes_read;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
 printf("elffingerprint line %d: %s\n", __LINE__, #c); } } while (0)
#ifdef __cplusplus
extern "C" {
#endif
static void RETRO_CALLCONV logger(enum retro_log_level l, const char* f, ...) { (void)l; (void)f; }
retro_log_printf_t log_cb = logger;
u32 isofs_file_seek(isofs_file_t* f, u32 offset)
{ f->offset = offset < f->length ? offset : f->length; return f->offset; }
s32 isofs_file_read(isofs_file_t* f, void* dst, s32 len)
{
 u32 n = (u32)len; if (n > f->length - f->offset) n = f->length - f->offset;
 if (short_word && n == 4) n--;
 bytes_read += n;
 memcpy(dst, image + f->offset, n); f->offset += n; return (s32)n;
}
#ifdef __cplusplus
}
#endif
static u32 crc(void)
{
 unsigned i; u32 sum = 0, word;
 for (i = 0; i < sizeof(image); i += 4) { memcpy(&word, image + i, 4); sum ^= word; }
 return sum;
}
static void put(u32 offset, u32 value) { memcpy(image + offset, &value, 4); }
static int verify(isofs_file_t* f, const elf_word_fingerprint* words, u32 count)
{
 int ok = elf_verify_iso_words(f, crc(), words, count);
 CHECK(ElfCRC == 123 && ElfEntry == 456 && !strcmp(LastELF, "unchanged"));
 return ok;
}
int main(void)
{
 ELF_HEADER h; u32 p[8]; unsigned i;
 isofs_file_t* f = (isofs_file_t*)calloc(1, sizeof(*f));
 static elf_word_fingerprint words[513];
 if (!f) return 2;
 /* Every real boot profile must fit the actual verifier, not just the
  * generator's ELF-section reader. One oversized entry rejects the table. */
 for (i = 0; i < sizeof(ttt_display_boot_profiles) / sizeof(ttt_display_boot_profiles[0]); i++)
  CHECK(ttt_display_boot_profiles[i].count > 0 && ttt_display_boot_profiles[i].count <= ELF_WORD_FINGERPRINT_MAX);
 memset(&h, 0, sizeof(h)); memcpy(h.e_ident, "\177ELF\1\1\1", 7);
 h.e_type = 2; h.e_machine = 8; h.e_version = 1; h.e_ehsize = sizeof(h);
 h.e_phoff = sizeof(h); h.e_phentsize = 32; h.e_phnum = 2;
 memcpy(image, &h, sizeof(h));
 memset(p, 0, sizeof(p)); p[0] = 1; p[1] = 256; p[2] = 0x100000; p[4] = 512; p[5] = 640;
 memcpy(image + h.e_phoff, p, sizeof(p));
 p[1] = 1024; p[2] = 0x200000; p[4] = p[5] = 128;
 memcpy(image + h.e_phoff + 32, p, sizeof(p));
 for (i = 0; i < 128; i++)
 { words[i].address = 0x100000 + i * 4; words[i].value = 0x12340000 + i; put(256 + i * 4, words[i].value); }
 for (i = 128; i < 513; i++) words[i] = words[0];
 memcpy(original, image, sizeof(image)); f->length = sizeof(image);
 ElfCRC = 123; ElfEntry = 456; strcpy(LastELF, "unchanged");
 CHECK(verify(f, words, 128)); CHECK(verify(f, words, 1));
 CHECK(verify(f, words, 256)); CHECK(verify(f, words, 360));
 CHECK(verify(f, words, 511)); CHECK(verify(f, words, 512));
 words[511].value ^= 1; CHECK(!verify(f, words, 512)); words[511].value ^= 1;
 words[256].value ^= 1; CHECK(!verify(f, words, 360)); words[256].value ^= 1;
 words[255].value ^= 1; CHECK(!verify(f, words, 256)); words[255].value ^= 1;
 {
  elf_word_profile profiles[3];u32 selected=99;
  profiles[0].crc=crc()^1u;profiles[0].words=words;profiles[0].count=128;
  profiles[1]=profiles[0];profiles[1].crc=crc();
  profiles[2]=profiles[0];profiles[2].crc=crc()^2u;
  bytes_read=0;
  CHECK(elf_verify_iso_word_profiles(f,profiles,3,&selected));CHECK(selected==1);
  CHECK(bytes_read<=sizeof(image)+1024u);
  CHECK(ElfCRC==123 && ElfEntry==456 && !strcmp(LastELF,"unchanged"));
  profiles[2].crc=profiles[1].crc;bytes_read=0;selected=99;
  CHECK(!elf_verify_iso_word_profiles(f,profiles,3,&selected));CHECK(selected==99 && !bytes_read);
  profiles[2].crc=crc()^2u;profiles[1].crc=crc()^4u;
  CHECK(!elf_verify_iso_word_profiles(f,profiles,3,&selected));CHECK(selected==99);
  profiles[1].crc=crc();profiles[1].words=NULL;
  CHECK(!elf_verify_iso_word_profiles(f,profiles,3,&selected));CHECK(selected==99);
  profiles[1].words=words;
  profiles[1].count=512;
  CHECK(elf_verify_iso_word_profiles(f,profiles,3,&selected));CHECK(selected==1);
  profiles[1].count=513;bytes_read=0;selected=99;
  CHECK(!elf_verify_iso_word_profiles(f,profiles,3,&selected));CHECK(selected==99 && !bytes_read);
  profiles[1].count=128;
  CHECK(!elf_verify_iso_word_profiles(f,profiles,0,&selected));
  CHECK(!elf_verify_iso_word_profiles(f,profiles,17,&selected));
  CHECK(!elf_verify_iso_word_profiles(f,NULL,3,&selected));
  words[0].value^=1;CHECK(!elf_verify_iso_word_profiles(f,profiles,3,&selected));words[0].value^=1;
  CHECK(selected==99);
 }

 CHECK(!elf_verify_iso_words(f, crc() ^ 1, words, 128));
 CHECK(!verify(f, words, 513)); CHECK(!verify(f, words, 0));
 CHECK(!elf_verify_iso_words(NULL, crc(), words, 1));
 CHECK(!elf_verify_iso_words(f, crc(), NULL, 1));
 words[0].value ^= 1; CHECK(!verify(f, words, 128)); words[0].value ^= 1;
 words[0].address++; CHECK(!verify(f, words, 128)); words[0].address--;
 words[0].address = 0x100200; CHECK(!verify(f, words, 1));
 words[0].address = 0x300000; CHECK(!verify(f, words, 1)); words[0].address = 0x100000;
 /* Compensating changes retain the CRC but fail the word fingerprints. */
 put(256, words[0].value ^ 1); put(260, words[1].value ^ 1);
 CHECK(!verify(f, words, 128)); memcpy(image, original, sizeof(image));
 short_word = 1; CHECK(!verify(f, words, 128)); short_word = 0;
 /* Malformed load mappings, all checked against their recomputed CRC. */
 put(h.e_phoff + 32 + 8, 0x100000); CHECK(!verify(f, words, 1));
 memcpy(image, original, sizeof(image));
 put(h.e_phoff + 32 + 8, 0x100001); CHECK(!verify(f, words, 1));
 memcpy(image, original, sizeof(image));
 put(h.e_phoff + 4, 0xfffffff0u); CHECK(!verify(f, words, 1));
 memcpy(image, original, sizeof(image));
 put(h.e_phoff + 20, 1); CHECK(!verify(f, words, 1));
 memcpy(image, original, sizeof(image));
 put(h.e_phoff + 8, 0xfffffff0u); CHECK(!verify(f, words, 1));
 memcpy(image, original, sizeof(image));
 image[5] = 2; CHECK(!verify(f, words, 1)); memcpy(image, original, sizeof(image));
 put(28, 2047); CHECK(!verify(f, words, 1)); memcpy(image, original, sizeof(image));
 f->length = 1; CHECK(!verify(f, words, 1));
 free(f);
 printf("elffingerprint: %u checks, %u failures\n", checks, failures);
 return failures ? 1 : 0;
}
