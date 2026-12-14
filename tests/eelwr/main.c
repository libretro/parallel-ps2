/*  The x86 EE recompiler's LWL and LWR, run as emitted code.
 *
 *  Links the real iR5900LoadStore.c with the real register allocator
 *  (iCore.c, iCore-32.c, iR5900Templates.c); the memory read is a stub
 *  that loads one test word, as vtlb's would return it in eax. Each op
 *  runs at every byte offset, with rt in memory or held in an x86
 *  register (its memory copy poisoned), and rt and the other registers
 *  are checked against the interpreter's semantics (intLWL/intLWR in
 *  R5900OpcodeImpl.c).
 *
 *  LWR at an unaligned address masked and merged rt with 32-bit
 *  operations, which on x86-64 clear the upper half of the register:
 *  the upper 32 bits of rt, which LWR keeps, were lost
 *  (PCSX2/pcsx2 29ea20f).
 *
 *  x86-64 only: the emitted code is x86 machine code.
 */

#include "Common.h"
#include "R5900OpcodeTables.h"
#include "x86/iR5900.h"
#include "x86/iR3000A.h"
#include "VU.h"
#include "Config.h"
#include "vtlb.h"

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
u32 pc;
static EEINST s_inst[2];
retro_log_printf_t log_cb;

void mVUFreeCOP2GPR(int hostreg) { (void)hostreg; }
void mVUFreeCOP2XMMreg(int hostreg) { (void)hostreg; }
int mVUIsReservedCOP2(int hostreg) { (void)hostreg; return 0; }
void iFlushCall(int flags) { (void)flags; _flushX86regs(); _flushXMMregs(); }
bool vtlb_IsFaultingPC(u32 guest_pc) { (void)guest_pc; return false; }

/* The word the load reads, whatever the address. */
static u32 s_word;
int vtlb_DynGenReadNonQuad(u32 bits, int sign, int xmm, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	(void)bits; (void)sign; (void)xmm; (void)addr_reg; (void)dest_reg_alloc;
	xe_mov32_rm(XE_AX, &s_word);
	return XE_AX;
}
static void unreached(const char* who) { fprintf(stderr, "eelwr: %s reached\n", who); abort(); }
int vtlb_DynGenReadNonQuad_Const(u32 bits, int sign, int xmm, u32 addr_const, vtlb_ReadRegAllocCallback d) { (void)bits; (void)sign; (void)xmm; (void)addr_const; (void)d; unreached("ReadNonQuad_Const"); return 0; }
int vtlb_DynGenReadQuad(u32 bits, int addr_reg, vtlb_ReadRegAllocCallback d) { (void)bits; (void)addr_reg; (void)d; unreached("ReadQuad"); return 0; }
int vtlb_DynGenReadQuad_Const(u32 bits, u32 addr_const, vtlb_ReadRegAllocCallback d) { (void)bits; (void)addr_const; (void)d; unreached("ReadQuad_Const"); return 0; }
void vtlb_DynGenWrite(u32 sz, int xmm, int addr_reg, int value_reg) { (void)sz; (void)xmm; (void)addr_reg; (void)value_reg; unreached("Write"); }
void vtlb_DynGenWrite_Const(u32 bits, int xmm, u32 addr_const, int value_reg) { (void)bits; (void)xmm; (void)addr_const; (void)value_reg; unreached("Write_Const"); }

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

void _eeMoveGPRtoR32(int to, int fromgpr, int allow_preload)
{
	if (fromgpr == 0)
		xe_xor32_rr(to, to);
	else if (GPR_IS_CONST1(fromgpr))
		xe_mov32_ri(to, g_cpuConstRegs[fromgpr].UL[0]);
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
			xe_mov32_rr(to, x86reg);
		else if (xmmreg >= 0)
			xe_movd_rx(to, xmmreg);
		else
			xe_mov32_rm(to, &cpuRegs.GPR.r[fromgpr].UL[0]);
	}
}

#define POISON 0xDEADBEEFCAFEF00Dull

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

static void emit_bytes(const u8* b, size_t n)
{
	memcpy(x86Ptr, b, n);
	x86Ptr += n;
}

/* push/pop every callee-saved GPR (the recompiler uses them freely). */
static void emit_prologue(void)
{
	static const u8 push[] = { 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57 };
	emit_bytes(push, sizeof(push));
}

static void emit_epilogue(void)
{
	static const u8 pop[] = { 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5f, 0x5e, 0x5d, 0x5b, 0xc3 };
	emit_bytes(pop, sizeof(pop));
}

#include "../eeisa.h"

void recLWL(void);
void recLWR(void);

/* intLWL / intLWR, on a word already read */
static u64 want_lwl(u64 rt, u32 mem, u32 shift)
{
	static const u32 mask[4] = { 0xffffff, 0x0000ffff, 0x000000ff, 0x00000000 };
	static const u8 sh[4] = { 24, 16, 8, 0 };
	return (u64)(s64)(s32)(((u32)rt & mask[shift]) | (mem << sh[shift]));
}

static u64 want_lwr(u64 rt, u32 mem, u32 shift)
{
	static const u32 mask[4] = { 0x000000, 0xff000000, 0xffff0000, 0xffffff00 };
	static const u8 sh[4] = { 0, 8, 16, 24 };
	const u32 lo = ((u32)rt & mask[shift]) | (mem >> sh[shift]);
	if (shift == 0)
		return (u64)(s64)(s32)lo;
	return (rt & 0xFFFFFFFF00000000ull) | lo;
}

int main(void)
{
	static const u32 kMem[] = { 0x89ABCDEF, 0x12345678 };
	static const u64 kRt[] = { 0x0123456789ABCDEFull, 0xFEDCBA9876543210ull };
	static const struct { const char* name; void (*fn)(void); int is_lwr; } kOps[] = {
		{ "LWL", recLWL, 0 }, { "LWR", recLWR, 1 },
	};
	const int rs = 4, rt = 5;
	int fails = 0, cases = 0;
	unsigned op, sh, m, v, held;
	u8* code = code_buffer();

	if (!code)
	{
		fprintf(stderr, "eelwr: no executable code buffer\n");
		return 1;
	}

	for (op = 0; op < 2; op++)
	for (sh = 0; sh < 4; sh++)
	for (m = 0; m < 2; m++)
	for (v = 0; v < 2; v++)
	for (held = 0; held < 2; held++)
	{
		const u64 rt0 = kRt[v];
		const u64 want = kOps[op].is_lwr ? want_lwr(rt0, kMem[m], sh) : want_lwl(rt0, kMem[m], sh);
		const u8 used = (u8)EEINST_USED;

		memset(&cpuRegs, 0, sizeof(cpuRegs));
		memset(g_cpuConstRegs, 0, sizeof(g_cpuConstRegs));
		memset(s_inst, 0, sizeof(s_inst));
		s_word = kMem[m];
		cpuRegs.GPR.r[rs].UD[0] = 0x00100000;
		cpuRegs.GPR.r[rt].UD[0] = rt0;
		cpuRegs.GPR.r[rt].UD[1] = 0x5555555555555555ull;
		cpuRegs.code = ((kOps[op].is_lwr ? 0x26u : 0x22u) << 26) | ((u32)rs << 21) | ((u32)rt << 16) | sh;
		g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
		s_inst[0].regs[rs] = s_inst[0].regs[rt] = used;

		g_pCurInstInfo = &s_inst[0];
		_initX86regs();
		_initXMMregs();
		x86Ptr = code;
		emit_prologue();
		if (held)
		{
			/* rt in a register; its memory copy is stale */
			_allocX86reg(X86TYPE_GPR, rt, MODE_READ | MODE_WRITE);
			xe_mov64_mi(&cpuRegs.GPR.r[rt].UD[0], XE_AX, POISON);
		}

		kOps[op].fn();

		_flushConstRegs();
		_flushX86regs();
		_flushXMMregs();
		emit_epilogue();
		((void (*)(void))code)();

		cases++;
		if (cpuRegs.GPR.r[rt].UD[0] != want || cpuRegs.GPR.r[rt].UD[1] != 0x5555555555555555ull
			|| cpuRegs.GPR.r[rs].UD[0] != 0x00100000 || cpuRegs.GPR.r[0].UD[0])
		{
			if (fails < 20)
				printf("  FAIL %s offset %u mem %08x rt %016llx %s: rt=%016llx, want %016llx\n",
					kOps[op].name, sh, kMem[m], (unsigned long long)rt0, held ? "held" : "in memory",
					(unsigned long long)cpuRegs.GPR.r[rt].UD[0], (unsigned long long)want);
			fails++;
		}
	}

	printf("eelwr: %d of %d cases match the interpreter\n", cases - fails, cases);
	return fails ? 1 : 0;
}
