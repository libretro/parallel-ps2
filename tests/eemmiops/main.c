/*  MMI ops whose recompiled form depends on the ISA level, run as
 *  emitted code: PLZCW, PMAXW, PMINW, PABSW, PABSH, PSLLVW, PSRLVW and
 *  PSRAVW.
 *
 *  Links the real iMMI.c with the real register allocator, and the real
 *  interpreter (MMI.c) as the oracle. rs and rt are $zero, the same
 *  register or two, rd is $zero, separate or aliases rs or rt; rs and rt
 *  start in memory, in XMM registers or (rs, for PLZCW) in an x86
 *  register, with the memory copy poisoned. Every case runs at each ISA
 *  level the host can execute (eeisa.h) and rd, LO and HI are compared
 *  with what the interpreter leaves.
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


#include "../eeisa.h"

void recPLZCW(void); void recPMAXW(void); void recPMINW(void); void recPABSW(void);
void recPABSH(void); void recPSLLVW(void); void recPSRLVW(void); void recPSRAVW(void);
void intPLZCW(void); void intPMAXW(void); void intPMINW(void); void intPABSW(void);
void intPABSH(void); void intPSLLVW(void); void intPSRLVW(void); void intPSRAVW(void);

static const struct { const char* name; void (*rec)(void); void (*in)(void); } kOps[] = {
	{ "PLZCW", recPLZCW, intPLZCW }, { "PMAXW", recPMAXW, intPMAXW },
	{ "PMINW", recPMINW, intPMINW }, { "PABSW", recPABSW, intPABSW },
	{ "PABSH", recPABSH, intPABSH }, { "PSLLVW", recPSLLVW, intPSLLVW },
	{ "PSRLVW", recPSRLVW, intPSRLVW }, { "PSRAVW", recPSRAVW, intPSRAVW },
};

static const int kRegs[][2] = { { 4, 5 }, { 0, 5 }, { 4, 0 }, { 0, 0 }, { 4, 4 } };
enum { RD_SEP, RD_ZERO, RD_RS, RD_RT, RD_COUNT };
enum { PL_MEM, PL_XMM, PL_XMM_USED, PL_X86, PL_COUNT };

int main(void)
{
	/* Words around every edge these ops have: sign, 0x80000000/0x8000 for */
	/* the absolute values, shift counts above 31 with garbage above bit 4, */
	/* zero and one for the leading-bit counts. */
	static const u32 kWords[][8] = { /* rs[0..3], rt[0..3] */
		{ 0x80000000, 0x7fffffff, 0x00000000, 0xffffffff, 0x00000001, 0x80000000, 0xfffffffe, 0x7fffffff },
		{ 0x0000001f, 0xdeadbeef, 0xffffffe1, 0x12345678, 0x80000001, 0x0000ffff, 0xc0000000, 0x00008000 },
		{ 0x00000021, 0x80008000, 0x0000003f, 0x7fff8001, 0xfffffff0, 0x80007fff, 0x00000003, 0xffff8000 },
		{ 0xffff8000, 0x00000010, 0x40000000, 0x00000020, 0x8000ffff, 0x0001ffff, 0x80000000, 0x7fff7fff },
		{ 0x00000000, 0x00000001, 0xffffffff, 0x00010000, 0x7fffffff, 0x80000000, 0x00000000, 0xfffe0001 },
	};
	int fails = 0, cases = 0;
	int isa, op, rg, rdk, pl, w;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eemmiops: no executable code buffer\n");
		return 1;
	}

	for (isa = 0; isa < EEISA_COUNT; isa++)
	for (op = 0; op < (int)(sizeof(kOps) / sizeof(kOps[0])); op++)
	for (rg = 0; rg < (int)(sizeof(kRegs) / sizeof(kRegs[0])); rg++)
	for (rdk = 0; rdk < RD_COUNT; rdk++)
	for (pl = 0; pl < PL_COUNT; pl++)
	for (w = 0; w < (int)(sizeof(kWords) / sizeof(kWords[0])); w++)
	{
		const int rs = kRegs[rg][0], rt = kRegs[rg][1];
		const int rd = rdk == RD_SEP ? 6 : rdk == RD_ZERO ? 0 : rdk == RD_RS ? rs : rt;
		const u8 used = (u8)(EEINST_USED | EEINST_XMM);
		cpuRegisters want, save;
		int bad;

		if (!eeisa_select(isa))
			continue;
		if ((rdk == RD_RS || rdk == RD_RT) && rd == 0)
			continue;
		/* only PLZCW reads rs through an x86 register */
		if (pl == PL_X86 && (op != 0 || !rs))
			continue;

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		if (rs) memcpy(cpuRegs.GPR.r[rs].UL, kWords[w], 16);
		if (rt && rt != rs) memcpy(cpuRegs.GPR.r[rt].UL, kWords[w] + 4, 16);
		if (rd && rd != rs && rd != rt)
			cpuRegs.GPR.r[rd].UD[0] = cpuRegs.GPR.r[rd].UD[1] = 0x6666666666666666ull;
		cpuRegs.LO.UD[0] = 0x0123456789abcdefull; cpuRegs.LO.UD[1] = 0x1111222233334444ull;
		cpuRegs.HI.UD[0] = 0xfedcba9876543210ull; cpuRegs.HI.UD[1] = 0x5555666677778888ull;
		cpuRegs.code = ((u32)rs << 21) | ((u32)rt << 16) | ((u32)rd << 11);

		memcpy(&save, &cpuRegs, sizeof(save));
		kOps[op].in();
		memcpy(&want, &cpuRegs, sizeof(want));
		memcpy(&cpuRegs, &save, sizeof(save));

		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		if (pl == PL_XMM_USED)
		{
			if (rd) s_inst[0].regs[rd] = used;
			if (rs) s_inst[0].regs[rs] = used;
			if (rt) s_inst[0].regs[rt] = used;
		}

		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (pl == PL_XMM || pl == PL_XMM_USED)
		{
			if (rs) place(rs, 0, 1, 2);
			if (rt && rt != rs) place(rt, 0, 1, 2);
		}
		else if (pl == PL_X86)
			place(rs, 1, 0, 1);

		kOps[op].rec();

		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();

		cases++;
		bad = memcmp(cpuRegs.LO.UL, want.LO.UL, 16) || memcmp(cpuRegs.HI.UL, want.HI.UL, 16) ||
		      (rd && memcmp(cpuRegs.GPR.r[rd].UL, want.GPR.r[rd].UL, 16)) ||
		      cpuRegs.GPR.r[0].UD[0] || cpuRegs.GPR.r[0].UD[1];
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL %-6s %s rs=%d rt=%d rd=%d place %d words %d: "
					"rd=%08x %08x %08x %08x, want %08x %08x %08x %08x\n",
					kOps[op].name, kEeIsaName[isa], rs, rt, rd, pl, w,
					cpuRegs.GPR.r[rd].UL[0], cpuRegs.GPR.r[rd].UL[1], cpuRegs.GPR.r[rd].UL[2], cpuRegs.GPR.r[rd].UL[3],
					want.GPR.r[rd].UL[0], want.GPR.r[rd].UL[1], want.GPR.r[rd].UL[2], want.GPR.r[rd].UL[3]);
			fails++;
		}
	}

	printf("eemmiops: %d of %d cases match the interpreter\n", cases - fails, cases);
	return fails ? 1 : 0;
}
