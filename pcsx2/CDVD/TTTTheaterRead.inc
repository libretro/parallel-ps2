/* Theatre asset reads use the original backend, DMA, error handling and
 * completion interrupt. The timing override belongs to one command only.
 * Never reopen the filesystem while thawing an in-flight read. */
static u32 theater_crc, theater_first, theater_end;
static u32 theater_lba, theater_sectors;

void cdvdSetTTTTheater(u32 crc)
{
 if (crc != theater_crc) {
  theater_crc = crc;
  theater_first = theater_end = 0;
  theater_lba = theater_sectors = 0;
 }
}

static bool theater_command(void)
{
 return theater_end && !cdvd.AbortRequested && cdvd.SectorCnt > 0 &&
  cdvd.SeekToSector >= theater_first && cdvd.SeekToSector < theater_end &&
  (u32)cdvd.SectorCnt == theater_end - cdvd.SeekToSector;
}

static bool theater_read(u32 first)
{
 isofs_file_t archive;
 if (!theater_crc || theater_crc != ElfCRC || cdvd.ReadMode != CDVD_MODE_2048 ||
     (cdvd.BlockSize != 2048 && cdvd.BlockSize != 2064) ||
     cdvd.SectorCnt <= 0 || cdvd.SectorCnt > 144 ||
     CDVDsys_GetSourceType() != CDVD_SOURCE_ISO)
  return false;
 if (!theater_sectors) {
  if (!isofs_file_open(&archive, NULL, "TEKKEN.BIN;1")) return false;
  theater_lba = archive.entry.lba;
  theater_sectors = archive.length / 2048u;
 }
 if (first < theater_lba || first - theater_lba >= theater_sectors ||
     (u32)cdvd.SectorCnt > theater_sectors - (first - theater_lba) ||
     first > 0xffffffffu - (u32)cdvd.SectorCnt)
  return false;
 theater_first = first;
 theater_end = first + cdvd.SectorCnt;
 return true;
}
