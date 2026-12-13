/*  The x86 EE recompiler's multiply and divide ops, run as emitted code.
 *
 *  Links the real iR5900MultDiv.c with the real register allocator
 *  (iCore.c, iCore-32.c, iR5900Templates.c), emits DIV, DIVU, MULT, MULTU,
 *  MADD, MADDU and their pipeline-1 forms through every entry point (both
 *  operands constant, rs constant, rt constant, neither), runs the code and
 *  checks HI, LO and rd against the interpreter's semantics
 *  (R5900OpcodeImpl.c, MMI.c). MFHI/MFLO/MTHI/MTLO and the parallel
 *  divides PDIVW, PDIVUW and PDIVBW (iR5900Move.c, iMMI.c) run the same way.
 *
 *  Each case first places rs, rt, LO and HI the way a block might have
 *  left them -- in memory, in an x86 register or in an XMM register --
 *  then overwrites their copies in memory with poison, so a read of a
 *  stale memory copy shows up as a wrong result. The placed registers are
 *  dirty and the final flush writes them back, which also proves the
 *  other pipeline's lane comes back untouched.
 *
 *  Every case runs at each ISA level the host can execute (eeisa.h):
 *  without SSE4.1 the pipeline-1 MADD accumulate and the parallel
 *  divides read words without pextrd and write them without pinsrq or
 *  pinsrd.
 *
 *  Constant-folded DIV/DIV1 sign-extended a negative quotient over HI
 *  (PCSX2/pcsx2#15252).
 *
 *  x86-64 only: the emitted code is x86 machine code.
 */

#include "Common.h"
#include "R5900OpcodeTables.h"
#include "x86/iR5900.h"
#include "x86/iR3000A.h"
#include "VU.h"
#include "Config.h"
#include <features/features_cpu.h>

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
#include "../eeisa.h"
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

void recDIV(void); void recDIVU(void); void recDIV1(void); void recDIVU1(void);
void recMULT(void); void recMULTU(void); void recMULT1(void); void recMULTU1(void);
void recMADD(void); void recMADDU(void); void recMADD1(void); void recMADDU1(void);
void recMFHI(void); void recMFLO(void); void recMFHI1(void); void recMFLO1(void);
void recMTHI(void); void recMTLO(void); void recMTHI1(void); void recMTLO1(void);
void recPDIVW(void); void recPDIVUW(void); void recPDIVBW(void);

enum { K_DIV, K_MULT, K_MADD, K_MF, K_MT, K_PDIVW, K_PDIVBW };
static const struct { const char* name; void (*fn)(void); int kind, sign, upper; } kOps[] = {
	{ "DIV",    recDIV,    K_DIV,  1, 0 }, { "DIVU",   recDIVU,   K_DIV,  0, 0 },
	{ "DIV1",   recDIV1,   K_DIV,  1, 1 }, { "DIVU1",  recDIVU1,  K_DIV,  0, 1 },
	{ "MULT",   recMULT,   K_MULT, 1, 0 }, { "MULTU",  recMULTU,  K_MULT, 0, 0 },
	{ "MULT1",  recMULT1,  K_MULT, 1, 1 }, { "MULTU1", recMULTU1, K_MULT, 0, 1 },
	{ "MADD",   recMADD,   K_MADD, 1, 0 }, { "MADDU",  recMADDU,  K_MADD, 0, 0 },
	{ "MADD1",  recMADD1,  K_MADD, 1, 1 }, { "MADDU1", recMADDU1, K_MADD, 0, 1 },
	/* for MF/MT, sign means HI */
	{ "MFHI",   recMFHI,   K_MF,   1, 0 }, { "MFLO",   recMFLO,   K_MF,   0, 0 },
	{ "MFHI1",  recMFHI1,  K_MF,   1, 1 }, { "MFLO1",  recMFLO1,  K_MF,   0, 1 },
	{ "MTHI",   recMTHI,   K_MT,   1, 0 }, { "MTLO",   recMTLO,   K_MT,   0, 0 },
	{ "MTHI1",  recMTHI1,  K_MT,   1, 1 }, { "MTLO1",  recMTLO1,  K_MT,   0, 1 },
	{ "PDIVW",  recPDIVW,  K_PDIVW, 1, 0 }, { "PDIVUW", recPDIVUW, K_PDIVW, 0, 0 },
	{ "PDIVBW", recPDIVBW, K_PDIVBW, 1, 0 },
};

enum { FORM_CONST, FORM_CONSTS, FORM_CONSTT, FORM_REG, FORM_COUNT };
static const char* const kFormName[FORM_COUNT] = { "const", "consts", "constt", "reg" };

/* Where the inputs live before the op, and what is used after it. */
#define P_S_X86   0x001
#define P_S_XMM   0x002
#define P_T_X86   0x004
#define P_T_XMM   0x008
#define P_LO_X86  0x010
#define P_LO_XMM  0x020
#define P_HI_X86  0x040
#define P_HI_XMM  0x080
#define P_USED    0x100 /* rs, rt, rd, LO and HI live after the op */
#define P_XMMHINT 0x200 /* ... in XMM ops */
#define P_RD_RS   0x400 /* rd == rs, rs dead after: the template renames */
#define P_RD_ZERO 0x800
static const unsigned kPlace[] = {
	0,
	P_S_X86 | P_T_X86 | P_LO_X86 | P_HI_X86 | P_USED,
	P_S_XMM | P_T_XMM | P_LO_XMM | P_HI_XMM | P_USED | P_XMMHINT,
	P_S_X86 | P_T_XMM | P_LO_X86 | P_HI_XMM | P_USED,
	P_S_XMM | P_T_X86 | P_LO_XMM | P_HI_X86,
	P_S_X86 | P_RD_RS | P_LO_X86 | P_HI_X86 | P_USED,
	P_RD_ZERO | P_LO_XMM | P_HI_XMM | P_USED | P_XMMHINT,
	P_USED | P_XMMHINT,
};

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

static void divide(int sign, u32 a, u32 b, s32* q, s32* r)
{
	if (sign)
	{
		const s32 sa = (s32)a, sb = (s32)b;
		if (a == 0x80000000u && b == 0xffffffffu) { *q = (s32)0x80000000; *r = 0; }
		else if (sb != 0) { *q = sa / sb; *r = sa % sb; }
		else { *q = (sa < 0) ? 1 : -1; *r = sa; }
	}
	else
	{
		if (b != 0) { *q = (s32)(a / b); *r = (s32)(a % b); }
		else { *q = -1; *r = (s32)a; }
	}
}

/* The interpreter's result: HI, LO and rd as they stand after the op. */
static void model(int op, const GPR_reg* s, const GPR_reg* t, int rd, GPR_reg* hi, GPR_reg* lo, u64* rdv)
{
	const int sign = kOps[op].sign, up = kOps[op].upper;
	const u32 a = s->UL[0], b = t->UL[0];
	s32 q, r;
	int n;
	switch (kOps[op].kind)
	{
		case K_DIV:
			divide(sign, a, b, &q, &r);
			lo->SD[up] = q; hi->SD[up] = r;
			break;
		case K_MULT:
		case K_MADD:
		{
			u64 m = sign ? (u64)((s64)(s32)a * (s64)(s32)b) : (u64)a * (u64)b;
			if (kOps[op].kind == K_MADD)
				m += (u64)lo->UL[up * 2] | ((u64)hi->UL[up * 2] << 32);
			lo->SD[up] = (s32)(u32)m;
			hi->SD[up] = (s32)(u32)(m >> 32);
			if (rd) *rdv = (u64)lo->SD[up];
			break;
		}
		case K_MF:
			if (rd) *rdv = sign ? hi->UD[up] : lo->UD[up];
			break;
		case K_MT:
			if (sign) hi->UD[up] = s->UD[0]; else lo->UD[up] = s->UD[0];
			break;
		case K_PDIVW:
			for (n = 0; n < 2; n++)
			{
				divide(sign, s->UL[n * 2], t->UL[n * 2], &q, &r);
				lo->SD[n] = q; hi->SD[n] = r;
			}
			break;
		case K_PDIVBW:
			for (n = 0; n < 4; n++)
			{
				const u16 d = t->US[0];
				if (s->UL[n] == 0x80000000u && d == 0xffff) { q = (s32)0x80000000; r = 0; }
				else if (d != 0) { q = s->SL[n] / (s16)d; r = s->SL[n] % (s16)d; }
				else { q = (s->SL[n] < 0) ? 1 : -1; r = s->SL[n]; }
				lo->SL[n] = q; hi->SL[n] = r;
			}
			break;
	}
}

int main(void)
{
	static const u32 kPairs[][2] = {
		{ 10, (u32)-3 }, { (u32)-10, 4 }, { 10, 3 }, { (u32)-10, (u32)-3 },
		{ 0x80000000u, 0xffffffffu }, { 0x80000000u, 1 }, { 0x7fffffffu, 0xffffffffu },
		{ 5, 0 }, { (u32)-5, 0 }, { 0, 7 }, { (u32)-7, 7 }, { 0xfffffffeu, 0xffffffffu },
		{ 0x80000001u, 2 }, { 1, 0x80000000u }, { 0x7fffffffu, 0x7fffffffu },
		{ 0x80000000u, 0x80000000u }, { 0xffffffffu, 2 }, { 12345, (u32)-678 }, { 1, 1 },
	};
	/* HI:LO seeds per lane; the second set carries out of LO and HI. */
	static const u64 kSeed[2][4] = {
		{ 0x0123456789ABCDEFull, 0x123456789ABCDEF0ull, 0x23456789ABCDEF01ull, 0x456789ABCDEF0123ull },
		{ 0x111111117FFFFFFFull, 0x22222222FFFFFFFFull, 0x33333333FFFFFFFFull, 0x44444444FFFFFFFEull },
	}; /* hi0, lo0, hi1, lo1 */
#define NPAIRS (sizeof(kPairs) / sizeof(kPairs[0]))
	int fails = 0, cases = 0;
	unsigned op, form, pl, p, sd;
	int isa;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eemuldiv: no executable code buffer\n");
		return 1;
	}

	for (isa = 0; isa < EEISA_COUNT; isa++)
	for (op = 0; op < sizeof(kOps) / sizeof(kOps[0]); op++)
	for (form = 0; form < FORM_COUNT; form++)
	for (pl = 0; pl < sizeof(kPlace) / sizeof(kPlace[0]); pl++)
	for (p = 0; p < sizeof(kPairs) / sizeof(kPairs[0]); p++)
	for (sd = 0; sd < 2; sd++)
	{
		if (!eeisa_select(isa))
			continue;
		const unsigned f = kPlace[pl];
		const u32 a = kPairs[p][0], b = kPairs[p][1];
				const int rs = 4, rt = 5;
		const int rd = (f & P_RD_ZERO) ? 0 : (f & P_RD_RS) ? rs : 6;
		const int sconst = (form == FORM_CONST || form == FORM_CONSTS);
		const int tconst = (form == FORM_CONST || form == FORM_CONSTT);
		const u8 used = (u8)(EEINST_USED | ((f & P_XMMHINT) ? EEINST_XMM : 0));
		const u64* seed = kSeed[sd];
		GPR_reg op_rs, op_rt, ehi, elo;
		u64 erd;
		int bad;

		/* MF has no operands: one form is enough. */
		if (kOps[op].kind == K_MF && form != FORM_REG)
			continue;

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		/* Garbage above bit 31: these ops read only the low word. */
		cpuRegs.GPR.r[rs].UD[0] = 0xA5A5A5A500000000ull | a;
		cpuRegs.GPR.r[rt].UD[0] = 0x5A5A5A5A00000000ull | b;
		/* Words 1-3 get the neighbouring pairs, so the parallel divides
		 * see different operands per lane. */
		cpuRegs.GPR.r[rs].UL[1] = kPairs[(p + 3) % NPAIRS][0];
		cpuRegs.GPR.r[rs].UL[2] = kPairs[(p + 1) % NPAIRS][0];
		cpuRegs.GPR.r[rs].UL[3] = kPairs[(p + 2) % NPAIRS][0];
		cpuRegs.GPR.r[rt].UL[1] = kPairs[(p + 3) % NPAIRS][1];
		cpuRegs.GPR.r[rt].UL[2] = kPairs[(p + 1) % NPAIRS][1];
		cpuRegs.GPR.r[rt].UL[3] = kPairs[(p + 2) % NPAIRS][1];
		cpuRegs.GPR.r[6].UD[0] = 0x6666666666666666ull;
		op_rs = cpuRegs.GPR.r[rs];
		op_rt = cpuRegs.GPR.r[rt];
		g_cpuConstRegs[rs].UD[0] = cpuRegs.GPR.r[rs].UD[0];
		g_cpuConstRegs[rt].UD[0] = cpuRegs.GPR.r[rt].UD[0];
		cpuRegs.HI.UD[0] = seed[0]; cpuRegs.LO.UD[0] = seed[1];
		cpuRegs.HI.UD[1] = seed[2]; cpuRegs.LO.UD[1] = seed[3];
		cpuRegs.code = ((u32)rs << 21) | ((u32)rt << 16) | ((u32)rd << 11);
		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		if (sconst) g_cpuHasConstReg |= 1u << rs;
		if (tconst) g_cpuHasConstReg |= 1u << rt;
		g_cpuFlushedConstReg = g_cpuHasConstReg;
		if (f & P_USED)
		{
			s_inst[0].regs[XMMGPR_LO] = s_inst[0].regs[XMMGPR_HI] = used;
			if (rd) s_inst[0].regs[rd] = used;
			if (!(f & P_RD_RS)) s_inst[0].regs[rs] = used;
			s_inst[0].regs[rt] = used;
		}

		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (!sconst) place(rs, f & P_S_X86, f & P_S_XMM, 2);
		if (!tconst) place(rt, f & P_T_X86, f & P_T_XMM, 2);
		place(XMMGPR_LO, f & P_LO_X86, f & P_LO_XMM, 2);
		place(XMMGPR_HI, f & P_HI_X86, f & P_HI_XMM, 2);

		kOps[op].fn();

		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();

		ehi.UD[0] = seed[0]; elo.UD[0] = seed[1];
		ehi.UD[1] = seed[2]; elo.UD[1] = seed[3];
		erd = rd ? 0x6666666666666666ull : 0;
		if (rd == rs) erd = op_rs.UD[0];
		model((int)op, &op_rs, &op_rt, rd, &ehi, &elo, &erd);
		cases++;
		bad = cpuRegs.LO.UD[0] != elo.UD[0] || cpuRegs.LO.UD[1] != elo.UD[1] ||
		      cpuRegs.HI.UD[0] != ehi.UD[0] || cpuRegs.HI.UD[1] != ehi.UD[1] ||
		      (rd && cpuRegs.GPR.r[rd].UD[0] != erd);
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL %-6s %s %-6s place %u seed %u %08x, %08x:\n"
				       "       got  HI=%016llx:%016llx LO=%016llx:%016llx rd=%016llx\n"
				       "       want HI=%016llx:%016llx LO=%016llx:%016llx rd=%016llx\n",
					kOps[op].name, kEeIsaName[isa], kFormName[form], pl, sd, (unsigned)a, (unsigned)b,
					(unsigned long long)cpuRegs.HI.UD[1], (unsigned long long)cpuRegs.HI.UD[0],
					(unsigned long long)cpuRegs.LO.UD[1], (unsigned long long)cpuRegs.LO.UD[0],
					(unsigned long long)cpuRegs.GPR.r[rd].UD[0],
					(unsigned long long)ehi.UD[1], (unsigned long long)ehi.UD[0],
					(unsigned long long)elo.UD[1], (unsigned long long)elo.UD[0],
					(unsigned long long)erd);
			fails++;
		}
	}

	printf("eemuldiv: %d of %d cases match the interpreter\n", cases - fails, cases);
	return fails ? 1 : 0;
}
