/* VU1 micro programs run through the x86 microVU (x86/microVU.c, the
 * real recompiler and register allocator), checked against what the VU
 * does.
 *
 * - MFIR sign-extended the VI register's cached host copy in place, so
 *   an ISW after it stored the VI's upper half as ones
 *   (PCSX2/pcsx2#15256). IBEQ, which compares 16 bits, is checked too.
 * - RNEXT steps R whatever it writes, VF0 included (PCSX2/pcsx2#15250),
 *   and RGET reads it back.
 *
 * x86-64 only: the emitted code is x86 machine code. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "Common.h"
#include "Config.h"
#include "VU.h"
#include "VUmicro.h"
#include "MTVU.h"
#include "Gif_Unit.h"
#include "HotConfig.h"
#include "VirtualMemory.h"
#include "x86/iR5900.h"
#include "R3000A.h"
#include "libretro.h"
#include "EmuOptions.h"
#include "common/FPControl.h"

PCSX2_ALIGN(16) cpuRegisters cpuRegs;
PCSX2_ALIGN(16) fpuRegisters fpuRegs;
PCSX2_ALIGN(16) psxRegisters psxRegs;
PCSX2_ALIGN(16) VURegs vuRegs[2];
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
Pcsx2Config EmuConfig;
u32 emu_hot;
s32 emu_hot_ee_cycle_rate; /* VU0microInterp's cycle scaling: off */
bool emu_config_vusync_hack(void) { return false; }
GPR_reg64 g_cpuConstRegs[32];
u32 g_cpuHasConstReg, g_cpuFlushedConstReg;
u32 pc;
int s_nBlockInterlocked;
Gif_Unit gifUnit;
VU_Thread vu1Thread;
retro_log_printf_t log_cb;
const struct VUmicroCpu* CpuVU0;
const struct VUmicroCpu* CpuVU1;
extern const struct VUmicroCpu vucpu_rec_vu1;
void vucpu_rec_vu1_reserve(void);
void vucpu_rec_vu0_reserve(void);
extern const struct VUmicroCpu vucpu_rec_vu0;

static SysMainMemory s_mem;
int vudiff_all(int trials, int verbose);
int vudiff_efu_held(void);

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
static PCSX2_ALIGN(16) u8 s_vu1mem[0x4000];
static PCSX2_ALIGN(16) u8 s_vu1micro[0x4000];

/* The instruction set microVU emits for: one level per run (MVUEXEC_ISA:
 * sse2, sse4 -- the default --, avx2, avx512), so each of its paths is
 * held to the interpreter. A level the host lacks is skipped, as the
 * emitted code would not run. */
#define MVUEXEC_ISA_SSE2   (RETRO_SIMD_SSE | RETRO_SIMD_SSE2)
#define MVUEXEC_ISA_SSE4   (MVUEXEC_ISA_SSE2 | RETRO_SIMD_SSE3 | RETRO_SIMD_SSSE3 | RETRO_SIMD_SSE4)
#define MVUEXEC_ISA_AVX2   (MVUEXEC_ISA_SSE4 | RETRO_SIMD_SSE42 | RETRO_SIMD_AVX | RETRO_SIMD_AVX2)
#define MVUEXEC_ISA_AVX512 (MVUEXEC_ISA_AVX2 | RETRO_SIMD_AVX512)
static uint64_t s_mvuexec_isa = MVUEXEC_ISA_SSE4;
uint64_t cpu_features_get(void) { return s_mvuexec_isa; }

/* 0: run at this level; 1: the host lacks it; -1: no such level */
static int mvuexec_isa_pick(const char* name)
{
	if (!name || !strcmp(name, "sse4"))
		s_mvuexec_isa = MVUEXEC_ISA_SSE4;
	else if (!strcmp(name, "sse2"))
		s_mvuexec_isa = MVUEXEC_ISA_SSE2;
	else if (!strcmp(name, "avx2"))
	{
		if (!__builtin_cpu_supports("avx2"))
			return 1;
		s_mvuexec_isa = MVUEXEC_ISA_AVX2;
	}
	else if (!strcmp(name, "avx512"))
	{
		/* RETRO_SIMD_AVX512 is the x86-64-v4 set */
		if (!__builtin_cpu_supports("avx512f") || !__builtin_cpu_supports("avx512bw")
			|| !__builtin_cpu_supports("avx512vl") || !__builtin_cpu_supports("avx512dq")
			|| !__builtin_cpu_supports("avx512cd"))
			return 1;
		s_mvuexec_isa = MVUEXEC_ISA_AVX512;
	}
	else
		return -1;
	return 0;
}
SysMainMemory* GetVmMemory(void) { return &s_mem; }
void code_reserve_init(struct CodeReserve* r) { memset(r, 0, sizeof(*r)); }
void code_reserve_assign(struct CodeReserve* r, const VirtualMemoryManager* a, size_t off, size_t size)
{
	(void)a; (void)off;
#ifdef _WIN32
	r->baseptr = (u8*)VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
	/* Near the (non-PIE) image, as the core places it: blocks call the
	 * dispatchers rel32. A hint alone can be passed over, so take the
	 * first free spot that lands exactly. */
	uptr at;
	r->baseptr = NULL;
	for (at = 0x20000000; at < 0x70000000 && !r->baseptr; at += 0x1000000)
	{
		void* p = mmap((void*)at, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED)
			continue;
		if (p == (void*)at)
			r->baseptr = (u8*)p;
		else
			munmap(p, size);
	}
	if (!r->baseptr)
	{
		fprintf(stderr, "no code memory within reach of the image\n");
		abort();
	}
#endif
	r->size = size;
}
void code_reserve_release(struct CodeReserve* r) { (void)r; }

static int failures;
static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		failures++;
}

/* VU encodings: a pair is lower (address +0) then upper (+4). */
#define UNOP   0x000002FFu
#define EBIT   0x40000000u
#define LNOP   0x8000033Cu
#define DEST(d) ((u32)(d) << 21)
#define FT(r)   ((u32)(r) << 16)
#define FS(r)   ((u32)(r) << 11)
#define ISUBIU(it, is, imm) ((0x09u << 25) | FT(it) | FS(is) | ((imm) & 0x7ff) | (((u32)(imm) >> 11) << 21))
#define IADDIU(it, is, imm) ((0x08u << 25) | FT(it) | FS(is) | ((imm) & 0x7ff) | (((u32)(imm) >> 11) << 21))
#define IBEQ(it, is, off)   ((0x28u << 25) | FT(it) | FS(is) | ((off) & 0x7ff))
#define MFIR(d, ft, is)     (0x800003FDu | DEST(d) | FT(ft) | FS(is))
#define RNEXT(d, ft)        (0x8000043Cu | DEST(d) | FT(ft))
#define ISW(d, it, is, imm) ((0x05u << 25) | DEST(d) | FT(it) | FS(is) | ((imm) & 0x7ff))

static u32 lfsr_step(u32 r)
{
	const u32 x = ((r >> 4) ^ (r >> 22)) & 1;
	return (((r << 1) ^ x) & 0x7fffff) | 0x3f800000;
}

static void run(const u32* prog, int pairs)
{
	memset(s_vu1micro, 0, sizeof(s_vu1micro));
	memcpy(s_vu1micro, prog, (size_t)pairs * 8);
	vucpu_rec_vu1.Clear(0, 0x4000);
	vuRegs[0].VI[REG_VPU_STAT].UL |= 0x100;
	vuRegs[1].VI[REG_TPC].UL = 0;
	vucpu_rec_vu1.Execute(100000);
}

#include "kick.h"

int main(void)
{
	static const u32 prog[] = {
		ISUBIU(1, 0, 1), UNOP,    /* vi1 = 0xffff */
		LNOP, UNOP,               /* vi2 = 0xffff from the VU's state: clean */
		MFIR(8, 1, 2), UNOP,      /* vf1.x = -1 */
		ISW(8, 2, 0, 0), UNOP,    /* VU mem word 0 = vi2, zero-extended */
		IBEQ(2, 1, 2), UNOP,      /* vi1 == vi2: on to pair 7 */
		LNOP, UNOP,               /* delay slot */
		IADDIU(3, 0, 1), UNOP,    /* skipped */
		IADDIU(4, 0, 2), UNOP,
		RNEXT(0xf, 0), UNOP,      /* steps R, writes nothing */
		RNEXT(0xf, 5), UNOP,
		LNOP, UNOP | EBIT,
		LNOP, UNOP,
	};
	const u32 r0 = 0x3fad0015;
	int i;
	const char* isa = getenv("MVUEXEC_ISA");
	const int isa_pick = mvuexec_isa_pick(isa);

	if (isa_pick < 0)
	{
		printf("mvuexec: no instruction set level \"%s\" (sse2, sse4, avx2, avx512)\n", isa);
		return 1;
	}
	if (isa_pick > 0)
	{
		printf("mvuexec %s: skipped, the host lacks it\n", isa);
		return 0;
	}
	printf("== microVU emitting for %s ==\n", isa ? isa : "sse4");

	emu_cpu_defaults(&EmuConfig.Cpu);
	emu_speedhack_defaults(&EmuConfig.Speedhacks);
	EmuConfig.Speedhacks.vuFlagHack = 0; /* the flags exact, as the interpreter has them */
	vuRegs[1].Mem = s_vu1mem;
	vuRegs[1].Micro = s_vu1micro;
	vuRegs[0].Mem = s_vu1mem;
	vuRegs[0].Micro = s_vu1micro;
	CpuVU1 = &vucpu_rec_vu1;
	vucpu_rec_vu0_reserve();
	vucpu_rec_vu1_reserve();
	CpuVU0 = &vucpu_rec_vu0;
	vucpu_rec_vu1.Reset();

	for (i = 0; i < 16; i++)
		vuRegs[1].VI[i].UL = 0;
	vuRegs[1].VI[2].UL = 0xffff;
	vuRegs[1].VF[0].i.w = 0x3f800000;
	vuRegs[1].VI[REG_R].UL = r0;
	run(prog, (int)(sizeof(prog) / 8));

	check(vuRegs[1].VI[1].UL == 0xffff && vuRegs[1].VI[2].UL == 0xffff, "vi1 = vi2 = 0xffff");
	check(vuRegs[1].VF[1].SL[0] == -1, "MFIR: vf1.x = -1");
	check(((u32*)s_vu1mem)[0] == 0xffff, "ISW after MFIR stores the VI zero-extended");
	check(vuRegs[1].VI[3].UL == 0 && vuRegs[1].VI[4].UL == 2, "IBEQ after MFIR takes equal negative VIs as equal");
	check(vuRegs[1].VI[REG_R].UL == lfsr_step(lfsr_step(r0)), "RNEXT to VF0 and to VF5: R stepped twice");
	check(vuRegs[1].VF[5].i.x == lfsr_step(lfsr_step(r0)) && vuRegs[1].VF[5].i.w == lfsr_step(lfsr_step(r0)),
		"RNEXT to VF5 writes the second step");
	check(vuRegs[1].VF[0].i.x == 0 && vuRegs[1].VF[0].i.w == 0x3f800000, "VF0 untouched");

	/* One JR site, two targets sharing a jump slot. Both straddle a
	 * program page. Re-enter without clearing the quick table to exercise
	 * emitted hits as well as collisions, then change the second page. */
	{
		u32* code = (u32*)s_vu1micro;
		int pass, ok = 1;
		memset(s_vu1micro, 0, sizeof(s_vu1micro));
		code[0] = (0x24u << 25) | FS(1);
		code[1] = UNOP;
		code[2] = LNOP;
		code[3] = UNOP;
		for (i = 31; i <= 95; i += 64)
		{
			code[i * 2] = LNOP;
			code[i * 2 + 1] = UNOP;
			code[i * 2 + 2] = IADDIU(3, 0, i);
			code[i * 2 + 3] = UNOP | EBIT;
			code[i * 2 + 4] = LNOP;
			code[i * 2 + 5] = UNOP;
		}
		for (pass = 0; pass < 2; pass++)
		{
			if (pass)
				code[96 * 2] = IADDIU(3, 0, 123);
			vucpu_rec_vu1.Clear(0, 0x4000);
			for (i = 0; i < 12; i++)
			{
				const u32 target = (i & 2) ? 95 : 31;
				vuRegs[1].VI[1].UL = target;
				vuRegs[1].VI[3].UL = 0;
				vuRegs[1].start_pc = 0;
				vuRegs[1].VI[REG_TPC].UL = 0;
				vuRegs[0].VI[REG_VPU_STAT].UL |= 0x100;
				vucpu_rec_vu1.Execute(100000);
				ok &= vuRegs[1].VI[3].UL == (pass && target == 95 ? 123 : target);
			}
		}
		check(ok, "JR collisions and modified code across a page boundary");
	}

	{
		const char* env = getenv("MVUEXEC_TRIALS");
		const int trials = env ? atoi(env) : 200;
		failures += test_kick();
		failures += vudiff_all(trials, env ? 4 : 1);
		printf("== VU1 EFU: held console cases ==\n");
		failures += vudiff_efu_held();
		if (getenv("MVUEXEC_EFU_EXPECTED"))
		{
			extern int vudiff_efu_console(const char* path);
			printf("== VU1 EFU against the console (ps2autotests efu.expected) ==\n");
			vudiff_efu_console(getenv("MVUEXEC_EFU_EXPECTED"));
		}
	}

	if (failures)
		printf("mvuexec %s: %d failure(s)\n", isa ? isa : "sse4", failures);
	else
		printf("mvuexec %s: ok\n", isa ? isa : "sse4");
	return failures != 0;
}
