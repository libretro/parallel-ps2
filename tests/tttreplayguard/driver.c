/* Execute production EE instructions against the callback-ownership oracle.
 * No frame count or host timer participates in the load decision. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "patch_manager/patch_manager.h"
static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) printf("tttreplayguard:%d %s\n",__LINE__,#c); } } while (0)
static uint32_t instruction(int mode, uint32_t address)
{
 const lrps2_patch_write_t* p;
 size_t n,i;
 int index = lrps2_patch_manager_find("SLUS-20001",0x67454c1eu);
 p = lrps2_patch_manager_display_boot(index,mode,&n);
 for (i = 0; i < n; i++) if (p[i].address == address) return p[i].value;
 if (address == 0x39816cu) return 0x8f829b70u;
 if (address == 0x398170u) return 0x30420001u;
 return 0;
}
static int arithmetic(uint32_t ins, uint32_t* r, unsigned status, unsigned id, unsigned iop)
{
 unsigned op = ins >> 26, rs = (ins >> 21) & 31u, rt = (ins >> 16) & 31u;
 uint32_t address = r[rs] + (uint32_t)(int32_t)(int16_t)ins;
 if (!ins) return 1;
 if (op == 9) r[rt] = address;
 else if (op == 12) r[rt] = r[rs] & (ins & 65535u);
 else if (op == 14) r[rt] = r[rs] ^ (ins & 65535u);
 else if (op == 35 && address == 0x005f6c60u) r[rt] = status;
 else if (op == 35 && address == 0x008bcd40u) r[rt] = id;
 else if (op == 36 && address == 0x008bcd57u) r[rt] = iop;
 else return 0;
 r[0] = 0; return 1;
}
static void run(int mode, unsigned status, unsigned id, unsigned iop)
{
 uint32_t r[32], before[32], pc = 0x39816cu;
 unsigned i,steps;
 int targeted = mode && id == 45 && iop == 1;
 int must_wait = !!(status & 1u) || (targeted && !(status & 64u));
 for (i = 0; i < 32; i++) r[i] = 0xacab0000u + i;
 r[0] = 0; r[18] = 0x008bcd40u; r[28] = 0x005fd0f0u;
 memcpy(before,r,sizeof(r));
 for (steps = 0; steps < 32 && pc != 0x398174u; steps++) {
  uint32_t ins = instruction(mode,pc), op = ins >> 26, target;
  if (op == 2 || op == 5) {
   target = op == 2 ? ((pc + 4u) & 0xf0000000u) | ((ins & 0x03ffffffu) << 2) :
    (r[(ins >> 21) & 31u] != r[(ins >> 16) & 31u] ? pc + 4u + (uint32_t)((int32_t)(int16_t)ins * 4) : pc + 8u);
   CHECK(arithmetic(instruction(mode,pc+4u),r,status,id,iop)); pc = target;
  } else { CHECK(arithmetic(ins,r,status,id,iop)); pc += 4u; }
 }
 CHECK(pc == 0x398174u);
 CHECK((r[2] != 0) == must_wait);
 for (i = 4; i < 32; i++) CHECK(r[i] == before[i]);
 CHECK(r[0] == 0);
}
int main(void)
{
 int mode;
 unsigned status,id,iop;
 for (mode = 0; mode <= 3; mode++)
  for (status = 0; status < 256; status++)
   for (id = 44; id <= 46; id++)
    for (iop = 0; iop <= 2; iop++) run(mode,status,id,iop);
 printf("tttreplayguard: %u checks, %u failures\n",checks,failures);
 return failures ? 1 : 0;
}
