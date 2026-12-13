/* diff.c on the arm64 microVU (arm64/aVU.c): the same per-op sweep
 * against the interpreter, run under qemu-aarch64 off an ARM host.
 * The devices a lone VU1 program never reaches are stubs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "Common.h"
#include "Config.h"
#include "VU.h"
#include "VUmicro.h"
#include "Gif_Unit.h"
#include "MTVU.h"
#include "SaveState.h"
#include "EmuOptions.h"
#include "HotConfig.h"
#include "R5900.h"
#include "common/FPControl.h"
#include <libretro.h>

static void quiet(enum retro_log_level level, const char* fmt, ...) { (void)level; (void)fmt; }
retro_log_printf_t log_cb = quiet;

Pcsx2Config EmuConfig;
u32 emu_hot;
PCSX2_ALIGN(16) cpuRegisters cpuRegs;
PCSX2_ALIGN(16) VURegs vuRegs[2];
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
Gif_Unit gifUnit;
VU_Thread vu1Thread;
const struct VUmicroCpu* CpuVU0;
const struct VUmicroCpu* CpuVU1;
extern const struct VUmicroCpu vucpu_rec_vu1;
void vucpu_rec_vu1_reserve(void);
int vudiff_run(int trials, int verbose, int fp);

void hwIntcIrq(int n) { (void)n; }
void CPU_INT(EE_EventType n, s32 ecycle) { (void)n; (void)ecycle; abort(); }
void SaveState_FreezeMem(SaveStateBase* s, void* data, int size) { (void)s; (void)data; (void)size; }
u32 gif_unit_get_packet_size(GIF_PATH pathIdx, u8* pMem, u32 offset, u32 size, bool flush)
{ (void)pathIdx; (void)pMem; (void)offset; (void)size; (void)flush; abort(); return 0; }
u32 gif_unit_transfer(GIF_TRANSFER_TYPE type, u8* pMem, u32 size) { (void)type; (void)pMem; (void)size; abort(); return 0; }
void gif_path_copy(Gif_Path* path, const u8* pMem, u32 size) { (void)path; (void)pMem; (void)size; abort(); }
void mtvu_get_changes(void) { }
bool mtvu_is_open(void) { return false; }
void mtvu_open(void) { }
void mtvu_wait_vu(void) { }

void* memjit_alloc(size_t len)
{
	void* p = mmap(NULL, len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}
void memjit_write_begin(void) { }
void memjit_write_end(void) { }
int memsync(void* start, void* end)
{
	__builtin___clear_cache((char*)start, (char*)end);
	return 0;
}

u64 emu_fpcr_set_vu(int unit)
{
	const FPControlRegister prev = fpcr_get_current();
	fpcr_set_current(unit ? EmuConfig.Cpu.VU1FPCR : EmuConfig.Cpu.VU0FPCR);
	return prev.bitmask;
}
void emu_fpcr_restore(u64 saved)
{
	FPControlRegister r;
	r.bitmask = saved;
	fpcr_set_current(r);
}

int main(void)
{
	const char* env = getenv("MVUEXEC_TRIALS");
	const int trials = env ? atoi(env) : 200;
	int failures = 0;

	emu_cpu_defaults(&EmuConfig.Cpu);
	emu_speedhack_defaults(&EmuConfig.Speedhacks);
	EmuConfig.Speedhacks.vuFlagHack = 0;
	CpuVU1 = &vucpu_rec_vu1;
	vucpu_rec_vu1_reserve();

	printf("== arm64 microVU against the interpreter ==\n");
	if (vudiff_run(trials, env ? 4 : 1, 0))
		failures++;
	/* The float ops under the accuracy options are reported: arm64 has
	 * not got the x86 overflow model yet (s_vuAddSubOvfEvent, the fused
	 * overflow blend, the MADDA/MSUBA hold). MVUEXEC_A64_FLOAT=1 holds
	 * them to the interpreter. */
	EmuConfig.Cpu.Recompiler.EnableVuExactMul = 1;
	EmuConfig.Cpu.Recompiler.EnableVuExactDiv = 1;
	EmuConfig.Cpu.Recompiler.EnableVuAccurateAddSub = 1;
	printf("== float ops, exact mul/div, accurate add/sub (%s) ==\n", getenv("MVUEXEC_A64_FLOAT") ? "held" : "reported");
	if (vudiff_run(trials, env ? 4 : 1, 1) && getenv("MVUEXEC_A64_FLOAT"))
		failures++;
	printf(failures ? "mvuexec a64: %d failure(s)\n" : "mvuexec a64: ok\n", failures);
	return failures != 0;
}
