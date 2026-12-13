#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))
#include "patch_manager/ttt/texture_detail.h"
#define ASSET 0x100000u
static unsigned char ram[0x2000000u], original[256], saved[256];
static unsigned writes;
static uint32_t edge_values[8192];
static const ttt_texture_edit edits[] = {
 {0u,0x10000100u,0x10000200u,0x10000200u,1u},
 {4u,0x20002000u,0x20006000u,0x20006000u,2u},
 {8u,0x3E800000u,0x3F000000u,0x3E800000u,0u},
 {16u,0x000FC00Au,0x003FC00Au,0x000FC00Au,0u}
};
#define PACK(o,a,b,c,k) (((uint64_t)(o)/4u)|((uint64_t)(k)<<19)|((uint64_t)(a)<<21)|((uint64_t)(b)<<34)|((uint64_t)(c)<<47))
static const uint32_t values[]={0x10000100u,0x10000200u,0x20002000u,0x20006000u,0x3E800000u,0x3F000000u,0x000FC00Au,0x003FC00Au};
static const uint64_t packed[]={PACK(0u,0u,1u,1u,1u),PACK(4u,2u,3u,3u,2u),PACK(8u,4u,5u,4u,0u)|(1ULL<<60),PACK(16u,6u,7u,6u,0u)};
static const uint16_t tex[]={0u,8u}, mscal[]={16u};
static void set(uint32_t address,uint32_t value) { memcpy(ram+address,&value,4u); }
static void write_word(uint32_t address,uint32_t value)
{ assert(address>=ASSET && address+4u<=ASSET+256u);set(address,value);writes++; }
static uint64_t reference_hash(const unsigned char* data)
{
 uint64_t h=14695981039346656037ULL; unsigned i; uint32_t v;
 for(i=0;i<256u;i+=4u) { memcpy(&v,data+i,4u);h^=v;h*=1099511628211ULL; }
 return h;
}
static void fixture(const ttt_texture_profile* p,ttt_texture_asset* a,uint32_t base,unsigned mode)
{
 size_t i;uint32_t v,offset=0u;
 memset(ram,0,sizeof(ram));memset(ram+ASSET,0x5A,256u);
 for(i=0;i<3u;i++)set(p->getter+4u*(uint32_t)i,p->words[i]);
 set(p->pointer,ASSET);ram[p->stage]=42u;
 for(i=0;i<COUNT(edits);i++)set(ASSET+edits[i].offset,edits[i].original);
 set(ASSET+32u,0x10000300u);set(ASSET+36u,0x20006000u);set(ASSET+64u,0x15000000u);set(ASSET+96u,0u);
 memcpy(original,ram+ASSET,256u);a->hash=reference_hash(original);
 for(i=0;i<COUNT(edits);i++)set(ASSET+edits[i].offset,mode==3u?
  (i==2u?edits[i].original:edits[i].detailed):ttt_texture_expected(&edits[i],mode));
 for(i=0;i<COUNT(tex);i++)
 {
  offset+=(uint32_t)tex[i]*4u;
  v=ttt_texture_word(ttt_texture_read(ram+ASSET+offset),1u,base);set(ASSET+offset,v);
  v=ttt_texture_word(ttt_texture_read(ram+ASSET+offset+4u),2u,base);set(ASSET+offset+4u,v);
 }
 writes=0;
}
int main(void)
{
 ttt_texture_asset a={42u,256u,packed,COUNT(packed),values,tex,COUNT(tex),mscal,COUNT(mscal),0u};
 const ttt_texture_profile* p;const ttt_texture_asset* real;
 ttt_texture_edit decoded,previous;
 size_t pi,i,j;unsigned bi,mode,checks=0;uint32_t base,off,v;
 /* Exercise every packed field at its boundary, independently of live data. */
 {
  static const uint64_t edge=PACK(0x1FFFFCu,8191u,0u,4096u,2u);
  ttt_texture_asset limits=a;
  edge_values[8191]=0xFFFFFFFFu;edge_values[0]=0x80000000u;edge_values[4096]=0x01234567u;
  limits.edits=&edge;limits.count=1u;limits.values=edge_values;
  ttt_texture_decode(&limits,0u,&decoded);
  assert(decoded.offset==0x1FFFFCu && decoded.kind==2u);
  assert(decoded.original==0xFFFFFFFFu && decoded.detailed==0x80000000u && decoded.legacy==0x01234567u);
 }
 for(i=0;i<COUNT(ttt_assets);i++)
 {
  real=&ttt_assets[i];assert(real->size && !(real->size&3u) && real->count && real->tex_count);
  for(j=0;j<real->count;j++) { ttt_texture_decode(real,j,&decoded);assert(decoded.offset+4u<=real->size);assert(!j||previous.offset<decoded.offset);assert(decoded.kind<=2u);previous=decoded; }
  off=0u;for(j=0;j<real->tex_count;j++) { off+=(uint32_t)real->tex[j]*4u;assert(off+8u<=real->size);assert(!j||real->tex[j]); }
 }
 for(pi=0;pi<COUNT(ttt_texture_profiles);pi++)for(bi=0;bi<3u;bi++)
 {
  p=&ttt_texture_profiles[pi];base=bi==0u?0u:(bi==1u?0x1234u:0x3FFFu);
  fixture(p,&a,base,0u);memcpy(saved,ram+ASSET,256u);
  assert(ttt_texture_apply_asset(p,&a,1,ram,sizeof(ram),write_word));assert(writes);
  writes=0;assert(ttt_texture_apply_asset(p,&a,1,ram,sizeof(ram),write_word));assert(!writes);
  assert(ttt_texture_apply_asset(p,&a,0,ram,sizeof(ram),write_word));assert(!memcmp(saved,ram+ASSET,256u));
  /* Mode 3 mixes the previous enhanced edits with original newly-added fields. */
  for(mode=0u;mode<4u;mode++)
  {
   fixture(p,&a,base,mode);
   for(off=0u;off<256u;off+=4u)
   {
    v=ttt_texture_read(ram+ASSET+off);set(ASSET+off,v^1u);writes=0;
    assert(!ttt_texture_apply_asset(p,&a,mode==1u?0:1,ram,sizeof(ram),write_word));assert(!writes);
    set(ASSET+off,v);checks++;
   }
   if(mode==3u)
   {
    fixture(p,&a,base,mode);
    assert(ttt_texture_apply_asset(p,&a,1,ram,sizeof(ram),write_word));
    assert(writes && ttt_texture_representation(&a,ram+ASSET,1u,&v));
    fixture(p,&a,base,mode);
    assert(ttt_texture_apply_asset(p,&a,0,ram,sizeof(ram),write_word));
    assert(writes && ttt_texture_representation(&a,ram+ASSET,0u,&v));
    fixture(p,&a,base,mode);
   }
   set(ASSET+64u,0x15000050u);set(ASSET+96u,0x524F3032u);
   assert(ttt_texture_apply_asset(p,&a,mode==1u?0:1,ram,sizeof(ram),write_word));
  }
  fixture(p,&a,base,0u);assert(!ttt_texture_apply_asset(p,&a,1,ram,ASSET+255u,write_word));
  set(p->getter,p->words[0]^1u);assert(!ttt_texture_apply_asset(p,&a,1,ram,sizeof(ram),write_word));assert(!writes);
  fixture(p,&a,base,0u);set(p->pointer,ASSET+1u);assert(!ttt_texture_apply_asset(p,&a,1,ram,sizeof(ram),write_word));assert(!writes);
  fixture(p,&a,base,0u);set(p->pointer,0xFFFFFFF0u);assert(!ttt_texture_apply_asset(p,&a,1,ram,sizeof(ram),write_word));assert(!writes);
  assert(!ttt_texture_apply(p,1,ram,sizeof(ram),write_word));assert(!writes);
 }
 printf("ttttexturedetail: %u single-word faults; eight profiles, relocation wrap, exact restore, legacy migration, native cache composition and bounds passed\n",checks);return 0;
}
