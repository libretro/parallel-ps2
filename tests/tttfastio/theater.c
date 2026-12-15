#include "../../patch_manager/ttt/ttt_theater_transition.h"
#include <assert.h>
#include <stdio.h>
static unsigned char ram[0x2000000];
static unsigned writes;
static void store(uint32_t addr,uint32_t v){memcpy(ram+addr,&v,4);writes++;}
int main(void){
 unsigned i,j;
 for(i=0;i<8;i++){
  const TttTheaterProfile *p=ttt_theater_profiles+i;
  const uint32_t a=p->pc;
  memcpy(ram+a-48,p->original,116);
  memcpy(ram+p->label,"%F%S%H%V%cLOADING...",21);
  store(p->screen,13);store(p->phase,1);writes=0;
#define TRY(on,pc,epc) ttt_theater_transition(p->crc,ram,sizeof ram,on,pc,epc,store)
  assert(!TRY(0,0,0) && !TRY(1,a,0) && !TRY(1,0,0x80000004u+a));
  assert(!ttt_theater_transition(0,ram,sizeof ram,1,0,0,store));
  assert(!ttt_theater_transition(p->crc,ram,sizeof ram-1,1,0,0,store));
  for(j=0;j<137;j++){
   uint32_t at=j<116?a-48+j:p->label+j-116;
   ram[at]^=1;assert(!TRY(1,0,0));ram[at]^=1;
  }
  assert(!writes);
  assert(!ttt_theater_loading(p->crc,ram,sizeof ram));
  for(j=0;j<16;j++){
   unsigned setup=p->original[26]&65535u;
   store(p->phase,j);
   assert(ttt_theater_loading(p->crc,ram,sizeof ram)==(j==setup || j==setup+1));
  }
  store(p->phase,p->original[26]&65535u);
  assert(!ttt_theater_loading(0,ram,sizeof ram));
  assert(!ttt_theater_loading(p->crc,ram,sizeof ram-1));
  store(p->screen,12);assert(!ttt_theater_loading(p->crc,ram,sizeof ram));
  store(p->screen,13);
  for(j=0;j<137;j++){
   unsigned at=j<116?a-48+j:p->label+j-116;
   ram[at]^=1;assert(!ttt_theater_loading(p->crc,ram,sizeof ram));ram[at]^=1;
  }
  store(p->phase,1);writes=0;

  for(j=0;j<20;j++){
   store(p->screen,j);
   if(j!=13)assert(!TRY(1,0,0));
  }
  store(p->screen,13);
  for(j=0;j<12;j++){
   store(p->phase,j);
   if(j!=1)assert(!TRY(1,0,0));
  }
  store(p->phase,1);writes=0;
  assert(TRY(1,0,0)==1 && !TRY(1,0,0) && writes==2);
  assert(!TRY(0,a+4,0));
  assert(TRY(0,0,0)==-1 && writes==4 && !memcmp(ram+a-48,p->original,116));
  assert(TRY(1,0,0)==1);store(p->phase,p->original[26]&65535);
  assert(TRY(1,0,0)==-1 && !memcmp(ram+a-48,p->original,116));
  store(p->phase,1);assert(TRY(1,0,0)==1);store(p->screen,12);
  assert(TRY(1,0,0)==-1 && !memcmp(ram+a-48,p->original,116));
  printf("%08x passed\n",p->crc);
 }
 return 0;
}
