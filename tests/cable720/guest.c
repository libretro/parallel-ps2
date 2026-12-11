#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SIZE 0x1000000u
#define BASE 0x006e0000u
#include "../../patch_manager/patch_manager.h"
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
/* Resolve the actual patched floating floor planes, including the
 * signed LWC1 displacement into the owned constant slot. */
static void floor_planes(void)
{
 static const uint32_t lower[] = {0x3405c4u,0x3407b0u};
 static const uint32_t upper[] = {0x3405ccu,0x340814u};
 static const unsigned fp[] = {22,21};
 unsigned i;
 uint32_t w, bits, address;
 float value;
 for(i=0;i<2;i++)
 {
  w=(uint32_t)read_value(lower[i],4);
  assert(w>>26==15 && ((w>>16)&31u)==1);
  step(w);bits=(uint32_t)r[1];memcpy(&value,&bits,4);
  assert(value==2048.0f-720.0f/2.0f);
  step((uint32_t)read_value(upper[i],4));
  w=(uint32_t)read_value(upper[i]+4u,4);
  assert(w>>26==49 && ((w>>16)&31u)==fp[i]);
  address=(uint32_t)r[(w>>21)&31u]+(uint32_t)(int32_t)(int16_t)w;
  assert(address==0xfde84u);
  bits=(uint32_t)read_value(address,4);memcpy(&value,&bits,4);
  assert(value==2048.0f+720.0f/2.0f);
 }
}
static void movie(unsigned profile)
{
 uint64_t saved[32];
 uint32_t target, w;
 unsigned i, width;
 target=profile>=2?0x39e010u:profile==1?0x39d4f8u:0x39d580u;
 for(width=0;width<=1024;width+=8)
 {
  for(i=0;i<32;i++)r[i]=0x12340000u+i;
  r[0]=0;r[19]=width;memcpy(saved,r,sizeof(r));
  step((uint32_t)read_value(0xfdff0u,4));
  step((uint32_t)read_value(0xfdff4u,4));
  w=(uint32_t)read_value(0xfdff8u,4);
  assert(w>>26==2 && (w&0x3ffffffu)*4u==target);
  step((uint32_t)read_value(0xfdffcu,4));
  assert(r[10]==width*9u/8u);
  for(i=0;i<32;i++)if(i!=10)assert(r[i]==saved[i]);
 }
}
static unsigned packet(uint32_t a,const unsigned* types,unsigned nr,unsigned loops,unsigned flag)
{
 uint64_t regs=0,tag;unsigned i,bytes=flag?8:16;
 for(i=0;i<nr;i++)regs|=(uint64_t)types[i]<<(i*4);
 tag=(uint64_t)loops|0x8000u|((uint64_t)flag<<58)|((uint64_t)(nr&15)<<60);put(a,tag,8);put(a+8,regs,8);
 for(i=0;i<nr*loops;i++) { put(a+16+i*bytes,0x7654321071006c00ULL,8);if(!flag)put(a+24+i*bytes,0x1122334455667788ULL,8); }
 return (16+nr*loops*bytes+15)&~15u;
}
static unsigned expected_x(unsigned x)
{
 int32_t n=9*(int32_t)x-32768;
 int32_t q=n>=0?n/8:-((7-n)/8);
 return (unsigned)q&65535u;
}
/* Independent register-layout oracle: only X and Z may change. */
static void depth_oracle(unsigned char* d, unsigned type, unsigned packed)
{
 uint32_t old, z, value;
 unsigned at = packed ? 8u : 4u;
 memcpy(&old, d + at, 4);
 z = packed && !(type & 1u) ? (old >> 4) & 0xFFFFFFu :
  !(type & 1u) ? old & 0xFFFFFFu : old;
 if (z > 65535u) z = 65535u;
 value = (z << 8) | (z >> 8);
 if (packed && !(type & 1u)) value = (old & 0xF000000Fu) | (value << 4);
 else if (!(type & 1u)) value |= old & 0xFF000000u;
 memcpy(d + at, &value, 4);
}
static void install(uint32_t a, uint32_t v) { put(a, v, 4); }
int main(void)
{
 static const unsigned types[7]={0,7,1,3,5,3,13};
 static const unsigned setup[1]={14};
 static const unsigned packed[5]={14,14,1,4,12};
 unsigned char expected[1024],before[1024];unsigned bytes,i,j,c,x,p;
 static const uint32_t crcs[] = {0x67454c1eu,0xe84c9242u,0x0dd8941cu,0xd07e8f35u};
 for(p=0;p<4;p++) {
 engine=p>=2?0x8c1210u:p==1?0x8bd210u:0x8bd310u;
 dispatch0=p>=2?0x39a010u:p==1?0x3994f8u:0x399580u;
 dispatch1=p>=2?0x39a0e0u:p==1?0x3995c8u:0x399650u;
 memset(ram,0,sizeof(ram));
 lrps2_patch_manager_display_profile(crcs[p]);
 lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);
 lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO);
 assert(lrps2_patch_manager_display_apply_boot(crcs[p],ram,sizeof(ram),install));
 movie(p);
 floor_planes();
 for(c=0;c<2;c++)for(j=0;j<2;j++) {
  memset(ram+BASE,0xa5,1024);bytes=packet(BASE,setup,1,1,0);bytes+=packet(BASE+bytes,types,7,3,j);
  memcpy(expected,ram+BASE,bytes);
  for(i=0;i<21;i++)if(i%7==4 || i%7==6) {
   unsigned at=32+16+i*(j?8:16);x=(unsigned)read_value(BASE+at,2);x=expected_x(x);memcpy(expected+at,&x,2);
  }
  run(c,BASE+bytes);assert(writes==6 && !memcmp(ram+BASE,expected,bytes));
 }
 /* Pause gradients have ten registers; XYZ in descriptor nibble eight
  * must be transformed too. All sixteen descriptor nibbles are live. */
 for(c=0;c<2;c++)for(j=0;j<2;j++) {
  static const unsigned wide_types[16]={0,1,4,1,4,1,4,1,4,14,5,3,12,1,13,15};
  unsigned nr;
  for(nr=10;nr<=16;nr+=6) {
   bytes=packet(BASE,wide_types,nr,2,j);memcpy(expected,ram+BASE,bytes);
   for(i=0;i<nr*2;i++)if((wide_types[i%nr]&6u)==4u) {
    unsigned at=16+i*(j?8:16);x=expected_x((unsigned)read_value(BASE+at,2));memcpy(expected+at,&x,2);
   }
   run(c,BASE+bytes);assert(!memcmp(ram+BASE,expected,bytes));
  }
 }
 for(x=0;x<65536;x++) {
  bytes=packet(BASE,packed,5,1,0);put(BASE+16+3*16,x,2);put(BASE+16+4*16,x,2);run(x&1,BASE+bytes);
  assert(read_value(BASE+16+3*16,2)==expected_x(x));assert(read_value(BASE+16+4*16,2)==expected_x(x));assert(writes==2);
 }
 bytes=packet(BASE,types,7,1,1);memcpy(before,ram+BASE,bytes);run(0,BASE+bytes-16);assert(!writes && !memcmp(ram+BASE,before,bytes));
 run(1,BASE-16);assert(!writes);run(1,BASE+1025);assert(!writes);
 /* The validation pass prevents an incomplete later tag from changing
  * an earlier valid primitive. */
 bytes=packet(BASE,types,7,1,1);bytes+=packet(BASE+bytes,packed,5,1,0);memcpy(before,ram+BASE,bytes);run(0,BASE+bytes-16);assert(!writes && !memcmp(ram+BASE,before,bytes));
 /* A zero-loop control tag followed by a real sprite is also valid. */
 bytes=packet(BASE,setup,1,0,0);bytes+=packet(BASE+bytes,types,7,1,1);run(0,BASE+bytes);assert(writes==2);
 }
 /* Depth promotion preserves UI ordering and all non-Z packet fields,
  * including PACKED XYZF's padding, fog and ADC. VESA only changes Z. */
 for(p=0;p<4;p++) {
  static const unsigned xyz[4]={4,5,12,13};
  unsigned output, mode;
  engine=p>=2?0x8c1210u:p==1?0x8bd210u:0x8bd310u;
  dispatch0=p>=2?0x39a010u:p==1?0x3994f8u:0x399580u;
  dispatch1=p>=2?0x39a0e0u:p==1?0x3995c8u:0x399650u;
  lrps2_patch_manager_display_profile(crcs[p]);
  for(output=0;output<2;output++)for(mode=2;mode<=3;mode++) {
   lrps2_patch_manager_output_request(output?LRPS2_DISPLAY_OUTPUT_CABLE:LRPS2_DISPLAY_OUTPUT_VESA);
   lrps2_patch_manager_display_latch((int)mode);
   assert(lrps2_patch_manager_display_apply_boot(crcs[p],ram,sizeof(ram),install));
   assert(read_value(0xfde88u,4)==(output?3u:2u));
   /* Execute the real clipping instructions: GS draws content sixteen
    * lines below the logical row coordinates. Keep the viewport exactly
    * four 80-line rows, reaching the inside of the frame at line 475. */
   {
    uint32_t shift = p >= 2 ? 0x1138u : p == 1 ? (uint32_t)-0xa0 : 0u;
    unsigned route;
    for(route=0;route<2;route++) {
     r[30]=139u;r[6]=0;r[17]=0;
     step((uint32_t)read_value((route?0x3dcd04u:0x3dccdcu)+shift,4));
     step((uint32_t)read_value(0x3dcd90u+shift,4));
     assert(r[6]==155u && r[17]==r[6]+4u*80u);
    }
   }

   for(c=0;c<2;c++)for(j=0;j<2;j++) {
    bytes=packet(BASE,xyz,4,2,j);memcpy(expected,ram+BASE,bytes);
    for(i=0;i<8;i++) {
     unsigned at=16+i*(j?8:16);
     if(output) {x=expected_x((unsigned)read_value(BASE+at,2));memcpy(expected+at,&x,2);}
     depth_oracle(expected+at,xyz[i%4],!j);
    }
    run(c,BASE+bytes);assert(!memcmp(ram+BASE,expected,bytes));
   }
   /* Fade quads use PACKED A+D: its vertex value is raw GS64.
    * Unknown GS addresses and reserved REGLIST A+D stay byte-identical. */
   {
    static const unsigned ids[] = {4,5,12,13,0x14,0x44,1,0x4c};
    static const uint32_t zs[] = {0,0xfff0,0xffff,0x10000,0xffffffffu};
    static const unsigned ad[] = {14};
    unsigned n;
    for(c=0;c<2;c++)for(n=0;n<sizeof(zs)/sizeof(zs[0]);n++) {
     bytes=packet(BASE,ad,1,8,0);
     for(i=0;i<8;i++) {
      unsigned at=16+i*16;
      uint32_t z=zs[n];
      if(!(ids[i]&1u))z=(z&0xffffffu)|0xab000000u;
      put(BASE+at+4,z,4);put(BASE+at+8,ids[i],8);
     }
     memcpy(expected,ram+BASE,bytes);
     for(i=0;i<4;i++) {
      unsigned at=16+i*16;
      if(output) {x=expected_x((unsigned)read_value(BASE+at,2));memcpy(expected+at,&x,2);}
      depth_oracle(expected+at,ids[i],0);
     }
     run(c,BASE+bytes);assert(!memcmp(ram+BASE,expected,bytes));
    }
    bytes=packet(BASE,ad,1,8,1);memcpy(before,ram+BASE,bytes);
    run(0,BASE+bytes);assert(!writes && !memcmp(ram+BASE,before,bytes));
    bytes=packet(BASE,ad,1,8,0);put(BASE+24,5,8);
    memcpy(before,ram+BASE,bytes);run(1,BASE+bytes-16);
    assert(!writes && !memcmp(ram+BASE,before,bytes));
   }
   /* All sixteen-bit depth values, both wire layouts. */
   if(p==0 && mode==2)for(j=0;j<2;j++)for(x=0;x<65536;x++) {
    bytes=packet(BASE,xyz,4,1,j);
    for(i=0;i<4;i++) {
     unsigned at=16+i*(j?8:16)+(j?4:8);
     uint32_t z=x;
     if(!j && !(xyz[i]&1u)) z=(x<<4)|0xA0000005u;
     else if(!(xyz[i]&1u)) z=x|0xAB000000u;
     put(BASE+at,z,4);
    }
    memcpy(expected,ram+BASE,bytes);
    for(i=0;i<4;i++) {
     unsigned at=16+i*(j?8:16);
     if(output) {unsigned want=expected_x((unsigned)read_value(BASE+at,2));memcpy(expected+at,&want,2);}
     depth_oracle(expected+at,xyz[i],!j);
    }
    run(x&1,BASE+bytes);assert(!memcmp(ram+BASE,expected,bytes));
   }
   /* The GS saturates overflowing Z16 inputs; it never wraps their low
    * bits. Cover real HUD values and the full unsigned XYZ2/3 input. */
   {
    static const uint32_t overflow[] = {0x10000u,0x1e401u,0xfe48feu,0xffffeeu,0xffffffu,0xffff0000u,0xffffffffu};
    unsigned n;
    for(n=0;n<sizeof(overflow)/sizeof(overflow[0]);n++)for(j=0;j<2;j++) {
     bytes=packet(BASE,xyz,4,1,j);
     for(i=0;i<4;i++) {
      unsigned at=16+i*(j?8:16)+(j?4:8);
      uint32_t z=overflow[n];
      if(!(xyz[i]&1u)) z=j?(z&0xffffffu)|0xab000000u:((z&0xffffffu)<<4)|0xa0000005u;
      put(BASE+at,z,4);
     }
     memcpy(expected,ram+BASE,bytes);
     for(i=0;i<4;i++) {
      unsigned at=16+i*(j?8:16);
      if(output) {unsigned want=expected_x((unsigned)read_value(BASE+at,2));memcpy(expected+at,&want,2);}
      depth_oracle(expected+at,xyz[i],!j);
     }
     run(n&1,BASE+bytes);assert(!memcmp(ram+BASE,expected,bytes));
    }
   }
   bytes=packet(BASE,xyz,4,1,1);memcpy(before,ram+BASE,bytes);
   run(1,BASE+bytes-16);assert(!writes && !memcmp(ram+BASE,before,bytes));
  }
 }
 puts("cable720 guest: packed/reglist, all XYZ registers, multiple tags/loops, both lists, bounds and preserved callee registers passed");return 0;
}
