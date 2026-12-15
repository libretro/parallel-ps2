#include "early_fps.h"
#include "early_pose/generated.h"
#include "early_pose/menu_shim_image.h"
#include "early_pose/menu_shim_legacy.h"
#include <string.h>

#define EARLY_ARENA_BEGIN 0x000A1000u
#define EARLY_ARENA_END 0x000E7170u
#define EARLY_RENDER_ACCEPTED 0x000E7168u
#define EARLY_PRESENT_READY 0x000E7164u
#define EARLY_FLAGS_BEGIN 0x000FFF00u
#define EARLY_FLAGS_END 0x000FFF40u
#define EARLY_DISPLAY_TAG 0x000FDE88u
#define EARLY_CONFIG_BEGIN 0x000E70E0u
#define EARLY_ACTIVE 0x000E7140u
#define EARLY_IRQ_ACC 0x000E7144u
#define EARLY_IRQ_FIELD 0x000E7148u
#define EARLY_OWNER 0x000E7154u
#define EARLY_HZ 0x000E7158u
#define EARLY_RAM_MIN 0x02000000u

static const early_fps_profile *early_profile(uint32_t crc)
{
 size_t i;
 for(i=0;i<sizeof(early_fps_profiles)/sizeof(early_fps_profiles[0]);i++)
  if(early_fps_profiles[i].crc==crc)return &early_fps_profiles[i];
 return NULL;
}
static uint32_t early_word(const unsigned char *ram,uint32_t address)
{
 uint32_t v;
 memcpy(&v,ram+address,sizeof(v));
 return v;
}
static int early_high(unsigned fps){return fps==90u || fps==120u;}
static int early_zero(const unsigned char *ram,uint32_t begin,uint32_t end)
{
 uint32_t a;
 for(a=begin;a<end;a++)if(ram[a])return 0;
 return 1;
}
/* Keep loader layouts atomic: accepting each differing word independently
 * would admit a mixed BSS/stack/heap tuple. SCPH-10000's signed ADDIU
 * arguments end the startup heap at 0x8F9F8; the existing layout ends
 * at 0x97624. Both precede EARLY_ARENA_BEGIN. Game allocation pairs,
 * hook fingerprints, zero arena and all other owners remain mandatory. */
typedef struct early_loader_word { uint32_t address,value; } early_loader_word;
static const early_loader_word early_loader_10000_changes[] = {
 {0x00082010u,0x24429E00u},
 {0x00082014u,0x2463D9F8u},
 {0x00082034u,0x3C040009u},
 {0x00082048u,0x24841DF0u},
 {0x0008204Cu,0x24A59E00u},
 {0x00082054u,0x24E7BE00u},
 {0x00082074u,0x2484D9F8u},
 {0x00082084u,0x0C020E40u},
};
/* Bind the remainder of this loader's startup, including its main call. */
static const early_loader_word early_loader_10000_tail[] = {
 {0x00082088u,0x0000202Du},
 {0x0008208Cu,0x42000038u},
 {0x00082090u,0x3C020009u},
 {0x00082094u,0x2442BE00u},
 {0x00082098u,0x8C440000u},
 {0x0008209Cu,0x0C020888u},
 {0x000820A0u,0x24450004u},
 {0x000820A4u,0x08020CB0u},
 {0x000820A8u,0x0040202Du},
 {0x000820ACu,0x00000000u},
 {0x000820B0u,0x08020CB0u},
 {0x000820B4u,0x0000202Du},
};
static int early_loader_owner_contract(const early_fps_profile *p,const unsigned char *ram)
{
 size_t i,j;
 unsigned count=0;
 int original=1,early=1;
 for(i=0;i<p->owner_count;i++)
 {
  const early_fps_word *w=&p->owners[i];
  uint32_t expected,value;
  if(w->address<0x82000u || w->address>0x82084u)continue;
  expected=w->original;
  for(j=0;j<sizeof(early_loader_10000_changes)/sizeof(early_loader_10000_changes[0]);j++)
   if(w->address==early_loader_10000_changes[j].address)expected=early_loader_10000_changes[j].value;
  value=early_word(ram,w->address);
  if(value!=w->original)original=0;
  if(value!=expected)early=0;
  count++;
 }
 if(count!=34u)return 0;
 if(original)return 1;
 if(!early)return 0;
 for(j=0;j<sizeof(early_loader_10000_tail)/sizeof(early_loader_10000_tail[0]);j++)
  if(early_word(ram,early_loader_10000_tail[j].address)!=early_loader_10000_tail[j].value)return 0;
 return 1;
}
static int early_owner_contract(const early_fps_profile *p,const unsigned char *ram)
{
 size_t i;
 uint32_t stack_hi=early_word(ram,0x416F88u),stack_lo=early_word(ram,0x416F9Cu);
 uint32_t heap_hi=early_word(ram,0x416FC0u),heap_lo=early_word(ram,0x416FC8u);
 uint32_t heap=p->crc==0x40DA9BB8u?0x000748D0u:0x000743D0u;
 if(!early_loader_owner_contract(p,ram))return 0;
 /* Same complete argument pairs as retail_stack.h/cache_heap.h. Both
  * stock and bounded TOOL allocations remain above this low arena. */
 if(!((stack_hi==0x3C050000u && stack_lo==0x24A5FFFFu) ||
  (stack_hi==0x3C0501F0u && stack_lo==0x24A50000u)))return 0;
 if(!((heap_hi==0x3C050000u && heap_lo==0x24A5FFFFu) ||
  (heap_hi==(0x3C050000u|(heap>>16)) && heap_lo==(0x34A50000u|(heap&0xFFFFu)))))return 0;
 for(i=0;i<p->owner_count;i++)
 {
  uint32_t a=p->owners[i].address;
  if(a>=0x82000u && a<=0x82084u)continue;
  if(a==0x416F88u || a==0x416F9Cu || a==0x416FC0u || a==0x416FC8u)continue;
  if(early_word(ram,a)!=p->owners[i].original)return 0;
 }
 return 1;
}
/* The old image and its state layout remain authoritative. Only the two
 * application calls can point at the separately verified menu extension. */
#define MENU_SHIM_START 0xD9A00u
#define MENU_SHIM_CALL 0x0C036680u
#define MENU_SCRATCH 0xD4200u
typedef struct early_menu_profile {
 uint32_t first,second;
 const unsigned char *code;
 size_t size;
 const unsigned char *prior;
 size_t prior_size;
} early_menu_profile;

static const early_menu_profile early_menu_profiles[] = {
 {0xE3AFCu,0xE3B2Cu,jp120_shim,sizeof(jp120_shim),jp120_prior,sizeof(jp120_prior)},
 {0xE3B00u,0xE3B30u,jp200_shim,sizeof(jp200_shim),jp200_prior,sizeof(jp200_prior)}
};

static const early_menu_profile *early_menu(const early_fps_profile *p)
{
 return &early_menu_profiles[p->crc==0x844B58EEu];
}

/* The previous JP 2.00 image used the address of the adjacent "EXIT"
 * string. Accept the old pair only as a complete, otherwise verified image. */
#define CROWD_FIRST  0xE3B0Cu
#define CROWD_SECOND 0xE3B3Cu
#define CROWD_OLD    0x34428B08u
#define CROWD_NEW    0x34428AF8u

#include "early_pose/damage_generated.h"
#define DAMAGE_CALL_SITE 0xE1554u
#define DAMAGE_BEGIN 0xE6000u
#define DAMAGE_SCRATCH 0xE68C0u
#define DAMAGE_END 0xE68CCu

static const uint32_t *damage_words(const early_fps_profile *p,size_t *count)
{
 if(p->crc==0x40DA9BB8u)
 {
  *count=sizeof(damage_120)/sizeof(damage_120[0]);
  return damage_120;
 }
 *count=sizeof(damage_200)/sizeof(damage_200[0]);
 return damage_200;
}
static uint32_t damage_call(const early_fps_profile *p)
{
 return p->crc==0x40DA9BB8u?DAMAGE_CALL_120:DAMAGE_CALL_200;
}
static int damage_present(const early_fps_profile *p,const unsigned char *ram)
{
 return early_word(ram,DAMAGE_CALL_SITE)==damage_call(p);
}
#include "early_pose/damage_legacy.h"
/* A state can resume inside the previous extension. Keep its exact code
 * and active return addresses until the next fresh installation. */
static int damage_legacy_valid(const early_fps_profile *p,const unsigned char *ram)
{
 const uint32_t *words=p->crc==0x40DA9BB8u?legacy_damage_120:legacy_damage_200;
 size_t i,n=(p->crc==0x40DA9BB8u?sizeof(legacy_damage_120):sizeof(legacy_damage_200))/4u;
 for(i=0;i<n;i++)
  if(early_word(ram,DAMAGE_BEGIN+(uint32_t)i*4u)!=words[i])return 0;
 return early_zero(ram,DAMAGE_BEGIN+(uint32_t)n*4u,DAMAGE_SCRATCH);
}
static int damage_valid(const early_fps_profile *p,const unsigned char *ram)
{
 size_t i,n;
 const uint32_t *words=damage_words(p,&n);
 if(!damage_present(p,ram))return early_zero(ram,DAMAGE_BEGIN,DAMAGE_END);
 for(i=0;i<n;i++)
  if(early_word(ram,DAMAGE_BEGIN+(uint32_t)i*4u)!=words[i])return damage_legacy_valid(p,ram);
 return early_zero(ram,DAMAGE_BEGIN+(uint32_t)n*4u,DAMAGE_SCRATCH);
}
static int early_image(const early_fps_profile *p,const unsigned char *ram)
{
 const early_menu_profile *m=early_menu(p);
 size_t i;
 int installed=early_word(ram,m->first)==MENU_SHIM_CALL;
 int old_crowd=p->crc==0x844B58EEu && early_word(ram,CROWD_FIRST)==CROWD_OLD;
 if(!damage_valid(p,ram))return 0;
 for(i=0;i<p->image_words;i++)
 {
  uint32_t a=0xE1000u+(uint32_t)i*4u;
  uint32_t expected=(installed && (a==m->first || a==m->second))?MENU_SHIM_CALL:p->image[i];
  if(old_crowd && (a==CROWD_FIRST || a==CROWD_SECOND))expected=CROWD_OLD;
  if(a==DAMAGE_CALL_SITE && damage_present(p,ram))expected=damage_call(p);
  if(early_word(ram,a)!=expected)return 0;
 }
 if(installed)
  return early_word(ram,EARLY_HZ)==120u &&
   (!memcmp(ram+MENU_SHIM_START,m->code,m->size) ||
    (!memcmp(ram+MENU_SHIM_START,m->prior,m->prior_size) &&
     early_zero(ram,MENU_SHIM_START+(uint32_t)m->prior_size,MENU_SHIM_START+(uint32_t)m->size)));
 return early_zero(ram,MENU_SCRATCH,MENU_SHIM_START+(uint32_t)m->size);
}

static void early_menu_install(const early_fps_profile *p,unsigned fps,const unsigned char *ram,
 void (*write_word)(uint32_t,uint32_t))
{
 const early_menu_profile *m=early_menu(p);
 size_t i;
 if(fps!=120u || early_word(ram,m->first)==MENU_SHIM_CALL)return;
 for(i=0;i<m->size;i+=4u)
 {
  uint32_t word;
  memcpy(&word,m->code+i,4u);
  write_word(MENU_SHIM_START+(uint32_t)i,word);
 }
 write_word(m->first,MENU_SHIM_CALL);
 write_word(m->second,MENU_SHIM_CALL);
}

/* The movie FIELD pair has one combined semantic owner. Display's
 * progressive counter is already advanced only by accepted callbacks. */
static uint32_t early_hook_word(const early_fps_profile *p,const early_fps_word *w,
 int installed,unsigned display)
{
 if(display==4u && w->address==p->movie_field)return 0x8E020018u;
 if(display==4u && w->address==p->movie_field+4u)return 0;
 return installed?w->patched:w->original;
}
static int early_hooks(const early_fps_profile *p,const unsigned char *ram,int installed,int after_display)
{
 size_t i;
 unsigned display=early_word(ram,EARLY_DISPLAY_TAG);
 int original_pair=0;
 if(display!=0u && display!=4u)return 0;
 if(after_display && !display)
  original_pair=early_word(ram,p->movie_field)==0xDC620000u &&
   early_word(ram,p->movie_field+4u)==0x0002137Au;
 for(i=0;i<p->hook_count;i++)
 {
  const early_fps_word *w=&p->hooks[i];
  if(installed && i+1u==p->hook_count && !damage_present(p,ram))
  {
   if(early_word(ram,w->address)!=w->original)return 0;
   continue;
  }
  if(original_pair && (w->address==p->movie_field || w->address==p->movie_field+4u))continue;
  if(early_word(ram,w->address)!=early_hook_word(p,w,installed,display))return 0;
 }
 return 1;
}
static int early_state_fields(const early_fps_profile *p,const unsigned char *ram,unsigned fps)
{
 uint32_t a=p->state,magic=early_word(ram,a),phase=early_word(ram,a+8u);
 unsigned i,quantum=fps==120u?60u:30u;
 if(early_word(ram,EARLY_OWNER)!=p->crc || early_word(ram,EARLY_HZ)!=fps ||
  early_word(ram,EARLY_IRQ_ACC)>=fps || early_word(ram,EARLY_IRQ_ACC)%quantum || early_word(ram,EARLY_IRQ_FIELD)>1u ||
  early_word(ram,EARLY_PRESENT_READY)>1u || early_word(ram,EARLY_RENDER_ACCEPTED)>1u || early_word(ram,0xE716Cu)>3u)return 0;
 if(magic==0u)
 {
  if(early_word(ram,a+4u)!=0u || phase || early_word(ram,a+12u)!=1u ||
   early_word(ram,a+16u) || early_word(ram,a+20u)>1u || early_word(ram,a+24u) ||
   early_word(ram,a+28u) || early_word(ram,a+32u) || early_word(ram,a+36u) || early_word(ram,a+40u))return 0;
 }
 else if(magic!=p->magic || early_word(ram,a+4u)!=fps || phase>=fps || phase%quantum ||
  early_word(ram,a+12u)!=(uint32_t)(phase==0u || phase+60u>fps) ||
  early_word(ram,a+16u)>1u || early_word(ram,a+20u)>1u)return 0;
 if(early_word(ram,EARLY_ACTIVE)!=early_word(ram,a+12u))return 0;
 for(i=0;i<2u;i++)
 {
  uint32_t restores=early_word(ram,p->restores+i*4u),count=early_word(ram,p->counts+i*4u);
  if(restores>1u || count>162u || (restores && count<98u) || (!magic && (restores || count)))return 0;
 }
 return 1;
}
static int early_owned(const early_fps_profile *p,const unsigned char *ram,unsigned fps,int after_display)
{
 if(fps!=120u && damage_present(p,ram))return 0;
 return early_owner_contract(p,ram) && early_image(p,ram) &&
  early_hooks(p,ram,1,after_display) && early_state_fields(p,ram,fps);
}
static int early_stock(const early_fps_profile *p,const unsigned char *ram)
{
 return early_owner_contract(p,ram) && early_hooks(p,ram,0,0) &&
  early_zero(ram,EARLY_ARENA_BEGIN,EARLY_ARENA_END) &&
  early_zero(ram,EARLY_FLAGS_BEGIN,EARLY_FLAGS_END);
}
static int early_has_hook(const early_fps_profile *p,const unsigned char *ram)
{
 size_t i;
 if(early_word(ram,EARLY_OWNER)==p->crc ||
  early_word(ram,p->movie_field)==0x3C02000Eu ||
  early_word(ram,p->movie_field+4u)==0x8C427148u)return 1;
 for(i=0;i<p->hook_count;i++)
 {
  const early_fps_word *w=&p->hooks[i];
  if(w->address==p->movie_field || w->address==p->movie_field+4u)continue;
  if(w->patched!=w->original && early_word(ram,w->address)==w->patched)return 1;
 }
 return 0;
}
int lrps2_ttt_early_fps_supported(uint32_t crc){return early_profile(crc)!=NULL;}
int lrps2_ttt_early_fps_state_preflight(uint32_t crc,unsigned fps,const void *memory,size_t size)
{
 const early_fps_profile *p=early_profile(crc);
 const unsigned char *ram=(const unsigned char*)memory;
 if(!p)return 1;
 if(!ram || size<EARLY_RAM_MIN)return 0;
 if(!early_high(fps))return !early_has_hook(p,ram);
 return early_owned(p,ram,fps,0) || early_stock(p,ram);
}
int lrps2_ttt_early_fps_boot_preflight(uint32_t crc,unsigned fps,const void *memory,size_t size)
{
 const early_fps_profile *p=early_profile(crc);
 const unsigned char *ram=(const unsigned char*)memory;
 if(!p)return 1;
 if(!ram || size<EARLY_RAM_MIN)return 0;
 if(fps && !early_high(fps))return 1;
 if(early_stock(p,ram))return 1;
 /* Zero selects layout validation before the requested rate is read. */
 if(!fps && (early_owned(p,ram,90u,0) || early_owned(p,ram,120u,0)))return 1;
 /* An actual ELF entry may retain this known image from the last boot,
  * but its retail hooks and newly loaded actor data must be original. */
 return early_owner_contract(p,ram) && early_hooks(p,ram,0,0) &&
  early_image(p,ram) && early_word(ram,EARLY_OWNER)==p->crc;
}
static void early_write(const unsigned char *ram,void (*write_word)(uint32_t,uint32_t),uint32_t a,uint32_t v)
{
 if(early_word(ram,a)!=v)write_word(a,v);
}
/* Install only after full legacy or retail preflight. Existing extended
 * states keep their live capture words and saved return addresses. */
static void damage_install(const early_fps_profile *p,const unsigned char *ram,
 void (*write_word)(uint32_t,uint32_t),unsigned fps)
{
 size_t i,n;
 const uint32_t *words=damage_words(p,&n);
 const early_fps_word *hook=&p->hooks[p->hook_count-1u];
 for(i=0;i<n;i++)
  early_write(ram,write_word,DAMAGE_BEGIN+(uint32_t)i*4u,fps==120u?words[i]:0);
 for(i=0;i<3u;i++)early_write(ram,write_word,DAMAGE_SCRATCH+(uint32_t)i*4u,0);
 if(fps==120u)
 {
  early_write(ram,write_word,DAMAGE_CALL_SITE,damage_call(p));
  early_write(ram,write_word,hook->address,hook->patched);
 }
}
int lrps2_ttt_early_fps_apply(uint32_t crc,unsigned fps,const unsigned char *ram,size_t size,
 void (*write_word)(uint32_t address,uint32_t value),int boot)
{
 const early_fps_profile *p=early_profile(crc);
 uint32_t a;
 size_t i;
 unsigned display;
 if(!p)return 1;
 if(!ram || size<EARLY_RAM_MIN || !write_word)return 0;
 if(!early_high(fps))
 {
  if(fps!=0u && fps!=60u)return 0;
  /* Only an actual cold entry with retail text can retire a known owner.
   * Clear its complete arena so OFF states cannot carry an active epoch. */
  if(boot && early_owner_contract(p,ram) && early_hooks(p,ram,0,0) &&
   early_image(p,ram) && early_word(ram,EARLY_OWNER)==p->crc)
  {
   for(a=EARLY_ARENA_BEGIN;a<EARLY_ARENA_END;a+=4u)early_write(ram,write_word,a,0);
   for(a=EARLY_FLAGS_BEGIN;a<EARLY_FLAGS_END;a+=4u)early_write(ram,write_word,a,0);
  }
  return !early_has_hook(p,ram);
 }
 if(!boot && early_owned(p,ram,fps,1))
 {
  if(p->crc==0x844B58EEu && early_word(ram,CROWD_FIRST)==CROWD_OLD)
  {
   early_write(ram,write_word,CROWD_FIRST,CROWD_NEW);
   early_write(ram,write_word,CROWD_SECOND,CROWD_NEW);
  }
  early_menu_install(p,fps,ram,write_word);
  if(fps==120u && !damage_present(p,ram))damage_install(p,ram,write_word,fps);
  display=early_word(ram,EARLY_DISPLAY_TAG);
  for(i=0;i<p->hook_count;i++)
   if(p->hooks[i].address==p->movie_field || p->hooks[i].address==p->movie_field+4u)
    early_write(ram,write_word,p->hooks[i].address,early_hook_word(p,&p->hooks[i],1,display));
  return 1;
 }
 if(!(boot?lrps2_ttt_early_fps_boot_preflight(crc,fps,ram,size):early_stock(p,ram)))return 0;
 display=early_word(ram,EARLY_DISPLAY_TAG);
 for(i=0;i<p->image_words;i++)early_write(ram,write_word,0xE1000u+(uint32_t)i*4u,p->image[i]);
 for(a=p->code_end;a<p->state_end;a+=4u)early_write(ram,write_word,a,0);
 for(a=MENU_SCRATCH;a<MENU_SHIM_START+early_menu(p)->size;a+=4u)
  early_write(ram,write_word,a,0);
 early_menu_install(p,fps,ram,write_word);
 for(a=EARLY_CONFIG_BEGIN;a<EARLY_ARENA_END;a+=4u)early_write(ram,write_word,a,0);
 for(a=EARLY_FLAGS_BEGIN;a<EARLY_FLAGS_END;a+=4u)early_write(ram,write_word,a,0);
 early_write(ram,write_word,p->state+12u,1);
 early_write(ram,write_word,EARLY_ACTIVE,1);
 early_write(ram,write_word,EARLY_HZ,fps);
 early_write(ram,write_word,EARLY_OWNER,p->crc);
 early_write(ram,write_word,EARLY_PRESENT_READY,early_word(ram,p->crc==0x40DA9BB8u?0x698D58u:0x699258u)==1u);
 early_write(ram,write_word,EARLY_RENDER_ACCEPTED,1);
 early_write(ram,write_word,0xE716Cu,(early_word(ram,p->crc==0x40DA9BB8u?0x89A294u:0x89A794u)&1u)|((early_word(ram,p->crc==0x40DA9BB8u?0x89A288u:0x89A788u)&1u)<<1));
 for(i=0;i+1u<p->hook_count;i++)
  early_write(ram,write_word,p->hooks[i].address,early_hook_word(p,&p->hooks[i],1,display));
 damage_install(p,ram,write_word,fps);
 return 1;
}
