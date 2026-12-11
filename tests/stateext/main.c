/* Exercise the real extension codec with deterministic surrounding state. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro/state_ext.h"
#include "libretro/audio_queue.h"
#include "pcsx2/MTGSOwner.h"
#include "pcsx2/IPU/ipu_decode_state.h"
#include "pcsx2/IopBios.h"
#define PREFIX 32u
#define CAP 65536u
struct mtgs_frame mtgs_pending;
struct ipu_decode_state ipu_decode;
static unsigned char buffer[PREFIX+CAP+32], saved[CAP], old[PREFIX+CAP];
static unsigned char loaded[16384];
static const unsigned char samples[12]={3,5,7,9,11,13,15,17,19,21,23,25};
static size_t loaded_size;
static uint32_t iop_state;
static int display_mode;
int lrps2_patch_manager_display_active(void){return display_mode;}
int lrps2_patch_manager_display_state_mode(void){return display_mode;}
static unsigned discarded, checks;
static void require(int ok,const char* why)
{
 checks++;
 if(!ok){fprintf(stderr,"stateext: %s\n",why);exit(1);}
}
u32 irxGetTTTFastIOState(void){return iop_state;}
void irxSetTTTFastIOState(u32 state){iop_state=state&1u;}
void audio_queue_discard(void){discarded++;loaded_size=0;}
size_t audio_queue_save(void* dst,size_t cap,uint32_t mark,uint32_t* before)
{
 require(cap>=sizeof(samples),"audio save room");
 require(mark==1234,"wrong source audio mark");
 memcpy(dst,samples,sizeof(samples));*before=8;return sizeof(samples);
}
uint32_t audio_queue_load(const void* src,size_t size,uint32_t before)
{
 require(size<=sizeof(loaded),"audio load exceeded room");
 memcpy(loaded,src,size);loaded_size=size;
 return 0x1200u+(before<size?before:(uint32_t)size);
}
static void put32(unsigned char* p,uint32_t value){memcpy(p,&value,4);}
static uint32_t get32(const unsigned char* p){uint32_t value;memcpy(&value,p,4);return value;}
static void setup(unsigned flag)
{
 unsigned i;
 memset(&mtgs_pending,0,sizeof(mtgs_pending));
 for(i=0;i<sizeof(mtgs_pending.regs);i++)mtgs_pending.regs[i]=(unsigned char)(i*17u+9u);
 mtgs_pending.pending=1;mtgs_pending.field=1;mtgs_pending.registers_written=1;
 mtgs_pending.audio_mark=1234;
 ipu_decode.mba_count=7;ipu_decode.idec_ready=0;ipu_decode.bdec_ready=1;
 iop_state=flag;
}
static void check_loaded(const struct mtgs_frame* expected,unsigned flag)
{
 struct mtgs_frame actual=mtgs_pending;
 actual.audio_mark=1234;
 require(!memcmp(&actual,expected,sizeof(actual)),"GS frame differs after load");
 require(mtgs_pending.audio_mark==0x1208,"queued audio mark changed");
 require(loaded_size==sizeof(samples) && !memcmp(loaded,samples,sizeof(samples)),"queued samples changed");
 require(ipu_decode.mba_count==7 && ipu_decode.idec_ready==0 && ipu_decode.bdec_ready==1,"IPU state changed");
 require(iop_state==flag,"allocation attempt flag changed");
}
static void idle_check(void)
{
 require(!mtgs_pending.pending && !iop_state,"missing extension retained pending state");
 require(!ipu_decode.mba_count && ipu_decode.idec_ready && ipu_decode.bdec_ready,"missing extension IPU defaults");
 require(!loaded_size,"missing extension audio defaults");
}
int main(void)
{
 size_t size=state_ext_size(),v1size,v2size,i;
 int mode, other;
 struct mtgs_frame expected;
 unsigned flag;
 require(size<=CAP && size>20,"invalid extension size");
 for(flag=0;flag<2;flag++){
  setup(flag);expected=mtgs_pending;memset(buffer,0xcd,sizeof(buffer));
  state_ext_write(buffer+PREFIX);
  for(i=0;i<PREFIX;i++)require(buffer[i]==0xcd,"write before extension");
  for(i=PREFIX+size;i<PREFIX+size+32;i++)require(buffer[i]==0xcd,"write after extension");
  require(get32(buffer+PREFIX+size-16)==size,"wrong version2 size");
  require(get32(buffer+PREFIX+size-12)==3,"wrong extension version");
  require(!memcmp(buffer+PREFIX+size-8,"LRPS2EXT",8),"footer magic changed");
  require(get32(buffer+PREFIX+size-24)==flag,"attempt word missing");
  require(state_ext_strip(buffer,PREFIX+size)==PREFIX,"version2 prefix not stripped");
  memcpy(saved,buffer+PREFIX,size);
  for(i=0;i<5;i++){
   setup(!flag);memset(loaded,0,sizeof(loaded));loaded_size=0;
   state_ext_read(buffer,PREFIX+size);check_loaded(&expected,flag);
  }
  /* A legacy extension has the same payload offsets and a shorter footer. */
  v1size=size-8;memcpy(old,buffer,PREFIX+size-24);
  put32(old+PREFIX+v1size-16,(uint32_t)v1size);
  put32(old+PREFIX+v1size-12,1);memcpy(old+PREFIX+v1size-8,"LRPS2EXT",8);
  require(state_ext_strip(old,PREFIX+v1size)==PREFIX,"version1 prefix not stripped");
  setup(1);state_ext_read(old,PREFIX+v1size);check_loaded(&expected,0);
  /* Truncated/unknown/malformed footers never consume a native prefix. */
  require(state_ext_strip(buffer,PREFIX+size-1)==PREFIX+size-1,"truncated footer recognized");
  put32(buffer+PREFIX+size-12,4);
  require(state_ext_strip(buffer,PREFIX+size)==PREFIX+size,"future version recognized");
  for(mode=0;mode<4;mode++)require(!state_ext_display_compatible(buffer,PREFIX+size,mode),"future footer accepted as legacy display");
  setup(1);state_ext_read(buffer,PREFIX+size);idle_check();
  memcpy(buffer+PREFIX,saved,size);put32(buffer+PREFIX+size-16,(uint32_t)(size-1));
  require(state_ext_strip(buffer,PREFIX+size)==PREFIX+size,"wrong block length recognized");
  for(mode=0;mode<4;mode++)require(!state_ext_display_compatible(buffer,PREFIX+size,mode),"corrupt footer accepted as legacy display");
  setup(1);state_ext_read(buffer,PREFIX+size);idle_check();
  memcpy(buffer+PREFIX,saved,size);put32(buffer+PREFIX+size-16,0xffffffffu);
  require(state_ext_strip(buffer,PREFIX+size)==PREFIX+size,"oversized block recognized");
  setup(1);state_ext_read(buffer,PREFIX+size);idle_check();
 }
 /* Every mode is distinct even when two modes have equal GS sizes. */
 for(mode=0;mode<4;mode++){
  display_mode=mode;setup(1);state_ext_write(buffer+PREFIX);
  for(other=0;other<4;other++)require(state_ext_display_compatible(buffer,PREFIX+size,other)==(mode==other),"display mode mismatch accepted");
  require(!state_ext_display_compatible(buffer,PREFIX+size,-1),"negative running mode accepted");
  require(!state_ext_display_compatible(buffer,PREFIX+size,4),"unknown running mode accepted");
 }
 put32(buffer+PREFIX+size-20,4);
 for(mode=0;mode<4;mode++)require(!state_ext_display_compatible(buffer,PREFIX+size,mode),"unknown stored mode accepted");
 /* Cable and VESA states have identical backing sizes but distinct CRT modes. */
 for(mode=9;mode<=11;mode++){
  display_mode=mode;setup(1);state_ext_write(buffer+PREFIX);
  for(other=0;other<12;other++)require(state_ext_display_compatible(buffer,PREFIX+size,other)==(mode==other),"cable output state mismatch accepted");
 }
 display_mode=1;setup(1);state_ext_write(buffer+PREFIX);
 for(other=9;other<=11;other++)require(!state_ext_display_compatible(buffer,PREFIX+size,other),"VESA state accepted as cable");
 /* Version 2 retains the loader-attempt flag but has no display tag. */
 v2size=size-4;memcpy(old,buffer,PREFIX+size-20);
 put32(old+PREFIX+v2size-16,(uint32_t)v2size);
 put32(old+PREFIX+v2size-12,2);memcpy(old+PREFIX+v2size-8,"LRPS2EXT",8);
 require(state_ext_strip(old,PREFIX+v2size)==PREFIX,"version2 prefix not stripped");
 setup(0);state_ext_read(old,PREFIX+v2size);check_loaded(&expected,1);
 for(mode=0;mode<4;mode++){
  require(state_ext_display_compatible(old,PREFIX+v2size,mode)==(mode==0),"legacy extension display mode");
  require(state_ext_display_compatible(buffer,PREFIX,mode)==(mode==0),"untagged display mode");
 }
 for(i=0;i<16;i++)require(state_ext_strip(buffer,i)==i,"short native prefix consumed");
 setup(1);state_ext_read(buffer,PREFIX);idle_check();
 require(discarded==7,"missing-state audio discard not called");
 printf("stateext: %u checks, v1/v2/v3 replay, display preflight and fallback state passed\n",checks);
 return 0;
}
