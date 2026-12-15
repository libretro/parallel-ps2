/* Early Japan secondary pause-menu replay. The existing sound, actor
 * clock and GS submission remain responsible for their original work. */
#define SECONDARY_CACHE 0xd4200u
#define SECONDARY_CAPACITY 0x2800u
#define SECONDARY_UPLOAD0 0xd6a00u
#define SECONDARY_UPLOAD1 0xd9760u
#define SECONDARY_INFO 0xd9840u
#ifdef TTT_EARLY_REV200
#define SECONDARY_LIST_BASE 0x89a740u
#define SECONDARY_TABLE 0x89c0b0u
#define SECONDARY_BUFFER 0x6c9a80u
#define SECONDARY_TEXTURE 0x5168c0u
#define SECONDARY_PALETTE 0x519620u
#else
#define SECONDARY_LIST_BASE 0x89a240u
#define SECONDARY_TABLE 0x89bbb0u
#define SECONDARY_BUFFER 0x6c9580u
#define SECONDARY_TEXTURE 0x516440u
#define SECONDARY_PALETTE 0x5191a0u
#endif
#define SECONDARY_CURSOR (SECONDARY_LIST_BASE+8u)
#define SECONDARY_TAIL (SECONDARY_LIST_BASE+12u)
#define SECONDARY_BANK (SECONDARY_LIST_BASE+24u)
#define SECONDARY_COUNT (SECONDARY_LIST_BASE+36u)
#define SECONDARY_READY (SECONDARY_LIST_BASE+68u)
#ifndef SECONDARY_HISTORY
#define SECONDARY_HISTORY early.history
#define SECONDARY_LAST_ACTIVE early.last_active
#endif

static int secondary_matches(uint32_t a, uint32_t b, unsigned words)
{
 unsigned i;
 for(i=0;i<words;i++)
  if(U32(a+i*4u)!=U32(b+i*4u))return 0;
 return 1;
}

static void early_secondary_menu(void)
{
 uint32_t bank,base,tail,end,count,split,size;
 bank=U32(SECONDARY_BANK);tail=U32(SECONDARY_TAIL);
 end=U32(SECONDARY_CURSOR);count=U32(SECONDARY_COUNT);
 if(bank>1u || U32(SECONDARY_READY)!=1u || U32(EARLY_MODE)!=0x00080004u ||
    (U32(0xfde88u)&~4u) || U32(EARLY_HUD_BASE)==0u){
  U32(SECONDARY_INFO)=0;return;
 }
 base=SECONDARY_BUFFER+bank*0x30000u;
 if(!SECONDARY_HISTORY||SECONDARY_LAST_ACTIVE){
  U32(SECONDARY_INFO)=0;
  if(count!=3u || tail<=base || end<=tail || end-base>SECONDARY_CAPACITY ||
     ((tail|end)&15u) || U32(SECONDARY_TABLE)!=base ||
     U32(SECONDARY_TABLE+4u)!=(tail-base)/16u ||
     U32(SECONDARY_TABLE+8u)!=SECONDARY_TEXTURE || U32(SECONDARY_TABLE+12u)!=0x2d6u ||
     U32(SECONDARY_TABLE+16u)!=SECONDARY_PALETTE || U32(SECONDARY_TABLE+20u)!=0xeu ||
     U32(SECONDARY_TABLE+24u)!=tail)return;
  copy_words(SECONDARY_CACHE,base,(end-base)/4u);
  copy_words(SECONDARY_UPLOAD0,SECONDARY_TEXTURE,0x2d60u/4u);
  copy_words(SECONDARY_UPLOAD1,SECONDARY_PALETTE,0xe0u/4u);
  U32(SECONDARY_INFO+4u)=tail-base;U32(SECONDARY_INFO+8u)=bank;
  U32(SECONDARY_INFO+12u)=U16(EARLY_TICK);
  U32(SECONDARY_INFO+16u)=U32(0xfde88u);
  U32(SECONDARY_INFO)=end-base;
  return;
 }
 size=U32(SECONDARY_INFO);split=U32(SECONDARY_INFO+4u);
 U32(SECONDARY_INFO)=0;
 if(!split || split>=size || size>SECONDARY_CAPACITY || ((split|size)&15u) ||
    bank+U32(SECONDARY_INFO+8u)!=1u || U32(SECONDARY_INFO+12u)!=U16(EARLY_TICK) ||
    U32(SECONDARY_INFO+16u)!=U32(0xfde88u) ||
    count || tail!=base || end!=base || U32(SECONDARY_TABLE)!=base ||
    U32(SECONDARY_TABLE+4u)!=0u ||
    !secondary_matches(SECONDARY_UPLOAD0,SECONDARY_TEXTURE,0x2d60u/4u) ||
    !secondary_matches(SECONDARY_UPLOAD1,SECONDARY_PALETTE,0xe0u/4u))return;
 copy_words(base,SECONDARY_CACHE,size/4u);
 U32(SECONDARY_TABLE+4u)=split/16u;
 U32(SECONDARY_TABLE+8u)=SECONDARY_TEXTURE;U32(SECONDARY_TABLE+12u)=0x2d6u;
 U32(SECONDARY_TABLE+16u)=SECONDARY_PALETTE;U32(SECONDARY_TABLE+20u)=0xeu;
 U32(SECONDARY_TABLE+24u)=base+split;
 U32(SECONDARY_TAIL)=base+split;U32(SECONDARY_CURSOR)=base+size;
 U32(SECONDARY_COUNT)=3u;
}
