/*  CDVD S-commands through cdvdWrite17/cdvdWrite16, as the IOP issues them,
 *  and the NVRAM file as cdvdLoadNVRAM takes it.
 *
 *  sceCdWriteILinkID (0x13) takes the ID as its eight parameter bytes
 *  (ps2sdk cdvdman sceCdWI: set_prev_command(0x13, buffer, 8, ...)), and
 *  sceCdReadILinkId (0x12) must then hand those eight bytes back. The
 *  write used to store the result buffer instead.
 *
 *  Includes CDVD.c for its static command handlers; the build drops the
 *  sections nothing reaches, which keeps the stubs below to a handful.
 */

#include "../../pcsx2/CDVD/CDVD.c"

EEVM_MemoryAllocMess* eeMem;
u32 BiosVersion = 0x0220;
u32 BiosRegion = 2;
bool BiosIsArcade;
char BiosPath[PCSX2_PATH_MAX];
bool NoOSD;
bool g_GameStarted;
bool g_SkipBiosHack;
retro_log_printf_t log_cb;
static CDVD_API s_api;
CDVD_API* CDVD = &s_api;

CDVD_SourceType CDVDsys_GetSourceType(void) { return CDVD_SOURCE_NODISC; }
bool CDVDsys_IsPhysical(void) { return false; }
s32 DoCDVDdetectDiskType(void) { return 0; }
void DoCDVDresetDiskTypeCache(void) {}
static bool fast_boot;
static bool effective_boot;
bool host_option_fast_boot(void) { return fast_boot; }
int host_clock_at_reset(int64_t* utc) { (void)utc; return HOST_CLOCK_NONE; }
void FWlinkId(u8 id[8]) { (void)id; }
bool emu_config_boot2_injection(void) { return effective_boot; }
void iopIntcIrq(uint irqType) { (void)irqType; }
void psxSetNextBranchDelta(s32 delta) { (void)delta; }
void vm_request_stop(void) {}
bool mecha_mg_keyed(void) { return false; }
int mecha_mg_scmd(u8 cmd, const u8* param, int param_cnt, u8* result, const MechaMgIds* ids)
{
	(void)cmd; (void)param; (void)param_cnt; (void)result; (void)ids;
	return -1;
}

static void quiet_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}

static int failures;

static void scmd(u8 cmd, const u8* param, int n)
{
	int i;
	cdvd.SCMDParamPos = 0;
	cdvd.SCMDParamCnt = 0;
	for (i = 0; i < n; i++)
		cdvdWrite17(param[i]);
	cdvdWrite16(cmd);
}

/* A COH-H board's NVRAM has no language or PStwo region block; read
 * back with those blank it must stay as it was, where a console's gets
 * the defaults filled in. */
static void test_nvram(const char* dir)
{
	const NVMLayout* l;
	FILE* f;
	char path[PCSX2_PATH_MAX];
	static u8 board[sizeof(s_nvram)];
	size_t i;

	for (i = 0; i < sizeof(board); i++)
		board[i] = (u8)(i * 7 + 3);
	BiosVersion = 0x0220;
	l = getNvmLayout();
	memset(board + l->config1 + 0x10, 0, 16);
	memset(board + l->regparams, 0, 12);
	snprintf(path, sizeof(path), "%s/bios.nvm", dir);
	f = fopen(path, "wb");
	if (!f || fwrite(board, 1, sizeof(board), f) != sizeof(board))
	{
		printf("  FAIL cannot write %s\n", path);
		failures++;
		if (f)
			fclose(f);
		return;
	}
	fclose(f);
	snprintf(BiosPath, PCSX2_PATH_MAX, "%s/bios.bin", dir);

	BiosIsArcade = true;
	memset(s_nvram, 0xEE, sizeof(s_nvram));
	cdvdLoadNVRAM();
	if (memcmp(s_nvram, board, sizeof(board)) != 0)
	{
		printf("  FAIL a COH-H BIOS: the NVRAM read back is not the file\n");
		failures++;
	}

	BiosIsArcade = false;
	memset(s_nvram, 0xEE, sizeof(s_nvram));
	cdvdLoadNVRAM();
	if (memcmp(s_nvram + l->config1 + 0x10, biosLangDefaults[BiosRegion], 16) != 0 ||
		memcmp(s_nvram + l->regparams, PStwoRegionDefaults[BiosRegion], 12) != 0)
	{
		printf("  FAIL a console BIOS: blank language and region not filled in\n");
		failures++;
	}
	memcpy(board + l->config1 + 0x10, biosLangDefaults[BiosRegion], 16);
	memcpy(board + l->regparams, PStwoRegionDefaults[BiosRegion], 12);
	if (memcmp(s_nvram, board, sizeof(board)))
	{
		printf("  FAIL repairing defaults changed console identity data\n");
		failures++;
	}
	remove(path);
	snprintf(path, sizeof(path), "%s/bios.bin.NVM", dir);
	f = fopen(path, "wb");
	if (f) { fwrite(board, 1, sizeof(board), f); fclose(f); }
	memset(s_nvram, 0xee, sizeof(s_nvram));
	cdvdLoadNVRAM();
	if (memcmp(s_nvram, board, sizeof(board)))
	{
		printf("  FAIL uppercase appended NVRAM companion not loaded\n");
		failures++;
	}
	remove(path);
}

static void put(const char* path, const void* data, size_t n)
{
	FILE* f = fopen(path, "wb");
	if (f)
	{
		fwrite(data, 1, n, f);
		fclose(f);
	}
}

static int same_file(const char* path, const void* data, size_t n)
{
	static u8 buf[2048];
	FILE* f = fopen(path, "rb");
	size_t got;
	if (!f)
		return 0;
	got = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	return got == n && !memcmp(buf, data, n);
}

static void expect(int ok, const char* what)
{
	if (!ok)
	{
		printf("  FAIL %s\n", what);
		failures++;
	}
}

static void test_dvd_region(void)
{
	static const u8 versions[][4] = {
		{3, 5, 4, 0}, {7, 5, 6, 0}, {7, 5, 7, 0},
		{7, 5, 8, 0}, {3, 6, 0, 0}, {0, 6, 6, 0}, {32, 6, 0, 0}
	};
	u8 params[12];
	unsigned i, j;
	for (i = 0; i < sizeof(params); i++)
		params[i] = (u8)(0x40 + i);
	memcpy(s_nvram + getNvmLayout()->regparams, params, sizeof(params));
	for (i = 0; i < sizeof(versions) / sizeof(versions[0]); i++)
	{
		memcpy(&s_mecha_version, versions[i], sizeof(s_mecha_version));
		scmd(0x36, NULL, 0);
		if (i == 0 || i == 3)
			expect(cdvd.SCMDResultCnt == 1 && cdvd.SCMDResultBuff[0] == 0x80,
				"old mechacons reject the DVD region command");
		else
		{
			unsigned bytes = i < 3 ? 3 : 15;
			u8 zone = versions[i][0] < 8 ? (u8)(1u << versions[i][0]) : 0;
			expect(cdvd.SCMDResultCnt == bytes && !cdvd.SCMDResultBuff[0] &&
				cdvd.SCMDResultBuff[1] == zone && !cdvd.SCMDResultBuff[2],
				"DVD region response matches the mechacon version and zone");
			if (bytes == 15)
			{
				for (j = 0; j < 10; j++)
					expect(cdvd.SCMDResultBuff[3 + j] == params[j],
						"DVD region response preserves all ten NVRAM identity bytes");
				expect(cdvd.SCMDResultBuff[13] == 0xff && !cdvd.SCMDResultBuff[14],
					"DVD region response has the player setup flags");
			}
		}
	}
}

/* A Python 2 game brings its machine's NVRAM, and an i.Link ID for one
 * made afresh: cdvd_set_nvram_files. */
static void test_nvram_files(const char* dir)
{
	static u8 game[sizeof(s_nvram)], bios[sizeof(s_nvram)], dump[0x400];
	static const u8 id8[8] = {0x08, 0x00, 0x46, 0x01, 0xaa, 0xbb, 0xcc, 0xdd};
	char game_nvm[PCSX2_PATH_MAX], bios_nvm[PCSX2_PATH_MAX], idfile[PCSX2_PATH_MAX], none[PCSX2_PATH_MAX];
	const NVMLayout* l;
	size_t i;

	BiosVersion  = 0x0220;
	BiosIsArcade = false;
	l = getNvmLayout();
	for (i = 0; i < sizeof(game); i++)
	{
		game[i] = (u8)(i * 13 + 1);
		bios[i] = (u8)(i * 5 + 2);
	}
	/* Language and region present, so neither is taken for blank. */
	memcpy(game + l->config1 + 0x10, biosLangDefaults[BiosRegion], 16);
	memcpy(game + l->regparams, PStwoRegionDefaults[BiosRegion], 12);
	memcpy(bios + l->config1 + 0x10, biosLangDefaults[BiosRegion], 16);
	memcpy(bios + l->regparams, PStwoRegionDefaults[BiosRegion], 12);

	snprintf(BiosPath, PCSX2_PATH_MAX, "%s/bios.bin", dir);
	snprintf(bios_nvm, sizeof(bios_nvm), "%s/bios.nvm", dir);
	snprintf(game_nvm, sizeof(game_nvm), "%s/game.nvm", dir);
	snprintf(idfile, sizeof(idfile), "%s/ilink.bin", dir);
	snprintf(none, sizeof(none), "%s/none.nvm", dir);
	put(bios_nvm, bios, sizeof(bios));
	put(game_nvm, game, sizeof(game));

	cdvd_set_nvram_files(game_nvm, NULL);
	cdvdLoadNVRAM();
	expect(!memcmp(s_nvram, game, sizeof(game)), "the game's NVRAM is loaded, not the BIOS's");
	s_nvram[0x123] ^= 0xff;
	cdvdSaveNVRAM();
	game[0x123] ^= 0xff;
	expect(same_file(game_nvm, game, sizeof(game)), "and saved back to the game's file");
	expect(same_file(bios_nvm, bios, sizeof(bios)), "the BIOS's NVRAM is left alone");

	/* No NVRAM yet: made afresh with the i.Link ID file's ID. */
	put(idfile, id8, 8);
	cdvd_set_nvram_files(none, idfile);
	cdvdLoadNVRAM();
	expect(!memcmp(s_nvram + l->ilinkId, id8, 8), "a new NVRAM takes an 8-byte i.Link ID file's ID");
	for (i = 0; i < sizeof(dump); i++)
		dump[i] = (u8)i;
	put(idfile, dump, sizeof(dump));
	cdvdLoadNVRAM();
	expect(!memcmp(s_nvram + l->ilinkId, dump + 0x1e0, 8), "or a 1 KiB NVRAM dump's, from 0x1e0");
	put(idfile, id8, 7);
	cdvdLoadNVRAM();
	expect(s_nvram[l->ilinkId + 1] == 0xAC, "a file of another size: the dummy ID");

	cdvd_set_nvram_files(NULL, NULL);
	cdvdLoadNVRAM();
	expect(!memcmp(s_nvram, bios, sizeof(bios)), "cleared, the BIOS's NVRAM is back");
	remove(none);
}

static void test_dvd_config(void)
{
	const NVMLayout* layout = getNvmLayout();
	u8 config[16];
	unsigned mode;
	u8 saved = s_nvram[layout->config1 + 16 + 2];
	s_nvram[layout->config1 + 16 + 2] = 0;
	for (mode = 0; mode < 4; mode++)
	{
		fast_boot = mode == 1 || mode == 2;
		effective_boot = mode == 2;
		NoOSD = mode == 3;
		cdvd.COffset = 1;
		cdvd.CBlockIndex = 1;
		cdvd.CReadWrite = 0;
		cdvd.CNumBlocks = 2;
		cdvd.DiscType = CDVD_TYPE_DVDV;
		cdvdReadConfig(config);
		expect(!!(config[2] & 0x80) == (mode >= 2), "DVD BIOS boot uses effective fast boot, preserving NoOSD");
		cdvd.CBlockIndex = 1;
		cdvd.DiscType = CDVD_TYPE_PS2DVD;
		cdvdReadConfig(config);
		expect(!!(config[2] & 0x80) == (mode >= 2), "game/ELF fast boot retains initialization workaround");
	}
	s_nvram[layout->config1 + 16 + 2] = saved;
	fast_boot = effective_boot = NoOSD = false;
}

static void test_mg_header_upload(void)
{
	u8 params[16] = {0, 0x21, 0x01, 0, 0};
	u8 block[16];
	u8 header[96];
	unsigned offset, i, count, size;
	int ok;

	memset(cdvd.mg_buffer, 0xa5, sizeof(cdvd.mg_buffer));
	cdvd.mg_size = 12;
	cdvd.mg_maxsize = 12;
	cdvd.mg_datatype = 0;
	scmd(0x90, params, 5);
	expect(cdvd.SCMDResultCnt == 1 && !cdvd.SCMDResultBuff[0] &&
		cdvd.mg_size == 0 && cdvd.mg_maxsize == 0x121 && cdvd.mg_datatype == 1,
		"MG header start replaces stale upload state with its little-endian length");
	for (i = 0; i < sizeof(block); i++) block[i] = (u8)(i * 29 + 17);
	scmd(0x8d, block, 16);
	expect(!cdvd.SCMDResultBuff[0] && cdvd.mg_size == 16 &&
		!memcmp(cdvd.mg_buffer, block, 16), "MG first 16-byte header fragment is accepted");
	ok = cdvd.mg_size == 16;
	for (offset = 16; ok && offset < 0x121; offset += count)
	{
		count = 1 + offset % 16;
		if (count > 0x121 - offset) count = 0x121 - offset;
		for (i = 0; i < count; i++) block[i] = (u8)((offset + i) * 29 + 17);
		scmd(0x8d, block, (int)count);
		ok = !cdvd.SCMDResultBuff[0] && cdvd.mg_size == (int)(offset + count);
	}
	for (i = 0; ok && i < 0x121; i++)
		ok = cdvd.mg_buffer[i] == (u8)(i * 29 + 17);
	expect(ok && cdvd.mg_buffer[0x121] == 0xa5,
		"MG mixed fragment sizes assemble the exact declared header without overrun");
	scmd(0x8d, block, 1);
	expect(cdvd.SCMDResultBuff[0] == 0x80 && cdvd.mg_size == 0x121 &&
		cdvd.mg_buffer[0x121] == 0xa5, "MG upload refuses data beyond declared capacity");
	scmd(0x8f, NULL, 0);
	expect(cdvd.SCMDResultBuff[0] == 0x80,
		"accepting header bytes does not accept a structurally invalid header");

	/* Original synthetic structural fixture, with no console key material.
	 * Zero optional-entry count gives BIT offset 0x48 and total size 0x60. */
	memset(header, 0, sizeof(header));
	header[0x14] = sizeof(header);
	for (i = 0; i < 32; i++) header[0x28 + i] = (u8)(i + 1);
	params[1] = sizeof(header);
	params[2] = 0;
	scmd(0x90, params, 5);
	for (offset = 0; offset < sizeof(header); offset += 16)
		scmd(0x8d, header + offset, 16);
	scmd(0x8f, NULL, 0);
	expect(!cdvd.SCMDResultBuff[0] && cdvd.mg_size == (int)sizeof(header) &&
		!memcmp(cdvd.mg_kbit, header + 0x28, 16) &&
		!memcmp(cdvd.mg_kcon, header + 0x38, 16),
		"MG complete synthetic header retains existing fallback structural handling");
	scmd(0x91, NULL, 0);
	expect(cdvd.SCMDResultCnt == 3 && !cdvd.SCMDResultBuff[0] &&
		cdvd.SCMDResultBuff[1] == 8 && !cdvd.SCMDResultBuff[2] && !cdvd.mg_maxsize,
		"MG BIT length closes header writes after structural validation");
	scmd(0x8d, block, 1);
	expect(cdvd.SCMDResultBuff[0] == 0x80 && cdvd.mg_size == 8,
		"MG header writes remain closed after BIT extraction");
	scmd(0x8e, NULL, 0);
	expect(cdvd.SCMDResultCnt == 8 && !cdvd.mg_size,
		"MG BIT data can be read after a completed header upload");

	/* The 16-bit maximum leaves the last byte of the 64 KiB buffer untouched. */
	params[1] = params[2] = 0xff;
	scmd(0x90, params, 5);
	ok = !cdvd.SCMDResultBuff[0] && cdvd.mg_maxsize == 65535;
	for (offset = 0; ok && offset < 65535; offset += count)
	{
		count = 65535 - offset;
		if (count > sizeof(block)) count = sizeof(block);
		for (i = 0; i < count; i++) block[i] = (u8)((offset + i) * 7);
		scmd(0x8d, block, (int)count);
		ok = !cdvd.SCMDResultBuff[0] && cdvd.mg_size == (int)(offset + count);
	}
	for (i = 0; ok && i < 65535; i++) ok = cdvd.mg_buffer[i] == (u8)(i * 7);
	scmd(0x8d, block, 1);
	expect(ok && cdvd.SCMDResultBuff[0] == 0x80 && cdvd.mg_size == 65535 &&
		cdvd.mg_buffer[65535] == 0xa5, "MG maximum header remains inside its buffer");

	params[1] = params[2] = 0;
	scmd(0x90, params, 5);
	scmd(0x8d, block, 1);
	expect(cdvd.SCMDResultBuff[0] == 0x80 && !cdvd.mg_size,
		"MG zero-capacity header refuses nonempty fragments");
	params[1] = 32;
	scmd(0x90, params, 5);
	scmd(0x8d, block, 16);
	scmd(0x8f, NULL, 0);
	expect(cdvd.SCMDResultBuff[0] == 0x80, "MG incomplete header remains invalid");
	for (size = 0; size <= sizeof(params); size++)
	{
		if (size == 5) continue;
		cdvd.mg_size = 16;
		cdvd.mg_maxsize = 65535;
		scmd(0x90, params, (int)size);
		expect(cdvd.SCMDResultBuff[0] == 0x80 && !cdvd.mg_maxsize && !cdvd.mg_size,
			"MG malformed header-start parameter count clears stale capacity");
		scmd(0x8d, block, 1);
		expect(cdvd.SCMDResultBuff[0] == 0x80 && !cdvd.mg_size,
			"MG fragment after malformed start remains refused");
	}
}

int main(int argc, char** argv)
{
	static const u8 id[8] = {0x08, 0x00, 0x46, 0x01, 0x23, 0x45, 0x67, 0x89};
	int i;

	log_cb = quiet_log;
	memset(s_nvram, 0, sizeof(s_nvram));

	scmd(0x13, id, 8);
	if (cdvd.SCMDResultCnt != 1 || cdvd.SCMDResultBuff[0] != 0)
	{
		printf("  FAIL sceCdWriteILinkID: result %u bytes, status %02x, want 1 byte, 00\n",
			(unsigned)cdvd.SCMDResultCnt, cdvd.SCMDResultBuff[0]);
		failures++;
	}

	scmd(0x12, NULL, 0);
	for (i = 0; i < 8 && cdvd.SCMDResultBuff[1 + i] == id[i]; i++) {}
	if (cdvd.SCMDResultCnt != 9 || cdvd.SCMDResultBuff[0] != 0 || i != 8)
	{
		printf("  FAIL sceCdReadILinkId after a write: got");
		for (i = 0; i < 8; i++)
			printf(" %02x", cdvd.SCMDResultBuff[1 + i]);
		printf(", want the ID written\n");
		failures++;
	}

	/* Seven bytes is not an ID: refused, NVRAM untouched. */
	scmd(0x13, id + 1, 7);
	scmd(0x12, NULL, 0);
	if (cdvd.SCMDResultBuff[1] != id[0])
	{
		printf("  FAIL a short sceCdWriteILinkID changed the stored ID\n");
		failures++;
	}

	test_nvram(argc > 1 ? argv[1] : ".");
	test_nvram_files(argc > 1 ? argv[1] : ".");
	test_dvd_region();
	test_dvd_config();
	test_mg_header_upload();

	if (failures)
	{
		printf("cdvdscmd: %d failure(s)\n", failures);
		return 1;
	}
	printf("cdvdscmd: the iLink ID written is the one read back; NVRAM loads as the BIOS needs,\n"
		"  from the game's own file when it brings one\n");
	return 0;
}
