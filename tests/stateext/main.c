/* Exercise the real extension codec with deterministic surrounding state. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro/state_ext.h"
#include "libretro/audio_queue.h"
#include "pcsx2/MTGSOwner.h"
#include "pcsx2/IPU/ipu_decode_state.h"
#include "pcsx2/IopBios.h"
#include "pcsx2/Mdec.h"
#include "pcsx2/ps2/pgifio.h"
#define PREFIX 32u
#define CAP 1048576u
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
/* The movie decoder's part: a pattern of the save's number, which a load
 * has to be handed back whole. */
static unsigned mdec_saves, mdec_loads, mdec_loaded_save;
static unsigned char mdec_byte(unsigned save,size_t i){return (unsigned char)(i*31u+save*7u+3u);}
void mdecStateSave(u8* dst){size_t i;mdec_saves++;for(i=0;i<MDEC_STATE_SIZE;i++)dst[i]=mdec_byte(mdec_saves,i);}
/* (and the PS1 GPU bridge's, a pattern of its own) */
static unsigned pgif_saves, pgif_loads, pgif_loaded_save;
static unsigned char pgif_byte(unsigned save,size_t i){return (unsigned char)(i*13u+save*5u+1u);}
void pgifStateSave(u8* dst){size_t i;pgif_saves++;for(i=0;i<PGIF_STATE_SIZE;i++)dst[i]=pgif_byte(pgif_saves,i);}
void pgifStateLoad(const u8* src)
{
 size_t i;unsigned save;
 pgif_loads++;
 for(save=1;save<=pgif_saves;save++){
  for(i=0;i<PGIF_STATE_SIZE && src[i]==pgif_byte(save,i);i++){}
  if(i==PGIF_STATE_SIZE){pgif_loaded_save=save;return;}
 }
 fprintf(stderr,"stateext: the PS1 GPU bridge was handed bytes it did not save\n");exit(1);
}
void mdecStateLoad(const u8* src)
{
 size_t i;unsigned save;
 mdec_loads++;
 for(save=1;save<=mdec_saves;save++){
  for(i=0;i<MDEC_STATE_SIZE && src[i]==mdec_byte(save,i);i++){}
  if(i==MDEC_STATE_SIZE){mdec_loaded_save=save;return;}
 }
 fprintf(stderr,"stateext: the movie decoder was handed bytes it did not save\n");exit(1);
}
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
 /* (what the block was before the movie decoder's part: version 4's size,
  * which the older versions are cut from) */
 const size_t body=size-MDEC_STATE_SIZE-PGIF_STATE_SIZE;
 /* (and version 5's: with the decoder's part, before the bridge's) */
 const size_t v5=size-PGIF_STATE_SIZE;
 unsigned loads, ploads;
 int mode, other;
 struct mtgs_frame expected;
 unsigned flag;
 require(size<=CAP && size>20,"invalid extension size");
 for(flag=0;flag<2;flag++){
  setup(flag);expected=mtgs_pending;memset(buffer,0xcd,sizeof(buffer));
  state_ext_write(buffer+PREFIX);
  for(i=0;i<PREFIX;i++)require(buffer[i]==0xcd,"write before extension");
  for(i=PREFIX+size;i<PREFIX+size+32;i++)require(buffer[i]==0xcd,"write after extension");
  require(get32(buffer+PREFIX+size-16)==size,"wrong version3 size");
  require(get32(buffer+PREFIX+size-12)==6,"wrong extension version");
  require(!memcmp(buffer+PREFIX+size-8,"LRPS2EXT",8),"footer magic changed");
  require(get32(buffer+PREFIX+body-36)==flag,"attempt word missing");
  require(state_ext_strip(buffer,PREFIX+size)==PREFIX,"version3 prefix not stripped");
  memcpy(saved,buffer+PREFIX,size);
  /* the decoder's part sits whole between the display words and the footer,
   * and a load hands back the bytes of this save */
  for(i=0;i<MDEC_STATE_SIZE;i++)require(buffer[PREFIX+body-16+i]==mdec_byte(mdec_saves,i),"decoder part misplaced");
  for(i=0;i<PGIF_STATE_SIZE;i++)require(buffer[PREFIX+v5-16+i]==pgif_byte(pgif_saves,i),"bridge part misplaced");
  loads=mdec_loads;ploads=pgif_loads;
  state_ext_read(buffer,PREFIX+size);
  require(mdec_loads==loads+1 && mdec_loaded_save==mdec_saves,"decoder part not loaded");
  require(pgif_loads==ploads+1 && pgif_loaded_save==pgif_saves,"bridge part not loaded");
  /* Version 5 is the block without the bridge's part: the decoder is
   * loaded and the bridge left alone. */
  memcpy(old,buffer,PREFIX+v5-16);
  put32(old+PREFIX+v5-16,(uint32_t)v5);
  put32(old+PREFIX+v5-12,5);memcpy(old+PREFIX+v5-8,"LRPS2EXT",8);
  require(state_ext_strip(old,PREFIX+v5)==PREFIX,"version5 prefix not stripped");
  loads=mdec_loads;ploads=pgif_loads;
  setup(!flag);state_ext_read(old,PREFIX+v5);check_loaded(&expected,flag);
  require(mdec_loads==loads+1 && pgif_loads==ploads,"a version5 state did not load the decoder, or touched the bridge");
  require(state_ext_display_compatible(old,PREFIX+v5,0),"version5 display mode rejected");
  /* Version 4 is the same block without it: the decoder is left alone. */
  memcpy(old,buffer,PREFIX+body-16);
  put32(old+PREFIX+body-16,(uint32_t)body);
  put32(old+PREFIX+body-12,4);memcpy(old+PREFIX+body-8,"LRPS2EXT",8);
  require(state_ext_strip(old,PREFIX+body)==PREFIX,"version4 prefix not stripped");
  loads=mdec_loads;ploads=pgif_loads;
  setup(!flag);state_ext_read(old,PREFIX+body);check_loaded(&expected,flag);
  require(mdec_loads==loads && pgif_loads==ploads,"a version4 state touched the decoder or the bridge");
  require(state_ext_rr5_display_compatible(old,PREFIX+body),"version4 layout rejected");
  require(state_ext_display_compatible(old,PREFIX+body,0),"version4 display mode rejected");
  for(i=0;i<5;i++){
   setup(!flag);memset(loaded,0,sizeof(loaded));loaded_size=0;
   state_ext_read(buffer,PREFIX+size);check_loaded(&expected,flag);
  }
  /* A legacy extension has the same payload offsets and a shorter footer. */
  v1size=body-20;memcpy(old,buffer,PREFIX+body-36);
  put32(old+PREFIX+v1size-16,(uint32_t)v1size);
  put32(old+PREFIX+v1size-12,1);memcpy(old+PREFIX+v1size-8,"LRPS2EXT",8);
  require(state_ext_strip(old,PREFIX+v1size)==PREFIX,"version1 prefix not stripped");
  setup(1);state_ext_read(old,PREFIX+v1size);check_loaded(&expected,0);
  /* Version 2 preserves the allocation word but has no layout identity. */
  v1size=body-16;memcpy(old,buffer,PREFIX+body-32);
  put32(old+PREFIX+v1size-16,(uint32_t)v1size);
  put32(old+PREFIX+v1size-12,2);memcpy(old+PREFIX+v1size-8,"LRPS2EXT",8);
  require(state_ext_strip(old,PREFIX+v1size)==PREFIX,"version2 prefix not stripped");
  setup(!flag);state_ext_read(old,PREFIX+v1size);check_loaded(&expected,flag);
  require(state_ext_rr5_display_compatible(buffer,PREFIX+size),"native v3 layout rejected");
  require(state_ext_rr5_display_compatible(old,PREFIX+v1size),"native v2 layout rejected");
  state_ext_set_display_layout(640,1,0x4f9c7fcfu);
  require(!state_ext_rr5_display_compatible(buffer,PREFIX+size),"native layout accepted as enlarged");
  require(!state_ext_rr5_display_compatible(old,PREFIX+v1size),"legacy layout accepted as enlarged");
  setup(flag);state_ext_write(buffer+PREFIX);
  require(state_ext_rr5_display_compatible(buffer,PREFIX+size),"matching enlarged layout rejected");
  state_ext_set_display_layout(720,1,0x4f9c7fcfu);
  require(!state_ext_rr5_display_compatible(buffer,PREFIX+size),"different width accepted");
  state_ext_set_display_layout(640,2,0x4f9c7fcfu);
  require(!state_ext_rr5_display_compatible(buffer,PREFIX+size),"different precision accepted");
  state_ext_set_display_layout(640,1,0x06ad9ca0u);
  require(!state_ext_rr5_display_compatible(buffer,PREFIX+size),"different disc accepted");
  state_ext_set_display_layout(0,0,0);
  require(!state_ext_rr5_display_compatible(buffer,PREFIX+size),"enlarged layout accepted as native");
  memcpy(buffer+PREFIX,saved,size);
  /* Truncated/unknown/malformed footers never consume a native prefix. */
  require(state_ext_strip(buffer,PREFIX+size-1)==PREFIX+size-1,"truncated footer recognized");
  put32(buffer+PREFIX+size-12,7);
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
 put32(buffer+PREFIX+body-32,4);
 for(mode=0;mode<4;mode++)require(!state_ext_display_compatible(buffer,PREFIX+size,mode),"unknown stored mode accepted");
 /* Cable and VESA states have identical backing sizes but distinct CRT modes. */
 for(mode=9;mode<=11;mode++){
  display_mode=mode;setup(1);state_ext_write(buffer+PREFIX);
  for(other=0;other<12;other++)require(state_ext_display_compatible(buffer,PREFIX+size,other)==(mode==other),"cable output state mismatch accepted");
 }
 display_mode=1;setup(1);state_ext_write(buffer+PREFIX);
 for(other=9;other<=11;other++)require(!state_ext_display_compatible(buffer,PREFIX+size,other),"VESA state accepted as cable");
 /* Version 2 retains the loader-attempt flag but has no display tag. */
 v2size=body-16;memcpy(old,buffer,PREFIX+body-32);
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
 /* Preserve both shipped version-3 formats: Tekken's mode word and the
  * private RR5 candidate's three-word physical layout. Length identifies
  * the formats; their first display word has a different meaning. */
 for(mode=0;mode<4;mode++){
  size_t v3size=body-12;
  display_mode=mode;setup(1);state_ext_set_display_layout(0,0,0);
  state_ext_write(buffer+PREFIX);
  memcpy(old,buffer,PREFIX+v3size-16);
  put32(old+PREFIX+v3size-16,(uint32_t)v3size);
  put32(old+PREFIX+v3size-12,3);memcpy(old+PREFIX+v3size-8,"LRPS2EXT",8);
  require(state_ext_strip(old,PREFIX+v3size)==PREFIX,"Tekken v3 prefix not stripped");
  require(state_ext_rr5_display_compatible(old,PREFIX+v3size),"Tekken v3 misread as RR5 layout");
  for(other=0;other<4;other++)require(state_ext_display_compatible(old,PREFIX+v3size,other)==(mode==other),"Tekken v3 mode lost");
  state_ext_set_display_layout(640,1,0x4f9c7fcfu);
  require(!state_ext_rr5_display_compatible(old,PREFIX+v3size),"Tekken v3 accepted as enlarged RR5");
 }
 {
  size_t v3size=body-4;
  display_mode=0;state_ext_set_display_layout(720,2,0x4f9c7fcfu);
  setup(1);state_ext_write(buffer+PREFIX);
  memcpy(old,buffer,PREFIX+body-32);
  memcpy(old+PREFIX+body-32,buffer+PREFIX+body-28,12);
  put32(old+PREFIX+v3size-16,(uint32_t)v3size);
  put32(old+PREFIX+v3size-12,3);memcpy(old+PREFIX+v3size-8,"LRPS2EXT",8);
  require(state_ext_strip(old,PREFIX+v3size)==PREFIX,"RR5 v3 prefix not stripped");
  require(state_ext_rr5_display_compatible(old,PREFIX+v3size),"RR5 v3 layout lost");
  require(state_ext_display_compatible(old,PREFIX+v3size,0),"RR5 v3 misread as Tekken mode");
  require(!state_ext_display_compatible(old,PREFIX+v3size,1),"RR5 v3 accepted as enhanced Tekken");
  state_ext_set_display_layout(640,2,0x4f9c7fcfu);
  require(!state_ext_rr5_display_compatible(old,PREFIX+v3size),"RR5 v3 width mismatch accepted");
 }
 printf("stateext: %u checks, v1 to v5 replay, the movie decoder's and the PS1 GPU bridge's parts, display preflight and fallback state passed\n",checks);
 return 0;
}
