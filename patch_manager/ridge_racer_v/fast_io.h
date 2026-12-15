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

/* The shared Now Loading draw is reached once per loader iteration.
 * Replace just the lettering with a one-shot flag. Keep the clear, packet
 * submission and all the game's loader, audio and completion checks.
 * The loop back edge consumes the flag. Only marked iterations can bypass
 * the next wait, and the original wait (including FPS Unlock) still runs
 * periodically for work which needs a real VBlank. Both words of state
 * live in guest RAM, following the FPS code ending at 0xfe574. */
static void rr5_loading_transition(const rr5_archive_loader* loader, int enable)
{
	const u32 loop = loader->loop_branch;
	const u32 draw = loader->loading_draw;
	const u32 wait = loop - 0xb0;
	const u32 stub = 0xfe600;
	const u32 draw_patch = 0x0c000000 | (stub >> 2);
	const u32 loop_patch = 0x08000000 | ((stub + 16) >> 2);
	const u32 code[] = {
		0x3c080010, 0x03e00008, 0xad1fe680, 0, /* jr ra; sw ra,flag */
		0x3c080010, 0x8d09e680, 0x11200009, 0xad00e680, /* consume flag */
		0x8d0ae684, 0x254a0001, 0x2d4b0040, 0x11600004, /* at most 64 passes */
		0xad0ae684, 0x08000000 | ((wait + 8) >> 2), 0x8e62000c, 0, /* reuse field */
		0x08000000 | (wait >> 2), 0xad00e684 /* wait and reset counter */
	};
	u32 entry[3], tail[3], field[4], i;
	static const u32 empty[sizeof(code) / sizeof(code[0])] = {0};
	memcpy(entry, eeMem->Main + draw - 4, sizeof(entry));
	memcpy(tail, eeMem->Main + loop - 8, sizeof(tail));
	memcpy(field, eeMem->Main + wait + 8, sizeof(field));
	if (entry[0] != 0x0080802d || entry[2] != 0x0200202d ||
		tail[0] != 0x0050001b || tail[1] != 0x00001012 ||
		field[0] != 0x30420001 || field[1] != 0xae200000 || field[3] != 0xae62000c)
		return;
	if (entry[1] == draw_patch && tail[2] == loop_patch)
	{
		if (!enable)
		{
			state_write_ee_patch(draw, loader->draw_jal);
			state_write_ee_patch(loop, 0x1000ffd3);
		}
		return;
	}
	if (!enable || entry[1] != loader->draw_jal || tail[2] != 0x1000ffd3)
		return;
	/* Leave an occupied code area alone. A prior OFF restore can leave
	 * our own stub here, including when the restored PC is inside it. */
	if (memcmp(eeMem->Main + stub, empty, sizeof(code)) &&
		memcmp(eeMem->Main + stub, code, sizeof(code)))
		return;
	for (i = 0; i < sizeof(code) / sizeof(code[0]); ++i)
		state_write_ee_patch(stub + 4 * i, code[i]);
	state_write_ee_patch(0xfe680, 0);
	state_write_ee_patch(0xfe684, 0);
	state_write_ee_patch(draw, draw_patch);
	state_write_ee_patch(loop, loop_patch);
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
	rr5_loading_transition(loader, replacement == RR5_ARCHIVE_BREAK);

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
