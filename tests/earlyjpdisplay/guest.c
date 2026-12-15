#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#define SIZE 0x2000000u
#define BASE 0x006e0000u
#include "../../patch_manager/ttt/early_japan_display_patches.h"

static uint32_t engine, dispatch0, dispatch1, scalar;
static unsigned char ram[SIZE];
static uint64_t r[32], lo, hi;
static uint32_t first, last;
static unsigned writes;
static uint64_t read_value(uint32_t a, unsigned bytes)
{
 uint64_t v=0;a&=0x1fffffffu;assert(a<=SIZE && bytes<=SIZE-a);memcpy(&v,ram+a,bytes);return v;
}
static void put(uint32_t a,uint64_t v,unsigned bytes) { assert(a<=SIZE && bytes<=SIZE-a);memcpy(ram+a,&v,bytes); }
static void step(uint32_t w)
{
 unsigned op=w>>26,rs=(w>>21)&31,rt=(w>>16)&31,rd=(w>>11)&31,sa=(w>>6)&31,fn=w&63;
 uint32_t a=(uint32_t)r[rs]+(uint32_t)(int32_t)(int16_t)w;
 if (!w) return;
 if (!op) {
  if(fn==0)r[rd]=(uint64_t)(int64_t)(int32_t)((uint32_t)r[rt]<<sa);
  else if(fn==2)r[rd]=(uint64_t)((uint32_t)r[rt]>>sa);
  else if(fn==3)r[rd]=(uint64_t)(int64_t)((int32_t)(uint32_t)r[rt]>>sa);
  else if(fn==6)r[rd]=(uint64_t)((uint32_t)r[rt]>>(r[rs]&31));
  else if(fn==10) { if(!r[rt])r[rd]=r[rs]; }
  else if(fn==16)r[rd]=hi;
  else if(fn==17)hi=r[rs];
  else if(fn==18)r[rd]=lo;
  else if(fn==25)lo=(uint64_t)(uint32_t)r[rs]*(uint32_t)r[rt];
  else if(fn==33)r[rd]=(uint64_t)(int64_t)(int32_t)((uint32_t)r[rs]+(uint32_t)r[rt]);
  else if(fn==35)r[rd]=(uint64_t)(int64_t)(int32_t)((uint32_t)r[rs]-(uint32_t)r[rt]);
  else if(fn==36)r[rd]=r[rs]&r[rt];
  else if(fn==37)r[rd]=r[rs]|r[rt];
  else if(fn==43)r[rd]=r[rs]<r[rt];
  else if(fn==45)r[rd]=r[rs]+r[rt];
  else if(fn==58)r[rd]=r[rt]>>sa;
  else { fprintf(stderr,"special %x\n",w);abort(); }
 } else if(op==9)r[rt]=(uint64_t)(int64_t)(int32_t)a;
 else if(op==10)r[rt]=(int64_t)r[rs]<(int64_t)(int16_t)w;
 else if(op==11)r[rt]=r[rs]<(uint64_t)(int64_t)(int16_t)w;
 else if(op==12)r[rt]=r[rs]&(w&65535u);
 else if(op==13)r[rt]=r[rs]|(w&65535u);
 else if(op==15)r[rt]=(uint64_t)(int64_t)(int32_t)(w<<16);
 else if(op==35)r[rt]=(uint64_t)(int64_t)(int32_t)(uint32_t)read_value(a,4);
 else if(op==36)r[rt]=read_value(a,1);
 else if(op==37)r[rt]=read_value(a,2);
 else if(op==55)r[rt]=read_value(a,8);
 else if(op==63) { assert(a>=0x7effa0u && a+8<=0x7f0000u);put(a,r[rt],8); }
 else if(op==40 || op==43) { unsigned bytes=op==40?1u:4u;a&=0x1fffffffu;assert(a>=first && a+bytes<=last);put(a,r[rt],bytes);writes++; }
 else if(op==41) { a&=0x1fffffffu;assert(a>=first && a+2<=last);put(a,r[rt],2);writes++; }
 else { fprintf(stderr,"opcode %x\n",w);abort(); }
 r[0]=0;
}
static void run(unsigned context,uint32_t end)
{
 uint64_t saved[32];uint32_t pc=context?dispatch1:scalar,w,target;unsigned count,i,op;int branch;
 for(i=0;i<32;i++)r[i]=((uint64_t)0xabc12340u<<32)|(0x98760000u+i);
 r[29]=0x7f0000u;r[0]=0;r[4]=context?end:0;r[5]=context?0x12345678u:end;memcpy(saved,r,sizeof(r));writes=0;
 put(engine+0x40+(context?8:0),BASE,4);first=BASE;last=end>=BASE && end<=BASE+1024?end:BASE;
 for(count=0;count<16384;count++) {
  w=(uint32_t)read_value(pc,4);op=w>>26;
  if(op==2 || op==4 || op==5) {
   target=pc+8;branch=op==2 || (op==4?r[(w>>21)&31]==r[(w>>16)&31]:r[(w>>21)&31]!=r[(w>>16)&31]);
   if(branch)target=op==2?((pc+4)&0xf0000000u)|((w&0x3ffffffu)<<2):pc+4+(uint32_t)((int32_t)(int16_t)w*4);
   step((uint32_t)read_value(pc+4,4));pc=target;
  } else { step(w);pc+=4; }
  if(pc==dispatch0 || pc==dispatch1+8u)break;
 }
 assert(count<16384 && pc==(context?dispatch1+8u:dispatch0));assert(r[4]==end && r[5]==end);
 for(i=16;i<24;i++)assert(r[i]==saved[i]);
 for(i=26;i<32;i++)if(i!=29)assert(r[i]==saved[i]);
 assert(r[29]==saved[29]-(context?64u:0u));

}
static unsigned packet(uint32_t a,const unsigned* types,unsigned nr,unsigned loops,unsigned flag)
{
 uint64_t regs=0,tag;unsigned i,bytes=flag?8:16;
 for(i=0;i<nr;i++)regs|=(uint64_t)types[i]<<(i*4);
 tag=(uint64_t)loops|0x8000u|((uint64_t)flag<<58)|((uint64_t)(nr&15)<<60);put(a,tag,8);put(a+8,regs,8);
 for(i=0;i<nr*loops;i++) { put(a+16+i*bytes,0x7654321071006c00ULL,8);if(!flag)put(a+24+i*bytes,0x1122334455667788ULL,8); }
 return (16+nr*loops*bytes+15)&~15u;
}

static unsigned clears;
static void clear(uint32_t a,uint32_t n) {(void)a;assert(n==4u);clears++;}
static void install(uint32_t a,uint32_t v) {put(a,v,4);}

static unsigned installs;
static void checked_install(uint32_t a,uint32_t v) {installs++;install(a,v);}
static void original(const ttt_early_display_profile* p)
{size_t i;memset(ram,0,sizeof(ram));for(i=0;i<p->count;i++)put(p->off[i].address,p->off[i].value,4);}
int main(void)
{
 static const unsigned xyz[4]={4,5,12,13},ad[1]={14};
 unsigned rev,output,c,j,t,y,b,at,v,k;size_t i;unsigned char expected[1024];
 static const uint32_t corrupt[]={0xf0000u,0xf07fcu,0xfde88u,0x400974u};
 for(rev=0;rev<2;rev++)
 {
  const ttt_early_display_profile* p=&ttt_early_display_profiles[rev];
  int index=lrps2_patch_manager_find("SLPS-20015",p->crc);
  assert(lrps2_patch_manager_display_supported("SLPS-20015",p->crc));
  assert(!lrps2_patch_manager_display_supported("SLUS-20001",p->crc));
  engine=rev?0x89a700u:0x89a200u;dispatch0=rev?0x456a78u:0x4566b8u;
  dispatch1=rev?0x456b18u:0x456758u;scalar=rev?0x48aab8u:0x48a610u;
  lrps2_patch_manager_display_profile(p->crc);
  for(output=0;output<2;output++)
  {
   original(p);lrps2_patch_manager_output_request(output?LRPS2_DISPLAY_OUTPUT_CABLE:LRPS2_DISPLAY_OUTPUT_VESA);
   lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO_MAX_FX);
   assert(lrps2_patch_manager_display_active()==LRPS2_PATCH_DISPLAY_AUTO);
   installs=0;assert(lrps2_patch_manager_display_apply_boot(p->crc,ram,SIZE,checked_install));assert(installs==p->count);
   assert(read_value(0xfde88u,4)==4u);
   assert(read_value(p->crt_mode,4)==(output?0x24060050u:0x2406001au));
    clears=0;
    assert(lrps2_patch_manager_display_resume(index,LRPS2_PATCH_DISPLAY_AUTO,ram,SIZE,clear));
    assert(!clears && p->logo_count==4u);
    for(i=0;i<p->logo_count;i++)put(p->off[i].address,p->off[i].value,4);
    put(p->on[0].address,p->on[0].value,4);
    assert(!lrps2_patch_manager_display_resume(index,LRPS2_PATCH_DISPLAY_AUTO,ram,SIZE,clear));
    assert(!clears);
    for(i=1;i<p->logo_count;i++)assert(read_value(p->off[i].address,4)==p->off[i].value);
    put(p->off[0].address,p->off[0].value,4);
    put(0xfde88u,0,4);
    assert(!lrps2_patch_manager_display_resume(index,LRPS2_PATCH_DISPLAY_AUTO,ram,SIZE,clear));
    assert(!clears);
    for(i=0;i<p->logo_count;i++)assert(read_value(p->off[i].address,4)==p->off[i].value);
    put(0xfde88u,4,4);
    assert(lrps2_patch_manager_display_resume(index,LRPS2_PATCH_DISPLAY_AUTO,ram,SIZE,clear));
    assert(clears==p->logo_count);
    for(i=0;i<p->logo_count;i++)assert(read_value(p->on[i].address,4)==p->on[i].value);
   installs=0;assert(lrps2_patch_manager_display_apply_boot(p->crc,ram,SIZE,checked_install));assert(!installs);
   for(i=0;i<sizeof(corrupt)/sizeof(corrupt[0]);i++)
   {
    uint32_t saved=(uint32_t)read_value(corrupt[i],4);put(corrupt[i],saved^1u,4);
    installs=0;assert(!lrps2_patch_manager_display_apply_boot(p->crc,ram,SIZE,checked_install));assert(!installs);
    assert(!lrps2_patch_manager_display_resume(index,LRPS2_PATCH_DISPLAY_AUTO,ram,SIZE,clear));put(corrupt[i],saved,4);
   }
   lrps2_patch_manager_output_request(output?LRPS2_DISPLAY_OUTPUT_VESA:LRPS2_DISPLAY_OUTPUT_CABLE);
   lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO);
   assert(!lrps2_patch_manager_display_resume(index,LRPS2_PATCH_DISPLAY_AUTO,ram,SIZE,clear));
   lrps2_patch_manager_output_request(output?LRPS2_DISPLAY_OUTPUT_CABLE:LRPS2_DISPLAY_OUTPUT_VESA);
   lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO);
   /* The receiver/floor clamp must accept the expanded vertical interval.
    * Execute both actual low/high clamp pairs; the old bounds make these
    * cases reject valid progressive geometry and produce a black quad. */
   for(k=0;k<2;k++)for(y=1750;y<2350;y++)
   {
    r[0]=0;r[3]=y;step((uint32_t)read_value(k?0x400a08u:0x400974u,4));
    assert(r[2]==(y<1808u));step((uint32_t)read_value(k?0x400a14u:0x400980u,4));
    assert(r[2]==2288u);
   }
   /* Execute real scalar/direct-context hooks, not a C reimplementation. */
   for(c=0;c<2;c++)for(j=0;j<2;j++)for(t=0;t<4;t++)for(y=0;y<448;y++)
   {
    b=packet(BASE,&xyz[t],1,1,j);at=16+(j?2:4);put(BASE+at,0x7900+8*y,2);memcpy(expected,ram+BASE,b);
    v=(2*(0x7900+8*y)-0x8000)&65535;memcpy(expected+at,&v,2);
    run(c,BASE+b);assert(!memcmp(expected,ram+BASE,b));
   }
   for(c=0;c<2;c++)for(t=0x40;t<=0x41;t++)for(y=0;y<224;y++)
   {
    b=packet(BASE,ad,1,1,0);put(BASE+16,639u<<16,4);put(BASE+20,(uint32_t)(y|(223u<<16)),4);put(BASE+24,t,8);
    memcpy(expected,ram+BASE,b);v=(2*y+16)|(463u<<16);memcpy(expected+20,&v,4);
    run(c,BASE+b);assert(!memcmp(expected,ram+BASE,b));
   }
   for(t=0;t<128;t++)
   {
    if(t==4||t==5||t==12||t==13||t==0x40||t==0x41)continue;
    b=packet(BASE,ad,1,1,0);put(BASE+16,0x0000008000000044ULL,8);put(BASE+24,t,8);
    memcpy(expected,ram+BASE,b);run(t&1,BASE+b);assert(!writes&&!memcmp(expected,ram+BASE,b));
   }
   /* Real fade source XY values must cover the complete progressive output. */
   for(k=0;k<8;k++)
   {
    static const uint32_t fade[8]={0x4fcd30u,0x4fcd40u,0x4fcd50u,0x4fcd60u,0x4fcd78u,0x4fcd88u,0x4fcd98u,0x4fcda8u};
    uint32_t xy=(uint32_t)read_value(fade[k]+(rev?0x480u:0u),4);
    b=packet(BASE,ad,1,1,0);put(BASE+16,xy,4);put(BASE+24,5u,8);run(k&1,BASE+b);
    assert(read_value(BASE+18,2)==((k%4<2)?0x7100u:0x8f00u));
   }
   b=packet(BASE,xyz,4,1,0);b+=packet(BASE+b,ad,1,1,0);memcpy(expected,ram+BASE,b);run(0,BASE+b-16);assert(!writes&&!memcmp(expected,ram+BASE,b));
  }
  /* Occupied helper padding rejects a fresh boot before its first write. */
  original(p);put(0xf07fcu,1u,4);installs=0;
  assert(!lrps2_patch_manager_display_apply_boot(p->crc,ram,SIZE,checked_install));assert(!installs);
 }
 puts("earlyjpdisplay: guarded ownership/resume, both real UI ABIs, field/scissor/fades and preserved blend registers passed");return 0;
}
