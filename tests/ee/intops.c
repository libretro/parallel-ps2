/*  The EE interpreter's trapping subtracts and LD, run through the real
 *  R5900OpcodeImpl.c (PCSX2/pcsx2#15256).
 *
 *  SUB and DSUB negated rt and added, so 0 - INT_MIN came out as an add
 *  of INT_MIN with no overflow and no trap. LD into $zero stored the
 *  loaded doubleword over r0.
 *
 *  Its dependencies are stubbed; the memory reads come from a counter so
 *  the test can see the read happen.
 */
#include <stdio.h>
#include <string.h>

#include "Common.h"
#include "R5900.h"
#include "R5900OpcodeTables.h"
#include "GSVideoMode.h"
#include "CDVD/CDVD.h"
#include "ps2/BiosTools.h"
#include "SaveState.h"
#include "Dmac.h"
#include "vtlb.h"

PCSX2_ALIGN(16) cpuRegisters cpuRegs;
EEVM_MemoryAllocMess* eeMem;
u32 ps2_exposed_ram;
bool g_SkipBiosHack, AllowParams1, AllowParams2, NoOSD;
BiosDebugInformation CurrentBiosInformation;
void (*Int_COP2PrintTable[32])(void);
const OPCODE tbl_Standard[64];

static int exceptions;
static u32 last_exception;
static int reads;

static void cancel(void) { }
static R5900cpu cpu_stub;
R5900cpu* Cpu = &cpu_stub;

void cpuException(u32 code, u32 bd) { (void)bd; exceptions++; last_exception = code; }
void SaveState_FreezeMem(SaveStateBase* s, void* data, int size) { (void)s; (void)data; (void)size; }
bool SaveState_FreezeTag(SaveStateBase* s, const char* src) { (void)s; (void)src; return true; }
void cdvdReadLanguageParams(u8* config) { (void)config; }
tDMA_TAG* dmaGetAddr(u32 addr, bool write) { (void)addr; (void)write; return NULL; }
void gsSetVideoMode(GS_VideoMode mode) { (void)mode; }
void* vtlb_GetPhyPtr(u32 paddr) { (void)paddr; return NULL; }
void mmap_NoteHostWrite(const void* host, size_t size) { (void)host; (void)size; }
mem8_t vtlb_memRead8(u32 mem) { (void)mem; reads++; return 0; }
mem16_t vtlb_memRead16(u32 mem) { (void)mem; reads++; return 0; }
mem32_t vtlb_memRead32(u32 mem) { (void)mem; reads++; return 0; }
mem64_t vtlb_memRead64(u32 mem) { (void)mem; reads++; return 0x0123456789abcdefull; }
RETURNS_R128 vtlb_memRead128(u32 mem) { (void)mem; reads++; return r128_zero(); }
void vtlb_memWrite8(u32 mem, mem8_t v) { (void)mem; (void)v; }
void vtlb_memWrite16(u32 mem, mem16_t v) { (void)mem; (void)v; }
void vtlb_memWrite32(u32 mem, mem32_t v) { (void)mem; (void)v; }
void vtlb_memWrite64(u32 mem, mem64_t v) { (void)mem; (void)v; }
#if PCSX2_MINGW_R128_BY_PTR
void vtlb_memWrite128(u32 mem, const r128* v) { (void)mem; (void)v; }
#else
void TAKES_R128 vtlb_memWrite128(u32 mem, r128 v) { (void)mem; (void)v; }
#endif

static int failures;
static void check(int ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		failures++;
}

#define RS(r) ((u32)(r) << 21)
#define RT(r) ((u32)(r) << 16)
#define RD(r) ((u32)(r) << 11)

static void sub_case(void (*op)(void), u32 funct, s64 rs, s64 rt, int traps, s64 want, const char* what)
{
	exceptions = 0;
	cpuRegs.GPR.r[1].SD[0] = rs;
	cpuRegs.GPR.r[2].SD[0] = rt;
	cpuRegs.GPR.r[3].SD[0] = 0x5555;
	cpuRegs.code = RS(1) | RT(2) | RD(3) | funct;
	op();
	check(exceptions == traps && (traps ? (last_exception == 0x30 && cpuRegs.GPR.r[3].SD[0] == 0x5555)
	                                    : cpuRegs.GPR.r[3].SD[0] == want), what);
}

int main(void)
{
	const s64 min32 = -2147483647 - 1;
	const s64 min64 = (s64)0x8000000000000000ull;

	cpu_stub.CancelInstruction = cancel;

	sub_case(intSUB, 0x22, 0, min32, 1, 0, "SUB 0 - INT32_MIN traps");
	sub_case(intSUB, 0x22, -1, min32, 0, 0x7fffffff, "SUB -1 - INT32_MIN is INT32_MAX, no trap");
	sub_case(intSUB, 0x22, min32, 1, 1, 0, "SUB INT32_MIN - 1 traps");
	sub_case(intSUB, 0x22, 5, 7, 0, -2, "SUB 5 - 7 is -2");
	sub_case(intDSUB, 0x2e, 0, min64, 1, 0, "DSUB 0 - INT64_MIN traps");
	sub_case(intDSUB, 0x2e, -1, min64, 0, 0x7fffffffffffffffll, "DSUB -1 - INT64_MIN is INT64_MAX, no trap");
	sub_case(intDSUB, 0x2e, min64, 1, 1, 0, "DSUB INT64_MIN - 1 traps");

	/* LD $zero: the read happens, r0 stays zero */
	memset(&cpuRegs.GPR.r[0], 0, sizeof(cpuRegs.GPR.r[0]));
	cpuRegs.GPR.r[1].UD[0] = 0x100000;
	reads = 0;
	cpuRegs.code = (0x37u << 26) | RS(1) | RT(0);
	intLD();
	check(reads == 1, "LD $zero still reads memory");
	check(cpuRegs.GPR.r[0].UD[0] == 0 && cpuRegs.GPR.r[0].UD[1] == 0, "LD $zero leaves r0 zero");
	cpuRegs.code = (0x37u << 26) | RS(1) | RT(4);
	intLD();
	check(cpuRegs.GPR.r[4].UD[0] == 0x0123456789abcdefull, "LD into r4 loads");

	printf(failures ? "intops: %d failure(s)\n" : "intops: ok\n", failures);
	return failures != 0;
}
