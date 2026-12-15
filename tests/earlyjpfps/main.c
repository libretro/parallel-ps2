#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "early_fps.c"
static unsigned char *test_ram;
static unsigned writes;
static void write_test(uint32_t a,uint32_t v){assert(a+4u<=EARLY_RAM_MIN && !(a&3u));memcpy(test_ram+a,&v,4);writes++;}
static void put(uint32_t a,uint32_t v){memcpy(test_ram+a,&v,4);}
int main(int argc,char **argv)
{
 FILE *f;
 const early_fps_profile *p;
 unsigned char *base;
 uint32_t crc,hz,a,v;
 size_t i;
 unsigned before,cases=0,st,hp,mask,loader10000;uint32_t heap;
 assert(argc==2 || argc==3);loader10000=argc==3 && !strcmp(argv[2],"--loader10000");crc=(uint32_t)strtoul(argv[1],NULL,16);p=early_profile(crc);assert(p);hz=90;
 test_ram=(unsigned char*)malloc(EARLY_RAM_MIN);base=(unsigned char*)malloc(EARLY_RAM_MIN);assert(test_ram && base);
 if(argc==3 && !loader10000){f=fopen(argv[2],"rb");assert(f && fread(base,1,EARLY_RAM_MIN,f)==EARLY_RAM_MIN);fclose(f);}
 else {memset(base,0,EARLY_RAM_MIN);for(i=0;i<p->hook_count;i++)memcpy(base+p->hooks[i].address,&p->hooks[i].original,4);for(i=0;i<p->owner_count;i++)memcpy(base+p->owners[i].address,&p->owners[i].original,4);}
 if(loader10000){
  for(i=0;i<sizeof(early_loader_10000_changes)/sizeof(early_loader_10000_changes[0]);i++)memcpy(base+early_loader_10000_changes[i].address,&early_loader_10000_changes[i].value,4);
  for(i=0;i<sizeof(early_loader_10000_tail)/sizeof(early_loader_10000_tail[0]);i++)memcpy(base+early_loader_10000_tail[i].address,&early_loader_10000_tail[i].value,4);
 }
 memcpy(test_ram,base,EARLY_RAM_MIN);
 if(loader10000){
  early_fps_profile incomplete=*p;incomplete.owners=p->owners+1;incomplete.owner_count=p->owner_count-1;
  assert(!early_loader_owner_contract(&incomplete,test_ram));
  /* Independently enumerate the complete two-layout domain, not per-word
   * acceptance. Every hybrid must refuse before any payload write. */
  for(mask=0;mask<256u;mask++){
   for(i=0;i<8u;i++){
    size_t k;uint32_t normal=0;int found=0;
    for(k=0;k<p->owner_count;k++)if(p->owners[k].address==early_loader_10000_changes[i].address){normal=p->owners[k].original;found=1;break;}
    assert(found);put(early_loader_10000_changes[i].address,mask&(1u<<i)?early_loader_10000_changes[i].value:normal);
   }
   assert(lrps2_ttt_early_fps_boot_preflight(crc,0,test_ram,EARLY_RAM_MIN)==(mask==0u || mask==255u));
  }
  for(i=0;i<sizeof(early_loader_10000_tail)/sizeof(early_loader_10000_tail[0]);i++){
   a=early_loader_10000_tail[i].address;v=early_word(test_ram,a);put(a,v^1u);assert(!lrps2_ttt_early_fps_boot_preflight(crc,0,test_ram,EARLY_RAM_MIN));put(a,v);cases++;
  }
  assert(!memcmp(test_ram,base,EARLY_RAM_MIN));assert(!writes);
 }
 assert(lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));
 heap=crc==0x40DA9BB8u?0x748D0u:0x743D0u;
 for(st=0;st<2u;st++)for(hp=0;hp<2u;hp++){
  put(0x416F88u,st?0x3C0501F0u:0x3C050000u);put(0x416F9Cu,st?0x24A50000u:0x24A5FFFFu);
  put(0x416FC0u,hp?(0x3C050000u|(heap>>16)):0x3C050000u);put(0x416FC8u,hp?(0x34A50000u|(heap&0xFFFFu)):0x24A5FFFFu);
  assert(lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));}
 put(0x416F88u,0x3C050000u);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(0x416F9Cu,0x24A5FFFFu);
 put(0x416FC0u,0x3C050000u);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(0x416FC8u,0x24A5FFFFu);
 assert(lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));
 assert(lrps2_ttt_early_fps_boot_preflight(crc,hz,test_ram,EARLY_RAM_MIN));assert(lrps2_ttt_early_fps_boot_preflight(crc,0,test_ram,EARLY_RAM_MIN));
 assert(lrps2_ttt_early_fps_apply(crc,hz,test_ram,EARLY_RAM_MIN,write_test,0));assert(writes);
 assert(lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));
 assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
 assert(!lrps2_ttt_early_fps_state_preflight(crc,0,test_ram,EARLY_RAM_MIN));
 before=writes;assert(lrps2_ttt_early_fps_apply(crc,hz,test_ram,EARLY_RAM_MIN,write_test,0));assert(writes==before);assert(lrps2_ttt_early_fps_boot_preflight(crc,0,test_ram,EARLY_RAM_MIN));
 /* Presentation metadata cannot publish an invalid token or context. */
 for(a=EARLY_PRESENT_READY;a<=0xE716Cu;a+=4u){v=early_word(test_ram,a);put(a,a==0xE716Cu?4u:2u);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));assert(!lrps2_ttt_early_fps_apply(crc,hz,test_ram,EARLY_RAM_MIN,write_test,0));assert(writes==before);put(a,v);}
 /* Full immutable image and every retail hook are independently checked. */
 for(i=0;i<p->image_words;i++){a=0xE1000u+(uint32_t)i*4u;v=early_word(test_ram,a);put(a,v^1u);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(a,v);cases++;}
 for(i=0;i<p->hook_count;i++){a=p->hooks[i].address;v=early_word(test_ram,a);put(a,v^1u);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(a,v);cases++;}
 for(i=0;i<p->owner_count;i++){a=p->owners[i].address;v=early_word(test_ram,a);put(a,v^1u);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(a,v);cases++;}
 assert(writes==before);
 put(p->state,p->magic);put(p->state+4u,hz);put(p->state+20u,1);
 assert(lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));
 /* Phase and movie accumulator must lie on the actual +60 modular orbit. */
 put(p->state+8u,1);put(p->state+12u,0);put(EARLY_ACTIVE,0);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(p->state+8u,0);put(p->state+12u,1);put(EARLY_ACTIVE,1);
 put(EARLY_IRQ_ACC,1);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(EARLY_IRQ_ACC,0);
 put(p->state+8u,hz);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(p->state+8u,0);
 put(p->restores,1);put(p->counts,163);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(p->restores,0);put(p->counts,0);
 put(EARLY_DISPLAY_TAG,4);assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));put(p->movie_field,0x8E020018u);put(p->movie_field+4u,0);assert(lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));
 /* OFF Display resume may restore the pair; typed FPS apply repairs only it. */
 put(EARLY_DISPLAY_TAG,0);put(p->movie_field,0xDC620000u);put(p->movie_field+4u,0x0002137Au);
 assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));before=writes;assert(lrps2_ttt_early_fps_apply(crc,hz,test_ram,EARLY_RAM_MIN,write_test,0));assert(writes==before+2u);assert(lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));
 /* Complete known image + freshly reloaded retail text is boot-only. */
 for(i=0;i<p->hook_count;i++)put(p->hooks[i].address,p->hooks[i].original);
 assert(!lrps2_ttt_early_fps_state_preflight(crc,hz,test_ram,EARLY_RAM_MIN));assert(lrps2_ttt_early_fps_boot_preflight(crc,120,test_ram,EARLY_RAM_MIN));assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,1));assert(lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
 {
  const early_fps_word *hook=&p->hooks[p->hook_count-1u];
  unsigned char *current=(unsigned char*)malloc(EARLY_RAM_MIN);
  assert(current && damage_present(p,test_ram));
  memcpy(current,test_ram,EARLY_RAM_MIN);
  {
   const uint32_t *old=crc==0x40DA9BB8u?legacy_damage_120:legacy_damage_200;
   size_t n=(crc==0x40DA9BB8u?sizeof(legacy_damage_120):sizeof(legacy_damage_200))/4u;
   memset(test_ram+DAMAGE_BEGIN,0,DAMAGE_SCRATCH-DAMAGE_BEGIN);
   for(a=0;a<n;a++)put(DAMAGE_BEGIN+a*4u,old[a]);
   before=writes;
   assert(lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
   assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
   assert(writes==before);
   for(a=DAMAGE_BEGIN;a<DAMAGE_SCRATCH;a+=4u)
   {
    v=early_word(test_ram,a);
    put(a,v^1u);
    assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
    put(a,v);
   }
   memcpy(test_ram,current,EARLY_RAM_MIN);
  }
  before=writes;
  for(a=DAMAGE_BEGIN;a<DAMAGE_SCRATCH;a+=4u)
  {
   v=early_word(test_ram,a);
   put(a,v^1u);
   assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
   assert(!lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
   assert(writes==before);
   put(a,v);
  }
  put(hook->address,hook->original);
  assert(!lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  put(DAMAGE_CALL_SITE,p->image[(DAMAGE_CALL_SITE-0xE1000u)/4u]);
  assert(!lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  memset(test_ram+DAMAGE_BEGIN,0,DAMAGE_END-DAMAGE_BEGIN);
  put(hook->address,hook->patched);
  assert(!lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  assert(writes==before);
  put(hook->address,hook->original);
  assert(lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
  assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  assert(!memcmp(current,test_ram,EARLY_RAM_MIN));
  put(DAMAGE_SCRATCH+4u,1234u);
  before=writes;
  assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  assert(writes==before && early_word(test_ram,DAMAGE_SCRATCH+4u)==1234u);
  free(current);
 }
 put(p->state,p->magic);put(p->state+4u,120);put(p->state+8u,30);put(p->state+12u,0);put(EARLY_ACTIVE,0);assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));put(p->state+8u,0);put(p->state+12u,1);put(EARLY_ACTIVE,1);
 before=writes;assert(!lrps2_ttt_early_fps_apply(crc,0,test_ram,EARLY_RAM_MIN,write_test,0));assert(writes==before);
 for(i=0;i<p->hook_count;i++)put(p->hooks[i].address,p->hooks[i].original);
 assert(lrps2_ttt_early_fps_apply(crc,0,test_ram,EARLY_RAM_MIN,write_test,1));assert(early_zero(test_ram,EARLY_ARENA_BEGIN,EARLY_ARENA_END));assert(early_zero(test_ram,EARLY_FLAGS_BEGIN,EARLY_FLAGS_END));assert(lrps2_ttt_early_fps_state_preflight(crc,0,test_ram,EARLY_RAM_MIN));assert(lrps2_ttt_early_fps_state_preflight(crc,90,test_ram,EARLY_RAM_MIN));
 memcpy(test_ram,base,EARLY_RAM_MIN);for(i=0;i<p->hook_count;i++){a=p->hooks[i].address;v=early_word(test_ram,a);if(v==p->hooks[i].patched)continue;put(a,p->hooks[i].patched);assert(!lrps2_ttt_early_fps_state_preflight(crc,0,test_ram,EARLY_RAM_MIN));put(a,v);}
 memcpy(test_ram,base,EARLY_RAM_MIN);put(EARLY_ARENA_BEGIN,1);before=writes;assert(!lrps2_ttt_early_fps_boot_preflight(crc,hz,test_ram,EARLY_RAM_MIN));assert(!lrps2_ttt_early_fps_boot_preflight(crc,0,test_ram,EARLY_RAM_MIN));assert(!lrps2_ttt_early_fps_apply(crc,hz,test_ram,EARLY_RAM_MIN,write_test,1));assert(writes==before);
 assert(lrps2_ttt_early_fps_state_preflight(0,90,NULL,0));assert(!lrps2_ttt_early_fps_state_preflight(crc,90,NULL,0));assert(!lrps2_ttt_early_fps_state_preflight(crc,90,test_ram,EARLY_RAM_MIN-1));
 /* A legacy 120 Hz image upgrades without relocating a single live
  * state member. Check full RAM, exact mixed-image rejection and idempotence. */
 {
  const early_menu_profile *m=early_menu(p);
  unsigned char *expected=(unsigned char*)malloc(EARLY_RAM_MIN);
  assert(expected);
  memcpy(test_ram,base,EARLY_RAM_MIN);
  assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,1));
  assert(early_word(test_ram,m->first)==MENU_SHIM_CALL);
  assert(early_word(test_ram,m->second)==MENU_SHIM_CALL);
  assert(!memcmp(test_ram+MENU_SHIM_START,m->code,m->size));
  memcpy(expected,test_ram,EARLY_RAM_MIN);
  before=writes;
  assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  assert(writes==before && !memcmp(test_ram,expected,EARLY_RAM_MIN));
  assert(m->prior_size<m->size);
  memset(test_ram+MENU_SHIM_START,0,m->size);
  memcpy(test_ram+MENU_SHIM_START,m->prior,m->prior_size);
  assert(lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
  assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  assert(writes==before && !memcmp(test_ram+MENU_SHIM_START,m->prior,m->prior_size));
  for(i=0;i<m->size;i+=4u){
   a=MENU_SHIM_START+(uint32_t)i;
   v=early_word(test_ram,a);put(a,v^1u);
   assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
   put(a,v);
  }
  memcpy(test_ram,expected,EARLY_RAM_MIN);
  for(i=0;i<m->size;i+=4u){
   a=MENU_SHIM_START+(uint32_t)i;
   v=early_word(test_ram,a);put(a,v^1u);
   assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
   assert(!lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0) && writes==before);
   put(a,v);
  }
  put(m->first,p->image[(m->first-0xE1000u)/4u]);
  assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
  put(m->second,p->image[(m->second-0xE1000u)/4u]);
  assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
  memset(test_ram+MENU_SHIM_START,0,m->size);
  assert(lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
  put(MENU_SCRATCH,1);
  assert(!lrps2_ttt_early_fps_state_preflight(crc,120,test_ram,EARLY_RAM_MIN));
  put(MENU_SCRATCH,0);
  assert(lrps2_ttt_early_fps_apply(crc,120,test_ram,EARLY_RAM_MIN,write_test,0));
  assert(writes==before+m->size/4u+2u && !memcmp(test_ram,expected,EARLY_RAM_MIN));
  free(expected);
 }
 /* Mixed crowd operands must fail before any write. The complete old
  * pair upgrades in place alongside either rate's owned guest image. */
 if(crc==0x844B58EEu)
 {
  static const unsigned rates[]={90u,120u};
  unsigned n;
  for(n=0;n<sizeof(rates)/sizeof(rates[0]);n++)
  {
   unsigned rate=rates[n];
   memcpy(test_ram,base,EARLY_RAM_MIN);
   assert(lrps2_ttt_early_fps_apply(crc,rate,test_ram,EARLY_RAM_MIN,write_test,1));
   assert(early_word(test_ram,CROWD_FIRST)==CROWD_NEW);
   assert(early_word(test_ram,CROWD_SECOND)==CROWD_NEW);
   put(CROWD_FIRST,CROWD_OLD);
   before=writes;
   assert(!lrps2_ttt_early_fps_state_preflight(crc,rate,test_ram,EARLY_RAM_MIN));
   assert(!lrps2_ttt_early_fps_apply(crc,rate,test_ram,EARLY_RAM_MIN,write_test,0) && writes==before);
   put(CROWD_SECOND,CROWD_OLD);
   assert(lrps2_ttt_early_fps_state_preflight(crc,rate,test_ram,EARLY_RAM_MIN));
   assert(lrps2_ttt_early_fps_apply(crc,rate,test_ram,EARLY_RAM_MIN,write_test,0) && writes==before+2u);
   assert(early_word(test_ram,CROWD_FIRST)==CROWD_NEW);
   assert(early_word(test_ram,CROWD_SECOND)==CROWD_NEW);
  }
 }
 printf("early FPS %08X: %u immutable faults, boot/state/display composition passed\n",(unsigned)crc,cases);free(base);free(test_ram);return 0;
}


