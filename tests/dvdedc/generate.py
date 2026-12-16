from pathlib import Path
import sys

root = Path(__file__).resolve().parents[2]
source = (Path(sys.argv[2]) if len(sys.argv) > 2 else root / 'pcsx2/CDVD/CDVD.c').read_text()


def body(signature):
    start = source.index(signature)
    return source[start:source.index('\n}\n', start) + 3]


prefix = r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t s32;
typedef int bool;
typedef struct { u8 Main[8192]; } Memory;
static Memory memory;
static Memory *iopMem = &memory;
static const u32 ps2_exposed_iop_ram = 8192;
static struct { s32 BlockSize; u32 CurrentSector, decSet; } cdvd;
static u32 HW_DMA3_BCR_H16, HW_DMA3_BCR_L16, HW_DMA3_CHCR, HW_DMA3_MADR;
static s32 dual;
static u32 layer_start;
static unsigned interrupts, clears, decrypts;
static void dual_info(s32 *type, u32 *start) { *type=dual; *start=layer_start; }
static struct { void (*getDualInfo)(s32*,u32*); } api = {dual_info};
#define CDVD (&api)
static void psxDmaInterrupt(unsigned channel) { assert(channel==3); interrupts++; }
static void clear_memory(u32 address,u32 words)
{ assert(address==1024 && words==(u32)(cdvd.BlockSize/4)); clears++; }
static struct { void (*Clear)(u32,u32); } cpu = {clear_memory};
#define psxCpu (&cpu)
static void mechaDecryptBytes(u32 address,int size)
{ int i; decrypts++; for(i=0;i<size;i++)memory.Main[address+i]^=0xaa; }
'''
helper = body('static u32 cdvdDvdEdc(') if 'static u32 cdvdDvdEdc(' in source else ''
tests = r'''
static u8 input[2352];
static u32 reference(const u8 *data,unsigned bytes)
{
 u32 c=0;unsigned i,b;
 for(i=0;i<bytes;i++)
 {
  c^=(u32)data[i]<<24;
  for(b=0;b<8;b++)c=(c<<1)^((c&0x80000000u)?0x80000011u:0u);
 }
 return c;
}
static u32 footer(const u8 *p)
{return (u32)p[2060]|((u32)p[2061]<<8)|((u32)p[2062]<<16)|((u32)p[2063]<<24);}
static void setup(unsigned size)
{
 unsigned i;
 memset(&memory,0xcc,sizeof(memory));memset(&cdvd,0,sizeof(cdvd));
 for(i=0;i<sizeof(input);i++)input[i]=(u8)(i*29+17);
 cdvd.BlockSize=size;dual=0;layer_start=0;HW_DMA3_BCR_L16=size/4;
 HW_DMA3_BCR_H16=1;HW_DMA3_CHCR=0x01000000;HW_DMA3_MADR=1024;
 interrupts=clears=decrypts=0;
}
static void sector(int direct,s32 type,u32 lsn,u32 start,u32 expected)
{
 u8 *destination;unsigned i;
 setup(2064);dual=type;cdvd.CurrentSector=lsn;layer_start=start;
 destination=memory.Main+1024;
 if(direct)memcpy(destination+12,input,2048);
 assert(cdvdReadSector(direct?NULL:input)==0);
 assert(!memcmp(destination+12,input,2048));
 assert(footer(destination)==expected);
 assert(footer(destination)==reference(destination,2060));
 for(i=4;i<12;i++)assert(!destination[i]);
 assert(memory.Main[1023]==0xcc && memory.Main[1024+2064]==0xcc);
 assert(clears==1 && interrupts==1 && !decrypts);
 assert(HW_DMA3_BCR_H16==0 && HW_DMA3_MADR==1024+2064 && !HW_DMA3_CHCR);
}
int main(void)
{
 unsigned i;
 /* Independent long-polynomial-division values (normal 0x180000011,
  * append32 zero bits, no initial/final XOR). CRC("123456789")=b27ce117.
  * Sector payload byte i=(29*i+17)&255; 8 prefix bytes following ID=0.
  * Header20030000 =>11121fc0;21030000=>4e05c47a;21fcffff=>f3358029. */
#if HAVE_DVD_EDC
 assert(cdvdDvdEdc((const u8*)"123456789",9)==0xb27ce117u);
 assert(cdvdDvdEdc(NULL,0)==0);
 setup(2064);
 for(i=0;i<=sizeof(input);i++)assert(cdvdDvdEdc(input,i)==reference(input,i));
#endif
 sector(0,0,0,0,0x11121fc0u);sector(1,0,0,0,0x11121fc0u);
 sector(0,1,1,1,0x4e05c47au);sector(1,1,1,1,0x4e05c47au);
 sector(0,2,1,1,0xf3358029u);sector(1,2,1,1,0xf3358029u);
 setup(2064);cdvd.decSet=1;
 assert(!cdvdReadSector(input) && decrypts==1);
 assert(footer(memory.Main+1024)==(0x11121fc0u^0xaaaaaaaau));
 setup(2064);HW_DMA3_BCR_H16=0;
 assert(cdvdReadSector(input)==-1 && !clears && interrupts==1);
 assert(memory.Main[1024]==0xcc && !HW_DMA3_CHCR);
 setup(2064);HW_DMA3_CHCR=0;
 assert(cdvdReadSector(input)==-1 && !clears && !interrupts);
 setup(2048);assert(!cdvdReadSector(input));
 assert(!memcmp(memory.Main+1024,input,2048) && memory.Main[1024+2048]==0xcc);
 setup(2368);assert(!cdvdReadSector(input));
 assert(!memcmp(memory.Main+1024,input,2352));
 for(i=2352;i<2368;i++)assert(!memory.Main[1024+i]);
 puts("DVD raw-sector EDC: production DMA body passed");return 0;
}
'''
Path(sys.argv[1]).write_text(prefix + '\n#define HAVE_DVD_EDC ' + str(int(bool(helper))) + '\n'
                             + helper + body('static bool cdvdDmaReady(')
                             + body('static int cdvdReadSector(') + tests)
