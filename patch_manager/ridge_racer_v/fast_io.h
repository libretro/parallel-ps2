/* Included by libretro/main.c at the EE patch boundary. */
typedef struct rr5_archive_loader
{
	u32 crc, call, jal, archive_bytes;
} rr5_archive_loader;

static const rr5_archive_loader* rr5_loader;
static u32 rr5_first_sector;
static u32 rr5_media;

static const rr5_archive_loader* rr5_loader_for_crc(u32 crc)
{
	static const rr5_archive_loader builds[] = {
		{0x4f9c7fcfu, 0x2926d4u, 0x0c0b1a4cu, 489742336u},
		{0x06ad9ca0u, 0x292fb4u, 0x0c0b1de0u, 481452032u},
		{0x5bbc2f40u, 0x29481cu, 0x0c0b25e2u, 481452032u}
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
	u32 sector, count, dst;
	if (!loader || cpuRegs.pc != loader->call + 4)
		return 0;

	/* Reproduce the JAL link and its delay slot (addu a0,a0,t0).
	 * The preceding guest code has checked readiness and resolved the
	 * archive entry. The separate IOP transfer call never passes here. */
	sector = cpuRegs.GPR.r[4].UL[0] + cpuRegs.GPR.r[8].UL[0];
	count = cpuRegs.GPR.r[5].UL[0];
	dst = cpuRegs.GPR.r[6].UL[0];
	cpuRegs.GPR.r[4].UD[0] = (s64)(s32)sector;
	cpuRegs.GPR.r[31].UD[0] = loader->call + 8;
	cpuRegs.pc = (loader->jal & 0x03ffffffu) << 2;
	if (rr5_media != cdvdImageGeneration() || cdvd.Tray.trayState != CDVD_DISC_ENGAGED ||
		CDVDsys_GetSourceType() != CDVD_SOURCE_ISO || loader->crc != ElfCRC ||
		cpuRegs.GPR.r[8].UL[0] != rr5_first_sector || sector < rr5_first_sector ||
		!count || count > loader->archive_bytes / 2048u ||
		sector - rr5_first_sector > loader->archive_bytes / 2048u - count ||
		dst < 0x100000u || dst >= ps2_exposed_ram || (dst & 63u) ||
		count > (ps2_exposed_ram - dst) / 2048u)
		return 1;

	state_clear_ee_ram(dst, count * 2048u);
	if (!cdvdReadImageData(eeMem->Main + dst, sector, count))
		return 1;
	cpuRegs.GPR.r[2].UD[0] = 1;
	cpuRegs.pc = loader->call + 8;
	return 1;
}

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
}
