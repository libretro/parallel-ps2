/* COP2 macro mode and the arm64 microVU's VI const tracker.
 *
 * The tracker (mVUconstReg) is micro-program compile state: wiped at
 * each micro block's entry, filled by the analysis pass, consulted when
 * a load/store address can be folded. The COP2 macro pipeline runs the
 * same analysis and address helpers one EE instruction at a time, so
 * without a guard a macro IADDI records a constant no micro program
 * computed, and a later macro LQI/SQI/LQD/SQD/ILWR/ISWR folds its VU0
 * address from it although the EE has since changed the register. The
 * x86 recompiler closed both directions (45d5dca0e, bc88e44ab); this
 * holds the arm64 twin to the same two rules:
 *   1. analysis in cop2 mode records no constant;
 *   2. address folding in cop2 mode ignores the tracker for any real VI
 *      (vi00 still folds: it is constant in every mode);
 * and checks micro mode keeps both behaviours. */
#include <stdio.h>
#include <string.h>

#include "arm64/aVU_IR.h"
#include "arm64/aVU_Misc.h"

PCSX2_ALIGN(32) microVU microVU0;
PCSX2_ALIGN(32) microVU microVU1;
Pcsx2Config EmuConfig;
VURegs vuRegs[2];
retro_log_printf_t log_cb;
void memjit_write_begin(void) { }
void memjit_write_end(void) { }
int memsync(void *start, void *end) { (void)start; (void)end; return 0; }

/* the order aVU.c includes them in */
#include "arm64/aVU_Analyze.inl"
#include "arm64/aVU_Alloc.inl"
#include "arm64/aVU_Clamp.inl"
#include "arm64/aVU_Misc.inl"

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL: %s\n", what); fails++; } } while (0)

static void reset_tracker(microVU* mVU)
{
	memset(mVU->prog.IRinfo.constReg, 0, sizeof(mVU->prog.IRinfo.constReg));
	memset(&mVU->prog.IRinfo.info[0], 0, sizeof(mVU->prog.IRinfo.info[0]));
	mVU->prog.IRinfo.curPC = 0;
}

int main(void)
{
	microVU* mVU = &microVU0;
	static u8 vu0mem[0x1000];
	vuRegs[0].Mem = vu0mem;
	mVU->index = 0;

	/* 1. micro mode: IADDI vi1 = vi0 + 5 records the constant */
	reset_tracker(mVU);
	mVU->cop2 = 0;
	mVUanalyzeIADDI(mVU, 0, 1, 5);
	CHECK(mVUconstReg[1].isValid && mVUconstReg[1].regValue == 5, "micro IADDI records vi1 = 5");

	/* 2. cop2 mode: the same IADDI records nothing */
	reset_tracker(mVU);
	mVU->cop2 = 1;
	mVUanalyzeIADDI(mVU, 0, 1, 5);
	CHECK(!mVUconstReg[1].isValid, "macro IADDI records no constant");

	/* 3. micro mode: a known vi1 folds the address */
	reset_tracker(mVU);
	mVU->cop2 = 0;
	mVUconstReg[1].isValid  = 1;
	mVUconstReg[1].regValue = 5;
	CHECK(mVUoptimizeConstantAddr(mVU, 1, 0, 0) == vu0mem + (5 << 4), "micro fold from known vi1");

	/* 4. cop2 mode: a tracker entry left over from micro compilation
	 * (or from an unguarded macro IADDI) must not be used */
	mVU->cop2 = 1;
	CHECK(mVUoptimizeConstantAddr(mVU, 1, 0, 0) == NULL, "macro op ignores stale vi1 constant");

	/* 5. cop2 mode: vi00 is a true constant and still folds */
	CHECK(mVUoptimizeConstantAddr(mVU, 0, 3, 0) == vu0mem + (3 << 4), "macro fold from vi00");

	if (fails)
	{
		printf("a64vucop2: %d failing\n", fails);
		return 1;
	}
	printf("a64vucop2: ok\n");
	return 0;
}
