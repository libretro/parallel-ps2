/*  The x86 EE recompiler's FPU paths that depend on the ISA level, run as
 *  emitted code: NEG.S, whose result goes through the fpuFloat3 clamp
 *  (pminsd/pminud on SSE4.1, an integer compare-and-subtract on SSE2),
 *  and MFC1 with both registers in XMM (insertps on SSE4.1).
 *
 *  Links the real iFPU.c with the real register allocator. fs, fd and rt
 *  start in memory or in XMM registers (memory copy poisoned), fd may
 *  alias fs, and the values cover +-0, denormals, fMax, +-Inf and NaNs
 *  of both signs. Results are checked bit-exactly at each ISA level the
 *  host can execute (eeisa.h), so the SSE2 clamp is held to the SSE4.1
 *  one's integer result, which DAZ cannot change.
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
#include "../eeisa.h"
retro_log_printf_t log_cb;
/* The exact-FPU thunk's state lives in iFPUd.c, which is not linked here;
 * NEG.S and MFC1 never reach it. */
PCSX2_ALIGN(16) u32 fpu_exact_buf[8];
const void* fpu_exact_stub;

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

#include "../eeisa.h"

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

void recNEG_S(void); void recMFC1(void);

/* NEG.S as fpuFloat3 leaves it: sign flipped, then exponent all ones */
/* becomes sign | 0x7f7fffff. */
static u32 neg_clamped(u32 x)
{
	x ^= 0x80000000u;
	if ((x & 0x7f800000u) == 0x7f800000u)
		x = (x & 0x80000000u) | 0x7f7fffffu;
	return x;
}

int main(void)
{
	static const u32 kVals[] = {
		0x00000000, 0x80000000, 0x00000001, 0x807fffff, 0x3f800000, 0xbf800000,
		0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7f800001, 0xffc00000,
		0x7fffffff, 0xff812345, 0x00800000, 0x80800000,
	};
	const int nv = (int)(sizeof(kVals) / sizeof(kVals[0]));
	int fails = 0, cases = 0;
	int isa, op, sw, dw, v, alias;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eefpusse2: no executable code buffer\n");
		return 1;
	}

	for (isa = 0; isa < EEISA_COUNT; isa++)
	for (op = 0; op < 2; op++)          /* NEG.S, MFC1 */
	for (sw = 0; sw < 2; sw++)          /* fs in memory / XMM */
	for (dw = 0; dw < 3; dw++)          /* fd or rt: memory, XMM, XMM + used later */
	for (alias = 0; alias < 2; alias++) /* NEG.S fd == fs */
	for (v = 0; v < nv; v++)
	{
		const int fs = 3, fd = alias ? 3 : 9, rt = 6;
		const u32 x = kVals[v];
		int bad;

		if (!eeisa_select(isa))
			continue;
		if (op == 1 && alias)
			continue;

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(&fpuRegs, 0, sizeof(fpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		fpuRegs.fpr[fs].UL = x;
		if (fd != fs) fpuRegs.fpr[fd].UL = 0x13572468;
		cpuRegs.GPR.r[rt].UD[0] = 0x5555666677778888ull;
		cpuRegs.GPR.r[rt].UD[1] = 0x99990000aaaabbbbull;
		cpuRegs.code = op == 0 ? (((u32)fs << 11) | ((u32)fd << 6)) : (((u32)rt << 16) | ((u32)fs << 11));
		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		if (op == 0 && dw == 2) s_inst[0].fpuregs[fd] = EEINST_USED;
		if (op == 1 && dw == 2) s_inst[0].regs[rt] = (u8)(EEINST_USED | EEINST_XMM);
		if (sw) s_inst[0].fpuregs[fs] = EEINST_USED;

		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (sw)
		{
			_allocFPtoXMMreg(fs, MODE_READ | MODE_WRITE);
			xe_mov32_mi(&fpuRegs.fpr[fs].UL, 0xdeadbeef);
		}
		if (dw)
		{
			if (op == 0 && fd != fs)
			{
				_allocFPtoXMMreg(fd, MODE_READ | MODE_WRITE);
				xe_mov32_mi(&fpuRegs.fpr[fd].UL, 0xdeadbeef);
			}
			else if (op == 1)
			{
				_allocGPRtoXMMreg(rt, MODE_READ | MODE_WRITE);
				xe_mov64_mi(&cpuRegs.GPR.r[rt].UD[0], XE_AX, POISON);
				xe_mov64_mi(&cpuRegs.GPR.r[rt].UD[1], XE_AX, POISON);
			}
		}

		if (op == 0) recNEG_S(); else recMFC1();

		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();

		cases++;
		if (op == 0)
			bad = fpuRegs.fpr[fd].UL != neg_clamped(x) || (fd != fs && fpuRegs.fpr[fs].UL != x);
		else
			bad = cpuRegs.GPR.r[rt].UD[0] != (u64)(s64)(s32)x ||
			      cpuRegs.GPR.r[rt].UD[1] != 0x99990000aaaabbbbull || fpuRegs.fpr[fs].UL != x;
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL %s %s fs@%d dst@%d alias %d x=%08x: fd=%08x rt=%016llx %016llx\n",
					op ? "MFC1" : "NEG.S", kEeIsaName[isa], sw, dw, alias, x, fpuRegs.fpr[fd].UL,
					(unsigned long long)cpuRegs.GPR.r[rt].UD[0], (unsigned long long)cpuRegs.GPR.r[rt].UD[1]);
			fails++;
		}
	}

	printf("eefpusse2: %d of %d cases match\n", cases - fails, cases);
	return fails ? 1 : 0;
}
