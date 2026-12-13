/* Exact byte coverage, including bytes sharing a target colour word. */
#include <stdio.h>
#include <string.h>
#include "GS/GSPsm.h"
#include "GS/GSTables.h"
#include "GS/GSOffset.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
static unsigned char expected[2 * VM_SIZE], observed[2 * VM_SIZE], valid[2 * VM_SIZE];
static unsigned memory_bytes, calls;
void gs_tc_target_add_dirty(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba)
{
 gs_offset off = gs_offset_make(&gs_psm[psm].info, t->m_base_block, bw, psm);
 int x, y, c;
 calls++;
 for (y = r[1]; y < r[3]; y++)
  for (x = r[0]; x < r[2]; x++)
  {
   gs_pa_memory_helper h;
   u32 a;
   gs_pa_init_for_memory(&h, &off, 0, y, memory_bytes);
   a = gs_pa_value_for_memory(&h, x) * 4;
   for (c = 0; c < 4; c++)
    if (rgba._u32 & (1u << c)) observed[a + c] = 1;
  }
}
int main(void)
{
 static const int rects[][4] = {{248,176,268,216},{228,176,248,216},{184,264,204,304},{164,264,184,304},{0,0,1,1},{15,15,17,17},{0,0,128,64},{3,6,37,29}};
 unsigned test, j;
 int failures = 0;
 gs_tables_init(); gs_psm_init();
 for (test = 0; test < 240; test++)
 {
  gs_tc_target t;
  gs_offset so, to;
  unsigned sbp, sbw, tbw, a;
  int x, y, c, vr[4], random_rect[4];
  const int* r = rects[test % 8];
  if(test >= 48)
  {
   random_rect[0]=(int)((test*37)%470); random_rect[1]=(int)((test*53)%460);
   random_rect[2]=random_rect[0]+1+(int)(test%43); random_rect[3]=random_rect[1]+1+(int)(test%39);
   r=random_rect;
  }
  memory_bytes = test & 1 ? 2 * VM_SIZE : VM_SIZE;
  memset(&t, 0, sizeof(t));
  t.m_base_block = (test / 16) % 3 == 2 ? memory_bytes / 256 - 32 : 6784;
  tbw = (test / 16) % 3 == 1 ? 2 : 1;
  t.m_block_shift = memory_bytes == 2 * VM_SIZE ? 15 : 14;
  t.m_TEX0.PSM = PSMCT32; t.m_TEX0.TBW = tbw;
  t.m_end_block = (t.m_base_block + tbw * 32 * 35 - 1) & (memory_bytes / 256 - 1);
  vr[0]=0; vr[1]=0; vr[2]=(int)tbw*64; vr[3]=1120; memcpy(&t.m_valid,vr,sizeof(vr));
  sbp = t.m_base_block + ((test % 16) >= 8 ? 32 : 0); sbw = 8;
  so = gs_offset_make(&gs_psm[PSMT8].info, sbp, sbw, PSMT8);
  to = gs_offset_make(&gs_psm[PSMCT32].info, t.m_base_block, tbw, PSMCT32);
  memset(expected,0,memory_bytes); memset(observed,0,memory_bytes); memset(valid,0,memory_bytes);
  for (y=0;y<1120;y++)
   for (x=0;x<(int)tbw*64;x++)
   {
    gs_pa_memory_helper h;
    gs_pa_init_for_memory(&h,&to,0,y,memory_bytes);
    a=gs_pa_value_for_memory(&h,x)*4;
    for(c=0;c<4;c++) valid[a+c]=1;
   }
  for(y=r[1];y<r[3];y++)
   for(x=r[0];x<r[2];x++)
   {
    gs_pa_memory_helper h;
    gs_pa_init_for_memory(&h,&so,0,y,memory_bytes);
    a=gs_pa_value_for_memory(&h,x);
    expected[a]=valid[a];
   }
  gs_tc_dirty_rect_by_page(sbp,PSMT8,sbw,&t,r);
  for(j=0;j<memory_bytes;j++)
   if(expected[j]!=observed[j])
   { printf("FAIL case %u byte %u expected %u observed %u\n",test,j,expected[j],observed[j]); failures++;break; }
 }
 printf("indexed byte coverage: %u cases, %u rectangles, %s\n",test,calls,failures?"FAIL":"PASS");
 return failures?1:0;
}
