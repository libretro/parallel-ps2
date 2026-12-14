#include <assert.h>
#include <stdio.h>
#include "../../pcsx2/GS/Renderers/Common/GSSpriteGrid.h"
static union gs_vertex vertices[560];
static uint16_t indices[560];
static void grid(unsigned width, unsigned height, unsigned offset)
{
 unsigned x, y, i, edge;
 memset(vertices, 0, sizeof(vertices));
 for (y = 0; y < 14; y++) for (x = 0; x < 20; x++)
 {
  i = (y * 20 + x) * 2;
  for (edge = 0; edge < 2; edge++)
  {
   struct gs_vertex_fields *p = &vertices[i + edge].f;
   p->XYZ.X = (uint16_t)(((x + edge) * 32 * 16 * width + 320) / 640 + 30000);
   p->XYZ.Y = (uint16_t)(((y + edge) * 16 * 16 * height + 112) / 224 + 30000);
   p->U = (uint16_t)((x + edge) * 32 * 16 + offset);
   p->V = (uint16_t)((y + edge) * 16 * 16 + offset);
   p->RGBAQ.A = 64;
   p->RGBAQ.Q = 1.0f;
   indices[i + edge] = i + edge;
  }
 }
}
int main(void)
{
 unsigned width, height, offset, i;
 union gs_vertex saved;
 for (width = 640; width <= 720; width += 80)
 for (height = 224; height <= 480; height += 256)
 for (offset = 0; offset <= 16; offset += 16)
 {
  grid(width, height, offset);
  assert(gs_sprite_grid(vertices, indices, 560));
  for (i = 0; i < 560; i++)
  {
   saved = vertices[i];
   vertices[i].f.XYZ.X += 2; assert(!gs_sprite_grid(vertices, indices, 560)); vertices[i] = saved;
   vertices[i].f.XYZ.Y += 2; assert(!gs_sprite_grid(vertices, indices, 560)); vertices[i] = saved;
   vertices[i].f.U++; assert(!gs_sprite_grid(vertices, indices, 560)); vertices[i] = saved;
   vertices[i].f.V++; assert(!gs_sprite_grid(vertices, indices, 560)); vertices[i] = saved;
   vertices[i].f.RGBAQ.A++; assert(!gs_sprite_grid(vertices, indices, 560)); vertices[i] = saved;
   vertices[i].f.XYZ.Z++; assert(!gs_sprite_grid(vertices, indices, 560)); vertices[i] = saved;
   vertices[i].f.FOG++; assert(!gs_sprite_grid(vertices, indices, 560)); vertices[i] = saved;
   indices[i] ^= 1; assert(!gs_sprite_grid(vertices, indices, 560)); indices[i] = i;
  }
  assert(!gs_sprite_grid(vertices, indices, 558));
  assert(!gs_sprite_grid(vertices, indices, 40));
  assert(!gs_sprite_grid(vertices, indices, 2));
 }
 puts("spritegrid: affine covers and every-vertex corruption controls passed");
 return 0;
}
