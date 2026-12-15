/* Early Japanese drivers keep their original 288-KiB banks. */
#ifndef TTT_FAST_IO_EARLY_JP_H
#define TTT_FAST_IO_EARLY_JP_H
#include "fast_io_jp120_profile.h"
#include "fast_io_jp200_profile.h"
typedef struct TttEarlyJpFastIO {
 uint32_t crc,module_size,text_size,mode,check,limit,rpc_callback;
 const TttFastIOProfile* profile;
} TttEarlyJpFastIO;
static const TttEarlyJpFastIO ttt_early_jp_fastio_layouts[]={
 {0x40DA9BB8u,0x11EDC4u,0xBB80u,0x11D752u,0x3964u,0x3970u,0x1ECu,&ttt_jp120_fastio_profile},
 {0x844B58EEu,0x11EDD4u,0xBB90u,0x11D762u,0x3974u,0x3980u,0x1ECu,&ttt_jp200_fastio_profile}
};
static const TttEarlyJpFastIO* ttt_early_jp_fastio_layout(uint32_t crc)
{
 unsigned i;for(i=0;i<2;i++)if(ttt_early_jp_fastio_layouts[i].crc==crc)return ttt_early_jp_fastio_layouts+i;
 return NULL;
}
static int ttt_early_jp_fastio_plan(const unsigned char* code,uint32_t base,uint32_t available,
 const TttEarlyJpFastIO* layout,int enabled,uint32_t* check,uint32_t* limit)
{
 uint32_t old_check,old_limit,sectors;
 if(!code || !layout || !check || !limit || layout->module_size>available)return 0;
 /* Japan 1.20 stalls at character select at 120 Hz with full 144-sector
  * reads. Keep the existing banks and leave eight sectors of headroom. */
 sectors = enabled && code[layout->mode]==0 ?
  (layout->crc==0x40DA9BB8u ? 136u : 144u) : 128u;
 *check=0x28430000u+sectors+1u;
 *limit=0x24020000u+sectors;
 old_check=ttt_fastio_word(code+layout->check);old_limit=ttt_fastio_word(code+layout->limit);
 if(old_check==*check && old_limit==*limit)return 1;
 /* A previous 144-sector pair still uses the shared legacy check below.
  * Only this revision can restore the intermediate size. */
 if(layout->crc==0x40DA9BB8u && old_check==0x28430089u && old_limit==0x24020088u)
  return layout->profile->hash && ttt_fastio_fingerprint_geometry_words(code,base,
   layout->profile,0,layout->check,layout->limit,0x28430081u,0x24020080u)==layout->profile->hash;
 return ttt_fastio_matches_hash_words(code,base,layout->profile,layout->profile->hash,
  layout->check,layout->limit,0x28430081u,0x24020080u);
}
#endif
