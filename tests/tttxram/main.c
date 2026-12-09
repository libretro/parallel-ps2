#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include "../../pcsx2/CDVD/CDVD.c"
#include "../../patch_manager/patch_manager.h"

EEVM_MemoryAllocMess* eeMem;
u32 ps2_exposed_ram = PS2MEM_TOTAL_RAM;
u32 ps2_exposed_iop_ram = PS2MEM_TOTAL_IOP_RAM;
psxRegisters psxRegs;
static unsigned backend_reads;
static unsigned archive_opens;
int DoCDVDreadTrack(u32 sector, int mode)
{
	(void)sector;
	(void)mode;
	backend_reads++;
	return -1;
}
void psxSetNextBranchDelta(s32 cycles) { (void)cycles; }
void PSX_INT(unsigned n, int cycles)
{
	psxRegs.interrupt |= 1u << n;
	psxRegs.sCycle[n] = psxRegs.cycle;
	psxRegs.eCycle[n] = cycles;
}
int psxRemainingCycles(unsigned n)
{
	(void)n;
	return 100000;
}
bool isofs_file_open(isofs_file_t* f, const isofs_dir_t* d, const char* name)
{
	(void)d;
	(void)name;
	archive_opens++;
	f->entry.lba = 24;
	f->length = 307849u * 2048u;
	return true;
}
static CDVD_API api;
CDVD_API* CDVD = &api;

int main(void)
{
	unsigned char sector[2048], got[2048];
	unsigned i;
	int index = lrps2_patch_manager_find("SLUS-20001", 0x67454c1e);
	size_t count;
	const lrps2_patch_write_t* boot;
	eeMem = (EEVM_MemoryAllocMess*)calloc(1, sizeof(*eeMem));
	assert(eeMem);
	assert(lrps2_patch_manager_expansion(index, "Auto", 0x8000000, 0x800000));
	assert(!lrps2_patch_manager_expansion(index, "Off", 0x8000000, 0x800000));
	assert(!lrps2_patch_manager_expansion(index, "Auto", 0x2000000, 0x800000));
	assert(!lrps2_patch_manager_expansion(index, "Auto", 0x8000000, 0x200000));
	assert(!lrps2_patch_manager_expansion(lrps2_patch_manager_find("SLUS-20002", 0x06ad9ca0u), "Auto", 0x8000000, 0x800000));
	assert(!lrps2_patch_manager_expansion(-1, "Auto", 0x8000000, 0x800000));
	assert(!lrps2_patch_manager_expansion(index, "enabled", 0x8000000, 0x800000));
	boot = lrps2_patch_manager_expansion_boot(index, &count);
	assert(boot && count == 6);
	assert(boot[2].address == 0x357308 && boot[2].value == 0x3c050003);
	assert(boot[3].address == 0x357310 && boot[3].value == 0x34a52110);
	assert(TTT_XRAM_END < 0x07f00000u);
	for (i = 0; i < sizeof(sector); i++)
		sector[i] = (unsigned char)(i * 13);
	cdvd.ReadMode = CDVD_MODE_2048;
	cdvd.BlockSize = 2048;
	{
		uint32_t* table = (uint32_t*)(eeMem->Main + 0x509e40);
		table[4] = 0x4820;
		table[5] = 32 * 2048 + 0x350a;
		table[7] = 1;
		table[8] = 0x4820 + TTT_XRAM_SLOTS;
		table[9] = 32 * 2048 + 0x350a;
		table[11] = 2;
	}
	cdvdSetTTTCache(true);
	assert(cdvdTTTCacheEnabled());
	assert(!cdvdTTTSector(24));
	assert(!ttt_xram_eligible(eeMem->Main, 60));
	assert(cdvdReadTrackCached(24, CDVD_MODE_2048) == -1 && backend_reads == 1);
	ttt_xram_put(eeMem->Main, 24, sector);
	assert(cdvdReadTrackCached(24, CDVD_MODE_2048) == 0 && backend_reads == 1);
	memcpy(got, cdvdTTTSector(24), 2048);
	assert(!memcmp(got, sector, 2048));
	/* An IOP destination can be reused without changing the saved sector. */
	cdvd.DiscType = CDVD_TYPE_PS2CD;
	cdvd.SpindlCtrl = 5;
	cdvd.Speed = 24;
	cdvd.CurrentSector = 100000;
	assert(cdvdStartSeek(24, MODE_CDROM, false) == 6144);
	assert(cdvd.nextSectorsBuffered == 1);
	assert(cdvdStartSeek(70000, MODE_CDROM, false) > 6144);
	memset(sector, 0xff, 2048);
	assert(memcmp(cdvdTTTSector(24), sector, 2048));
	ttt_xram_put(eeMem->Main, 24 + TTT_XRAM_SLOTS, sector);
	assert(!cdvdTTTSector(24));
	assert(!memcmp(cdvdTTTSector(24 + TTT_XRAM_SLOTS), sector, 2048));
	cdvd.ReadMode = CDVD_MODE_2328;
	assert(!cdvdTTTSector(24 + TTT_XRAM_SLOTS));
	cdvd.ReadMode = CDVD_MODE_2048;
	cdvdSetTTTCache(false);
	assert(!cdvdTTTSector(24 + TTT_XRAM_SLOTS));
	cdvdSetTTTCache(true);
	assert(!cdvdTTTSector(24 + TTT_XRAM_SLOTS));
	ttt_xram_put(eeMem->Main, 24, sector);
	cdvdClearTTTCache();
	assert(!cdvdTTTSector(24));
	cdvdSetTTTCache(true);
	assert(!cdvdTTTSector(24));
	/* Autoload restores cache bytes before host eligibility. No ISO access,
	 * filter rebuild, tag clear or counter reset may occur on this path. */
	ttt_xram_put(eeMem->Main, 24, sector);
	*(u32*)(eeMem->Main + TTT_XRAM_STATS) = 123;
	*(u32*)(eeMem->Main + TTT_XRAM_STATS + 4) = 456;
	{
		unsigned opens_before = archive_opens;
		EEVM_MemoryAllocMess* saved_mem = eeMem;
		s_ttt_cache = false;
		s_ttt_cache_media = false;
		assert(cdvdRestoreTTTCache());
		assert(cdvdTTTCacheEnabled());
		assert(!memcmp(cdvdTTTSector(24), sector, 2048));
		assert(ttt_xram_eligible(eeMem->Main, 24));
		assert(!ttt_xram_eligible(eeMem->Main, 60));
		cdvdSetTTTCache(true);
		assert(archive_opens == opens_before);
		assert(!memcmp(cdvdTTTSector(24), sector, 2048));
		assert(*(u32*)(eeMem->Main + TTT_XRAM_STATS) == 123);
		assert(*(u32*)(eeMem->Main + TTT_XRAM_STATS + 4) == 456);
		/* Failed restoration leaves the host flags and cache bytes intact. */
		s_ttt_cache = false;
		s_ttt_cache_media = false;
		ps2_exposed_iop_ram = PS2MEM_IOP_RAM;
		assert(!cdvdRestoreTTTCache() && !s_ttt_cache && !s_ttt_cache_media);
		ps2_exposed_iop_ram = PS2MEM_TOTAL_IOP_RAM;
		ps2_exposed_ram = PS2MEM_MAIN_RAM;
		assert(!cdvdRestoreTTTCache() && !s_ttt_cache && !s_ttt_cache_media);
		ps2_exposed_ram = PS2MEM_TOTAL_RAM;
		eeMem = NULL;
		assert(!cdvdRestoreTTTCache() && !s_ttt_cache && !s_ttt_cache_media);
		eeMem = saved_mem;
		assert(cdvdRestoreTTTCache());
		assert(!memcmp(cdvdTTTSector(24), sector, 2048));
		assert(archive_opens == opens_before);
	}
	assert(!ttt_xram_build_filter(eeMem->Main, TTT_XRAM_SECTORS - 1, 2));
	ps2_exposed_iop_ram = PS2MEM_IOP_RAM;
	cdvdSetTTTCache(true);
	assert(!cdvdTTTCacheEnabled());
	free(eeMem);
	puts("tttxram: policy, heap reservation, sector bytes, alias eviction, modes, reset, state restoration and fallback passed");
	return 0;
}
