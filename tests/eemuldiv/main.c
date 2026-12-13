/*  The x86 EE recompiler's DIV/DIVU/DIV1/DIVU1, run as emitted code.
 *
 *  Links the real pcsx2/x86/ix86-32/iR5900MultDiv.c, emits each op through
 *  each of its four entry points (both operands constant, rs constant, rt
 *  constant, neither), runs the code and checks HI and LO against the
 *  interpreter's semantics (intDIV, intDIV1 and friends), which match
 *  console captures (PCSX2/pcsx2#15252, SCPH-77001).
 *
 *  The allocator stubs hand out no registers, so every result goes
 *  through memory and lands in cpuRegs where it can be read back. The
 *  other pipeline's HI/LO lane is seeded and must come back untouched.
 *
 *  x86-64 only: the emitted code is x86 machine code.
 */

#include "Common.h"
#include "R5900OpcodeTables.h"
#include "x86/iR5900.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

PCSX2_ALIGN(16) cpuRegisters cpuRegs;
GPR_reg64 g_cpuConstRegs[32];
u32 g_cpuHasConstReg, g_cpuFlushedConstReg;
static EEINST s_inst;
EEINST* g_pCurInstInfo = &s_inst;
PCSX2_THREAD_LOCAL u8* x86Ptr PCSX2_TLS_INITIAL_EXEC;

void recDIV(void);
void recDIVU(void);
void recDIV1(void);
void recDIVU1(void);

/* Which entry point eeRecompileCodeRC0 takes. */
enum { FORM_CONST, FORM_CONSTS, FORM_CONSTT, FORM_REG, FORM_COUNT };
static const char* const kFormName[FORM_COUNT] = { "const", "consts", "constt", "reg" };
static int s_form;

int _allocX86reg(int type, int reg, int mode) { (void)type; (void)reg; (void)mode; return -1; }
int _checkX86reg(int type, int reg, int mode) { (void)type; (void)reg; (void)mode; return -1; }
int _allocGPRtoXMMreg(int gprreg, int mode) { (void)gprreg; (void)mode; return -1; }
int _checkXMMreg(int type, int reg, int mode) { (void)type; (void)reg; (void)mode; return -1; }
void _deleteGPRtoX86reg(int reg, int flush) { (void)reg; (void)flush; }
void _deleteGPRtoXMMreg(int reg, int flush) { (void)reg; (void)flush; }
void _deleteEEreg(int reg, int flush) { (void)reg; (void)flush; }
void _eeOnWriteReg(int reg, int signext) { (void)reg; (void)signext; }

void _eeMoveGPRtoR64(int to, int fromgpr, int allow_preload)
{
	(void)allow_preload;
	xe_mov64_rm(to, &cpuRegs.GPR.r[fromgpr].UD[0]);
}

void eeRecompileCodeRC0(R5900FNPTR constcode, R5900FNPTR_INFO constscode,
	R5900FNPTR_INFO consttcode, R5900FNPTR_INFO noconstcode, int xmminfo)
{
	(void)xmminfo;
	switch (s_form)
	{
		case FORM_CONST:  constcode(); break;
		case FORM_CONSTS: constscode(0); break;
		case FORM_CONSTT: consttcode(0); break;
		default:          noconstcode(0); break;
	}
}

/* Code buffer in .bss, next to cpuRegs, so every operand is in rel32 reach. */
#define CODE_SIZE 65536
static u8 s_code[CODE_SIZE + 65536];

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

#define SEED_HI0 0x0123456789ABCDEFull
#define SEED_LO0 0x123456789ABCDEF0ull
#define SEED_HI1 0x23456789ABCDEF01ull
#define SEED_LO1 0x456789ABCDEF0123ull

/* Interpreter semantics: intDIV/intDIVU in R5900OpcodeImpl.c, intDIV1/intDIVU1 in MMI.c. */
static void expect(int sign, u32 a, u32 b, s64* lo, s64* hi)
{
	if (sign)
	{
		const s32 sa = (s32)a, sb = (s32)b;
		if (a == 0x80000000u && b == 0xffffffffu) { *lo = (s32)0x80000000; *hi = 0; }
		else if (sb != 0) { *lo = sa / sb; *hi = sa % sb; }
		else { *lo = (sa < 0) ? 1 : -1; *hi = sa; }
	}
	else
	{
		if (b != 0) { *lo = (s32)(a / b); *hi = (s32)(a % b); }
		else { *lo = -1; *hi = (s32)a; }
	}
}

int main(void)
{
	static const u32 kPairs[][2] = {
		{ 10, (u32)-3 }, { (u32)-10, 4 }, { 10, 3 }, { (u32)-10, (u32)-3 },
		{ 0x80000000u, 0xffffffffu }, { 0x80000000u, 1 }, { 0x7fffffffu, 0xffffffffu },
		{ 5, 0 }, { (u32)-5, 0 }, { 0, 7 }, { (u32)-7, 7 }, { 0xfffffffeu, 0xffffffffu },
		{ 0x80000001u, 2 }, { 1, 0x80000000u },
	};
	static const struct { const char* name; void (*fn)(void); int sign, upper; } kOps[] = {
		{ "DIV", recDIV, 1, 0 }, { "DIVU", recDIVU, 0, 0 },
		{ "DIV1", recDIV1, 1, 1 }, { "DIVU1", recDIVU1, 0, 1 },
	};
	const int rs = 4, rt = 5;
	int fails = 0, cases = 0;
	unsigned op, form, p;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eemuldiv: no executable code buffer\n");
		return 1;
	}

	for (op = 0; op < sizeof(kOps) / sizeof(kOps[0]); op++)
	for (form = 0; form < FORM_COUNT; form++)
	for (p = 0; p < sizeof(kPairs) / sizeof(kPairs[0]); p++)
	{
		const u32 a = kPairs[p][0], b = kPairs[p][1];
		const int up = kOps[op].upper;
		s64 elo, ehi;

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		/* Garbage above bit 31: these ops read only the low word. */
		cpuRegs.GPR.r[rs].UD[0] = 0xA5A5A5A500000000ull | a;
		cpuRegs.GPR.r[rt].UD[0] = 0x5A5A5A5A00000000ull | b;
		g_cpuConstRegs[rs].UD[0] = cpuRegs.GPR.r[rs].UD[0];
		g_cpuConstRegs[rt].UD[0] = cpuRegs.GPR.r[rt].UD[0];
		cpuRegs.HI.UD[0] = SEED_HI0; cpuRegs.LO.UD[0] = SEED_LO0;
		cpuRegs.HI.UD[1] = SEED_HI1; cpuRegs.LO.UD[1] = SEED_LO1;
		cpuRegs.code = ((u32)rs << 21) | ((u32)rt << 16);
		g_cpuHasConstReg = 1;
		if (form == FORM_CONST || form == FORM_CONSTS) g_cpuHasConstReg |= 1u << rs;
		if (form == FORM_CONST || form == FORM_CONSTT) g_cpuHasConstReg |= 1u << rt;
		s_form = (int)form;

		x86Ptr = code;
		kOps[op].fn();
		*x86Ptr++ = 0xC3; /* ret */
		((void (*)(void))code)();

		expect(kOps[op].sign, a, b, &elo, &ehi);
		cases++;
		if (cpuRegs.LO.SD[up] != elo || cpuRegs.HI.SD[up] != ehi ||
		    cpuRegs.HI.UD[!up] != (up ? SEED_HI0 : SEED_HI1) ||
		    cpuRegs.LO.UD[!up] != (up ? SEED_LO0 : SEED_LO1))
		{
			printf("  FAIL %-5s %-6s %08x / %08x: LO=%016llx HI=%016llx, want LO=%016llx HI=%016llx%s\n",
				kOps[op].name, kFormName[form], (unsigned)a, (unsigned)b,
				(unsigned long long)cpuRegs.LO.UD[up], (unsigned long long)cpuRegs.HI.UD[up],
				(unsigned long long)elo, (unsigned long long)ehi,
				(cpuRegs.HI.UD[!up] != (up ? SEED_HI0 : SEED_HI1) ||
				 cpuRegs.LO.UD[!up] != (up ? SEED_LO0 : SEED_LO1)) ? " (other lane clobbered)" : "");
			fails++;
		}
	}

	printf("eemuldiv: %d of %d cases match the interpreter\n", cases - fails, cases);
	return fails ? 1 : 0;
}
