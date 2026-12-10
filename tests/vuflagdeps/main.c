/* Exercise the shared production dependency walk, including latency,
 * stops, retained STATUS consumers and restoration of the decoded opcode. */
#include <stdio.h>
#include <string.h>
typedef int bool;
#define __ri
struct test_op
{
 struct { unsigned doFlag, doNonSticky; } sFlag;
 struct { unsigned doFlag; } mFlag;
 struct { struct { unsigned reg; } VF_write; } uOp;
 int stall;
};
struct test_vu
{
 struct test_op ops[16];
 unsigned micro[16], code;
 int pc, count, hack, index;
};
#define mV struct test_vu* mVU
#define iPC mVU->pc
#define mVUcount mVU->count
#define mVUsFlagHack mVU->hack
#define sFLAG mVU->ops[iPC / 2].sFlag
#define mFLAG mVU->ops[iPC / 2].mFlag
#define mVUup mVU->ops[iPC / 2].uOp
#define mVUstall mVU->ops[iPC / 2].stall
#define setCode() do { mVU->code = mVU->micro[iPC / 2]; } while (0)
#define incPC(x) do { iPC = (iPC + (x)) & 31; setCode(); } while (0)
#include "../../pcsx2/microVU/microVU_FlagDeps.inl"
static unsigned failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %u: %s\n", (unsigned)__LINE__, #x); failures++; } } while (0)
static void setup(struct test_vu* vu, int hack)
{
 unsigned i;
 memset(vu, 0, sizeof(*vu));
 vu->pc = 16; vu->count = 8; vu->hack = hack; vu->index = 1;
 for (i = 0; i < 16; i++)
 {
  vu->micro[i] = 0x12340000u + i;
  vu->ops[i].sFlag.doFlag = 1;
  vu->ops[i].uOp.VF_write.reg = 1;
 }
 vu->code = vu->micro[8];
}
static void check_range(const struct test_vu* vu, unsigned lo, unsigned hi, int mac, int status)
{
 unsigned i;
 CHECK(vu->pc == 16 && vu->count == 8 && vu->code == vu->micro[8]);
 for (i = 0; i < 16; i++)
 {
  int live = i >= lo && i <= hi;
  CHECK(vu->ops[i].mFlag.doFlag == (unsigned)(live && mac));
  CHECK(vu->ops[i].sFlag.doNonSticky == (unsigned)(live && status));
 }
}
int main(void)
{
 struct test_vu vu;
 setup(&vu, 1); flagSet(&vu, 1); check_range(&vu, 1, 4, 1, 0);
 setup(&vu, 1); flagSet(&vu, 0); check_range(&vu, 1, 4, 0, 1);
 setup(&vu, 1); flagSet(&vu, 0); flagSet(&vu, 1); check_range(&vu, 1, 4, 1, 1);
 setup(&vu, 1); flagSet(&vu, 1); flagSet(&vu, 0); check_range(&vu, 1, 4, 1, 1);
 setup(&vu, 0); flagSet(&vu, 1); check_range(&vu, 1, 4, 1, 1);
 setup(&vu, 1); vu.index = 0; flagSet(&vu, 1); check_range(&vu, 1, 4, 1, 1);
 setup(&vu, 1); vu.ops[8].stall = 3; flagSet(&vu, 1); check_range(&vu, 4, 7, 1, 0);
 setup(&vu, 1); vu.ops[4].sFlag.doFlag = 0; flagSet(&vu, 1); check_range(&vu, 0, 3, 1, 0);
 if (failures) return 1;
 puts("vuflagdeps: MAC/STATUS consumers, flag-hack-off/VU0 compatibility, latency, sparse producers and opcode restoration passed");
 return 0;
}
