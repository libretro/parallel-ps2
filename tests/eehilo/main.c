/*  The x86 EE recompiler's HI/LO moves, run as emitted code.
 *
 *  Links the real iR5900Move.c with the real register allocator and emits
 *  MFHI, MFLO, MTHI, MTLO and their pipeline-1 forms (MFHI1...), with the
 *  source and destination each in memory, in an x86 register or in an
 *  XMM register (memory copy poisoned), with and without a later XMM or
 *  GPR use, and rs constant. Checks the destination's moved half, the
 *  half left alone and every other register against MIPS semantics, at
 *  each ISA level the host can execute (eeisa.h): without SSE4.1 the
 *  moves use movq/movhps/punpcklqdq instead of pinsrq/pextrq. MFSA (in
 *  iR5900Misc.c) runs the same way: SA zero-extended into rd's low half,
 *  movsd instead of blendpd.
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

/* iR5900Misc.c's branch ops are not run here */
int g_branch;
u32 pc;
void SaveBranchState(void) { abort(); }
void LoadBranchState(void) { abort(); }
void recompileNextInstruction(int delayslot, int swapped_delay_slot) { (void)delayslot; (void)swapped_delay_slot; abort(); }
void SetBranchImm(u32 imm) { (void)imm; abort(); }
void cpuException(u32 code, u32 bd) { (void)code; (void)bd; abort(); }
void iFlushCall(int flushtype) { (void)flushtype; abort(); }
void _eeMoveGPRtoR32(int to, int fromgpr, int allow_preload) { (void)to; (void)fromgpr; (void)allow_preload; abort(); }
void recMFSA(void);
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

void recMFHI(void); void recMFLO(void); void recMTHI(void); void recMTLO(void);
void recMFHI1(void); void recMFLO1(void); void recMTHI1(void); void recMTLO1(void);

static const struct { const char* name; void (*fn)(void); int to_hilo, hi, upper; } kOps[] = {
	{ "MFHI",  recMFHI,  0, 1, 0 }, { "MFLO",  recMFLO,  0, 0, 0 },
	{ "MTHI",  recMTHI,  1, 1, 0 }, { "MTLO",  recMTLO,  1, 0, 0 },
	{ "MFHI1", recMFHI1, 0, 1, 1 }, { "MFLO1", recMFLO1, 0, 0, 1 },
	{ "MTHI1", recMTHI1, 1, 1, 1 }, { "MTLO1", recMTLO1, 1, 0, 1 },
};

/* where a register starts, and what the block does with it afterwards */
enum { WHERE_MEM, WHERE_X86, WHERE_XMM, WHERE_COUNT };
enum { USE_NONE, USE_GPR, USE_XMM, USE_COUNT };

int main(void)
{
	int fails = 0, cases = 0;
	int isa, op, gw, hw, gu, hu, cst;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eehilo: no executable code buffer\n");
		return 1;
	}

	for (isa = 0; isa < EEISA_COUNT; isa++)
	for (op = 0; op < (int)(sizeof(kOps) / sizeof(kOps[0])); op++)
	for (gw = 0; gw < WHERE_COUNT; gw++)   /* the GPR: rd for MF, rs for MT */
	for (hw = 0; hw < WHERE_COUNT; hw++)   /* HI or LO */
	for (gu = 0; gu < USE_COUNT; gu++)
	for (hu = 0; hu < USE_COUNT; hu++)
	for (cst = 0; cst < 2; cst++)
	{
		const int to = kOps[op].to_hilo, up = kOps[op].upper;
		const int gpr = 7;
		const int hilo = kOps[op].hi ? XMMGPR_HI : XMMGPR_LO;
		GPR_reg* hreg = kOps[op].hi ? &cpuRegs.HI : &cpuRegs.LO;
		GPR_reg g0, h0, other;
		u64 want_g[2], want_h[2];
		int bad;

		if (!eeisa_select(isa))
			continue;
		/* a constant is only an MT source, and lives in no register */
		if (cst && (!to || gw != WHERE_MEM))
			continue;

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		cpuRegs.GPR.r[gpr].UD[0] = 0x8123456789abcdefull; cpuRegs.GPR.r[gpr].UD[1] = 0x0f0e0d0c0b0a0908ull;
		cpuRegs.HI.UD[0] = 0xa1a2a3a4a5a6a7a8ull; cpuRegs.HI.UD[1] = 0xb1b2b3b4b5b6b7b8ull;
		cpuRegs.LO.UD[0] = 0xc1c2c3c4c5c6c7c8ull; cpuRegs.LO.UD[1] = 0xd1d2d3d4d5d6d7d8ull;
		other = kOps[op].hi ? cpuRegs.LO : cpuRegs.HI;
		g0 = cpuRegs.GPR.r[gpr];
		h0 = *hreg;
		want_g[0] = g0.UD[0]; want_g[1] = g0.UD[1];
		want_h[0] = h0.UD[0]; want_h[1] = h0.UD[1];
		if (to) want_h[up] = g0.UD[0];
		else    want_g[0] = h0.UD[up];
		cpuRegs.code = to ? ((u32)gpr << 21) : ((u32)gpr << 11);

		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		if (cst)
		{
			g_cpuConstRegs[gpr].UD[0] = g0.UD[0];
			g_cpuHasConstReg |= 1u << gpr;
			g_cpuFlushedConstReg = g_cpuHasConstReg;
		}
		if (gu) s_inst[0].regs[gpr] = (u8)(EEINST_USED | (gu == USE_XMM ? EEINST_XMM : 0));
		if (hu) s_inst[0].regs[hilo] = (u8)(EEINST_USED | (hu == USE_XMM ? EEINST_XMM : 0));

		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (!cst && gw != WHERE_MEM) place(gpr, gw == WHERE_X86, gw == WHERE_XMM, 2);
		if (hw != WHERE_MEM) place(hilo, hw == WHERE_X86, hw == WHERE_XMM, 2);

		kOps[op].fn();

		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();

		cases++;
		/* a placed x86 register held only the low half: its upper half */
		/* was never poisoned, so memory still has the original */
		bad = cpuRegs.GPR.r[gpr].UD[0] != want_g[0] || cpuRegs.GPR.r[gpr].UD[1] != want_g[1] ||
		      hreg->UD[0] != want_h[0] || hreg->UD[1] != want_h[1] ||
		      (kOps[op].hi ? cpuRegs.LO.UD[0] != other.UD[0] || cpuRegs.LO.UD[1] != other.UD[1]
		                   : cpuRegs.HI.UD[0] != other.UD[0] || cpuRegs.HI.UD[1] != other.UD[1]);
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL %-5s %s gpr@%d hilo@%d use %d/%d const %d: gpr=%016llx %016llx %s=%016llx %016llx, want %016llx %016llx / %016llx %016llx\n",
					kOps[op].name, kEeIsaName[isa], gw, hw, gu, hu, cst,
					(unsigned long long)cpuRegs.GPR.r[gpr].UD[0], (unsigned long long)cpuRegs.GPR.r[gpr].UD[1],
					kOps[op].hi ? "HI" : "LO",
					(unsigned long long)hreg->UD[0], (unsigned long long)hreg->UD[1],
					(unsigned long long)want_g[0], (unsigned long long)want_g[1],
					(unsigned long long)want_h[0], (unsigned long long)want_h[1]);
			fails++;
		}
	}

	/* MFSA: rd.UD[0] = SA zero-extended, rd.UD[1] untouched */
	for (isa = 0; isa < EEISA_COUNT; isa++)
	for (gw = 0; gw < WHERE_COUNT; gw++)
	for (gu = 0; gu < USE_COUNT; gu++)
	{
		const int rd = 7;
		int bad;
		if (!eeisa_select(isa))
			continue;
		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(s_inst, 0, sizeof(s_inst));
		cpuRegs.sa = 0x9abcdef0;
		cpuRegs.GPR.r[rd].UD[0] = 0x8123456789abcdefull; cpuRegs.GPR.r[rd].UD[1] = 0x0f0e0d0c0b0a0908ull;
		cpuRegs.code = (u32)rd << 11;
		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		if (gu) s_inst[0].regs[rd] = (u8)(EEINST_USED | (gu == USE_XMM ? EEINST_XMM : 0));
		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (gw != WHERE_MEM) place(rd, gw == WHERE_X86, gw == WHERE_XMM, 2);
		recMFSA();
		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();
		cases++;
		bad = cpuRegs.GPR.r[rd].UD[0] != 0x9abcdef0ull ||
		      cpuRegs.GPR.r[rd].UD[1] != 0x0f0e0d0c0b0a0908ull;
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL MFSA %s rd@%d use %d: rd=%016llx %016llx\n", kEeIsaName[isa], gw, gu,
					(unsigned long long)cpuRegs.GPR.r[rd].UD[0], (unsigned long long)cpuRegs.GPR.r[rd].UD[1]);
			fails++;
		}
	}

	printf("eehilo: %d of %d cases match\n", cases - fails, cases);
	return fails ? 1 : 0;
}
