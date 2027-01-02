/* SPDX-License-Identifier: LGPL-3.0+ */
#include <stdio.h>
#include <string.h>
#include "Config.h"
#include "Counters.h"
#include "GSVideoMode.h"
#include "GS.h"
#include "GSmmio.h"
#include "R5900.h"
#include "SaveState.h"
#include "CDVD/CDVD.h"
#include "ps2/BiosTools.h"
#include "ps2/HwInternal.h"

GS_VideoMode gsVideoMode;
bool gsIsInterlaced;
u32 BiosRegion;
PCSX2_ALIGN(16) u8 g_RealGSMem[PS2MEM_GS_REGS];
PCSX2_ALIGN(16) cpuRegisters cpuRegs;
int cdvdGetDiscRegion(void) { return 0; }
static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
 printf("vesarate line %d: %s\n", __LINE__, #c); } } while (0)

/* Bounded storage for the real counter serializer; no VM or files. */
void SaveState_FreezeMem(SaveStateBase* s, void* data, int size)
{
 if (size < 0 || s->idx < 0 || (size_t)s->idx > s->memory_cap ||
  (size_t)size > s->memory_cap - (size_t)s->idx)
 {
  s->error = true;
  return;
 }
 if (s->is_saving)
  memcpy(s->memory + s->idx, data, (size_t)size);
 else
  memcpy(data, s->memory + s->idx, (size_t)size);
 s->idx += size;
}

int main(void)
{
 static const u32 inputs[] = {0, 50000, 60000, 90000, 120000, 90110, 1, 0xffffffffu};
 unsigned i;
 emu_gs_defaults(&EmuConfig.GS);
 CHECK(EmuConfig.GS.VesaVblankMilliHz == 0);
 memset(g_RealGSMem, 0, sizeof(g_RealGSMem));
 /* Interlaced NTSC/PAL register setup, then double-strike below. */
 *(u32*)PS2GS_BASE(GS_SYNCV) = 1;
 *(u32*)PS2GS_BASE(GS_SMODE1) = 0x6000;
 for (i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++)
 {
  const u32 rate = inputs[i];
  const u32 expected = rate == 50000 || rate == 60000 || rate == 90000 || rate == 120000 ? rate : 60000;
  const u32 cable = rate == 60000 || rate == 90000 || rate == 120000 ? rate : 59940;
  EmuConfig.GS.VesaVblankMilliHz = rate;
  gsVideoMode = GS_VIDEOMODE_VESA;
  CHECK(GetVerticalFrequencyMilliHz() == expected);
  CHECK(GetVerticalFrequency() == expected / 1000.0);
  gsVideoMode = GS_VIDEOMODE_SDTV_480P;
  CHECK(GetVerticalFrequencyMilliHz() == cable);
  EmuConfig.GS.RR5DisplayWidth = 720;
  EmuConfig.GS.RR5DisplayMode = 1;
  CHECK(GetVerticalFrequencyMilliHz() == expected);
  EmuConfig.GS.RR5DisplayMode = 0;
  CHECK(GetVerticalFrequencyMilliHz() == cable);
  EmuConfig.GS.RR5DisplayWidth = 0;
  gsVideoMode = GS_VIDEOMODE_HDTV_720P;
  CHECK(GetVerticalFrequencyMilliHz() == 60000);
  gsVideoMode = GS_VIDEOMODE_NTSC;
  EmuConfig.GS.FramerateNTSC = 90.11f;
  CHECK(GetVerticalFrequencyMilliHz() == 90110);
  *(u32*)PS2GS_BASE(GS_SYNCV) = 0;
  CHECK(GetVerticalFrequencyMilliHz() == 90000);
  gsVideoMode = GS_VIDEOMODE_VESA;
  CHECK(GetVerticalFrequencyMilliHz() == expected);
  *(u32*)PS2GS_BASE(GS_SYNCV) = 1;
  gsVideoMode = GS_VIDEOMODE_PAL;
  CHECK(GetVerticalFrequencyMilliHz() == 50000);
  gsVideoMode = GS_VIDEOMODE_UNINITIALIZED;
  CHECK(GetVerticalFrequencyMilliHz() == 59940);
 }
 /* Current configuration wins over a restored mode, rather than a
  * cached rate or the NTSC-specific compensation. */
 gsVideoMode = GS_VIDEOMODE_VESA;
 EmuConfig.GS.VesaVblankMilliHz = 120000;
 CHECK(GetVerticalFrequencyMilliHz() == 120000);
 EmuConfig.GS.VesaVblankMilliHz = 90000;
 CHECK(GetVerticalFrequencyMilliHz() == 90000);
 EmuConfig.GS.VesaVblankMilliHz = 0;
 CHECK(GetVerticalFrequencyMilliHz() == 60000);
 {
  static u8 data[2048];
  SaveStateBase state;
  memset(&state, 0, sizeof(state));
  state.memory = data;
  state.memory_cap = sizeof(data);
  state.is_saving = true;
  EmuConfig.GS.VesaVblankMilliHz = 120000;
  UpdateVSyncRate(true);
  counters[0].mode.ClockSource = 3;
  CHECK(rcntFreeze(&state));
  CHECK(state.idx > 0);
  state.is_saving = false;
  state.idx = 0;
  EmuConfig.GS.VesaVblankMilliHz = 90000;
  CHECK(rcntFreeze(&state));
  /* (the rate is taken once the GS registers are loaded too: here there
   * are none to load) */
  rcntStateLoaded();
  CHECK(gsVideoMode == GS_VIDEOMODE_VESA);
  CHECK(GetVerticalFrequencyMilliHz() == 90000);
  CHECK(counters[0].rate == 6242);
  state.idx = 0;
  EmuConfig.GS.VesaVblankMilliHz = 0;
  CHECK(rcntFreeze(&state));
  rcntStateLoaded();
  CHECK(GetVerticalFrequencyMilliHz() == 60000);
  CHECK(counters[0].rate == 9362);
 }
 printf("vesarate: %u checks, %u failures\n", checks, failures);
 return failures != 0;
}
