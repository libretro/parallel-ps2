#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>
#include "CDVD/CDVD.h"
#include "CDVD/IsoFS/iso9660.h"
static const char* text;
static unsigned checks, failures, logs, live, fail_alloc;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
 printf("cdvdbootprobe line %d: %s\n", __LINE__, #c); } } while (0)
#ifdef __cplusplus
extern "C" {
#endif
void* probe_malloc(size_t n) { void* p; if (fail_alloc) return NULL; p = malloc(n); if (p) live++; return p; }
void probe_free(void* p) { if (p) live--; free(p); }
static void RETRO_CALLCONV logger(enum retro_log_level level, const char* fmt, ...) { (void)level; (void)fmt; logs++; }
retro_log_printf_t log_cb = logger;
CDVD_API CDVDapi_Iso;
bool isofs_file_open(isofs_file_t* f, const isofs_dir_t* d, const char* path)
{
 (void)d; CHECK(!strcmp(path, "SYSTEM.CNF;1"));
 memset(f, 0, sizeof(*f)); if (!text) return false;
 f->length = (u32)strlen(text); return true;
}
size_t isofs_file_read_line(isofs_file_t* f, char* out, size_t size)
{
 size_t n = 0;
 while (f->offset < f->length && text[f->offset] != '\n')
 { if (n + 1 < size) out[n++] = text[f->offset]; f->offset++; }
 if (f->offset < f->length) f->offset++;
 if (size) out[n] = 0;
 return n;
}
#ifdef __cplusplus
}
#endif
static void query(const char* cnf, int expected, int region, const char* path)
{
 char name[128]; int got_region = 99; int published = cdvdGetDiscRegion();
 text = cnf; logs = 0; memset(name, 0xa5, sizeof(name));
 CHECK(cdvdProbeBootElf(name, sizeof(name), &got_region) == expected);
 CHECK(got_region == region); CHECK(!strcmp(name, path));
 CHECK(cdvdGetDiscRegion() == published); CHECK(!logs && !live);
}
int main(void)
{
 char name[128]; int region;
 CDVDsys_SetFile((CDVD_SourceType)CDVD_SOURCE_ISO, "cdrom://G:/drive.iso");
 CDVDsys_ChangeSource((CDVD_SourceType)CDVD_SOURCE_ISO);
 CHECK(CDVDsys_IsPhysical());
 CDVDsys_SetFile((CDVD_SourceType)CDVD_SOURCE_ISO, "cdrom://drive0-track01.bin");
 CHECK(CDVDsys_IsPhysical());
 CDVDsys_SetFile((CDVD_SourceType)CDVD_SOURCE_ISO, "test.iso");
 CHECK(!CDVDsys_IsPhysical());
 CDVDsys_ChangeSource((CDVD_SourceType)CDVD_SOURCE_NODISC);
 CHECK(!CDVDsys_IsPhysical());
 text = "BOOT2 = cdrom0:\\PAL_TEST.01;1\nVMODE = PAL\nVER = 1.0\n";
 CHECK(GetPS2ElfName(name, sizeof(name)) == 2);
 CHECK(cdvdGetDiscRegion() == 1 && logs > 0);
 query("BOOT2 = cdrom0:\\TEST_000.01;1\nVMODE = NTSC\n", 2, 0, "cdrom0:\\TEST_000.01;1");
 query(" BOOT2\t=  cdrom0:\\TEST_000.01;1  \n", 2, 0, "cdrom0:\\TEST_000.01;1");
 query("BOOT=cdrom:\\PS1.EXE;1\nVMODE=PAL\n", 1, 1, "cdrom:\\PS1.EXE;1");
 query("VMODE=PAL\n", 0, -1, ""); query("", 0, -1, ""); query(NULL, 0, -1, "");
 query("bad line\nBOOT2=\nBOOT2=cdrom0:\\GOOD;1\n", 2, 0, "cdrom0:\\GOOD;1");
 text = "BOOT2=cdrom0:\\TOO_LONG;1\nVMODE=NTSC\n";
 logs = 0; region = 99;
 CHECK(cdvdProbeBootElf(name, 4, &region) == 0);
 CHECK(!name[0] && region == -1 && cdvdGetDiscRegion() == 1 && !logs && !live);
 CHECK(cdvdProbeBootElf(NULL, sizeof(name), &region) == 0 && region == -1);
 CHECK(cdvdProbeBootElf(name, 0, NULL) == 0);
 fail_alloc = 1; query(text, 0, -1, ""); fail_alloc = 0;
 text = "BOOT2=cdrom0:\\NTSC_TEST.01;1\n";
 CHECK(GetPS2ElfName(name, sizeof(name)) == 2 && cdvdGetDiscRegion() == 0);
 query("VMODE=PAL\nBOOT2=cdrom0:\\OTHER;1\n", 2, 1, "cdrom0:\\OTHER;1");
 text = NULL; CHECK(GetPS2ElfName(name, sizeof(name)) == 0);
 CHECK(cdvdGetDiscRegion() == -1 && !live);
 printf("cdvdbootprobe: %u checks, %u failures\n", checks, failures);
 return failures ? 1 : 0;
}
