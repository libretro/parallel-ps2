#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))
#include "patch_manager/ttt/texture_detail.h"
#define ASSET 0x00100000u
#define SYNTHETIC_HASH 0x304B6264D97D7FDDULL
static unsigned char ram[0x02000000u],saved[TTT_TEXTURE_ASSET_SIZE];
static unsigned writes;
static uint32_t bank_base=8960u;
static void write_word(uint32_t address,uint32_t value)
{ assert(address>=ASSET && address+4u<=ASSET+TTT_TEXTURE_ASSET_SIZE); memcpy(ram+address,&value,4u); writes++; }
static void set(uint32_t address,uint32_t value) { memcpy(ram+address,&value,4u); }
static void fixture(const ttt_texture_profile* p)
{
 size_t i;
 memset(ram,0,sizeof(ram));memset(ram+ASSET,0x5A,TTT_TEXTURE_ASSET_SIZE);
 for(i=0;i<3u;i++)set(p->getter+4u*i,p->words[i]);
 set(p->pointer,ASSET);
 for(i=0;i<COUNT(ttt_texture_edits);i++)
  set(ASSET+ttt_texture_edits[i].offset,ttt_texture_word(ttt_texture_edits[i].original,ttt_texture_edits[i].kind,bank_base));
 writes=0;
}
int main(void)
{
 size_t i,j;uint32_t off,current;unsigned checks=0;
 const ttt_texture_profile* p=&ttt_texture_profiles[COUNT(ttt_texture_profiles)-1u];
 for(i=0;i<COUNT(ttt_texture_profiles);i++)
 {
  p=&ttt_texture_profiles[i];fixture(p);memcpy(saved,ram+ASSET,sizeof(saved));
  assert(ttt_texture_hash(ram+ASSET)==SYNTHETIC_HASH);
  assert(ttt_texture_apply(p,0,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!writes);
  assert(ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(writes);
  writes=0;assert(ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!writes);
  assert(ttt_texture_apply(p,0,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!memcmp(saved,ram+ASSET,sizeof(saved)));checks++;
 }
 { static const uint32_t bases[]={0u,7680u,8960u,12000u,16300u};
  for(j=0;j<COUNT(bases);j++)
  {
   bank_base=bases[j];fixture(p);memcpy(saved,ram+ASSET,sizeof(saved));
   assert(ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));
   assert(ttt_texture_apply(p,0,ram,sizeof(ram),write_word,SYNTHETIC_HASH));
   assert(!memcmp(saved,ram+ASSET,sizeof(saved)));checks++;
  }
  bank_base=8960u;
 }
 fixture(p);
 for(i=0;i<COUNT(ttt_texture_edits);i++)
 {
  off=ASSET+ttt_texture_edits[i].offset;current=ttt_texture_read(ram+off);
  set(off,current^1u);assert(!ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!writes);set(off,current);checks++;
 }
 /* Each installed word is checked before restoration as well. */
 assert(ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));writes=0;
 for(i=0;i<COUNT(ttt_texture_edits);i++)
 {
  off=ASSET+ttt_texture_edits[i].offset;current=ttt_texture_read(ram+off);
  set(off,current^1u);assert(!ttt_texture_apply(p,0,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!writes);set(off,current);checks++;
 }
 assert(ttt_texture_apply(p,0,ram,sizeof(ram),write_word,SYNTHETIC_HASH));writes=0;
 /* Whole-asset ownership, beyond the edited fields, gates mutations. */
 for(i=0;i<32u;i++)
 {
  off=(uint32_t)i*4096u;current=ttt_texture_read(ram+ASSET+off);
  for(j=0;j<COUNT(ttt_texture_hash_skips);j++)if(ttt_texture_hash_skips[j]==off)break;
  if(j<COUNT(ttt_texture_hash_skips))continue;
  set(ASSET+off,current^1u);assert(!ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!writes);set(ASSET+off,current);checks++;
 }
 current=ttt_texture_read(ram+p->getter);set(p->getter,current^1u);
 assert(!ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!writes);set(p->getter,current);
 assert(!ttt_texture_apply(p,1,ram,ASSET+TTT_TEXTURE_ASSET_SIZE-1u,write_word,SYNTHETIC_HASH));
 set(p->pointer,0xFFFFFFF0u);assert(!ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));
 set(p->pointer,ASSET+1u);assert(!ttt_texture_apply(p,1,ram,sizeof(ram),write_word,SYNTHETIC_HASH));assert(!writes);
 puts("ttttexturedetail: exact enable/restore, idempotence, eight identities, partial states, whole-asset ownership and bounds passed");printf("cases=%u\n",checks);return 0;
}
