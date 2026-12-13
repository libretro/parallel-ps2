/*  PMFHL and PMTHL from the x86 EE recompiler, run as emitted code.
 *
 *  Links the real iMMI.c with the real register allocator and the real
 *  interpreter (MMI.c) as the oracle. Emits PMFHL.LW, UW, SLW, LH and SH
 *  and PMTHL.LW with LO and HI around the s16 and s32 saturation edges,
 *  rd or rs $zero or not, LO and HI placed in memory or in XMM registers
 *  (memory copy poisoned), with SSE4.1 reported present and absent, and
 *  compares rd, LO and HI with what intPMFHL/intPMTHL leave.
 *
 *  x86-64 only: the emitted code is x86 machine code.
 */

#include "Common.h"
#include "R5900OpcodeTables.h"
#include "x86/iR5900.h"
#include "x86/iR3000A.h"
#include "VU.h"
#include "Config.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

PCSX2_ALIGN(16) cpuRegisters cpuRegs;
PCSX2_ALIGN(16) fpuRegisters fpuRegs;
PCSX2_ALIGN(16) psxRegisters psxRegs;
VURegs vuRegs[2];
Pcsx2Config EmuConfig;
GPR_reg64 g_cpuConstRegs[32];
u32 g_cpuHasConstReg, g_cpuFlushedConstReg;
u32 g_psxConstRegs[32];
u32 g_psxHasConstReg, g_psxFlushedConstReg;
static EEINST s_inst[2];
retro_log_printf_t log_cb;

void mVUFreeCOP2GPR(int hostreg) { (void)hostreg; }
void mVUFreeCOP2XMMreg(int hostreg) { (void)hostreg; }
int mVUIsReservedCOP2(int hostreg) { (void)hostreg; return 0; }

/* Transcribed from ix86-32/iR5900-32.c, which drags in the whole rec. */
void _eeMoveGPRtoR64(int to, int fromgpr, int allow_preload)
{
	if (fromgpr == 0)
		xe_xor32_rr(to, to);
	else if (GPR_IS_CONST1(fromgpr))
		xe_mov64_ri(to, g_cpuConstRegs[fromgpr].UD[0]);
	else
	{
		int x86reg = _checkX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		int xmmreg = _checkXMMreg(XMMTYPE_GPRREG, fromgpr, MODE_READ);

		if (allow_preload && x86reg < 0 && xmmreg < 0)
		{
			if (EEINST_XMMUSEDTEST(fromgpr))
				xmmreg = _allocGPRtoXMMreg(fromgpr, MODE_READ);
			else if (EEINST_USEDTEST(fromgpr))
				x86reg = _allocX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		}

		if (x86reg >= 0)
			xe_mov64_rr(to, x86reg);
		else if (xmmreg >= 0)
			xe_movq_rx(to, xmmreg);
		else
			xe_mov64_rm(to, &cpuRegs.GPR.r[fromgpr].UD[0]);
	}
}

#define POISON 0xDEADBEEFCAFEF00Dull

/* Code buffer in .bss, next to cpuRegs, so every operand is in rel32 reach. */
#define CODE_SIZE 65536
static u8 s_code[CODE_SIZE + 65536];
PCSX2_ALIGN(16) static u8 s_xmmsave[10 * 16];

static u8* code_buffer(void)
{
	u8* p = (u8*)(((uintptr_t)s_code + 65535) & ~(uintptr_t)65535);
#ifdef _WIN32
	DWORD old;
	if (!VirtualProtect(p, CODE_SIZE, PAGE_EXECUTE_READWRITE, &old))
		return NULL;
#else
	if (mprotect(p, CODE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
		return NULL;
#endif
	return p;
}

static void emit_bytes(const u8* b, size_t n)
{
	memcpy(x86Ptr, b, n);
	x86Ptr += n;
}

/* push/pop every callee-saved GPR, and xmm6-15 for Win64. */
static void emit_prologue(void)
{
	static const u8 push[] = { 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57 };
	int i;
	emit_bytes(push, sizeof(push));
	for (i = 6; i < 16; i++)
		xe_movdqa_mx(&s_xmmsave[(i - 6) * 16], i);
}

static void emit_epilogue(void)
{
	static const u8 pop[] = { 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5f, 0x5e, 0x5d, 0x5b, 0xc3 };
	int i;
	for (i = 6; i < 16; i++)
		xe_movdqa_xm(i, &s_xmmsave[(i - 6) * 16]);
	emit_bytes(pop, sizeof(pop));
}

static GPR_reg* gpr_ptr(int gpr)
{
	return gpr == XMMGPR_LO ? &cpuRegs.LO : gpr == XMMGPR_HI ? &cpuRegs.HI : &cpuRegs.GPR.r[gpr];
}

static void place(int gpr, int x86, int xmm, int lanes)
{
	GPR_reg* m = gpr_ptr(gpr);
	if (x86)
		_allocX86reg(X86TYPE_GPR, gpr, MODE_READ | MODE_WRITE);
	else if (xmm)
		_allocGPRtoXMMreg(gpr, MODE_READ | MODE_WRITE);
	else
		return;
	/* The register holds the value now; the memory copy is stale. */
	xe_mov64_mi(&m->UD[0], XE_AX, POISON);
	if (xmm && lanes > 1)
		xe_mov64_mi(&m->UD[1], XE_AX, POISON);
}


static uint64_t s_features;
uint64_t cpu_features_get(void) { return s_features; }

void recPMFHL(void); void recPMTHL(void);
void intPMFHL(void); void intPMTHL(void);

#define P_XMM  1
#define P_USED 2

int main(void)
{
	/* Lane values as HI:LO; the SLW edges are 0x7fffffff, 0x80000000 and */
	/* their neighbours, plus words whose high halves differ for LH/SH. */
	static const u64 kVals[] = {
		0x000000007fffffffull, 0x0000000080000000ull, 0x000000007ffffffeull,
		0xffffffff80000000ull, 0xffffffff7fffffffull, 0xffffffff80000001ull,
		0x0000000000000000ull, 0xffffffffffffffffull, 0x8000000000000000ull,
		0x7fffffffffffffffull, 0x0000000100000000ull, 0xfffffffe00000001ull,
		0x00000000ffff8000ull, 0x0000000000007fffull, 0x12345678fedcba98ull,
		0xffffffff00008000ull,
	};
	/* Odd words of LO and HI, read by UW, LH and SH. */
	static const u32 kOdd[2] = { 0x00008000, 0xffff7fff };
	const int nv = (int)(sizeof(kVals) / sizeof(kVals[0]));
	int fails = 0, cases = 0;
	int sse, sa, reg, pl, i, j, k;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eepmfhl: no executable code buffer\n");
		return 1;
	}

	for (sse = 0; sse < 2; sse++)
	for (sa = 0; sa < 6; sa++) /* 0-4 PMFHL, 5 PMTHL.LW */
	for (reg = 0; reg < 2; reg++)
	for (pl = 0; pl < 4; pl++)
	for (i = 0; i < nv; i++)
	for (j = 0; j < nv; j += 3)
	for (k = 0; k < 2; k++)
	{
		const int thl = sa == 5;
		const int r = reg ? 6 : 0; /* rd for PMFHL, rs for PMTHL */
		const u8 used = (u8)(EEINST_USED | EEINST_XMM);
		cpuRegisters want;
		int bad;

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		cpuRegs.LO.UL[0] = (u32)kVals[i];        cpuRegs.HI.UL[0] = (u32)(kVals[i] >> 32);
		cpuRegs.LO.UL[2] = (u32)kVals[j];        cpuRegs.HI.UL[2] = (u32)(kVals[j] >> 32);
		cpuRegs.LO.UL[1] = kOdd[k] ^ (u32)kVals[j]; cpuRegs.HI.UL[1] = kOdd[!k];
		cpuRegs.LO.UL[3] = kOdd[!k];             cpuRegs.HI.UL[3] = kOdd[k] ^ (u32)(kVals[i] >> 32);
		if (r)
		{
			cpuRegs.GPR.r[r].UL[0] = (u32)kVals[j]; cpuRegs.GPR.r[r].UL[1] = (u32)(kVals[i] >> 32);
			cpuRegs.GPR.r[r].UL[2] = 0x6666aaaa;    cpuRegs.GPR.r[r].UL[3] = (u32)kVals[i];
		}
		cpuRegs.code = thl ? (((u32)r << 21) | (0u << 6)) : (((u32)r << 11) | ((u32)sa << 6));

		memcpy(&want, &cpuRegs, sizeof(want));
		{
			cpuRegisters save;
			memcpy(&save, &cpuRegs, sizeof(save));
			if (thl) intPMTHL(); else intPMFHL();
			memcpy(&want, &cpuRegs, sizeof(want));
			memcpy(&cpuRegs, &save, sizeof(save));
		}

		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		if (pl & P_USED)
		{
			s_inst[0].regs[XMMGPR_LO] = s_inst[0].regs[XMMGPR_HI] = used;
			if (r) s_inst[0].regs[r] = used;
		}
		s_features = sse ? RETRO_SIMD_SSE4 : 0;

		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (pl & P_XMM)
		{
			if (thl && r) place(r, 0, 1, 2);
			place(XMMGPR_LO, 0, 1, 2);
			place(XMMGPR_HI, 0, 1, 2);
		}

		if (thl) recPMTHL(); else recPMFHL();

		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();

		cases++;
		bad = memcmp(cpuRegs.LO.UL, want.LO.UL, 16) || memcmp(cpuRegs.HI.UL, want.HI.UL, 16) ||
		      (r && memcmp(cpuRegs.GPR.r[r].UL, want.GPR.r[r].UL, 16)) ||
		      cpuRegs.GPR.r[0].UD[0] || cpuRegs.GPR.r[0].UD[1];
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL %s.%d %s r=%d place %d vals %d,%d,%d: "
					"rd=%08x %08x %08x %08x LO=%08x %08x %08x %08x HI=%08x %08x %08x %08x, "
					"want rd=%08x %08x %08x %08x LO=%08x %08x %08x %08x HI=%08x %08x %08x %08x\n",
					thl ? "PMTHL" : "PMFHL", thl ? 0 : sa, sse ? "sse4.1" : "sse2", r, pl, i, j, k,
					cpuRegs.GPR.r[r].UL[0], cpuRegs.GPR.r[r].UL[1], cpuRegs.GPR.r[r].UL[2], cpuRegs.GPR.r[r].UL[3],
					cpuRegs.LO.UL[0], cpuRegs.LO.UL[1], cpuRegs.LO.UL[2], cpuRegs.LO.UL[3],
					cpuRegs.HI.UL[0], cpuRegs.HI.UL[1], cpuRegs.HI.UL[2], cpuRegs.HI.UL[3],
					want.GPR.r[r].UL[0], want.GPR.r[r].UL[1], want.GPR.r[r].UL[2], want.GPR.r[r].UL[3],
					want.LO.UL[0], want.LO.UL[1], want.LO.UL[2], want.LO.UL[3],
					want.HI.UL[0], want.HI.UL[1], want.HI.UL[2], want.HI.UL[3]);
			fails++;
		}
	}

	printf("eepmfhl: %d of %d cases match the interpreter\n", cases - fails, cases);
	return fails ? 1 : 0;
}
