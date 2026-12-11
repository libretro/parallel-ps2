#include <assert.h>
#include <stdio.h>
#include "Config.h"
#include "ps2/HwInternal.h"
int main(void)
{
 static const u32 inputs[]={0,59940,60000,90000,120000,1,100000,120001};
 static const u32 cable[]={59940,59940,60000,90000,120000,59940,59940,59940};
 static const u32 vesa[]={60000,60000,60000,90000,120000,60000,60000,60000};
 unsigned i;
 for(i=0;i<sizeof(inputs)/sizeof(inputs[0]);i++) {
  EmuConfig.GS.VesaVblankMilliHz=inputs[i];
  assert(emu_config_cable_framerate_mhz()==cable[i]);
  assert(emu_config_vesa_framerate_mhz()==vesa[i]);
 }
 puts("displayoutput: default DTV cadence preserved; only 60/90/120 overrides accepted");
 return 0;
}
