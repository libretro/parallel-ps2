/* Early Japanese archive ownership is a loader property, not a table column.
 * Mark the exact file sectors only for the EE RPC path, before its IOP request
 * is queued. Tags/filter/payload remain in the existing guest-owned cache. */
#include "cache_loader.h"
#include "expansion_ram.h"
static const TttMemoryProfile* active;
static uint32_t last_patch_crc;
static void cache_loader_read(uint32_t pc,uint32_t id,uint32_t dst,uint32_t iop,
 unsigned char* ram,size_t size)
{
 static const uint32_t offsets[]={4u,8u,12u,16u,20u,24u,28u,32u,36u,40u,
  0xacu,0xb0u,0xb4u,0xb8u,0xbcu,0xc4u,0xc8u,0x2a4u,0x2c0u};
 static const uint32_t words[]={0xffb20020u,0xffb40040u,0x00a0902du,0xffb30030u,
  0x00c0a02du,0xffb10010u,0x00e0982du,0xffbf0050u,0x0080882du,0x3242000fu,
  0x3c020fffu,0x3c032000u,0x3442ffffu,0x02421024u,0x00431025u,0xae020004u,
  0xae120004u,0x2405204eu,0x24052045u};
 uint32_t i,v;
 if(!active || pc!=active->loader+4u || !ram || size!=0x08000000u ||
  active->loader>size-0x2c4u)return;
 memcpy(&v,ram+active->loader,4);if(v!=TTT_CACHE_LOADER_BREAK)return;
 for(i=0;i<sizeof(offsets)/sizeof(offsets[0]);i++){
  memcpy(&v,ram+active->loader+offsets[i],4);if(v!=words[i])return;
 }
 (void)ttt_xram_mark_early_ee_read(ram,(uint32_t)size,active,id,dst,iop);
}
void lrps2_ttt_cache_loader_configure(uint32_t crc,int enabled)
{
 const TttMemoryProfile* p=ttt_memory_profile(crc);
 if(!crc)last_patch_crc=0;
 active=enabled && p && p->record_words==3u?p:NULL;
 lrps2_ttt_cache_loader_hook=active?cache_loader_read:NULL;
}
int lrps2_ttt_cache_loader_patch(uint32_t crc,uint32_t* address,uint32_t* value)
{
 const TttMemoryProfile* p=ttt_memory_profile(crc);
 if(!p || p->record_words!=3u || !address || !value)return 0;
 if(active==p){last_patch_crc=crc;*address=p->loader;*value=TTT_CACHE_LOADER_BREAK;return 1;}
 /* Cold Off installs no EE hook or recurring patch. A live disable only
  * queues the original word if this instance previously installed the hook. */
 if(last_patch_crc!=crc)return 0;
 last_patch_crc=0;*address=p->loader;*value=0x27bdffa0u;return 1;
}
