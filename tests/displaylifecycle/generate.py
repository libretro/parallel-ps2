from pathlib import Path
import sys
root=Path(__file__).resolve().parents[2]
s=(root/'pcsx2/VMManager.c').read_text()
start=s.index('bool vm_change_disc(');end=s.index('\nstatic void InitializeCPUProviders',start)
body=s[start:end]
prefix=r"""
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
typedef int bool;
#define true 1
#define false 0
#define PCSX2_PATH_MAX 4096
#define RETRO_LOG_ERROR 0
typedef int CDVD_SourceType;
#define CDVD_SOURCE_NODISC 0
#define CDVD_SOURCE_ISO 1
#define CDVD_DISC_OPEN 3
static int active, source_type, writes, opens;
static char iso[4096];
static struct {struct {int cdvdActionSeconds, trayState;} Tray;} cdvd;
static int lrps2_patch_manager_display_active(void){return active;}
static int CDVDsys_GetSourceType(void){return source_type;}
static const char* CDVDsys_GetFile(int source){return source==1?iso:"";}
static void CDVDsys_ChangeSource(int source){source_type=source;writes++;}
static void CDVDsys_SetFile(int source,const char* path){if(source==1)strcpy(iso,path);writes++;}
static int OpenCDVD(void){opens++;return 1;}
static void log_cb(int level,const char* text){(void)level;(void)text;}
static size_t strlcpy(char* dst,const char* src,size_t size){size_t n=strlen(src);if(size){size_t k=n<size-1?n:size-1;memcpy(dst,src,k);dst[k]=0;}return n;}
static void reset(int mode){active=mode;source_type=1;writes=opens=0;strcpy(iso,"USA.bin");cdvd.Tray.cdvdActionSeconds=7;cdvd.Tray.trayState=9;}
static void require(int ok,const char* what){if(!ok){fprintf(stderr,"displaylifecycle: %s\n",what);exit(1);}}
"""
suffix=r"""
int main(void)
{
 int mode;
 reset(0);require(vm_change_disc(1,"Other.bin"),"OFF blocks another disc");require(opens==1 && !strcmp(iso,"Other.bin"),"OFF changed disc semantics");
 for(mode=1;mode<=3;mode++){
  reset(mode);require(!vm_change_disc(1,"Other.bin"),"another title accepted into expanded GS");require(!writes && !opens && source_type==1 && !strcmp(iso,"USA.bin") && cdvd.Tray.trayState==9 && cdvd.Tray.cdvdActionSeconds==7,"rejected disc already mutated machine");
  require(!vm_change_disc(2,"USA.bin") && !vm_change_disc(1,NULL),"unverified source accepted");require(!writes && !opens,"invalid source opened reader");
  require(vm_change_disc(0,""),"eject rejected");require(source_type==0 && opens==1,"eject semantics changed");
  require(vm_change_disc(1,"USA.bin"),"same disc reinsert rejected");require(source_type==1 && opens==2 && !strcmp(iso,"USA.bin"),"same disc not restored");
 }
 puts("displaylifecycle: OFF, all active modes, no-mutation rejection and same-disc eject/reinsert passed");return 0;
}
"""
Path(sys.argv[1]).write_text(prefix+body+suffix)
