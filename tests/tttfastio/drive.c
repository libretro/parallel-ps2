/* Use the actual CDVD command predicates against an isolated drive. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef uint32_t u32;
enum { CDVD_MODE_2048=2, CDVD_SOURCE_ISO=3 };
static struct {
 int AbortRequested, SectorCnt, ReadMode, BlockSize;
 u32 SeekToSector;
} cdvd;
static u32 ElfCRC;
typedef struct { struct { u32 lba; } entry; u32 length; } isofs_file_t;
static int media, valid, opens;
static int CDVDsys_GetSourceType(void) { return media; }
static int isofs_file_open(isofs_file_t *f, void *unused, const char *path)
{
 (void)unused;
 assert(path && path[0]=='T');
 opens++;
 f->entry.lba=24;
 f->length=1000*2048;
 return valid;
}
#include "../../pcsx2/CDVD/TTTTheaterRead.inc"
int main(void)
{
 unsigned i;
 cdvd.BlockSize=2048;
 cdvd.ReadMode=CDVD_MODE_2048;
 cdvd.SectorCnt=144;
 ElfCRC=0x67454c1e;
 media=CDVD_SOURCE_ISO;
 assert(!theater_read(24) && !opens);
 cdvdSetTTTTheater(ElfCRC+1);
 assert(!theater_read(24) && !opens);
 cdvdSetTTTTheater(ElfCRC);
 assert(!theater_read(24) && opens==1);
 valid=1;
 assert(!theater_read(23) && !theater_read(881) && !theater_read(0xffffffffu));
 assert(theater_read(880) && opens==2);
 for(i=0;i<144;i++){
  cdvd.SeekToSector=880+i;
  cdvd.SectorCnt=144-(int)i;
  assert(theater_command());
  cdvd.SectorCnt--;
  assert(!theater_command());
  cdvd.SectorCnt++;
  cdvd.AbortRequested=1;
  assert(!theater_command());
  cdvd.AbortRequested=0;
 }
 cdvdSetTTTTheater(0);
 assert(!theater_command() && !theater_read(24));
 cdvdSetTTTTheater(ElfCRC);
 media=0;
 assert(!theater_read(24));
 media=CDVD_SOURCE_ISO;
 cdvd.SectorCnt=-1;assert(!theater_read(24));
 cdvd.SectorCnt=0;assert(!theater_read(24));
 cdvd.SectorCnt=145;assert(!theater_read(24));
 cdvd.SectorCnt=1;cdvd.ReadMode=0;assert(!theater_read(24));
 cdvd.ReadMode=CDVD_MODE_2048;cdvd.BlockSize=2352;assert(!theater_read(24));
 cdvd.BlockSize=2064;assert(theater_read(1023) && opens==3);
 return 0;
}
