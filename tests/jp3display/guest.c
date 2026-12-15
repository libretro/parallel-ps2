#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
#define SIZE 0x2000000u
#define BASE 0x006e0000u

static uint32_t engine, dispatch0, dispatch1;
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
 uint64_t saved[32];uint32_t pc=0xf7800u,w,target;unsigned count,i,op;int branch;
 for(i=0;i<32;i++)r[i]=((uint64_t)0xabc12340u<<32)|(0x98760000u+i);
 r[29]=0x7f0000u;r[0]=0;r[4]=context;r[5]=end;memcpy(saved,r,sizeof(r));writes=0;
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
 assert(r[29]==saved[29]-(context?96u:0u));
 if(context)assert(read_value(0x7effe0u,8)==saved[20]);
}
static unsigned packet(uint32_t a,const unsigned* types,unsigned nr,unsigned loops,unsigned flag)
{
 uint64_t regs=0,tag;unsigned i,bytes=flag?8:16;
 for(i=0;i<nr;i++)regs|=(uint64_t)types[i]<<(i*4);
 tag=(uint64_t)loops|0x8000u|((uint64_t)flag<<58)|((uint64_t)(nr&15)<<60);put(a,tag,8);put(a+8,regs,8);
 for(i=0;i<nr*loops;i++) { put(a+16+i*bytes,0x7654321071006c00ULL,8);if(!flag)put(a+24+i*bytes,0x1122334455667788ULL,8); }
 return (16+nr*loops*bytes+15)&~15u;
}

static void clear(uint32_t a,uint32_t n) {(void)a;(void)n;}
static void install(uint32_t a,uint32_t v) {put(a,v,4);}
int main(void) {
 unsigned char expected[1024];unsigned y,c,j,t,b,at,x,v,flags,output,mode,i;
 static const unsigned xyz[4]={4,5,12,13},ad[1]={14};
 lrps2_patch_manager_display_profile(0x06979f19u);
 lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_VESA);
 lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO);
 assert(lrps2_patch_manager_display_apply_boot(0x06979f19u,ram,sizeof(ram),install));
 assert(read_value(0xfde88,4)==4);
 assert(lrps2_patch_manager_display_resume(6,LRPS2_PATCH_DISPLAY_AUTO,ram,sizeof(ram),clear));
 put(0xf7800,read_value(0xf7800,4)^1,4);
 assert(!lrps2_patch_manager_display_resume(6,LRPS2_PATCH_DISPLAY_AUTO,ram,sizeof(ram),clear));
 put(0xf7800,read_value(0xf7800,4)^1,4);
 assert(lrps2_patch_manager_display_resume(6,LRPS2_PATCH_DISPLAY_AUTO,ram,sizeof(ram),clear));
 for(output=0;output<2;output++)for(mode=1;mode<=3;mode++) {
  lrps2_patch_manager_output_request(output?LRPS2_DISPLAY_OUTPUT_CABLE:LRPS2_DISPLAY_OUTPUT_VESA);
  lrps2_patch_manager_display_latch((int)mode);
  assert(lrps2_patch_manager_display_apply_boot(0x06979f19u,ram,sizeof(ram),install));
  assert(read_value(0xfde88,4)==(4u|(output?1u:0u)|(mode>=2?2u:0u)));
  assert(lrps2_patch_manager_display_resume(6,(int)mode,ram,sizeof(ram),clear));
  {
   static const unsigned site[] = {0x365d2c,0x365d44,0x365e04,0x365e0c};
   static const unsigned original[] = {0x52843,0x24a57900,0x31842,0x24630790};
   static const unsigned fixed[] = {0,0x24a57200,0,0x24630720};
   unsigned mask,j;
   for(j=0;j<4;j++) assert(read_value(site[j],4)==fixed[j]);
   for(mask=1;mask<16;mask++) {
    for(j=0;j<4;j++) put(site[j],(mask&(1u<<j))?original[j]:fixed[j],4);
    if(mask==15) {
     put(0xfde88,read_value(0xfde88,4)^1,4);
     assert(!lrps2_patch_manager_display_resume(6,(int)mode,ram,sizeof(ram),clear));
     for(j=0;j<4;j++) assert(read_value(site[j],4)==original[j]);
     put(0xfde88,read_value(0xfde88,4)^1,4);
    }
    assert(lrps2_patch_manager_display_resume(6,(int)mode,ram,sizeof(ram),clear)==(mask==15));
    for(j=0;j<4;j++)
     assert(read_value(site[j],4)==((mask!=15 && (mask&(1u<<j)))?original[j]:fixed[j]));
   }
  }
  {
   static const unsigned types[1]={14};
   uint32_t vtx,packet_bytes;
   unsigned quad,k;
   uint32_t saved_flags=(uint32_t)read_value(0xfde88u,4);
   engine=0x7e1010;dispatch0=0x397f90;dispatch1=0x398060;
   /* The real fade builder copies source XY into raw A+D XYZ2 and
    * tail-calls the context-1 commit. Execute those installed words. */
   put(0xfde88u,4u|(output?1u:0u),4);
   for(quad=0;quad<2;quad++)for(k=0;k<4;k++) {
    vtx=(uint32_t)read_value((quad?0x43ec68u:0x43ec20u)+k*16u,4);
    packet_bytes=packet(BASE,types,1,1,0);
    put(BASE+16,vtx,4);put(BASE+24,5u,8);
    run(1,BASE+packet_bytes);
    assert(read_value(BASE+18,2)==(k<2?0x7100u:0x8f00u));
    assert(read_value(BASE+16,2)==(k&1u?(output?0x9680u:0x9400u):(output?0x6980u:0x6c00u)));
   }
   put(0xfde88u,saved_flags,4);
  }
  {
   static const uint32_t owners[2]={0x1ee49c0u,0x1ee6040u};
   unsigned owner;
   for(owner=0;owner<2;owner++) {
    put(owners[owner],0x44d80000u,4);put(owners[owner]+16u,0x45140000u,4);
   }
   put(0x5e5b20u,5u,2);put(0x5e6628u,1u,4);
   assert(lrps2_patch_manager_display_resume(6,(int)mode,ram,sizeof(ram),clear));
   assert(read_value(0x5e6628u,4)==0);
   for(owner=0;owner<2;owner++) {
    assert(read_value(owners[owner],4)==(output?0x44d30000u:0x44d80000u));
    assert(read_value(owners[owner]+16u,4)==(output?0x45168000u:0x45140000u));
   }
   put(0x5e5b20u,4u,2);put(0x5e6628u,1u,4);
   assert(lrps2_patch_manager_display_resume(6,(int)mode,ram,sizeof(ram),clear));
   assert(read_value(0x5e6628u,4)==1);
  }
  if(mode==3) {
   static const uint32_t bases[5]={0x5109b8u,0x5109d0u,0x5109e8u,0x510a00u,0x510a18u};
   static const uint32_t blocks[5]={128u,64u,32u,448u,128u};
   uint32_t frame=(uint32_t)read_value(0x45b3e0u,4);
   uint32_t shadow_start=frame&511u, bw=(frame>>16)&63u;
   uint32_t side=output?448u:512u, shadow_end=shadow_start+bw*((side+63u)/64u);
   uint32_t color_end=(output?12u:10u)*15u, resource_end=0;
   uint32_t sampler=((uint32_t)read_value(0x356b94u,4)<<16)|((uint32_t)read_value(0x356ba0u,4)&65535u);
   float scale;uint32_t scale_bits=(uint32_t)read_value(0x3424e4u,4)<<16;
   memcpy(&scale,&scale_bits,4);assert(scale==(float)side);
   assert(((sampler>>14)&63u)==bw && (sampler&16383u)==shadow_start*32u);
   assert(shadow_start>=color_end && shadow_end<=256u);
   assert((uint32_t)read_value(0x45b400u,4)==((side-1u)<<16));
   for(i=0;i<5;i++) {
    uint32_t start=(uint32_t)read_value(bases[i],4),end=start+blocks[i];
    assert(start>=shadow_end*32u && end<=256u*32u);
    if(i)assert(start>=resource_end);
    resource_end=end;
    put(bases[i],start^1u,4);
    assert(!lrps2_patch_manager_display_resume(6,(int)mode,ram,sizeof(ram),clear));
    put(bases[i],start,4);
   }
  }

  put(0x397364,read_value(0x397364,4)^1,4);
  assert(!lrps2_patch_manager_display_resume(6,(int)mode,ram,sizeof(ram),clear));
  put(0x397364,read_value(0x397364,4)^1,4);
 }
 engine=0x7e1010;dispatch0=0x397f90;dispatch1=0x398060;
 for(flags=0;flags<=5;flags++) { if(flags==2||flags==3)continue;put(0xfde88,flags,4);
 for(c=0;c<2;c++)for(j=0;j<2;j++)for(t=0;t<4;t++)for(y=0;y<448;y++) {
 b=packet(BASE,&xyz[t],1,1,j);at=16+(j?2:4);put(BASE+at,0x7900+8*y,2);memcpy(expected,ram+BASE,b);
 if(flags&4){v=(2*(0x7900+8*y)-0x8000)&65535;memcpy(expected+at,&v,2);}
 if(flags&1){x=(unsigned)read_value(BASE+16,2);v=(unsigned)((int)x+(((int)x-32768)>>3))&65535;memcpy(expected+16,&v,2);}
 run(c,BASE+b);assert(!memcmp(expected,ram+BASE,b));
 }
 for(c=0;c<2;c++)for(t=0x40;t<=0x41;t++)for(y=0;y<224;y++) {
 b=packet(BASE,ad,1,1,0);put(BASE+16,639u<<16,4);put(BASE+20,(uint32_t)(y|(223u<<16)),4);put(BASE+24,t,8);memcpy(expected,ram+BASE,b);
 if(flags&4){v=(2*y+16)|(463u<<16);memcpy(expected+20,&v,4);}
 run(c,BASE+b);assert(!memcmp(expected,ram+BASE,b));
 }
 }
 /* GSRegs.h: SCISSOR_1/2 are 0x40/0x41; ALPHA_1 is 0x42.
  * Check every other A+D register, especially both blend registers. */
 put(0xfde88,4,4);
 for(t=0;t<128;t++) {
  if(t==4||t==5||t==12||t==13||t==0x40||t==0x41)continue;
  b=packet(BASE,ad,1,1,0);put(BASE+16,0x0000008000000044ULL,8);put(BASE+24,t,8);
  memcpy(expected,ram+BASE,b);run(t&1,BASE+b);
  assert(!writes&&!memcmp(expected,ram+BASE,b));
 }
 /* Malformed later tag must leave the entire stream unchanged. */
 put(0xfde88,4,4);b=packet(BASE,xyz,4,1,0);b+=packet(BASE+b,ad,1,1,0);memcpy(expected,ram+BASE,b);run(0,BASE+b-16);assert(!writes&&!memcmp(expected,ram+BASE,b));
 puts("JP3 field-Y/scissor guest words: passed");return 0;
}
