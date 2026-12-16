from pathlib import Path
import sys

root = Path(__file__).resolve().parents[2]
source = (root / 'pcsx2/VMManager.c').read_text()
start = source.index('bool vm_initialize(')
end = source.index('\nvoid vm_shutdown(', start)
prefix = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef int bool;
#define true 1
#define false 0
#define PCSX2_PATH_MAX 64
#define GS_LOCAL_MEMORY_SIZE 1
#define LRPS2_PATCH_DISPLAY_OFF 0
#define VM_STATE_INITIALIZING 1
#define VM_STATE_SHUTDOWN 2
#define VM_STATE_PAUSED 3
#define CDVD_TYPE_PS2CD 0x12
#define CDVD_TYPE_PS2DVD 0x14
#define CDVD_TYPE_DVDV 0xfe
#define THREAD_VU1 0
typedef struct { int fast; const char *override; } VMBootParameters;
static struct {
 int UseBOOT2Injection;
 struct {int FPUFPCR;} Cpu;
 struct {int IntcStat;} Speedhacks;
} EmuConfig;
static int s_state, s_vm_thread_id, s_cpu_implementation_changed;
static char s_elf_override[64];
static int media, fail_open, opened, resets, fast_at_reset, closed, cleared;
static int ApplyBootParameters(const VMBootParameters *p)
{
 EmuConfig.UseBOOT2Injection = p->fast;
 strcpy(s_elf_override, p->override);
 return true;
}
static int OpenCDVD(void) { opened = !fail_open; return opened; }
static int DoCDVDdetectDiskType(void) { assert(opened); return media; }
static void cpuReset(void)
{
 assert(opened);
 resets++;
 fast_at_reset = EmuConfig.UseBOOT2Injection;
}
#define gs_local_memory_set_boot_size(n) ((void)(n))
#define lrps2_patch_manager_display_latch(n) ((void)(n))
#define lrps2_patch_manager_display_profile(n) ((void)(n))
#define retro_atomic_store_release_int(p,v) (*(p)=(v))
#define sthread_get_current_thread_id() 1
#define emu_config_fullpath_to_bios(c,p,n) ((void)(c),(void)(n),strcpy(p,"bios"))
#define IsBIOSAvailable(p) ((void)(p),1)
#define FileMcd_EmuOpen() ((void)0)
#define CDVDsys_ClearFiles() (++cleared)
#define FileMcd_EmuClose() (++closed)
#define host_prepare_boot_display(p) ((void)(p))
#define SPU2_Open() ((void)0)
#define SPU2_Close() ((void)0)
#define PADinit() 0
#define PADopen() 0
#define PADclose() ((void)0)
#define PADshutdown() ((void)0)
#define DoCDVDclose() ((void)0)
#define DEV9init() 0
#define DEV9open() 0
#define DEV9close() ((void)0)
#define DEV9shutdown() ((void)0)
#define USBopen() 1
#define FWopen() ((void)0)
#define UpdateCPUImplementations() ((void)0)
#define vm_clear_cpu_execution_caches() ((void)0)
#define fpcr_set_current(v) ((void)(v))
#define memBindConditionalHandlers(a,b) ((void)(a),(void)(b))
#define ForgetLoadedPatches() ((void)0)
#define UpdateVSyncRate(v) ((void)(v))
#define hwReset() ((void)0)
#define UpdateRunningGame(a,b,c) ((void)(a),(void)(b),(void)(c))
#define PrepareFPSBootProfile() ((void)0)
#define PrepareDisplayBacking() ((void)0)
#define SetEmuThreadAffinities() ((void)0)
#define perf_metrics_clear() ((void)0)
'''
suffix = r'''
int main(void)
{
 static const int types[] = {CDVD_TYPE_PS2CD, CDVD_TYPE_PS2DVD, CDVD_TYPE_DVDV};
 unsigned i;
 int fast, override;
 VMBootParameters p;
 for (i = 0; i < sizeof(types)/sizeof(types[0]); i++)
  for (fast = 0; fast < 2; fast++)
   for (override = 0; override < 2; override++)
   {
    media = types[i]; opened = resets = closed = cleared = 0;
    p.fast = fast; p.override = override ? "player.elf" : "";
    assert(vm_initialize(&p) && resets == 1);
    assert(fast_at_reset == (media == CDVD_TYPE_DVDV && !override ? 0 : fast));
    assert(!closed && !cleared && s_state == VM_STATE_PAUSED);
   }
 fail_open = 1; opened = resets = closed = cleared = 0;
 assert(!vm_initialize(&p) && !resets);
 assert(closed == 1 && cleared == 1 && s_state == VM_STATE_SHUTDOWN);
 puts("dvdboot: DVD BIOS boot, game fast boot, ELF override and failed-open cleanup passed");
 return 0;
}
'''
Path(sys.argv[1]).write_text(prefix + source[start:end] + suffix)
