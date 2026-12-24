#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include "../../pcsx2/CDVD/CDVD.c"
#include "../../patch_manager/patch_manager.h"

EEVM_MemoryAllocMess* eeMem;
u32 ps2_exposed_ram = PS2MEM_TOTAL_RAM;
u32 ps2_exposed_iop_ram = PS2MEM_TOTAL_IOP_RAM;
u32 ElfCRC;
CDVD_SourceType CDVDsys_GetSourceType(void) { return CDVD_SOURCE_ISO; }
bool CDVDsys_IsPhysical(void) { return false; }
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

/* Owned synthetic table uses its own full identity; production callers
 * select immutable profiles by executable CRC instead. */
static TttMemoryProfile fixture;
static void test_cache(bool enabled)
{
 if (eeMem) fixture.table_hash = ttt_xram_table_hash(eeMem->Main + fixture.table, fixture.records);
 cdvdSetTTTCacheProfile(enabled, &fixture);
}
static bool test_restore(void)
{
 if (eeMem) fixture.table_hash = ttt_xram_table_hash(eeMem->Main + fixture.table, fixture.records);
 return cdvdRestoreTTTCacheProfile(&fixture);
}

IopVM_MemoryAllocMess* iopMem;
PCSX2_ALIGN(__pagealignsize) u8 iopHw[PS2MEM_IOP_HARDWARE];
static R3000Acpu dvd_cpu;
R3000Acpu* psxCpu = &dvd_cpu;
static unsigned dma_irqs, code_clears;
static s32 dvd_dual_type;
static u32 dvd_layer_start;
void psxDmaInterrupt(int n){assert(n==3);dma_irqs++;}
static void dvd_clear(u32 address,u32 words){assert(address==0x10000 && words==516);code_clears++;}
static s32 dvd_dual_info(s32* type,u32* start){*type=dvd_dual_type;*start=dvd_layer_start;return 0;}
static void dvd_dma_setup(void)
{
 memset(iopMem->Main+0x10000-16,0xa5,2064+32);
 HW_DMA3_MADR=0x10000;
 HW_DMA3_BCR=(1u<<16)|516u;
 HW_DMA3_CHCR=0x01000000u;
}
static void dvd_cache_checks(const unsigned char* payload)
{
 unsigned type,side,shift,flags,i,before;
 unsigned char expected[2064];
 const unsigned char* cached;
 iopMem=(IopVM_MemoryAllocMess*)calloc(1,sizeof(*iopMem));assert(iopMem);
 dvd_cpu.Clear=dvd_clear;api.getDualInfo=dvd_dual_info;
 cdvd.BlockSize=2064;cdvd.ReadMode=CDVD_MODE_2048;
 ttt_xram_put(eeMem->Main,24,payload);ttt_xram_put(eeMem->Main,26,payload);
 cached=cdvdTTTSector(24);assert(cached && !memcmp(cached,payload,2048));
 before=backend_reads;
 assert(cdvdReadTrackCached(24,CDVD_MODE_2048)==0 && backend_reads==before);
 assert(cdvdReadTrackCached(24,CDVD_MODE_2328)==-1 && backend_reads==before+1);
 dvd_layer_start=25;
 for(type=0;type<3;type++)for(side=0;side<2;side++)
  for(shift=0;shift<8;shift++)for(flags=0;flags<4;flags++)
  {
   dvd_dual_type=(s32)type;cdvd.CurrentSector=side?26:24;
   cdvd.decSet=(u8)((shift<<4)|flags);cdvd.Key[4]=0x96;
   dvd_dma_setup();assert(cdvdReadSector(payload)==0);
   memcpy(expected,iopMem->Main+0x10000,2064);
   dvd_dma_setup();assert(cdvdReadSector(cdvdTTTSector(cdvd.CurrentSector))==0);
   assert(!memcmp(expected,iopMem->Main+0x10000,2064));
   assert(!memcmp(cdvdTTTSector(cdvd.CurrentSector),payload,2048));
   for(i=0;i<16;i++)assert(iopMem->Main[0x10000-16+i]==0xa5 && iopMem->Main[0x10000+2064+i]==0xa5);
   assert(HW_DMA3_MADR==0x10000+2064 && !HW_DMA3_BCR_H16 && !(HW_DMA3_CHCR&0x01000000));
  }
 assert(dma_irqs==384 && code_clears==384);
 cdvd.decSet=0;free(iopMem);iopMem=NULL;
}

int main(void)
{
	unsigned char sector[2048], got[2048];
	unsigned i;
	int index = lrps2_patch_manager_find("SLUS-20001", 0x67454c1e);
	size_t count;
	const lrps2_patch_write_t* boot;
	fixture = ttt_memory_profiles[0];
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
	test_cache(true);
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
	assert(cdvdStartSeek(24, MODE_CDROM, false, true) == 6144);
	assert(cdvd.nextSectorsBuffered == 1);
	assert(cdvdStartSeek(70000, MODE_CDROM, false, true) > 6144);
	memset(sector, 0xff, 2048);
	assert(memcmp(cdvdTTTSector(24), sector, 2048));
	ttt_xram_put(eeMem->Main, 24 + TTT_XRAM_SLOTS, sector);
	assert(!cdvdTTTSector(24));
	assert(!memcmp(cdvdTTTSector(24 + TTT_XRAM_SLOTS), sector, 2048));
	cdvd.ReadMode = CDVD_MODE_2328;
	assert(!cdvdTTTSector(24 + TTT_XRAM_SLOTS));
	cdvd.ReadMode = CDVD_MODE_2048;
	test_cache(false);
	assert(!cdvdTTTSector(24 + TTT_XRAM_SLOTS));
	test_cache(true);
	assert(!cdvdTTTSector(24 + TTT_XRAM_SLOTS));
	ttt_xram_put(eeMem->Main, 24, sector);
	cdvdClearTTTCache();
	assert(!cdvdTTTSector(24));
	test_cache(true);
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
		assert(test_restore());
		assert(cdvdTTTCacheEnabled());
		assert(!memcmp(cdvdTTTSector(24), sector, 2048));
		assert(ttt_xram_eligible(eeMem->Main, 24));
		assert(!ttt_xram_eligible(eeMem->Main, 60));
		test_cache(true);
		assert(archive_opens == opens_before);
		assert(!memcmp(cdvdTTTSector(24), sector, 2048));
		assert(*(u32*)(eeMem->Main + TTT_XRAM_STATS) == 123);
		assert(*(u32*)(eeMem->Main + TTT_XRAM_STATS + 4) == 456);
		/* Failed restoration leaves the host flags and cache bytes intact. */
		s_ttt_cache = false;
		s_ttt_cache_media = false;
		ps2_exposed_iop_ram = PS2MEM_IOP_RAM;
		assert(!test_restore() && !s_ttt_cache && !s_ttt_cache_media);
		ps2_exposed_iop_ram = PS2MEM_TOTAL_IOP_RAM;
		ps2_exposed_ram = PS2MEM_MAIN_RAM;
		assert(!test_restore() && !s_ttt_cache && !s_ttt_cache_media);
		ps2_exposed_ram = PS2MEM_TOTAL_RAM;
		eeMem = NULL;
		assert(!test_restore() && !s_ttt_cache && !s_ttt_cache_media);
		eeMem = saved_mem;
		assert(test_restore());
		assert(!memcmp(cdvdTTTSector(24), sector, 2048));
		assert(archive_opens == opens_before);
	}
	assert(!ttt_xram_build_filter(eeMem->Main, ps2_exposed_ram, TTT_XRAM_SECTORS - 1, 2, &fixture));

 /* Identity and bounds failures preserve the previous filter snapshot. */
 {
  unsigned char before = eeMem->Main[TTT_XRAM_FILTER];
  TttMemoryProfile bad = fixture;
  bad.table_hash ^= 1u;
  assert(!ttt_xram_build_filter(eeMem->Main, ps2_exposed_ram, 24, 307849u, &bad));
  assert(eeMem->Main[TTT_XRAM_FILTER] == before);
  bad = fixture; bad.table = ps2_exposed_ram - 8u;
  assert(!ttt_xram_build_filter(eeMem->Main, ps2_exposed_ram, 24, 307849u, &bad));
  assert(eeMem->Main[TTT_XRAM_FILTER] == before);
  bad = fixture; bad.records = 0;
  assert(!ttt_xram_build_filter(eeMem->Main, ps2_exposed_ram, 24, 307849u, &bad));
  assert(eeMem->Main[TTT_XRAM_FILTER] == before);
  assert(!cdvdRestoreTTTCache(0));
 }
	dvd_cache_checks(sector);
	ps2_exposed_iop_ram = PS2MEM_IOP_RAM;
	test_cache(true);
	assert(!cdvdTTTCacheEnabled());
	free(eeMem);
	puts("tttxram: policy, heap reservation, sector bytes, alias eviction, modes, reset, state restoration and fallback passed");
	return 0;
}
