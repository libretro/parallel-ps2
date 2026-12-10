/* CPU readback fixture: expected bank comes from the unwrapped block,
 * and the within-bank address from the original four-MiB pixel swizzle. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/HW/GSTCReadback.h"
#include "GS/Renderers/Common/GSTextureBase.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/HW/GSTCPaletteSource.h"
static union { u32 align; u8 bytes[2u * VM_SIZE]; } actual, expected;
static u32 pixels[2048];
static u32 changed[32];
static gs_local_memory mem;
static gs_tc_readback rb;
static gs_download_texture dl;
static gs_download_texture_ops ops;
static unsigned checks, failures, flushes, maps, unmaps;
gs_lm_psm gs_lm_psm_table[64];
retro_log_printf_t log_cb;
/* PE links retain unused GPU entry points. They must never be reached by
 * this CPU-store fixture; a mistaken call fails instead of passing silently. */
gs_device* g_gs_device_c;
gs_vec4i gs_dirty_rect_get(const gs_dirty_rect* d, u32 psm, int align)
{ (void)d; (void)psm; (void)align; abort(); return gs_v4i_set4(0,0,0,0); }
float gs_tc_native_sample(const gs_tc_target* t, int hpo)
{ (void)t; (void)hpo; abort(); return 0.0f; }
void gs_device_recycle(gs_device* dev, gs_texture* t)
{ (void)dev; (void)t; abort(); }
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned fmt, bool clear)
{ (void)dev; (void)w; (void)h; (void)fmt; (void)clear; abort(); return NULL; }

#define CHECK(c) do { checks++; if (!(c)) { failures++; if (failures < 10) printf("readback8 line %d: %s\n",__LINE__,#c); } } while (0)
static void flush(gs_download_texture* t) { (void)t; flushes++; }
static int map(gs_download_texture* t, const gs_texture_rect* r) { (void)t; (void)r; maps++; return 1; }
static void unmap(gs_download_texture* t) { (void)t; unmaps++; }
int main(void)
{
 static const u32 formats[] = {PSMCT32,PSMCT24,PSMCT16,PSMCT16S,PSMZ32,PSMZ24,PSMZ16,PSMZ16S};
 static const u32 bases[] = {0, 16352, 16384, 32736, 32760};
 gs_tc_pending_read p;
 unsigned f, b, x, y, i, pixbytes;
 gs_tables_init(); gs_psm_init(); gs_util_init();
 for (i=0;i<64;i++) gs_lm_psm_table[i].attr=gs_psm[i];
 mem.m_vm8=actual.bytes; mem.m_vm_bytes=2u*VM_SIZE;
 gs_tc_readback_init(&rb); rb.mem=&mem; rb.partial=true;
 ops.flush=flush;ops.map=map;ops.unmap=unmap;dl.m_ops=&ops;
 dl.m_map_pointer=(const u8*)pixels;
 for (f=0;f<sizeof(formats)/sizeof(formats[0]);f++)
  for (b=0;b<sizeof(bases)/sizeof(bases[0]);b++)
  {
   gs_offset off;
   memset(&p,0,sizeof(p));p.dl=&dl;p.TEX0.TBP0=bases[b]&16383u;p.TEX0.TBW=2;p.TEX0.PSM=formats[f];p.base_block=bases[b];
   p.tr[0]=3;p.tr[1]=5;p.tr[2]=67;p.tr[3]=13;p.drc[2]=64;p.drc[3]=8;p.last_draw=77;
   pixbytes=gs_psm[formats[f]].bpp/8u;
   p.write_mask=gs_psm[formats[f]].trbpp==24 ? 0x00ffffffu : 0xffffffffu;
   dl.m_current_pitch=64u*pixbytes+16u;
   for(i=0;i<sizeof(pixels)/sizeof(pixels[0]);i++)pixels[i]=0x12345678u+i*0x1020304u;
   memset(actual.bytes,0xa5,sizeof(actual.bytes));memset(expected.bytes,0xa5,sizeof(expected.bytes));
   off=gs_offset_make(&gs_psm[formats[f]].info,bases[b],2,formats[f]);
   for(y=5;y<13;y++)for(x=3;x<67;x++)
   {
    u32 bn=gs_offset_bn_nowrap(&off,(int)x,(int)y);
    u32 addr=(gs_offset_pa(&off,(int)x,(int)y)&(VM_SIZE/pixbytes-1u))|((bn&16384u)<<(pixbytes==4u?6:7));
    const u8* src=(const u8*)pixels+(y-5u)*dl.m_current_pitch+(x-3u)*pixbytes;
    if(pixbytes==4u){u32 value;memcpy(&value,src,4);((u32*)expected.bytes)[addr]=(0xa5a5a5a5u&~p.write_mask)|(value&p.write_mask);}
    else memcpy(expected.bytes+addr*2u,src,2);
   }
   CHECK(gs_tc_read_store(&rb,&p));
   CHECK(!memcmp(actual.bytes,expected.bytes,sizeof(actual.bytes)));
   CHECK(flushes==maps && maps==unmaps);
  }
 /* Same hardware TEX0, separate physical banks and channel stamps. */
 gs_tc_page_reads_clear(&rb);p.TEX0.U64=0;p.TEX0.TBW=1;p.TEX0.PSM=PSMCT24;
 p.tr[0]=p.tr[1]=0;p.tr[2]=64;p.tr[3]=32;
 gs_tc_page_reads_stamp_at(&rb,&p.TEX0,16384u,p.tr,19,7);
 for(i=0;i<4;i++){CHECK(rb.page_read_draw[i][0]==-1);CHECK(rb.upper_page_read_draw[i][0]==(i<3?19:-1));}
 gs_tc_page_reads_stamp_at(&rb,&p.TEX0,0,p.tr,23,8);
 CHECK(rb.page_read_draw[3][0]==23);CHECK(rb.upper_page_read_draw[3][0]==-1);
 p.base_block=16385u;i=maps;CHECK(!gs_tc_read_store(&rb,&p));CHECK(maps==i);
 /* A restored page is consumed in its own bank, once. */
 memset(changed,0xff,sizeof(changed));
 gs_tc_pages_restored(&rb,changed);
 for(i=0;i<1024;i++)
 {
  CHECK(gs_tc_take_restored_pages(&rb,i*32u,1,PSMCT32,p.tr));
  CHECK(!gs_tc_take_restored_pages(&rb,i*32u,1,PSMCT32,p.tr));
 }
 for(i=0;i<16;i++){CHECK(rb.restored[i]==0);CHECK(rb.upper_restored[i]==0);}
 mem.m_vm_bytes=VM_SIZE;gs_tc_pages_restored(&rb,changed);
 for(i=0;i<16;i++){CHECK(rb.restored[i]==0xffffffffu);CHECK(rb.upper_restored[i]==0);}
 mem.m_vm_bytes=2u*VM_SIZE;
 printf("gstcreadback8: %u checks, %u failures\n",checks,failures);
 return failures?1:0;
}
