/* Reuse the synthetic BIOS/GIF emitter; no disc content is involved. */
#define main swdraw_fixture_main
#include "../swdraw/main.c"
#undef main
int main(int argc, char** argv)
{
 static const unsigned colour[4] = {0x800000ffu,0x8000ff00u,0x80ff0000u,0x80ffffffu};
 unsigned i, x, y;
 if(argc!=3 && argc!=4)return 2;
 s_smode1_hi=0x17u;s_smode1_lo=0x40410504u;s_smode2=2;
 s_syncv_hi=0x00c78000u;s_syncv_lo=0x01e00009u;
 if(argc==4 && atoi(argv[3])==483) {s_syncv_hi=0x00c78c00u;s_syncv_lo=0x01e00006u;}
 s_disp_fbw=12;s_disp_dh=479;s_disp_dw=1439;
 s_disp_dx=232;s_disp_dy=35;s_disp_magh=1;
 if(atoi(argv[2])>=2) {s_pmode=atoi(argv[2])==2?0x66u:0xff27u;s_circuit2=1;s_disp2_fbp=0;}
 ad_common();
 ad(GS_FRAME_1,0,12ul<<16);
 ad(GS_SCISSOR,479ul<<16,719ul<<16);
 ad(GS_PRIM,0,6);
 for(i=0;i<4;i++) {
  x=(i&1)*360;y=(i>>1)*240;
  ad(GS_RGBAQ,0x3f800000u,colour[i]);
  ad(GS_XYZ2,0,XY(x,y));
  ad(GS_XYZ2,0,XY(x+360,y+240));
 }
 return sl_write_bios(argv[1])?0:1;
}
