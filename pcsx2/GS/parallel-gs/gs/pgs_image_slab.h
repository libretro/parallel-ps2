/* Bounded index for reusable Vulkan images. One render-thread owner.
 * Handles remain with GSRenderer; this C89 index owns no GPU resources. */
#ifndef PGS_IMAGE_SLAB_H
#define PGS_IMAGE_SLAB_H
#include <stdint.h>
#include <string.h>
#define PGS_IMAGE_SLAB_BUCKETS 64u
#define PGS_IMAGE_SLAB_SLOTS 4096u
#define PGS_IMAGE_SLAB_NONE 0xffffu
struct pgs_image_slab_slot {
 uint32_t width, height, levels, layers;
 uint16_t next, prev, newer, older;
};
struct pgs_image_slab_index {
 struct pgs_image_slab_slot slots[PGS_IMAGE_SLAB_SLOTS];
 uint16_t heads[PGS_IMAGE_SLAB_BUCKETS];
 uint16_t free_slots[PGS_IMAGE_SLAB_SLOTS];
 unsigned free_count;
 uint16_t oldest, newest;
};
static unsigned pgs_image_slab_bucket(uint32_t w, uint32_t h, uint32_t m, uint32_t l)
{
 uint32_t v = w * 0x9e3779b1u ^ h * 0x85ebca6bu ^ m * 0xc2b2ae35u ^ l;
 v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15;
 return v & (PGS_IMAGE_SLAB_BUCKETS - 1u);
}
static void pgs_image_slab_reset(struct pgs_image_slab_index *p)
{
 unsigned i;
 for (i = 0; i < PGS_IMAGE_SLAB_BUCKETS; ++i) p->heads[i] = PGS_IMAGE_SLAB_NONE;
 for (i = 0; i < PGS_IMAGE_SLAB_SLOTS; ++i) p->free_slots[i] = (uint16_t)i;
 p->free_count = PGS_IMAGE_SLAB_SLOTS;
 p->oldest = p->newest = PGS_IMAGE_SLAB_NONE;
}
static void pgs_image_slab_unlink(struct pgs_image_slab_index *p, unsigned id)
{
 struct pgs_image_slab_slot *s = &p->slots[id];
 unsigned bucket = pgs_image_slab_bucket(s->width, s->height, s->levels, s->layers);
 if (s->prev != PGS_IMAGE_SLAB_NONE) p->slots[s->prev].next = s->next;
 else p->heads[bucket] = s->next;
 if (s->next != PGS_IMAGE_SLAB_NONE) p->slots[s->next].prev = s->prev;
 if (s->older != PGS_IMAGE_SLAB_NONE) p->slots[s->older].newer = s->newer;
 else p->oldest = s->newer;
 if (s->newer != PGS_IMAGE_SLAB_NONE) p->slots[s->newer].older = s->older;
 else p->newest = s->older;
}
/* Newest exact match first. A taken slot is free before the next give. */
static unsigned pgs_image_slab_take(struct pgs_image_slab_index *p,
 uint32_t w, uint32_t h, uint32_t m, uint32_t l)
{
 unsigned id = p->heads[pgs_image_slab_bucket(w,h,m,l)];
 while (id != PGS_IMAGE_SLAB_NONE) {
  struct pgs_image_slab_slot *s = &p->slots[id];
  if (s->width == w && s->height == h && s->levels == m && s->layers == l) {
   pgs_image_slab_unlink(p,id);
   p->free_slots[p->free_count++] = (uint16_t)id;
   return id;
  }
  id = s->next;
 }
 return PGS_IMAGE_SLAB_NONE;
}
/* Only a globally full pool evicts, oldest first. The caller releases the
 * evicted handle in this slot before assigning its new handle. */
static unsigned pgs_image_slab_give(struct pgs_image_slab_index *p,
 uint32_t w, uint32_t h, uint32_t m, uint32_t l, int *evicted)
{
 unsigned id, bucket;
 struct pgs_image_slab_slot *s;
 *evicted = p->free_count == 0;
 if (*evicted) { id = p->oldest; pgs_image_slab_unlink(p,id); }
 else id = p->free_slots[--p->free_count];
 bucket = pgs_image_slab_bucket(w,h,m,l);
 s = &p->slots[id]; s->width=w; s->height=h; s->levels=m; s->layers=l;
 s->prev=PGS_IMAGE_SLAB_NONE; s->next=p->heads[bucket];
 if (s->next != PGS_IMAGE_SLAB_NONE) p->slots[s->next].prev=(uint16_t)id;
 p->heads[bucket]=(uint16_t)id;
 s->older=p->newest; s->newer=PGS_IMAGE_SLAB_NONE;
 if (p->newest != PGS_IMAGE_SLAB_NONE) p->slots[p->newest].newer=(uint16_t)id;
 else p->oldest=(uint16_t)id;
 p->newest=(uint16_t)id;
 return id;
}
#endif
