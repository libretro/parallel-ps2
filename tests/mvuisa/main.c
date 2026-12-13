/* VU1 micro programs through the x86 microVU at every ISA level the host
 * can execute (tests/eeisa.h): the microVU paths that SSE4.1 hosts take
 * with insertps, extractps, blendps, pblendw, pminsd/pminud, ptest, dpps,
 * pabsd and the exact-multiply tree stub have SSE2 forms, and those must
 * leave the whole VU1 state - VF, VI with the flag registers, ACC, Q, P
 * and VU memory - exactly as the SSE4.1 forms do.
 *
 * Each run loads VF1-VF8 with specials (+-Inf, NaNs of both signs,
 * denormals, +-fMax, +-0) and random values and runs one program: full
 * and partial-mask ADD/SUB/MUL/MADD and broadcast forms (single-lane
 * merges included), CLIP, SQ under every two- and three-lane mask, two
 * pipelined DIVs (the second Q instance), a divide by zero, SQRT and
 * RSQRT, ELENG and ERLENG. On an SSE4.1 host the dot product those use is
 * also checked against dpps itself over 200000 vectors. Five configurations: no clamping; overflow
 * and sign-overflow clamping; extra operand clamping; exact multiply;
 * accurate add/sub. Every run starts from the same VU1 state, flag
 * pipelines included, under the core's float control (chop, DAZ, FTZ):
 * the SSE4.1 accurate add/sub fast path assumes chop rounding, so under
 * the host's round-to-nearest it parts from the full stage the other
 * levels run.
 *
 * Under tests/eesse2gate only the SSE2 level runs, where an instruction
 * above SSE2 faults.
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

PCSX2_ALIGN(16) cpuRegisters cpuRegs;
PCSX2_ALIGN(16) fpuRegisters fpuRegs;
PCSX2_ALIGN(16) psxRegisters psxRegs;
PCSX2_ALIGN(16) VURegs vuRegs[2];
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
Pcsx2Config EmuConfig;
u32 emu_hot;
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

static SysMainMemory s_mem;
static PCSX2_ALIGN(16) u8 s_vu1mem[0x4000];
static PCSX2_ALIGN(16) u8 s_vu1micro[0x4000];

SysMainMemory* GetVmMemory(void) { return &s_mem; }
void code_reserve_init(struct CodeReserve* r) { memset(r, 0, sizeof(*r)); }
void code_reserve_assign(struct CodeReserve* r, const VirtualMemoryManager* a, size_t off, size_t size)
{
	(void)a; (void)off;
#ifdef _WIN32
	r->baseptr = (u8*)VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
	/* near the (non-PIE) image, as the core places it: blocks call the
	 * dispatchers rel32 */
	static uptr hint = 0x40000000;
	r->baseptr = (u8*)mmap((void*)hint, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (r->baseptr == (u8*)MAP_FAILED)
		r->baseptr = NULL;
	hint += (size + 0xffff) & ~(uptr)0xffff;
#endif
	r->size = size;
}
void code_reserve_release(struct CodeReserve* r) { (void)r; }

#include "../eeisa.h"
#include "common/FPControl.h"


#define UNOP   0x000002FFu
#define EBIT   0x40000000u
#define LNOP   0x8000033Cu
#define DEST(d) ((u32)(d) << 21)
#define FT(r)   ((u32)(r) << 16)
#define FS(r)   ((u32)(r) << 11)
#define FD(r)   ((u32)(r) << 6)
#define UP(op, d, fd, fs, ft) (DEST(d) | FT(ft) | FS(fs) | FD(fd) | (op))
#define ADD(d, fd, fs, ft)   UP(0x28, d, fd, fs, ft)
#define SUB(d, fd, fs, ft)   UP(0x2C, d, fd, fs, ft)
#define MUL(d, fd, fs, ft)   UP(0x2A, d, fd, fs, ft)
#define MADD(d, fd, fs, ft)  UP(0x29, d, fd, fs, ft)
#define ADDbc(bc, d, fd, fs, ft) UP(0x00 + (bc), d, fd, fs, ft)
#define MULbc(bc, d, fd, fs, ft) UP(0x18 + (bc), d, fd, fs, ft)
#define ADDq(d, fd, fs)      UP(0x20, d, fd, fs, 0)
#define CLIPW(fs, ft)        (DEST(0xE) | FT(ft) | FS(fs) | 0x1FFu)
#define SQ(d, fs, imm)       ((0x01u << 25) | DEST(d) | FT(0) | FS(fs) | ((imm) & 0x7ff))
#define DIV(fs, fsf, ft, ftf)   (0x800003BCu | ((u32)(ftf) << 23) | ((u32)(fsf) << 21) | FT(ft) | FS(fs))
#define SQRT(ft, ftf)           (0x800003BDu | ((u32)(ftf) << 23) | FT(ft))
#define RSQRT(fs, fsf, ft, ftf) (0x800003BEu | ((u32)(ftf) << 23) | ((u32)(fsf) << 21) | FT(ft) | FS(fs))
#define WAITQ                   0x800003BFu
#define ELENG(fs)               (0x8000073Eu | DEST(0xE) | FS(fs))
#define ERLENG(fs)              (0x8000073Fu | DEST(0xE) | FS(fs))
#define WAITP                   0x800007BFu
#define MFP(d, ft)              (0x8000067Cu | DEST(d) | FT(ft))

static const u32 kProg[] = {
	LNOP, ADD(0xF, 10, 1, 2),
	LNOP, ADD(0x5, 11, 1, 3),        /* .yw */
	LNOP, SUB(0xA, 12, 2, 4),        /* .xz */
	LNOP, MUL(0x4, 13, 1, 5),        /* .y */
	LNOP, MUL(0xE, 14, 3, 6),        /* .xyz */
	LNOP, MULbc(0, 0x1, 15, 2, 7),   /* MULx.w */
	LNOP, ADDbc(1, 0x2, 16, 4, 8),   /* ADDy.z */
	LNOP, MADD(0x9, 17, 5, 6),       /* .xw */
	LNOP, SUB(0x8, 18, 7, 8),        /* .x */
	LNOP, MUL(0x1, 19, 8, 1),        /* .w */
	LNOP, CLIPW(1, 2),
	LNOP, CLIPW(3, 4),
	SQ(0x5, 10, 0x100), UNOP,        /* yw */
	SQ(0x7, 11, 0x101), UNOP,        /* yzw */
	SQ(0x9, 12, 0x102), UNOP,        /* xw */
	SQ(0xA, 13, 0x103), UNOP,        /* xz */
	SQ(0xB, 14, 0x104), UNOP,        /* xzw */
	SQ(0xD, 15, 0x105), UNOP,        /* xyw */
	SQ(0xE, 16, 0x106), UNOP,        /* xyz */
	SQ(0x6, 17, 0x107), UNOP,        /* yz */
	DIV(1, 0, 2, 1), UNOP,           /* Q = vf1.x / vf2.y */
	DIV(3, 2, 4, 3), UNOP,           /* pipelined: second Q instance */
	WAITQ, ADDq(0xF, 20, 0),
	DIV(5, 1, 0, 0), UNOP,           /* by vf0.x = 0 */
	WAITQ, ADDq(0xF, 21, 0),
	SQRT(6, 2), UNOP,
	WAITQ, ADDq(0xF, 22, 0),
	RSQRT(7, 3, 8, 0), UNOP,
	WAITQ, ADDq(0xF, 23, 0),
	ELENG(3), UNOP,
	WAITP, UNOP,
	MFP(0xF, 24), UNOP,
	ERLENG(4), UNOP,
	WAITP, UNOP,
	MFP(0xF, 25), UNOP,
	SQ(0xF, 20, 0x110), UNOP,
	SQ(0xF, 21, 0x111), UNOP,
	LNOP, UNOP | EBIT,
	LNOP, UNOP,
};

static const u32 kSpecials[] = {
	0x7f800000, 0xff800000, 0x7fc00000, 0xffc00001, 0x7f7fffff, 0xff7fffff,
	0x00000001, 0x807fffff, 0x00000000, 0x80000000, 0x3f800000, 0xc0000000,
	0x7fffffff, 0x00800000, 0x4b800001, 0x3f7fffff,
};

/* microVU's dot product for ELENG/ERLENG/ESUM-style sums (mVU_sumXYZ) */
/* replaced dpps $0x71 on every CPU; the same sequence here must give */
/* dpps's bits, NaN payloads included, under the VU's float control. */
#if defined(__GNUC__)
__attribute__((target("sse4.1")))
#endif
static int dot_matches(const u32* v)
{
	u32 a, b;
	__asm__ volatile(
		"movups (%2), %%xmm0\n\t"
		"movaps %%xmm0, %%xmm1\n\t"
		"dpps $0x71, %%xmm1, %%xmm1\n\t"
		"movd %%xmm1, %0\n\t"
		"mulps %%xmm0, %%xmm0\n\t"
		"pshufd $0x55, %%xmm0, %%xmm2\n\t"
		"movhlps %%xmm0, %%xmm3\n\t"
		"addss %%xmm0, %%xmm2\n\t"
		"addss %%xmm3, %%xmm2\n\t"
		"movd %%xmm2, %1\n\t"
		: "=r"(a), "=r"(b) : "r"(v) : "xmm0", "xmm1", "xmm2", "xmm3", "memory");
	return a == b;
}

static u32 rng = 0x9e3779b9;
static u32 rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return rng;
}

#define NRUNS 48
#define NCONF 5
static PCSX2_ALIGN(16) u32 s_in[NRUNS][8][4];
static VURegs s_ref[NCONF][NRUNS];
static PCSX2_ALIGN(16) u8 s_refmem[NCONF][NRUNS][0x4000];

static void configure(int conf)
{
	memset(&EmuConfig.Cpu.Recompiler, 0, sizeof(EmuConfig.Cpu.Recompiler));
	EmuConfig.Cpu.Recompiler.EnableVU1 = 1;
	if (conf == 1) { EmuConfig.Cpu.Recompiler.vu1Overflow = 1; EmuConfig.Cpu.Recompiler.vu1SignOverflow = 1; }
	if (conf == 2) { EmuConfig.Cpu.Recompiler.vu1Overflow = 1; EmuConfig.Cpu.Recompiler.vu1ExtraOverflow = 1; EmuConfig.Cpu.Recompiler.vu1SignOverflow = 1; }
	if (conf == 3) EmuConfig.Cpu.Recompiler.EnableVuExactMul = 1;
	if (conf == 4) EmuConfig.Cpu.Recompiler.EnableVuAccurateAddSub = 1;
}

static void run_one(int r, const struct VUmicroCpu* cpu)
{
	int i, l;
	VURegs* vu = &vuRegs[1];
	memset(vu->micro_macflags, 0, sizeof(vu->micro_macflags));
	memset(vu->micro_clipflags, 0, sizeof(vu->micro_clipflags));
	memset(vu->micro_statusflags, 0, sizeof(vu->micro_statusflags));
	vu->macflag = vu->statusflag = vu->clipflag = 0;
	vu->pending_q = vu->pending_p = 0;
	vu->cycle = 0;
	memset(&vu->q, 0, sizeof(vu->q));
	memset(&vu->p, 0, sizeof(vu->p));
	memset(s_vu1mem, 0, sizeof(s_vu1mem));
	memset(s_vu1micro, 0, sizeof(s_vu1micro));
	memcpy(s_vu1micro, kProg, sizeof(kProg));
	memset(vuRegs[1].VF, 0, sizeof(vuRegs[1].VF));
	memset(vuRegs[1].VI, 0, sizeof(vuRegs[1].VI));
	memset(&vuRegs[1].ACC, 0, sizeof(vuRegs[1].ACC));
	vuRegs[1].VF[0].i.w = 0x3f800000;
	for (i = 0; i < 8; i++)
		for (l = 0; l < 4; l++)
			vuRegs[1].VF[1 + i].UL[l] = s_in[r][i][l];
	cpu->Clear(0, 0x4000);
	vuRegs[0].VI[REG_VPU_STAT].UL |= 0x100;
	vuRegs[1].VI[REG_TPC].UL = 0;
	cpu->Execute(100000);
}

static int same(const VURegs* a, const u8* amem)
{
	return memcmp(a->VF, vuRegs[1].VF, sizeof(a->VF)) == 0 &&
	       memcmp(a->VI, vuRegs[1].VI, sizeof(a->VI)) == 0 &&
	       memcmp(&a->ACC, &vuRegs[1].ACC, sizeof(a->ACC)) == 0 &&
	       memcmp(&a->q, &vuRegs[1].q, sizeof(a->q)) == 0 &&
	       memcmp(&a->p, &vuRegs[1].p, sizeof(a->p)) == 0 &&
	       memcmp(amem, s_vu1mem, sizeof(s_vu1mem)) == 0;
}

int main(void)
{
	int isa, conf, r, i, l, level, have_ref = 0, failures = 0, runs = 0, compared = 0;

	for (r = 0; r < NRUNS; r++)
		for (i = 0; i < 8; i++)
			for (l = 0; l < 4; l++)
			{
				const u32 v = rnd();
				/* half specials, half random with moderate exponents */
				s_in[r][i][l] = (v & 1) ? kSpecials[(v >> 1) % (sizeof(kSpecials) / sizeof(kSpecials[0]))]
				                        : ((v & 0x807fffff) | (((v >> 8) % 60 + 100) << 23));
			}

	/* the core's float control: chop, DAZ and FTZ for the EE and both VUs; */
	/* the EE thread runs under it, so microVU, finding the VU's equal, */
	/* loads nothing */
	EmuConfig.Cpu.FPUFPCR = fpcr_emu_default();
	EmuConfig.Cpu.VU0FPCR = fpcr_emu_default();
	EmuConfig.Cpu.VU1FPCR = fpcr_emu_default();
	fpcr_set_current(fpcr_emu_default());

	__builtin_cpu_init();
	if (__builtin_cpu_supports("sse4.1"))
	{
		int bad = 0;
		for (r = 0; r < 200000; r++)
		{
			u32 v[4];
			for (l = 0; l < 4; l++)
			{
				const u32 x = rnd();
				v[l] = (x & 3) == 0 ? kSpecials[(x >> 2) % (sizeof(kSpecials) / sizeof(kSpecials[0]))]
				     : (x & 3) == 1 ? (0x7f800000u | (x >> 9) | ((x & 4) << 29)) /* NaN payloads */
				     : x;
			}
			if (!dot_matches(v))
				bad++;
		}
		printf("  dot product vs dpps: %d of 200000 differ\n", bad);
		failures += bad;
	}

	vuRegs[1].Mem = s_vu1mem;
	vuRegs[1].Micro = s_vu1micro;
	vuRegs[0].Mem = s_vu1mem;
	vuRegs[0].Micro = s_vu1micro;
	CpuVU1 = &vucpu_rec_vu1;
	vucpu_rec_vu1_reserve();

	/* SSE4.1 first: its results are the reference */
	for (isa = 0; isa < EEISA_COUNT; isa++)
	{
		level = isa == 0 ? 2 : (isa <= 2 ? isa - 1 : isa);
		if (!eeisa_select(level))
			continue;
		for (conf = 0; conf < NCONF; conf++)
		{
			configure(conf);
			vucpu_rec_vu1.Reset(); /* dispatchers and the exact-multiply stub for this level */
			for (r = 0; r < NRUNS; r++)
			{
				run_one(r, &vucpu_rec_vu1);
				runs++;
				if (level == 2)
				{
					s_ref[conf][r] = vuRegs[1];
					memcpy(s_refmem[conf][r], s_vu1mem, sizeof(s_vu1mem));
				}
				else if (have_ref)
				{
					compared++;
					if (!same(&s_ref[conf][r], s_refmem[conf][r]))
					{
						if (failures < 20)
						{
							printf("  FAIL %s config %d run %d:", kEeIsaName[level], conf, r);
							for (i = 0; i < 32; i++)
								if (memcmp(&s_ref[conf][r].VF[i], &vuRegs[1].VF[i], 16))
									printf(" vf%d", i);
							for (i = 0; i < 32; i++)
								if (s_ref[conf][r].VI[i].UL != vuRegs[1].VI[i].UL)
									printf(" vi%d", i);
							if (memcmp(&s_ref[conf][r].ACC, &vuRegs[1].ACC, 16)) printf(" acc");
							if (memcmp(s_refmem[conf][r], s_vu1mem, sizeof(s_vu1mem))) printf(" mem");
							printf("\n");
						}
						failures++;
					}
				}
			}
		}
		if (level == 2)
			have_ref = 1;
	}

	printf("mvuisa: %d runs, %d compared with SSE4.1, %d failure(s)\n", runs, compared, failures);
	return failures != 0;
}
