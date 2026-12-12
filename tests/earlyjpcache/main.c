#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/ttt/cache_loader.h"
#include "../../patch_manager/ttt/expansion_ram.h"
struct fixture {uint32_t crc,guards[19],table[2244];};
#include "fixtures.h"
void (*lrps2_ttt_cache_loader_hook)(uint32_t,uint32_t,uint32_t,uint32_t,unsigned char*,size_t);
#define SIZE 0x08000000u
static unsigned char* ram;
static void put(uint32_t a,uint32_t v){memcpy(ram+a,&v,4);}
static void profile(const struct fixture* f)
{
 static const unsigned offsets[]={4,8,12,16,20,24,28,32,36,40,0xac,0xb0,0xb4,0xb8,0xbc,0xc4,0xc8,0x2a4,0x2c0};
 const TttMemoryProfile* p=ttt_memory_profile(f->crc);
 uint32_t i,id=0,first,count,a,v;unsigned char* saved;
 assert(p && p->record_words==3u);lrps2_ttt_cache_loader_configure(0,0);lrps2_ttt_cache_loader_configure(f->crc,0);assert(!lrps2_ttt_cache_loader_patch(f->crc,&a,&v));memset(ram,0,SIZE);
 memcpy(ram+p->table,f->table,sizeof(f->table));
 assert(ttt_xram_profile_matches(ram,SIZE,p));
 assert(ttt_xram_build_filter(ram,SIZE,1000,400000,p));
 assert(ttt_xram_early_meta_matches(ram,SIZE,p));
 for(i=3;i<748;i++)if(f->table[i*3+1]>0x350au && f->table[i*3+1]-0x350au<0x01000000u){id=i;break;}
 assert(id);first=f->table[id*3]-0x4820u+1000u;v=f->table[id*3+1]-0x350au;count=(v+2047u)/2048u;
 assert(!ttt_xram_eligible(ram,first));
 for(i=0;i<19;i++)put(p->loader+offsets[i],f->guards[i]);
 lrps2_ttt_cache_loader_configure(f->crc,1);assert(lrps2_ttt_cache_loader_hook);
 assert(lrps2_ttt_cache_loader_patch(f->crc,&a,&v) && a==p->loader && v==TTT_CACHE_LOADER_BREAK);put(a,v);
 lrps2_ttt_cache_loader_hook(a+4,id,0x100000,1,ram,SIZE);assert(!ttt_xram_eligible(ram,first));
 lrps2_ttt_cache_loader_hook(a+4,4095,0x100000,0,ram,SIZE);assert(!ttt_xram_eligible(ram,first));
 lrps2_ttt_cache_loader_hook(a+4,id,0,0,ram,SIZE);assert(!ttt_xram_eligible(ram,first));
 put(a+0x2a4,0);lrps2_ttt_cache_loader_hook(a+4,id,0x100000,0,ram,SIZE);assert(!ttt_xram_eligible(ram,first));put(a+0x2a4,f->guards[17]);
 lrps2_ttt_cache_loader_hook(a+4,id,0x100000,0,ram,SIZE);
 for(i=0;i<count;i++){assert(ttt_xram_eligible(ram,first+i));}
 assert(!ttt_xram_eligible(ram,first+count));
 saved=(unsigned char*)malloc(65536);assert(saved);memcpy(saved,ram+TTT_XRAM_FILTER,65536);
 put(p->table,f->table[0]^1u);lrps2_ttt_cache_loader_hook(a+4,id+1,0x100000,0,ram,SIZE);assert(!memcmp(saved,ram+TTT_XRAM_FILTER,65536));put(p->table,f->table[0]);
 put(TTT_XRAM_EARLY_META+4,p->crc^1u);assert(!ttt_xram_early_meta_matches(ram,SIZE,p));lrps2_ttt_cache_loader_hook(a+4,id+1,0x100000,0,ram,SIZE);assert(!memcmp(saved,ram+TTT_XRAM_FILTER,65536));put(TTT_XRAM_EARLY_META+4,p->crc);
 ttt_xram_clear(ram);assert(ttt_xram_early_meta_matches(ram,SIZE,p) && !memcmp(saved,ram+TTT_XRAM_FILTER,65536));free(saved);
 lrps2_ttt_cache_loader_configure(f->crc,0);assert(!lrps2_ttt_cache_loader_hook);assert(lrps2_ttt_cache_loader_patch(f->crc,&a,&v) && v==0x27bdffa0u);
 lrps2_ttt_cache_loader_configure(0,1);assert(!lrps2_ttt_cache_loader_hook && !lrps2_ttt_cache_loader_patch(0,&a,&v));
}
int main(void){unsigned i;ram=(unsigned char*)calloc(1,SIZE);assert(ram);for(i=0;i<2;i++)profile(fixtures+i);free(ram);puts("earlyjpcache: exact tables, actual EE ownership, IOP exclusion, metadata/state preservation and guards passed");return 0;}
