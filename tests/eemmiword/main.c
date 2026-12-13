/*  The x86 EE recompiler's MMI word multiplies, run as emitted code.
 *
 *  Links the real iMMI.c with the real register allocator (iCore.c,
 *  iCore-32.c, iR5900Templates.c), emits PMULTW, PMULTUW, PMADDW, PMADDUW
 *  and PMSUBW with rs, rt or both $zero, rs == rt, and rd $zero, separate
 *  or aliasing rs or rt, runs the code and checks rd, LO and HI against
 *  the interpreter's semantics (MMI.c).
 *
 *  rs, rt, LO and HI are placed in memory or in XMM registers first, and
 *  a placed register's memory copy is poisoned, so a read of a stale copy
 *  -- or of a register the allocator never loaded -- shows up as a wrong
 *  result. Each case runs with SSE4.1 reported present and absent.
 *
 *  recPMADDUW multiplied unallocated XMM registers when rs or rt was $zero
 *  (PCSX2/pcsx2#15253).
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

void recPMULTW(void); void recPMULTUW(void); void recPMADDW(void);
void recPMADDUW(void); void recPMSUBW(void);

enum { K_MULT, K_MADD, K_MSUB };
static const struct { const char* name; void (*fn)(void); int kind, sign; } kOps[] = {
	{ "PMULTW",  recPMULTW,  K_MULT, 1 }, { "PMULTUW", recPMULTUW, K_MULT, 0 },
	{ "PMADDW",  recPMADDW,  K_MADD, 1 }, { "PMADDUW", recPMADDUW, K_MADD, 0 },
	{ "PMSUBW",  recPMSUBW,  K_MSUB, 1 },
};

/* rs, rt: 4 and 5, either $zero, or the same register. */
static const int kRegs[][2] = { { 4, 5 }, { 0, 5 }, { 4, 0 }, { 0, 0 }, { 4, 4 } };
enum { RD_SEP, RD_ZERO, RD_RS, RD_RT, RD_COUNT };

#define P_XMM  1 /* rs, rt, LO and HI start in XMM registers */
#define P_USED 2 /* and are live after the op */

static u32 lane_word(int gpr, const u32* w, int lane)
{
	return gpr ? w[lane * 2] : 0;
}

int main(void)
{
	static const u32 kWords[][4] = { /* rs[0], rs[2], rt[0], rt[2] */
		{ 0x00000005, 0xfffffffb, 0x00000002, 0x7fffffff },
		{ 0x80000000, 0xffffffff, 0x80000000, 0x00000003 },
		{ 0x12345678, 0x9abcdef0, 0xfedcba98, 0x00000001 },
		{ 0xffffffff, 0x7fffffff, 0xffffffff, 0x80000001 },
	};
	static const u64 kSeed[2][4] = { /* hi0, lo0, hi1, lo1 */
		{ 0x0123456789ABCDEFull, 0x123456789ABCDEF0ull, 0x23456789ABCDEF01ull, 0x456789ABCDEF0123ull },
		{ 0x111111117FFFFFFFull, 0x22222222FFFFFFFFull, 0x33333333FFFFFFFFull, 0x44444444FFFFFFFEull },
	};
	int fails = 0, cases = 0;
	unsigned op, rg, rdk, pl, w, sd, sse;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eemmiword: no executable code buffer\n");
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
		const u64* seed = kSeed[sd];
		u32 sw[4], tw[4];
		u64 elo[2], ehi[2], erd[2];
		int lane, bad = 0;

		/* rd aliasing a $zero operand is the rd $zero case already. */
		if ((rdk == RD_RS || rdk == RD_RT) && rd == 0)
			continue;

		/* Odd words are garbage: these ops read words 0 and 2 only. */
		sw[0] = kWords[w][0]; sw[1] = 0xA5A5A5A5; sw[2] = kWords[w][1]; sw[3] = 0x5A5A5A5A;
		if (rs == rt) memcpy(tw, sw, sizeof(tw));
		else { tw[0] = kWords[w][2]; tw[1] = 0x3C3C3C3C; tw[2] = kWords[w][3]; tw[3] = 0xC3C3C3C3; }

		for (lane = 0; lane < 2; lane++)
		{
			const u32 a = lane_word(rs, sw, lane), b = lane_word(rt, tw, lane);
			const u64 acc = (u64)(u32)seed[lane * 2 + 1] | ((u64)(u32)seed[lane * 2] << 32);
			const u64 prod = kOps[op].sign ? (u64)((s64)(s32)a * (s64)(s32)b) : (u64)a * (u64)b;
			const u64 r = kOps[op].kind == K_MULT ? prod : kOps[op].kind == K_MADD ? acc + prod : acc - prod;
			elo[lane] = (u64)(s64)(s32)(u32)r;
			ehi[lane] = (u64)(s64)(s32)(u32)(r >> 32);
			erd[lane] = r;
		}

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		if (rs) memcpy(cpuRegs.GPR.r[rs].UL, sw, sizeof(sw));
		if (rt) memcpy(cpuRegs.GPR.r[rt].UL, tw, sizeof(tw));
		if (rd && rd != rs && rd != rt)
			cpuRegs.GPR.r[rd].UD[0] = cpuRegs.GPR.r[rd].UD[1] = 0x6666666666666666ull;
		cpuRegs.HI.UD[0] = seed[0]; cpuRegs.LO.UD[0] = seed[1];
		cpuRegs.HI.UD[1] = seed[2]; cpuRegs.LO.UD[1] = seed[3];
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
		for (lane = 0; lane < 2; lane++)
		{
			if (cpuRegs.LO.UD[lane] != elo[lane] || cpuRegs.HI.UD[lane] != ehi[lane])
				bad = 1;
			if (rd && cpuRegs.GPR.r[rd].UD[lane] != erd[lane])
				bad = 1;
		}
		if (cpuRegs.GPR.r[0].UD[0] || cpuRegs.GPR.r[0].UD[1])
			bad = 1;
		if (bad)
		{
			if (fails < 40)
				printf("  FAIL %-7s %s rs=%d rt=%d rd=%d place %u words %u seed %u: "
					"LO=%016llx,%016llx HI=%016llx,%016llx rd=%016llx,%016llx, "
					"want LO=%016llx,%016llx HI=%016llx,%016llx rd=%016llx,%016llx\n",
					kOps[op].name, sse ? "sse4.1" : "sse2", rs, rt, rd, pl, w, sd,
					(unsigned long long)cpuRegs.LO.UD[0], (unsigned long long)cpuRegs.LO.UD[1],
					(unsigned long long)cpuRegs.HI.UD[0], (unsigned long long)cpuRegs.HI.UD[1],
					(unsigned long long)cpuRegs.GPR.r[rd].UD[0], (unsigned long long)cpuRegs.GPR.r[rd].UD[1],
					(unsigned long long)elo[0], (unsigned long long)elo[1],
					(unsigned long long)ehi[0], (unsigned long long)ehi[1],
					(unsigned long long)erd[0], (unsigned long long)erd[1]);
			fails++;
		}
	}

	printf("eemmiword: %d of %d cases match the interpreter\n", cases - fails, cases);
	return fails ? 1 : 0;
}
