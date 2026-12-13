/* Forty-eight palettes, two identical sweeps. The 16-entry window
 * decodes the same index texture 96 times; 64 entries need only 48.
 * All pixels have a closed-form oracle, independent of another core. */
#define main swdraw_embedded_main
#include "../swdraw/main.c"
#undef main
#include <assert.h>
#include <stdint.h>
static void rr_palette_working_set(int history)
{
 unsigned i,j,pass;
 stream_image(0x1800,2,20,0,0,64,64,128);
 for(i=0;i<128;i++)qw(0x11111111u,0x11111111u,0x11111111u,0x11111111u);
 for(i=0;i<48;i++) {
  unsigned v=0x80000000u | ((i+1)*0x010101u);
  stream_image(0x2000+i*4,1,0,0,0,8,2,4);
  for(j=0;j<4;j++)qw(v,v,v,v);
 }
 if(history) {
  stream_image(0x1900,2,19,0,0,64,64,256);
  for(i=0;i<256;i++)qw(0x11111111u,0x11111111u,0x11111111u,0x11111111u);
  stream_image(0x2400,1,0,0,0,16,16,64);
  for(i=0;i<64;i++)qw(0x80808080u,0x80808080u,0x80808080u,0x80808080u);
 }
 stream_draw_setup(2+2*48*6+(history?12:0),0);
 qw((1u<<16)|(1u<<17),0,GS_TEST_1,0);qw(0,0,GS_TEX1_1,0);
 for(pass=0;pass<2;pass++) {
  if(history && pass==1) {
   qw(0x1900|(2u<<14)|(19u<<20)|(6u<<26)|(2u<<30),1u|(1u<<2)|(1u<<3)|(0x2400u<<5)|(1u<<29),GS_TEX0_1,0);
   qw(6|0x10|0x100,0,GS_PRIM,0);qw(0,0,GS_UV,0);
   qw((unsigned)XY(0,64),0,GS_XYZ2,0);qw((64u<<4)|((64u<<4)<<16),0,GS_UV,0);qw((unsigned)XY(16,80),0,GS_XYZ2,0);
  }
  for(i=0;i<48;i++) {
   unsigned cbp=0x2000+i*4;
   qw(0x1800|(2u<<14)|(20u<<20)|(6u<<26)|(2u<<30),1u|(1u<<2)|(1u<<3)|(cbp<<5)|(1u<<29),GS_TEX0_1,0);
   qw(6|0x10|0x100,0,GS_PRIM,0);qw(0,0,GS_UV,0);
   qw((unsigned)XY((i%24)*16,(i/24)*16),0,GS_XYZ2,0);
   qw((64u<<4)|((64u<<4)<<16),0,GS_UV,0);
   qw((unsigned)XY((i%24)*16+16,(i/24)*16+16),0,GS_XYZ2,0);
  }
 }
 if(history) {
  /* No reload: entry17 must retain the full palette's128, even after
   * each 16-colour update changed entries0..15. */
  qw(0x1900|(2u<<14)|(19u<<20)|(6u<<26)|(2u<<30),1u|(1u<<2)|(1u<<3)|(0x2400u<<5),GS_TEX0_1,0);
  qw(6|0x10|0x100,0,GS_PRIM,0);qw(0,0,GS_UV,0);
  qw((unsigned)XY(16,64),0,GS_XYZ2,0);qw((64u<<4)|((64u<<4)<<16),0,GS_UV,0);qw((unsigned)XY(32,80),0,GS_XYZ2,0);
 }
 kick(0,s_qw_count,0);s_run_frames=40;
}
int main(int argc, char **argv)
{
 int history=argc==3 && !strcmp(argv[1],"--history");
 if((argc==2 || history) && !strcmp(argv[argc-1],"--expect")) {
  uint64_t hash=UINT64_C(14695981039346656037);
  unsigned x,y,c;
  for(y=0;y<448;y++) for(x=0;x<640;x++) {
   unsigned v=(x<384 && y<32)?1+x/16+(y/16)*24:0;
   if(history && x<32 && y>=64 && y<80)v=128;
   for(c=0;c<3;c++) hash=(hash^v)*UINT64_C(1099511628211);
  }
  printf("640x448:%016llx\n",(unsigned long long)hash);return 0;
 }
 if(argc!=2 && !history) {fprintf(stderr,"usage: fixture <bios> | --expect\n");return 1;}
 rr_palette_working_set(history);assert(s_qw_count<SL_MAX_QW);
 return sl_write_bios(argv[argc-1])?0:1;
}
