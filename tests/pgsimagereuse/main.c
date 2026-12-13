#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include "pgs_image_slab.h"
static struct pgs_image_slab_index pool;
struct model_slot { uint32_t w,h,m,l,age; int live; };
static struct model_slot model[PGS_IMAGE_SLAB_SLOTS];
static uint32_t rng=1;
static uint32_t random_value(void) { rng=rng*1664525u+1013904223u; return rng; }
int main(void)
{
 unsigned i,j,id,expected,live=0; int evicted; uint32_t age=0;
 pgs_image_slab_reset(&pool);
 /* One shape may use every existing slot, rather than only 64. */
 for(i=0;i<PGS_IMAGE_SLAB_SLOTS;i++) {
  id=pgs_image_slab_give(&pool,1024,1024,1,1,&evicted);
  assert(id<PGS_IMAGE_SLAB_SLOTS && !evicted);
 }
 for(i=0;i<PGS_IMAGE_SLAB_SLOTS;i++)
  assert(pgs_image_slab_take(&pool,1024,1024,1,1)!=PGS_IMAGE_SLAB_NONE);
 assert(pgs_image_slab_take(&pool,1024,1024,1,1)==PGS_IMAGE_SLAB_NONE);
 pgs_image_slab_reset(&pool);
 for(i=0;i<20000;i++) {
  uint32_t w=1u<<(random_value()%11u),h=1u<<(random_value()%11u);
  uint32_t m=1u+random_value()%5u,l=1u+random_value()%3u;
  if(i<PGS_IMAGE_SLAB_SLOTS+100 || (random_value()&3u)!=0) {
   expected=PGS_IMAGE_SLAB_NONE;
   if(live==PGS_IMAGE_SLAB_SLOTS) {
    uint32_t oldest=0xffffffffu;
    for(j=0;j<PGS_IMAGE_SLAB_SLOTS;j++) if(model[j].live && model[j].age<oldest) {oldest=model[j].age;expected=j;}
   }
   id=pgs_image_slab_give(&pool,w,h,m,l,&evicted);
   assert(id<PGS_IMAGE_SLAB_SLOTS);
   assert(evicted==(live==PGS_IMAGE_SLAB_SLOTS));
   if(evicted) assert(id==expected); else {assert(!model[id].live);live++;}
   model[id].w=w;model[id].h=h;model[id].m=m;model[id].l=l;model[id].age=++age;model[id].live=1;
  } else {
   uint32_t newest=0;
   expected=PGS_IMAGE_SLAB_NONE;
   for(j=0;j<PGS_IMAGE_SLAB_SLOTS;j++)
    if(model[j].live && model[j].w==w && model[j].h==h && model[j].m==m && model[j].l==l && model[j].age>newest) {newest=model[j].age;expected=j;}
   id=pgs_image_slab_take(&pool,w,h,m,l);assert(id==expected);
   if(id!=PGS_IMAGE_SLAB_NONE) {model[id].live=0;live--;}
  }
  assert(pool.free_count+live==PGS_IMAGE_SLAB_SLOTS);
 }
 pgs_image_slab_reset(&pool);
 assert(pool.free_count==PGS_IMAGE_SLAB_SLOTS && pool.oldest==PGS_IMAGE_SLAB_NONE);
 puts("pgsimagereuse: concentrated shapes, exact keys, newest reuse, global eviction, reset and 20000 model operations: ok");
 return 0;
}
