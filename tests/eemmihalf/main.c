/*  The x86 EE recompiler's MMI halfword multiplies, run as emitted code.
 *
 *  Links the real iMMI.c with the real register allocator (iCore.c,
 *  iCore-32.c, iR5900Templates.c), emits PMULTH, PMADDH, PMSUBH, PHMADH
 *  and PHMSBH with rs or rt $zero, rs == rt, and rd $zero, separate or
 *  aliasing rs or rt, runs the code and checks rd, LO and HI against the
 *  interpreter's semantics (MMI.c), including PHMSBH's undocumented NOT
 *  of the upper product in the odd words.
 *
 *  rs, rt, LO and HI are placed in memory or in XMM registers first, and
 *  a placed register's memory copy is poisoned, so a read of a stale copy
 *  shows up as a wrong result. Each case runs with SSE4.1 reported
 *  present and absent.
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

void recPMULTH(void); void recPMADDH(void); void recPMSUBH(void);
void recPHMADH(void); void recPHMSBH(void);

enum { K_MULT, K_MADD, K_MSUB, K_HMAD, K_HMSB };
static const struct { const char* name; void (*fn)(void); int kind; } kOps[] = {
	{ "PMULTH", recPMULTH, K_MULT }, { "PMADDH", recPMADDH, K_MADD },
	{ "PMSUBH", recPMSUBH, K_MSUB }, { "PHMADH", recPHMADH, K_HMAD },
	{ "PHMSBH", recPHMSBH, K_HMSB },
};

static const int kRegs[][2] = { { 4, 5 }, { 0, 5 }, { 4, 0 }, { 0, 0 }, { 4, 4 } };
enum { RD_SEP, RD_ZERO, RD_RS, RD_RT, RD_COUNT };

#define P_XMM  1
#define P_USED 2

/* Expected LO, HI and rd, as MMI.c computes them. */
static void expect(int kind, const u32* s, const u32* t, const u32* lo_in, const u32* hi_in,
	u32* lo, u32* hi, u32* rd)
{
	s32 p[8];
	int i;
	for (i = 0; i < 8; i++)
	{
		const s16 a = (s16)(s[i >> 1] >> ((i & 1) * 16));
		const s16 b = (s16)(t[i >> 1] >> ((i & 1) * 16));
		p[i] = (s32)a * (s32)b;
	}
	if (kind == K_HMAD || kind == K_HMSB)
	{
		for (i = 0; i < 2; i++)
		{
			const int n = i * 4;
			const u32 r0 = kind == K_HMAD ? (u32)p[n + 1] + (u32)p[n] : (u32)p[n + 1] - (u32)p[n];
			const u32 r1 = kind == K_HMAD ? (u32)p[n + 3] + (u32)p[n + 2] : (u32)p[n + 3] - (u32)p[n + 2];
			lo[i * 2]     = r0;
			lo[i * 2 + 1] = kind == K_HMAD ? (u32)p[n + 1] : ~(u32)p[n + 1];
			hi[i * 2]     = r1;
			hi[i * 2 + 1] = kind == K_HMAD ? (u32)p[n + 3] : ~(u32)p[n + 3];
		}
	}
	else
	{
		static const int lo_half[4] = { 0, 1, 4, 5 }, hi_half[4] = { 2, 3, 6, 7 };
		for (i = 0; i < 4; i++)
		{
			u32 l = (u32)p[lo_half[i]], h = (u32)p[hi_half[i]];
			if (kind == K_MADD) { l = lo_in[i] + l; h = hi_in[i] + h; }
			else if (kind == K_MSUB) { l = lo_in[i] - l; h = hi_in[i] - h; }
			lo[i] = l; hi[i] = h;
		}
	}
	rd[0] = lo[0]; rd[1] = hi[0]; rd[2] = lo[2]; rd[3] = hi[2];
}

int main(void)
{
	static const u32 kWords[][8] = { /* rs[0..3], rt[0..3] */
		{ 0x7fff8000, 0x00010002, 0xffff7fff, 0x12345678, 0x80007fff, 0xfffe0003, 0x8000ffff, 0x9abcdef0 },
		{ 0x80008000, 0x7fff7fff, 0x0000ffff, 0xfedcba98, 0x80008000, 0x80007fff, 0x7fff0001, 0x01234567 },
		{ 0x00050002, 0xfffbfffe, 0x00030004, 0x7fff8001, 0x00020007, 0x0003fff9, 0xffff0005, 0x80017fff },
	};
	static const u32 kSeed[2][8] = { /* lo[0..3], hi[0..3] */
		{ 0x89ABCDEF, 0x01234567, 0x9ABCDEF0, 0x12345678, 0xABCDEF01, 0x23456789, 0xCDEF0123, 0x456789AB },
		{ 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x00000000, 0x80000001, 0x7FFFFFFE, 0x00000001, 0xFFFFFFFE },
	};
	int fails = 0, cases = 0;
	unsigned op, rg, rdk, pl, w, sd, sse;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eemmihalf: no executable code buffer\n");
		return 1;
	}

	for (sse = 0; sse < 2; sse++)
	for (op = 0; op < sizeof(kOps) / sizeof(kOps[0]); op++)
	for (rg = 0; rg < sizeof(kRegs) / sizeof(kRegs[0]); rg++)
	for (rdk = 0; rdk < RD_COUNT; rdk++)
	for (pl = 0; pl < 4; pl++)
	for (w = 0; w < sizeof(kWords) / sizeof(kWords[0]); w++)
	for (sd = 0; sd < 2; sd++)
	{
		const int rs = kRegs[rg][0], rt = kRegs[rg][1];
		const int rd = rdk == RD_SEP ? 6 : rdk == RD_ZERO ? 0 : rdk == RD_RS ? rs : rt;
		const u8 used = (u8)(EEINST_USED | EEINST_XMM);
		static const u32 zero[4] = { 0, 0, 0, 0 };
		const u32* sw = rs ? kWords[w] : zero;
		const u32* tw = rt ? (rs == rt ? kWords[w] : kWords[w] + 4) : zero;
		u32 elo[4], ehi[4], erd[4];
		int bad;

		if ((rdk == RD_RS || rdk == RD_RT) && rd == 0)
			continue;

		expect(kOps[op].kind, sw, tw, kSeed[sd], kSeed[sd] + 4, elo, ehi, erd);

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		if (rs) memcpy(cpuRegs.GPR.r[rs].UL, sw, 16);
		if (rt) memcpy(cpuRegs.GPR.r[rt].UL, tw, 16);
		if (rd && rd != rs && rd != rt)
			cpuRegs.GPR.r[rd].UD[0] = cpuRegs.GPR.r[rd].UD[1] = 0x6666666666666666ull;
		memcpy(cpuRegs.LO.UL, kSeed[sd], 16);
		memcpy(cpuRegs.HI.UL, kSeed[sd] + 4, 16);
		cpuRegs.code = ((u32)rs << 21) | ((u32)rt << 16) | ((u32)rd << 11);
		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		if (pl & P_USED)
		{
			s_inst[0].regs[XMMGPR_LO] = s_inst[0].regs[XMMGPR_HI] = used;
			if (rd) s_inst[0].regs[rd] = used;
			if (rs) s_inst[0].regs[rs] = used;
			if (rt) s_inst[0].regs[rt] = used;
		}
		s_features = sse ? RETRO_SIMD_SSE4 : 0;

		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (pl & P_XMM)
		{
			if (rs) place(rs, 0, 1, 2);
			if (rt && rt != rs) place(rt, 0, 1, 2);
			place(XMMGPR_LO, 0, 1, 2);
			place(XMMGPR_HI, 0, 1, 2);
		}

		kOps[op].fn();

		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();

		cases++;
		bad = memcmp(cpuRegs.LO.UL, elo, 16) || memcmp(cpuRegs.HI.UL, ehi, 16) ||
		      (rd && memcmp(cpuRegs.GPR.r[rd].UL, erd, 16)) ||
		      cpuRegs.GPR.r[0].UD[0] || cpuRegs.GPR.r[0].UD[1];
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL %-6s %s rs=%d rt=%d rd=%d place %u words %u seed %u: "
					"LO=%08x %08x %08x %08x HI=%08x %08x %08x %08x rd=%08x %08x %08x %08x, "
					"want LO=%08x %08x %08x %08x HI=%08x %08x %08x %08x rd=%08x %08x %08x %08x\n",
					kOps[op].name, sse ? "sse4.1" : "sse2", rs, rt, rd, pl, w, sd,
					cpuRegs.LO.UL[0], cpuRegs.LO.UL[1], cpuRegs.LO.UL[2], cpuRegs.LO.UL[3],
					cpuRegs.HI.UL[0], cpuRegs.HI.UL[1], cpuRegs.HI.UL[2], cpuRegs.HI.UL[3],
					cpuRegs.GPR.r[rd].UL[0], cpuRegs.GPR.r[rd].UL[1], cpuRegs.GPR.r[rd].UL[2], cpuRegs.GPR.r[rd].UL[3],
					elo[0], elo[1], elo[2], elo[3], ehi[0], ehi[1], ehi[2], ehi[3],
					erd[0], erd[1], erd[2], erd[3]);
			fails++;
		}
	}

	printf("eemmihalf: %d of %d cases match the interpreter\n", cases - fails, cases);
	return fails ? 1 : 0;
}
