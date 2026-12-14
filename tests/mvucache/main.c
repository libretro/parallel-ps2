/* The arm64 microVU when the host refuses its 64 MB code cache (a Switch 2
 * JIT budget, a full address space): the unit reports itself not ready,
 * so VMManager keeps it and the EE's COP2 macro ops on the interpreter,
 * and its reset emits nothing (on Switch 2 the emitter's writable view of
 * a NULL cache aborts).
 * With the cache given, the unit is ready and its reset emits the
 * dispatchers into it. pcsx2/arm64/aVU.c linked whole, the rest stubs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common.h"
#include "Config.h"
#include "VUmicro.h"
#include "Gif_Unit.h"
#include "MTVU.h"
#include "SaveState.h"
#include "ps2float.h"
#include "x86/iCore.h"
#include <libretro.h>

static void quiet(enum retro_log_level level, const char* fmt, ...) { (void)level; (void)fmt; }
retro_log_printf_t log_cb = quiet;

Pcsx2Config EmuConfig;
cpuRegisters cpuRegs;
VURegs vuRegs[2];
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
Gif_Unit gifUnit;
const struct VUmicroCpu* CpuVU1;

void hwIntcIrq(int n) { (void)n; }
void SaveState_FreezeMem(SaveStateBase* s, void* data, int size) { (void)s; (void)data; (void)size; }
u32 gif_unit_get_packet_size(GIF_PATH pathIdx, u8* pMem, u32 offset, u32 size, bool flush)
{ (void)pathIdx; (void)pMem; (void)offset; (void)size; (void)flush; return 0; }
u32 gif_unit_transfer(GIF_TRANSFER_TYPE type, u8* pMem, u32 size) { (void)type; (void)pMem; (void)size; return 0; }
void gif_path_copy(Gif_Path* path, const u8* pMem, u32 size) { (void)path; (void)pMem; (void)size; }
ps2f_u64 ps2f_div(ps2f_u32 a, ps2f_u32 b) { (void)a; (void)b; return 0; }
ps2f_u64 ps2f_sqrt(ps2f_u32 a) { (void)a; return 0; }
ps2f_u64 ps2f_rsqrt(ps2f_u32 a, ps2f_u32 b) { (void)a; (void)b; return 0; }
ps2f_u64 ps2f_esqrt(ps2f_u32 a) { (void)a; return 0; }
ps2f_u64 ps2f_ersqrt(ps2f_u32 a) { (void)a; return 0; }
ps2f_u64 ps2f_ercpr(ps2f_u32 a) { (void)a; return 0; }
u32 vuops_efu_exact(int op, const u32* fs) { (void)op; (void)fs; return 0; }
VU_Thread vu1Thread;
void mtvu_get_changes(void) { }
bool mtvu_is_open(void) { return false; }
void mtvu_open(void) { }
void mtvu_wait_vu(void) { }

/* The code cache, given or refused */
static int s_refuse;
void* memjit_alloc(size_t len) { return s_refuse ? NULL : malloc(len); }
void memjit_write_begin(void) { }
void memjit_write_end(void) { }
/* Code published: what an emit into the cache ends with */
static int s_syncs;
int memsync(void* start, void* end) { (void)start; (void)end; s_syncs++; return 0; }

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL: %s\n", what); fails++; } } while (0)

int main(void)
{
	static u8 micro0[0x1000], mem0[0x1000];
	vuRegs[0].Micro = micro0;
	vuRegs[0].Mem   = mem0;

	s_refuse = 1;
	vucpu_rec_vu0_reserve();
	CHECK(!vucpu_rec_vu_ready(0), "a refused code cache leaves the unit not ready");
	s_syncs = 0;
	vucpu_rec_vu0.Reset();
	CHECK(s_syncs == 0, "a reset with no cache emits nothing");
	vucpu_rec_vu0.Shutdown();

	s_refuse = 0;
	vucpu_rec_vu0_reserve();
	CHECK(vucpu_rec_vu_ready(0), "a given code cache makes the unit ready");
	s_syncs = 0;
	vucpu_rec_vu0.Reset();
	CHECK(s_syncs > 0, "a reset with the cache emits the dispatchers into it");
	vucpu_rec_vu0.Shutdown();

	if (!fails)
		puts("mvucache: a refused microVU cache stays on the interpreter");
	return fails != 0;
}
