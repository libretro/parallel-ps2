#include "Common.h"
#include "Config.h"
#include "VUmicro.h"
#include "MTVU.h"
#include "../../patch_manager/ttt/native_vu1.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
Pcsx2Config EmuConfig;
VURegs vuRegs[2];
VU_Thread vu1Thread;
u8 eeHw[65536];
static unsigned char micro[16384], memory[16384];
static unsigned waits, executes, resets, starts, clears, resumes, shuts, kicks, ends;
static void shutdown_stub(void) { shuts++; }
static void reset_stub(void) { resets++; }
static void start_stub(u32 pc)
{
	assert(pc == 0x1234);
	starts++;
}
static void execute_stub(u32 n)
{
	assert(n == 3000000);
	executes++;
}
static void clear_stub(u32 a, u32 n)
{
	assert(a == 32 && n == 16);
	clears++;
}
static void resume_stub(void) { resumes++; }
const struct VUmicroCpu vucpu_rec_vu1 = {1, 0, shutdown_stub, reset_stub, start_stub, execute_stub, clear_stub, resume_stub};
static const struct VUmicroCpu interpreter = {1, 1, shutdown_stub, reset_stub, start_stub, execute_stub, clear_stub, resume_stub};
const struct VUmicroCpu* CpuVU1 = &vucpu_rec_vu1;
void mtvu_wait_vu(void) { waits++; }
void mVU_XGKICK_(u32 a)
{
	(void)a;
	kicks++;
}
int lrps2_vu1_native_ready(void) { return 1; }
void lrps2_vu1_native_complete(u32 n)
{
	(void)n;
	ends++;
}
int main(void)
{
	const struct VUmicroCpu* wrapped;
	lrps2_ttt_vu1_configure(0);
	assert(waits == 0 && CpuVU1 == &vucpu_rec_vu1);
	lrps2_ttt_vu1_configure(1);
#if defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64)
	wrapped = CpuVU1;
	assert(wrapped != &vucpu_rec_vu1 && waits == 1 && !wrapped->is_interpreter);
	wrapped->SetStartPC(0x1234);
	wrapped->Execute(3000000);
	wrapped->Clear(32, 16);
	wrapped->Reset();
	wrapped->ResumeXGkick();
	wrapped->Shutdown();
	assert(starts == 1 && executes == 1 && clears == 1 && resets == 1 && resumes == 1 && shuts == 1 && !kicks && !ends);
	{
		unsigned i;
		EmuConfig.Cpu.VU1FPCR = fpcr_emu_default();
		EmuConfig.Speedhacks.vuFlagHack = 1;
		vuRegs[0].VI[REG_VPU_STAT].UL = 0x100;
		vuRegs[1].VI[REG_TPC].UL = 0x564;
		vuRegs[1].VI[REG_I].UL = 0x43000000;
		vuRegs[1].VF[0].UL[3] = 0x3F800000;
		for (i = 0; i < 4; i++)
			vuRegs[1].VF[1].UL[i] = 0x3F800000;
		vuRegs[1].Micro = micro;
		vuRegs[1].Mem = memory;
		wrapped->Execute(3000000);
		assert(executes == 2 && !kicks && !ends); /* unknown program signature */
		EmuConfig.Speedhacks.vuFlagHack = 0;
		wrapped->Execute(3000000);
		assert(executes == 3 && !kicks && !ends);
		EmuConfig.Speedhacks.vuFlagHack = 1;
		vuRegs[1].VI[REG_TPC].UL = 0x32;
		wrapped->Execute(3000000);
		vuRegs[1].VI[REG_TPC].UL = 0x55a;
		wrapped->Execute(3000000);
		vuRegs[1].VI[12].UL = 32767;
		vuRegs[1].VI[REG_TPC].UL = 0x320;
		wrapped->Execute(3000000); /* unknown flat program signature */
		vuRegs[1].VI[REG_TPC].UL = 0x3a2;
		memory[5 * 16] = 1;
		wrapped->Execute(3000000); /* unknown textured program signature */
		vuRegs[1].VI[REG_TPC].UL = 0x50;
		memory[5 * 16] = 1;
		wrapped->Execute(3000000); /* nonempty, unknown mesh signature */
		assert(executes == 8 && !kicks && !ends);
		memory[5 * 16] = 0;
		wrapped->Execute(3000000); /* empty */
		memory[5 * 16] = 63;
		wrapped->Execute(3000000); /* oversized */
		memory[5 * 16] = 1;
		memory[0] = 2;
		wrapped->Execute(3000000); /* specialized variant */
		vuRegs[1].Mem = NULL;
		wrapped->Execute(3000000);
		vuRegs[1].Mem = memory;
		assert(executes == 12 && !kicks && !ends);
	}
	lrps2_ttt_vu1_configure(1);
	assert(waits == 1 && CpuVU1 == wrapped);
	lrps2_ttt_vu1_configure(0);
	assert(waits == 2 && CpuVU1 == &vucpu_rec_vu1);
	CpuVU1 = &interpreter;
	lrps2_ttt_vu1_configure(1);
	assert(CpuVU1 == &interpreter && waits == 2);
	CpuVU1 = &vucpu_rec_vu1;
	lrps2_ttt_vu1_rebind();
	assert(CpuVU1 == wrapped && waits == 3);
	lrps2_ttt_vu1_configure(0);
	assert(CpuVU1 == &vucpu_rec_vu1 && waits == 4);
#else
	(void)wrapped;
	assert(CpuVU1 == &vucpu_rec_vu1 && waits == 0);
#endif
	puts("tttnativevu1 provider: off path unchanged, original fallback/lifecycle, interpreter selection and rebind passed");
	return 0;
}
