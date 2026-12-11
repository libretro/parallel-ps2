/* Execute the original USA integer visibility blocks with the real
 * Patch Manager overlays. The rectangle oracle is independent of MIPS. */
#include <stdio.h>
#include <string.h>
#include "patch_manager/patch_manager.h"
static unsigned checks, failures;
static int cable, left, right;
#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) printf("tttdisplayclip line %d: %s\n", __LINE__, #c); } } while (0)
static const uint32_t point_words[] = {
 0x8FA40080u,
 0x28826C00u,
 0x1440000Du,
 0x28C26C00u,
 0x8FA30084u,
 0x28627200u,
 0x14400009u,
 0x28C26C00u,
 0x34029400u,
 0x0044102Au,
 0x14400005u,
 0x28C26C00u,
 0x34028E00u,
 0x0043102Au,
 0x10400010u,
 0x28C26C00u,
 0x14400096u,
 0x8FA50094u,
 0x28A27200u,
 0x14400094u,
 0xC7A20070u,
 0x34029400u,
 0x0046102Au,
 0x54400091u,
 0x26730001u,
 0x34028E00u,
 0x0045102Au,
 0x5440008Du,
 0x26730001u,
 0x10000003u,
 0x8FA3008Cu,
 0x8FA50094u,
 0x8FA3008Cu,
};
static const uint32_t radius_words[] = {
 0x24037200u,
 0x24026C00u,
 0x00682823u,
 0x00481023u,
 0x34049400u,
 0x34038E00u,
 0x01042021u,
 0x0162102Au,
 0x14400091u,
 0x01031821u,
 0x0145102Au,
 0x1440008Fu,
 0x8F828DF0u,
 0x0089102Au,
 0x1440008Cu,
 0x8F828DF0u,
 0x0067102Au,
 0x14400089u,
 0x8F828DF0u,
};

static void overlay(uint32_t* dst, const uint32_t* src, size_t count, uint32_t start, int mode)
{
 const lrps2_patch_write_t* writes;
 size_t n, i, j;
 const int index = lrps2_patch_manager_find("SLUS-20001", 0x67454C1Eu);
 memcpy(dst, src, count * 4);
 writes = lrps2_patch_manager_display_boot(index, mode, &n);
 for (i = 0; i < count; i++)
  for (j = 0; j < n; j++)
   if (writes[j].address == start + (uint32_t)i * 4u) dst[i] = writes[j].value;
 if(cable && mode) for(i=0;i<count;i++)
  dst[i]=lrps2_patch_manager_display_output_word(start+(uint32_t)i*4u,dst[i]);
}
static uint32_t load(uint32_t address, const int* p)
{
 switch (address) {
 case 0x1080: return (uint32_t)p[0];
 case 0x1084: return (uint32_t)p[1];
 case 0x1090: return (uint32_t)p[2];
 case 0x1094: return (uint32_t)p[3];
 default: return 0; /* unrelated globals/FP registers on rejected paths */
 }
}
static int execute(uint32_t word, uint32_t* r, const int* p)
{
 const unsigned op = word >> 26, rs = (word >> 21) & 31, rt = (word >> 16) & 31, rd = (word >> 11) & 31;
 const int32_t simm = (int16_t)(word & 65535u);
 if (!word) return 1;
 if (op == 9) r[rt] = r[rs] + (uint32_t)simm;
 else if (op == 13) r[rt] = r[rs] | (word & 65535u);
 else if (op == 10) r[rt] = (int32_t)r[rs] < simm;
 else if (op == 35) r[rt] = load(r[rs] + (uint32_t)simm, p);
 else if (op == 49) { /* LWC1: no integer visibility dependency */ }
 else if (!op) {
  const unsigned f = word & 63;
  if (f == 0x21) r[rd] = r[rs] + r[rt];
  else if (f == 0x23) r[rd] = r[rs] - r[rt];
  else if (f == 0x2a) r[rd] = (int32_t)r[rs] < (int32_t)r[rt];
  else return 0;
 } else return 0;
 r[0] = 0;
 return 1;
}
static int run(const uint32_t* code, size_t count, uint32_t start, const int* p, int radius, int pair)
{
 uint32_t r[32], pc = start;
 unsigned steps;
 memset(r, 0, sizeof(r));
 r[29] = 0x1000; r[28] = 0x2000;
 r[6] = (uint32_t)p[2];
 if (!pair) {
  r[11] = (uint32_t)p[0]; r[10] = (uint32_t)p[1];
  r[9] = (uint32_t)p[2]; r[7] = (uint32_t)p[3]; r[8] = (uint32_t)radius;
 }
 for (steps = 0; steps < 128; steps++) {
  uint32_t word, target;
  unsigned op, rs, rt;
  int taken, imm;
  if (pair && (pc == 0x3A91C8u || pc == 0x3A91D0u)) return 1;
  if (pair && pc >= 0x3A93E8u) return 0;
  if (!pair && pc == start + count * 4u) return 1;
  if (!pair && pc >= 0x345F40u) return 0;
  if (pc < start || (pc-start)/4u >= count) return -1;
  word = code[(pc-start)/4u]; op = word >> 26;
  if (op == 4 || op == 5 || op == 21) {
   rs = (word >> 21) & 31; rt = (word >> 16) & 31;
   taken = op == 4 ? r[rs] == r[rt] : r[rs] != r[rt];
   imm = (int16_t)(word & 65535u);
   target = taken ? pc + 4u + (uint32_t)(imm * 4) : pc + 8u;
   if ((taken || op != 21) && ((pc-start)/4u+1u >= count || !execute(code[(pc-start)/4u+1u],r,p))) return -1;
   pc = target;
  } else {
   if (!execute(word,r,p)) return -1;
   pc += 4;
  }
 }
 return -1;
}
static int inside(int x, int y, int top, int bottom)
{
 return x >= left && x <= right && y >= top && y <= bottom;
}
int main(void)
{
 static const int xs[] = {0x6970,0x6980,0x6990,0x6BF0,0x6C00,0x6C10,0x8000,0x93F0,0x9400,0x9410,0x9670,0x9680,0x9690};
 static const int ys[] = {0x70F0,0x7100,0x7110,0x71F0,0x7200,0x7210,0x7FF0,0x8DF0,0x8E00,0x8E10,0x8EF0,0x8F00,0x8F10};
 static const int radii[] = {0,16,128};
 uint32_t points[sizeof(point_words)/4], radial[sizeof(radius_words)/4];
 int mode, p[4], top, bottom, expected;
 unsigned a,b,c,e,z;
 lrps2_patch_manager_display_profile(0x67454c1eu);
 for(cable=0;cable<2;cable++) for (mode=0;mode<4;mode++) {
  lrps2_patch_manager_output_request(cable?LRPS2_DISPLAY_OUTPUT_CABLE:LRPS2_DISPLAY_OUTPUT_VESA);
  lrps2_patch_manager_display_latch(mode);
  left=cable&&mode?0x6980:0x6c00;right=cable&&mode?0x9680:0x9400;
  top=mode?0x7100:0x7200; bottom=mode?0x8F00:0x8E00;
  overlay(points,point_words,sizeof(point_words)/4,0x3A9154u,mode);
  overlay(radial,radius_words,sizeof(radius_words)/4,0x345CD8u,mode);
  for(a=0;a<sizeof(xs)/sizeof(xs[0]);a++) for(b=0;b<sizeof(ys)/sizeof(ys[0]);b++)
   for(c=0;c<sizeof(xs)/sizeof(xs[0]);c++) for(e=0;e<sizeof(ys)/sizeof(ys[0]);e++) {
    p[0]=xs[a];p[1]=ys[b];p[2]=xs[c];p[3]=ys[e];
    expected=inside(p[0],p[1],top,bottom)||inside(p[2],p[3],top,bottom);
    CHECK(run(points,sizeof(point_words)/4,0x3A9154u,p,0,1)==expected);
    for(z=0;z<sizeof(radii)/sizeof(radii[0]);z++) {
     expected=!(p[0]<left-radii[z] || p[1]<top-radii[z] || p[2]>right+radii[z] || p[3]>bottom+radii[z]);
     CHECK(run(radial,sizeof(radius_words)/4,0x345CD8u,p,radii[z],0)==expected);
    }
   }
 }
 printf("tttdisplayclip: %u checks, %u failures (original 448, VESA640 and Cable720 visibility)\n",checks,failures);
 return failures?1:0;
}
