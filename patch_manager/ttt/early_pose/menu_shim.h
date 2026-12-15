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

/* Enhanced Practice menus upload the same font twice, with a second
 * command span between uploads. The previous bank remains live until
 * the next active tick. Check every range before reading either bank. */
#define MENU_MORE (SECONDARY_INFO+20u)
#define MENU_HASH (SECONDARY_INFO+24u)
#define MENU_LIMIT 0x8000u

static uint32_t menu_signature(uint32_t src, uint32_t bytes)
{
 uint32_t h=0x811c9dc5u;
 while(bytes){
  h=(h^U32(src))*16777619u;
  src+=4u;bytes-=4u;
 }
 return h;
}

static int menu_font(unsigned ofs)
{
 return U32(SECONDARY_TABLE+ofs)==SECONDARY_TEXTURE &&
  U32(SECONDARY_TABLE+ofs+4u)==0x2d6u &&
  U32(SECONDARY_TABLE+ofs+8u)==SECONDARY_PALETTE &&
  U32(SECONDARY_TABLE+ofs+12u)==0xeu;
}

static void menu_capture_six(uint32_t base,uint32_t tail,uint32_t end,uint32_t bank)
{
 uint32_t mid=U32(SECONDARY_TABLE+24u);
 if(mid<=base || tail<=mid || end<=tail || end-base>MENU_LIMIT ||
    ((mid|tail|end)&15u) || U32(SECONDARY_TABLE)!=base ||
    U32(SECONDARY_TABLE+4u)!=(mid-base)/16u || !menu_font(8u) ||
    U32(SECONDARY_TABLE+28u)!=(tail-mid)/16u || !menu_font(32u) ||
    U32(SECONDARY_TABLE+48u)!=tail)return;
 copy_words(SECONDARY_UPLOAD0,SECONDARY_TEXTURE,0x2d60u/4u);
 copy_words(SECONDARY_UPLOAD1,SECONDARY_PALETTE,0xe0u/4u);
 U32(MENU_MORE)=mid-base;
 U32(MENU_HASH)=menu_signature(base,end-base);
 U32(SECONDARY_INFO+4u)=tail-base;U32(SECONDARY_INFO+8u)=bank;
 U32(SECONDARY_INFO+12u)=U16(EARLY_TICK);
 U32(SECONDARY_INFO+16u)=U32(0xfde88u);
 U32(SECONDARY_INFO)=end-base;
}

static void menu_replay_six(uint32_t base,uint32_t size,uint32_t split,uint32_t bank)
{
 uint32_t mid=U32(MENU_MORE),prev=SECONDARY_BUFFER+(1u-bank)*0x30000u;
 if(!mid || mid>=split || split>=size || size>MENU_LIMIT || ((mid|split|size)&15u) ||
    U32(SECONDARY_INFO+8u)!=1u-bank || U32(SECONDARY_INFO+12u)!=U16(EARLY_TICK) ||
    U32(SECONDARY_INFO+16u)!=U32(0xfde88u) || U32(SECONDARY_COUNT) ||
    U32(SECONDARY_TAIL)!=base || U32(SECONDARY_CURSOR)!=base ||
    U32(SECONDARY_TABLE)!=base || U32(SECONDARY_TABLE+4u) ||
    !secondary_matches(SECONDARY_UPLOAD0,SECONDARY_TEXTURE,0x2d60u/4u) ||
    !secondary_matches(SECONDARY_UPLOAD1,SECONDARY_PALETTE,0xe0u/4u) ||
    menu_signature(prev,size)!=U32(MENU_HASH))return;
 copy_words(base,prev,size/4u);
 U32(SECONDARY_TABLE+4u)=mid/16u;
 U32(SECONDARY_TABLE+8u)=SECONDARY_TEXTURE;U32(SECONDARY_TABLE+12u)=0x2d6u;
 U32(SECONDARY_TABLE+16u)=SECONDARY_PALETTE;U32(SECONDARY_TABLE+20u)=0xeu;
 U32(SECONDARY_TABLE+24u)=base+mid;U32(SECONDARY_TABLE+28u)=(split-mid)/16u;
 U32(SECONDARY_TABLE+32u)=SECONDARY_TEXTURE;U32(SECONDARY_TABLE+36u)=0x2d6u;
 U32(SECONDARY_TABLE+40u)=SECONDARY_PALETTE;U32(SECONDARY_TABLE+44u)=0xeu;
 U32(SECONDARY_TABLE+48u)=base+split;
 U32(SECONDARY_TAIL)=base+split;U32(SECONDARY_CURSOR)=base+size;
 U32(SECONDARY_COUNT)=6u;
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
  U32(MENU_MORE)=0;
  if(count==6u){menu_capture_six(base,tail,end,bank);return;}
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
 if(U32(MENU_MORE)){menu_replay_six(base,size,split,bank);return;}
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
