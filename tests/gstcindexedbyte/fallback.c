/* The non-batched device path must honor each update's own mask. */
#include <stdio.h>
#include "GS/Renderers/HW/GSTCTargetUpdate.c"
gs_device* g_gs_device_c;
static unsigned count, masks[3];
static void record(unsigned mask) { if(count<3) masks[count]=mask; count++; }
static void masked(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t,
 const gs_rectf* tr, bool r, bool g, bool b, bool a, int shader)
{
 (void)d;(void)s;(void)sr;(void)t;(void)tr;(void)shader;
 record((unsigned)r|((unsigned)g<<1)|((unsigned)b<<2)|((unsigned)a<<3));
}
static void plain(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t,
 const gs_rectf* tr, int shader, bool linear)
{
 (void)d;(void)s;(void)sr;(void)t;(void)tr;(void)shader;(void)linear;record(15);
}
int main(void)
{
 static gs_device dev;
 struct gs_device_ops ops;
 gs_multi_stretch_rect rects[3];
 memset(&ops,0,sizeof(ops));memset(rects,0,sizeof(rects));
 ops.stretch_rect=plain;ops.stretch_rect_mask=masked;
 dev.m_ops=&ops;g_gs_device_c=&dev;
 rects[0].wmask.wrgba=2;rects[1].wmask.wrgba=15;rects[2].wmask.wrgba=8;
 tc_draw(rects,3,NULL,GS_SHADER_CONVERT_COPY);
 if(count!=3||masks[0]!=2||masks[1]!=15||masks[2]!=8) {puts("FAIL per-rectangle masks");return 1;}
 puts("per-rectangle fallback masks: PASS");return 0;
}
