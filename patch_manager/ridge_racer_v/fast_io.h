/* Included by libretro/main.c at the EE patch boundary. */
typedef struct rr5_archive_loader
{
	u32 crc, call, jal, archive_bytes;
	u32 loading_draw, draw_jal, loop_branch;
} rr5_archive_loader;

static const rr5_archive_loader* rr5_loader;
static u32 rr5_first_sector;
static u32 rr5_media;

static const rr5_archive_loader* rr5_loader_for_crc(u32 crc)
{
	static const rr5_archive_loader builds[] = {
		{0x4f9c7fcfu, 0x2926d4u, 0x0c0b1a4cu, 489742336u, 0x245c5c, 0x0c0916b2, 0x21e018},
		{0x06ad9ca0u, 0x292fb4u, 0x0c0b1de0u, 481452032u, 0x245a9c, 0x0c091642, 0x21dfd0},
		{0x5bbc2f40u, 0x29481cu, 0x0c0b25e2u, 481452032u, 0x2465e4, 0x0c091914, 0x21e010}
	};
	unsigned i;
	for (i = 0; i < sizeof(builds) / sizeof(builds[0]); ++i)
		if (builds[i].crc == crc)
			return &builds[i];
	return NULL;
}

static int rr5_read_archive(void)
{
	const rr5_archive_loader* loader = rr5_loader;
	/* All three builds dispatch sceCdReadIOPMem 64 bytes before sceCdRead.
	 * Both paths have already checked readiness and selected an R5.ALL entry. */
	const int iop = loader && cpuRegs.pc == loader->call - 64 + 4;
	u32 sector, count, dst, call, jal, limit;
	if (!loader || (!iop && cpuRegs.pc != loader->call + 4))
		return 0;

	call = loader->call - (iop ? 64 : 0);
	jal = loader->jal + (iop ? 0x74 : 0);
	sector = cpuRegs.GPR.r[4].UL[0];
	if (iop)
	{
		/* Delay slot is lw a1,4(v0), from the archive directory. */
		const u32 entry = cpuRegs.GPR.r[2].UL[0];
		if ((entry & 3) || entry > ps2_exposed_ram - 8)
			return 0;
		memcpy(&count, eeMem->Main + entry + 4, sizeof(count));
		cpuRegs.GPR.r[5].UD[0] = (s64)(s32)count;
	}
	else
	{
		sector += cpuRegs.GPR.r[8].UL[0];
		cpuRegs.GPR.r[4].UD[0] = (s64)(s32)sector;
		count = cpuRegs.GPR.r[5].UL[0];
	}
	dst = cpuRegs.GPR.r[6].UL[0];
	limit = iop ? ps2_exposed_iop_ram : ps2_exposed_ram;
	cpuRegs.GPR.r[31].UD[0] = call + 8;
	cpuRegs.pc = (jal & 0x03ffffffu) << 2;
	if (rr5_media != cdvdImageGeneration() || cdvd.Tray.trayState != CDVD_DISC_ENGAGED ||
		CDVDsys_GetSourceType() != CDVD_SOURCE_ISO || loader->crc != ElfCRC ||
		(!iop && cpuRegs.GPR.r[8].UL[0] != rr5_first_sector) || sector < rr5_first_sector ||
		!count || count > loader->archive_bytes / 2048u ||
		sector - rr5_first_sector > loader->archive_bytes / 2048u - count ||
		dst < (iop ? 0x10000u : 0x100000u) || dst >= limit || (dst & 63u) ||
		count > (limit - dst) / 2048u)
		return 1;

	if (iop)
		psxCpu->Clear(dst, count * 512u);
	else
		state_clear_ee_ram(dst, count * 2048u);
	if (!cdvdReadImageData((iop ? iopMem->Main : eeMem->Main) + dst, sector, count))
		return 1;
	cpuRegs.GPR.r[2].UD[0] = 1;
	cpuRegs.pc = call + 8;
	return 1;
}

#include "loading_transition.h"

static void rr5_install_fast_io(void)
{
	const rr5_archive_loader* loader = rr5_loader;
	const char* path = patch_image_path();
	isofs_file_t archive;
	u32 words[4], replacement;
	if (!loader || ElfCRC != loader->crc || loader->call + 8 > ps2_exposed_ram)
		return;
	memcpy(words, eeMem->Main + loader->call - 8, sizeof(words));
	if (words[0] != 0x8c640000u || words[1] != 0x8c450004u ||
		(words[2] != loader->jal && words[2] != RR5_ARCHIVE_BREAK) || words[3] != 0x00882021u)
		return;
	replacement = loader->jal;
	if (setting_rr5_fast_io && path && *path && strncmp(path, "cdrom://", 8) &&
		isofs_file_open(&archive, NULL, "R5.ALL;1") && archive.length == loader->archive_bytes)
	{
		rr5_first_sector = archive.entry.lba;
		rr5_media = cdvdImageGeneration();
		lrps2_rr5_read_hook = rr5_read_archive;
		replacement = RR5_ARCHIVE_BREAK;
	}
	if (words[2] != replacement)
		state_write_ee_patch(loader->call, replacement);
	rr5_loading_transition(eeMem->Main, loader->loading_draw, loader->draw_jal,
		loader->loop_branch, replacement == RR5_ARCHIVE_BREAK, state_write_ee_patch);

	/* Check the IOP call independently, including its load delay slot. */
	memcpy(words, eeMem->Main + loader->call - 72, sizeof(words));
	if (words[0] == 0x00872021u && (words[1] >> 16) == 0x2787u &&
		(words[2] == loader->jal + 0x74 || words[2] == RR5_ARCHIVE_BREAK) && words[3] == 0x8c450004u)
	{
		if (replacement != RR5_ARCHIVE_BREAK)
			replacement = loader->jal + 0x74;
		if (words[2] != replacement)
			state_write_ee_patch(loader->call - 64, replacement);
	}
}
