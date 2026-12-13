/*  eerecbench: time the x86 EE recompiler's code for one op at each ISA
 *  level, so a new SSE4.1, AVX2 or AVX-512 path is kept only where it
 *  beats the path before it.
 *
 *  Links the real recompiler units (iMMI.c, iFPU.c and the register
 *  allocator), emits a loop of 64 copies of an op with every operand
 *  held in an XMM register and times it with rdtsc, best of several
 *  runs. "tput" copies are independent (rd separate); "lat" copies form
 *  a dependency chain (rd is also a source, or PMADDW/PMSUBW chain
 *  through LO/HI). Reported in TSC ticks per op.
 *
 *  Build against any checkout with ROOT=/path/to/tree sh build.sh, so a
 *  before and after can be compared on the same machine. Not a test:
 *  nothing here runs in CI.
 */

#include "Common.h"
#include "R5900OpcodeTables.h"
#include "x86/iR5900.h"
#include "x86/iR3000A.h"
#include "VU.h"
#include "Config.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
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
#include "../../tests/eeisa.h"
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
#define CODE_SIZE 65536 * 4
static u8 s_code[65536 * 4 + 65536];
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

#include "../../tests/eeisa.h"

u32 pc;
int TrySwapDelaySlot(u32 rs, u32 rt, u32 rd, int allow_loadstore) { (void)rs; (void)rt; (void)rd; (void)allow_loadstore; abort(); return 0; }
void iFlushCall(int flushtype) { (void)flushtype; abort(); }
void _eeFlushAllDirty(void) { abort(); }
void recDoBranchImm(u32 branchTo, uint8_t* jmpSkip, int isLikely, int swappedDelaySlot) { (void)branchTo; (void)jmpSkip; (void)isLikely; (void)swappedDelaySlot; abort(); }
#define STUB_INFO(n) void n(int info) { (void)info; abort(); }
#define STUB_VOID(n) void n(void) { abort(); }
STUB_INFO(DOUBLE_recABS_S_xmm) STUB_INFO(DOUBLE_recADDA_S_xmm) STUB_INFO(DOUBLE_recADD_S_xmm)
STUB_INFO(DOUBLE_recDIV_S_xmm) STUB_INFO(DOUBLE_recMADDA_S_xmm) STUB_INFO(DOUBLE_recMADD_S_xmm)
STUB_INFO(DOUBLE_recMOV_S_xmm) STUB_INFO(DOUBLE_recMSUBA_S_xmm) STUB_INFO(DOUBLE_recMSUB_S_xmm)
STUB_INFO(DOUBLE_recMULA_S_xmm) STUB_INFO(DOUBLE_recMUL_S_xmm) STUB_INFO(DOUBLE_recNEG_S_xmm)
STUB_INFO(DOUBLE_recRSQRT_S_xmm) STUB_INFO(DOUBLE_recSQRT_S_xmm) STUB_INFO(DOUBLE_recSUBA_S_xmm)
STUB_INFO(DOUBLE_recSUB_S_xmm)
STUB_VOID(intABS_S) STUB_VOID(intADDA_S) STUB_VOID(intADD_S) STUB_VOID(intCVT_S) STUB_VOID(intC_EQ)
STUB_VOID(intC_LE) STUB_VOID(intC_LT) STUB_VOID(intDIV_S) STUB_VOID(intMADDA_S) STUB_VOID(intMADD_S)
STUB_VOID(intMAX_S) STUB_VOID(intMIN_S) STUB_VOID(intMOV_S) STUB_VOID(intMSUBA_S) STUB_VOID(intMSUB_S)
STUB_VOID(intMULA_S) STUB_VOID(intMUL_S) STUB_VOID(intNEG_S) STUB_VOID(intRSQRT_S) STUB_VOID(intSQRT_S)
STUB_VOID(intSUBA_S) STUB_VOID(intSUB_S)

#include <x86intrin.h>

void recPMFHL(void); void recPMULTW(void); void recPMULTUW(void); void recPMADDW(void);
void recPMADDUW(void); void recPMSUBW(void); void recPABSW(void); void recPSLLVW(void);
void recPSRLVW(void); void recPSRAVW(void); void recMFC1(void);

enum { CH_NONE, CH_RD_RS, CH_RD_RT, CH_ACC };
static const struct { const char* name; void (*fn)(void); int sa, chain, fpu; } kOps[] = {
	{ "PMFHL.SLW", recPMFHL,   2, CH_NONE,  0 },
	{ "PMULTW",    recPMULTW,  0, CH_RD_RS, 0 },
	{ "PMULTUW",   recPMULTUW, 0, CH_RD_RS, 0 },
	{ "PMADDW",    recPMADDW,  0, CH_ACC,   0 },
	{ "PMADDUW",   recPMADDUW, 0, CH_ACC,   0 },
	{ "PMSUBW",    recPMSUBW,  0, CH_ACC,   0 },
	{ "PABSW",     recPABSW,   0, CH_RD_RT, 0 },
	{ "PSLLVW",    recPSLLVW,  0, CH_RD_RT, 0 },
	{ "PSRLVW",    recPSRLVW,  0, CH_RD_RT, 0 },
	{ "PSRAVW",    recPSRAVW,  0, CH_RD_RT, 0 },
	{ "MFC1",      recMFC1,    0, CH_NONE,  1 },
};

#define COPIES 64
#define ITERS  20000
static volatile int s_counter;

/* emit one op with operands in XMM registers; lat: make it depend on the last */
static void emit_op(int op, int lat)
{
	const int rs = 4, rt = 5;
	int rd = 6;
	if (lat && kOps[op].chain == CH_RD_RS) rd = rs;
	if (lat && kOps[op].chain == CH_RD_RT) rd = rt;
	if (kOps[op].fpu)
		cpuRegs.code = ((u32)rt << 16) | (3u << 11);
	else
		cpuRegs.code = ((u32)rs << 21) | ((u32)rt << 16) | ((u32)rd << 11) | ((u32)kOps[op].sa << 6);
	kOps[op].fn();
}

static double run(int op, int lat, u8* code)
{
	const u8 used = (u8)(EEINST_USED | EEINST_XMM);
	u8* top;
	u8* jnz;
	int i, rep;
	u64 best = ~(u64)0;

	memset(&cpuRegs, 0, sizeof(cpuRegs));
	memset(&fpuRegs, 0, sizeof(fpuRegs));
	memset(s_inst, 0, sizeof(s_inst));
	for (i = 1; i < 32; i++) { cpuRegs.GPR.r[i].UD[0] = 0x0000000700000003ull * (u64)i; cpuRegs.GPR.r[i].UD[1] = 0x0000000500000002ull * (u64)i; }
	fpuRegs.fpr[3].UL = 0xc0490fdb;
	g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
	s_inst[0].regs[4] = s_inst[0].regs[5] = s_inst[0].regs[6] = used;
	s_inst[0].regs[XMMGPR_LO] = s_inst[0].regs[XMMGPR_HI] = used;
	s_inst[0].fpuregs[3] = EEINST_USED;

	g_pCurInstInfo = &s_inst[0];
	_initX86regs();
	_initXMMregs();
	x86Ptr = code;
	emit_prologue();
	/* everything in registers before the loop */
	_allocGPRtoXMMreg(4, MODE_READ | MODE_WRITE);
	_allocGPRtoXMMreg(5, MODE_READ | MODE_WRITE);
	_allocGPRtoXMMreg(6, MODE_READ | MODE_WRITE);
	_allocGPRtoXMMreg(XMMGPR_LO, MODE_READ | MODE_WRITE);
	_allocGPRtoXMMreg(XMMGPR_HI, MODE_READ | MODE_WRITE);
	if (kOps[op].fpu) _allocFPtoXMMreg(3, MODE_READ);
	emit_op(op, lat); /* settle the allocation once outside the timed loop */
	top = x86Ptr;
	for (i = 0; i < COPIES; i++)
		emit_op(op, lat);
	/* dec dword [s_counter]; jnz top */
	{
		intptr_t rel;
		*x86Ptr++ = 0xff;
		*x86Ptr++ = 0x0d;
		rel = (intptr_t)&s_counter - (intptr_t)(x86Ptr + 4);
		memcpy(x86Ptr, &rel, 4); x86Ptr += 4;
		*x86Ptr++ = 0x0f; *x86Ptr++ = 0x85;
		jnz = x86Ptr;
		rel = (intptr_t)top - (intptr_t)(jnz + 4);
		memcpy(x86Ptr, &rel, 4); x86Ptr += 4;
	}
	_flushConstRegs();
	_flushX86regs();
	_flushXMMregs();
	emit_epilogue();

	for (rep = 0; rep < 15; rep++)
	{
		u64 t0, t1;
		s_counter = ITERS;
		t0 = __rdtsc();
		((void (*)(void))code)();
		t1 = __rdtsc();
		if (t1 - t0 < best) best = t1 - t0;
	}
	return (double)best / ((double)ITERS * COPIES);
}

int main(int argc, char** argv)
{
	int op, isa, lat;
	u8* code = code_buffer();
	const char* label = argc > 1 ? argv[1] : "";
	if (!code)
		return 1;
	printf("%-10s %-4s", "op", "mode");
	for (isa = 0; isa < EEISA_COUNT; isa++)
		printf(" %8s", kEeIsaName[isa]);
	printf("   %s\n", label);
	for (op = 0; op < (int)(sizeof(kOps) / sizeof(kOps[0])); op++)
	for (lat = 0; lat < 2; lat++)
	{
		if (lat && kOps[op].chain == CH_NONE)
			continue;
		printf("%-10s %-4s", kOps[op].name, lat ? "lat" : "tput");
		for (isa = 0; isa < EEISA_COUNT; isa++)
		{
			if (!eeisa_select(isa)) { printf(" %8s", "-"); continue; }
			printf(" %8.2f", run(op, lat, code));
		}
		printf("\n");
	}
	return 0;
}
