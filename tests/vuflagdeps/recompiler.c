/* Execute synthetic FMAC/FMAND/FSAND programs through real ARM microVU.
 * The remaining devices are stubs; no game or BIOS is needed. */
#include <stdio.h>
#include <stdlib.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include <string.h>

#include "Common.h"
#include "Config.h"
#include "VUmicro.h"
#include "Gif_Unit.h"
#include "MTVU.h"
#include "SaveState.h"
#include "ps2float.h"
#include "x86/iCore.h"
#include <libretro.h>

static void quiet(enum retro_log_level level, const char* fmt, ...) { (void)level; (void)fmt; }
retro_log_printf_t log_cb = quiet;

Pcsx2Config EmuConfig;
cpuRegisters cpuRegs;
VURegs vuRegs[2];
PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
Gif_Unit gifUnit;
const struct VUmicroCpu* CpuVU1;

void hwIntcIrq(int n) { (void)n; }
void SaveState_FreezeMem(SaveStateBase* s, void* data, int size) { (void)s; (void)data; (void)size; }
u32 gif_unit_get_packet_size(GIF_PATH pathIdx, u8* pMem, u32 offset, u32 size, bool flush)
{ (void)pathIdx; (void)pMem; (void)offset; (void)size; (void)flush; return 0; }
u32 gif_unit_transfer(GIF_TRANSFER_TYPE type, u8* pMem, u32 size) { (void)type; (void)pMem; (void)size; return 0; }
void gif_path_copy(Gif_Path* path, const u8* pMem, u32 size) { (void)path; (void)pMem; (void)size; }
ps2f_u64 ps2f_div(ps2f_u32 a, ps2f_u32 b) { (void)a; (void)b; return 0; }
ps2f_u64 ps2f_sqrt(ps2f_u32 a) { (void)a; return 0; }
ps2f_u64 ps2f_rsqrt(ps2f_u32 a, ps2f_u32 b) { (void)a; (void)b; return 0; }
ps2f_u64 ps2f_esqrt(ps2f_u32 a) { (void)a; return 0; }
ps2f_u64 ps2f_ersqrt(ps2f_u32 a) { (void)a; return 0; }
ps2f_u64 ps2f_ercpr(ps2f_u32 a) { (void)a; return 0; }
u32 vuops_efu_exact(int op, const u32* fs) { (void)op; (void)fs; return 0; }
VU_Thread vu1Thread;
void mtvu_get_changes(void) { }
bool mtvu_is_open(void) { return false; }
void mtvu_open(void) { }
void mtvu_wait_vu(void) { }

/* Executable storage for the generated test programs. */
void* memjit_alloc(size_t len)
{
#if defined(_WIN32)
 return VirtualAlloc(NULL, len, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
 void* p;
 p = mmap(NULL, len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
 return p == MAP_FAILED ? NULL : p;
#endif
}
void memjit_write_begin(void) { }
void memjit_write_end(void) { }
/* Code published: what an emit into the cache ends with */
int memsync(void* start, void* end)
{
#if defined(_WIN32)
 FlushInstructionCache(GetCurrentProcess(), start, (size_t)((char*)end - (char*)start));
#else
 __builtin___clear_cache((char*)start, (char*)end);
#endif
 return 0;
}


static unsigned failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL case %u line %u: %s\n", mode, (unsigned)__LINE__, #x); failures++; } } while (0)
static u32 micro[0x4000 / 4];
static u8 memory[0x4000];
static void build_program(int status_read, int add_op)
{
 unsigned i;
 for (i = 0; i < 8; i++)
 {
  micro[i * 2] = 0x8000033cu;
  micro[i * 2 + 1] = 0x000002ffu;
 }
 /* vf2 = vf3 op vf4, all lanes; three NOP pairs before FMAND. */
 micro[1] = (15u << 21) | (4u << 16) | (3u << 11) | (2u << 6) | (add_op ? 0x28u : 0x2au);
 micro[8] = (0x1au << 25) | (1u << 16) | (2u << 11);
 if (status_read)
  micro[10] = (0x16u << 25) | (5u << 16) | 3u;
 micro[13] |= 0x40000000u;
}
int main(void)
{
 unsigned mode, i;
 CpuVU1 = &vucpu_rec_vu1;
 EmuConfig.Cpu.Recompiler.EnableVU1 = 1;
 EmuConfig.Cpu.Recompiler.vu1Overflow = 1;
 EmuConfig.Cpu.VU1FPCR = fpcr_emu_default();
 EmuConfig.Cpu.VU0FPCR = fpcr_emu_default();
 EmuConfig.Cpu.FPUFPCR = fpcr_emu_default();
 vuRegs[1].Mem = memory;
 vuRegs[1].Micro = (u8*)micro;
 vucpu_rec_vu1_reserve();
 for (mode = 0; mode < 6; mode++)
 {
  int status_read = mode % 3 == 1, accurate = mode % 3 == 2, add_op = mode >= 3;
  unsigned mac = add_op ? 0x21u : 0x8021u;
  EmuConfig.Speedhacks.vuFlagHack = !accurate;
  vuRegs[0].VI[REG_VPU_STAT].UL = 0;
  vucpu_rec_vu1.Reset();
  memset(&vuRegs[1], 0, sizeof(vuRegs[1]));
  vuRegs[1].Mem = memory;
  vuRegs[1].Micro = (u8*)micro;
  vuRegs[1].VF[0].UL[3] = 0x3f800000u;
  vuRegs[1].VF[3].UL[0] = 0x7f7fffffu;
  vuRegs[1].VF[3].UL[1] = 0x3f800000u;
  vuRegs[1].VF[3].UL[2] = 0xbf800000u;
  for (i = 0; i < 3; i++)
   vuRegs[1].VF[4].UL[i] = add_op ? vuRegs[1].VF[3].UL[i] : 0x40000000u;
  if (add_op) vuRegs[1].VF[4].UL[0] = 0;
  vuRegs[1].VF[4].UL[3] = add_op ? 0 : 0x3f800000u;
  vuRegs[1].VI[2].UL = 0xffffu;
  vuRegs[1].VI[REG_STATUS_FLAG].UL = 0xc0u;
  for (i = 0; i < 4; i++) vuRegs[1].micro_statusflags[i] = 0xffu;
  build_program(status_read, add_op);
  vuRegs[0].VI[REG_VPU_STAT].UL = 0x100u;
  fpcr_set_current(EmuConfig.Cpu.VU1FPCR);
  vucpu_rec_vu1.Execute(3000000);
  CHECK(vuRegs[1].VI[1].US[0] == mac);
  CHECK(vuRegs[1].VI[REG_MAC_FLAG].UL == mac);
  if (status_read || accurate)
  {
   CHECK((vuRegs[1].VI[REG_STATUS_FLAG].UL & 3u) == 3u);
   CHECK((vuRegs[1].VI[REG_STATUS_FLAG].UL & 8u) == (add_op ? 0u : 8u));
   if (status_read) CHECK(vuRegs[1].VI[5].US[0] == 3u);
  }
  else
  {
   CHECK(vuRegs[1].VI[REG_STATUS_FLAG].UL == 0xc0u);
   for (i = 0; i < 4; i++) CHECK(vuRegs[1].micro_statusflags[i] == 0xffu);
  }
 }
 /* MFIR sign-extends into a temp: an ISW after it stores the VI
  * zero-extended. RNEXT steps R also when it writes VF0. */
 {
  static const u32 prog[] = {
   0x8000033cu, 0x000002ffu,
   0x800003fdu | (8u << 21) | (1u << 16) | (2u << 11), 0x000002ffu, /* MFIR.x vf1, vi2 */
   (0x05u << 25) | (8u << 21) | (2u << 16), 0x000002ffu,             /* ISW.x vi2, 0(vi0) */
   0x8000043cu | (15u << 21), 0x000002ffu,                           /* RNEXT vf0 */
   0x8000043cu | (15u << 21) | (5u << 16), 0x000002ffu,              /* RNEXT vf5 */
   0x8000037eu | (8u << 21) | (6u << 16), 0x000002ffu,                 /* LQD.x vf6, (--vi0) */
   0x8000033cu, 0x400002ffu,
   0x8000033cu, 0x000002ffu,
  };
  u32 r = 0x3fad0015u;
  mode = 6;
  vuRegs[0].VI[REG_VPU_STAT].UL = 0;
  vucpu_rec_vu1.Reset();
  memset(&vuRegs[1], 0, sizeof(vuRegs[1]));
  memset(memory, 0, sizeof(memory));
  memset(micro, 0, sizeof(micro));
  memcpy(micro, prog, sizeof(prog));
  vuRegs[1].Mem = memory;
  vuRegs[1].Micro = (u8*)micro;
  vuRegs[1].VF[0].UL[3] = 0x3f800000u;
  vuRegs[1].VI[2].UL = 0xffffu;
  vuRegs[1].VI[REG_R].UL = r;
  ((u32*)memory)[0x3ff0 / 4] = 0x5a5a1234u;
  vuRegs[0].VI[REG_VPU_STAT].UL = 0x100u;
  vucpu_rec_vu1.Execute(3000000);
  for (i = 0; i < 2; i++)
   r = (((r << 1) ^ (((r >> 4) ^ (r >> 22)) & 1u)) & 0x7fffffu) | 0x3f800000u;
  CHECK(vuRegs[1].VF[1].UL[0] == 0xffffffffu);
  CHECK(((u32*)memory)[0] == 0xffffu);
  CHECK(vuRegs[1].VI[REG_R].UL == r);
  CHECK(vuRegs[1].VF[5].UL[0] == r && vuRegs[1].VF[5].UL[3] == r);
  CHECK(vuRegs[1].VF[0].UL[0] == 0 && vuRegs[1].VF[0].UL[3] == 0x3f800000u);
  CHECK(vuRegs[1].VF[6].UL[0] == 0x5a5a1234u); /* LQD through VI0: the last quadword */
 }
 if (failures) return 1;
 puts("vuflagdeps: ARM JIT MAC sign/zero/overflow, real STATUS reads and flag-hack-off behavior passed");
 puts("vuflagdeps: ARM JIT MFIR keeps the VI zero-extended, RNEXT steps R into VF0 and VF5, LQD through VI0 reads the last quadword");
 return 0;
}
