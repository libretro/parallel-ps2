/* Built-in enhancement patches, offered per game as core options. */

#include <string.h>

#include "patch_manager.h"
#include "ttt/early_fps.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#include "ttt/cable_display_patches.h"
#include "ttt/ui_draw_patches.h"
#include "ttt/korea_display_native448.h"
#include "ttt/early_japan_display_patches.h"
static const ttt_cable_display_profile* s_display_cable;
static void ttt_wide_cache_projection(void);

int lrps2_patch_fields_shown_whole;

/* No frontend configuration or verified boot yet: no activation. */
static int s_display_requested;
static int s_display_hint;
static int s_display_active;
static int s_output_requested = LRPS2_DISPLAY_OUTPUT_VESA;
static int s_output_active;
static uint32_t s_display_crc;
static const ttt_early_display_profile* ttt_display_early_profile(void)
{
 size_t i;
 for (i=0;i<COUNT(ttt_early_display_profiles);i++)
  if (ttt_early_display_profiles[i].crc==s_display_crc) return &ttt_early_display_profiles[i];
 return NULL;
}
static int ttt_display_early_japan(void) { return ttt_display_early_profile()!=NULL; }

static int ttt_display_korea(void) { return s_display_crc == 0xD73A8856u; }
static int ttt_display_jp3(void) { return s_display_crc == 0x06979F19u; }
static int ttt_display_usa1(void) { return s_display_crc == 0xE84C9242u; }
static int ttt_display_pal(void) { return s_display_crc == 0x0DD8941Cu || s_display_crc == 0xD07E8F35u; }
void lrps2_patch_manager_display_profile(uint32_t crc)
{
 size_t i;
 s_display_cable = NULL;
 for (i = 0; i < COUNT(ttt_cable_profiles); i++)
  if (ttt_cable_profiles[i].crc == crc) s_display_cable = &ttt_cable_profiles[i];
 s_display_crc = crc == 0x40DA9BB8u || crc == 0x844B58EEu || crc == 0xD73A8856u || crc == 0x06979F19u || crc == 0x67454C1Eu || crc == 0xE84C9242u || crc == 0x0DD8941Cu || crc == 0xD07E8F35u ? crc : 0;
 ttt_wide_cache_projection();
}
int lrps2_patch_manager_display_pal_movie_rows(void)
{
 return s_display_active && ttt_display_pal() && s_output_active != LRPS2_DISPLAY_OUTPUT_STOCK;
}
int lrps2_patch_manager_display_crc_compatible(uint32_t crc)
{
 return !s_display_active || (s_display_crc && crc == s_display_crc);
}
int lrps2_patch_manager_display_supported(const char* serial, uint32_t crc)
{
 if (!serial) return 0;
 if (!strcmp(serial, "SCPS-56002") && crc == 0xD73A8856u) return 1;
 if (!strcmp(serial, "SLPS-20015") && (crc == 0x06979F19u || crc == 0x40DA9BB8u || crc == 0x844B58EEu)) return 1;
 if (!strcmp(serial, "SLUS-20001") && (crc == 0x67454C1Eu || crc == 0xE84C9242u)) return 1;
 return !strcmp(serial, "SCES-50001") && (crc == 0x0DD8941Cu || crc == 0xD07E8F35u);
}


int lrps2_patch_manager_output_mode(const char* value)
{
 if (!value || !strcmp(value, "Progressive (VESA)")) return LRPS2_DISPLAY_OUTPUT_VESA;
 if (!strcmp(value, "Progressive (Cable)")) return LRPS2_DISPLAY_OUTPUT_CABLE;
 return LRPS2_DISPLAY_OUTPUT_STOCK;
}
void lrps2_patch_manager_output_request(int output)
{
 s_output_requested = output >= LRPS2_DISPLAY_OUTPUT_STOCK && output <= LRPS2_DISPLAY_OUTPUT_VESA ? output : LRPS2_DISPLAY_OUTPUT_STOCK;
}
int lrps2_patch_manager_output_active(void) { return s_output_active; }
int lrps2_patch_manager_display_state_mode(void)
{
 return s_display_active | (s_display_active && s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE ? LRPS2_DISPLAY_STATE_CABLE | LRPS2_DISPLAY_STATE_CABLE720 : 0);
}
uint32_t lrps2_patch_manager_display_output_word(uint32_t address, uint32_t value)
{
 const ttt_cable_display_profile* p = s_display_cable;
 size_t i;
 if (ttt_display_early_japan())
 {
  const ttt_early_display_profile* early=ttt_display_early_profile();
  return s_output_active==LRPS2_DISPLAY_OUTPUT_CABLE && address==early->crt_mode ? 0x24060050u : value;
 }
 if (ttt_display_korea())
  return s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE && address == 0x0039B0ECu ? 0x24060050u : value;
 if (s_output_active != LRPS2_DISPLAY_OUTPUT_CABLE || !p) return value;
 /* JP3 Cable needs 180 colour pages. A 448-square PSMCT16S shadow
  * occupies pages 180..228; UI resources occupy 229..255. Stage and
  * fighter textures keep their original addresses starting at page 256. */
 if (s_display_crc == 0x06979F19u && s_display_active == LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
 {
  switch (address)
  {
   case 0x005109B8u: return 0x00001CA7u;
   case 0x005109D0u: return 0x00001D27u;
   case 0x005109E8u: return 0x00001D67u;
   case 0x00510A00u: return 0x00001DC0u;
   case 0x00510A18u: return 0x00001F80u;
   case 0x0045B3E0u: return 0x0A0700B4u;
   case 0x0045B3F0u: case 0x0045B3F4u:
   case 0x0045B440u: case 0x0045B444u: return 0x00007200u;
   case 0x0045B400u: case 0x0045B404u: return 0x01BF0000u;
   case 0x0045B460u: case 0x0045B464u: return 0x00008E00u;
   case 0x0045B470u: case 0x0045B474u: return 0x01BE0001u;
   case 0x003424E4u: return 0x3C0143E0u;
   case 0x00356B94u: return 0x3C0764A1u;
   case 0x00356BA0u: return 0x34E7D680u;
  }
 }

 /* DTV uses two CRTC clocks per pixel. PAL's SDK adds 16 clocks to DX;
  * compensate here so both families scan the same 1440-clock envelope. */
 if (address == p->crt_mode) return 0x24060050u;
 if (address == p->crt_dy) return 0x26450023u;
 if (address == p->crt_dx) return 0x64E30000u | p->dx;
 if (address == p->crt_dw) return 0x2602059Fu;
 if (address >= p->clear_first && address <= p->clear_first + 0x98u && !(address & 7u))
 {
  uint32_t n = (address - p->clear_first) / 8u;
  return (value & 0xFFFF0000u) | (0x6980u + ((n + 1u) / 2u) * 0x480u);
 }
 for (i = 0; i < p->count; i++)
  if (p->words[i].address == address) return p->words[i].value;
 return value;
}


void lrps2_patch_manager_display_request(int mode, int no_interlacing_hint)
{
	s_display_requested = mode >= LRPS2_PATCH_DISPLAY_OFF && mode <= LRPS2_PATCH_DISPLAY_AUTO_MAX_FX ? mode : 0;
	s_display_hint = no_interlacing_hint != 0;
}

int lrps2_patch_manager_display_hint(void)
{
	return s_display_hint;
}

int lrps2_patch_manager_display_requested(void)
{
	return s_display_requested;
}

void lrps2_patch_manager_display_latch(int mode)
{
	s_display_active = mode >= LRPS2_PATCH_DISPLAY_OFF && mode <= LRPS2_PATCH_DISPLAY_AUTO_MAX_FX ? mode : 0;
 if ((ttt_display_korea() || ttt_display_early_japan()) && s_display_active) s_display_active = LRPS2_PATCH_DISPLAY_AUTO;
 s_output_active = s_display_active ? s_output_requested : LRPS2_DISPLAY_OUTPUT_STOCK;
 ttt_wide_cache_projection();
}

int lrps2_patch_manager_display_active(void)
{
	return s_display_active;
}


int lrps2_patch_manager_display_mode(const char* value)
{
	if (value)
	{
		if (!strcmp(value, "AUTO"))
			return LRPS2_PATCH_DISPLAY_AUTO;
		if (!strcmp(value, "AUTO (MAX)"))
			return LRPS2_PATCH_DISPLAY_AUTO_MAX;
		if (!strcmp(value, "AUTO (MAX FX)"))
			return LRPS2_PATCH_DISPLAY_AUTO_MAX_FX;
	}
	return LRPS2_PATCH_DISPLAY_OFF;
}

int lrps2_patch_manager_display_select(int requested, int hint,
	int verified_boot, int supported_renderer)
{
	if (requested < LRPS2_PATCH_DISPLAY_AUTO || requested > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX ||
		!hint || !verified_boot || !supported_renderer)
		return LRPS2_PATCH_DISPLAY_OFF;
	return ttt_display_korea() || ttt_display_early_japan() ? LRPS2_PATCH_DISPLAY_AUTO : requested;
}


#include "ridge_racer_v/patches.h"
#include "ridge_racer_v/display_policy.h"
#include "ridge_racer_v/pal_fps/generated.h"
#include "ridge_racer_v/display_boot/generated.h"

const lrps2_patch_write_t *lrps2_rr5_display_boot(const lrps2_rr5_display *d, size_t *count)
{
	if (!count)
		return NULL;
	*count = 0;
	if (!d || !d->serial || (d->mode != LRPS2_RR5_DISPLAY_AUTO &&
		d->mode != LRPS2_RR5_DISPLAY_MAX) ||
		(d->output != LRPS2_RR5_OUTPUT_VESA && d->output != LRPS2_RR5_OUTPUT_CABLE))
		return NULL;
#define RR5_BOOT(region) do { \
	if (d->output == LRPS2_RR5_OUTPUT_CABLE) { *count = COUNT(rr5_display_##region##_cable); return rr5_display_##region##_cable; } \
	*count = COUNT(rr5_display_##region##_vesa); return rr5_display_##region##_vesa; } while (0)
	if (d->crc == 0x4f9c7fcfu && !strcmp(d->serial, "SLPS-20001")) RR5_BOOT(jp);
	if (d->crc == 0x06ad9ca0u && !strcmp(d->serial, "SLUS-20002")) RR5_BOOT(us);
	if (d->crc == 0x5bbc2f40u && !strcmp(d->serial, "SCES-50000")) RR5_BOOT(pal);
#undef RR5_BOOT
	return NULL;
}

#include "ttt/widescreen.h"
#include "ttt/retail_stack.h"
#include "ttt/memory_profiles.h"
#include "ttt/cache_heap.h"
#include "ttt/fast_io_builds.h"
#include "ttt/patches.h"
#include "ttt/usa1_feature_patches.h"
#include "ttt/pal_feature_patches.h"
#include "ttt/jp3_feature_patches.h"
#include "ttt/korea_code_optimizations.h"
#include "ttt/korea_fps_patches.h"

static uint32_t s_fps_boot_crc;
void lrps2_patch_manager_ttt_fps_boot_profile(uint32_t crc){s_fps_boot_crc=crc;}
int lrps2_patch_manager_ttt_fps_boot_verified(uint32_t crc)
{ return (crc!=0xD73A8856u && !lrps2_ttt_early_fps_supported(crc)) || s_fps_boot_crc==crc; }
/* Read-only preflight: immutable instructions only; pose caches and snapshots
 * are game progress and are never treated as executable identity. */
uint32_t lrps2_patch_manager_korea_legacy_fps_word(uint32_t address,uint32_t value)
{
 switch(address)
 {
  case 0xF8980u:return 0x3C06FFC7u;
  case 0xF898Cu:return 0xC463CC00u;
  case 0xF8B24u:return 0x15600007u;
  default:return address>=0xFFF84u && address<0xFFFB0u ? 0u : value;
 }
}

uint32_t lrps2_patch_manager_korea_unguarded_fps_word(uint32_t address,uint32_t value)
{
 switch(address)
 {
  case 0xF81BCu:return 0xAC450000u;
  case 0xF81C0u:return 0x10460009u;
  case 0xF820Cu:return 0xAC450000u;
  case 0xF8210u:return 0x10460009u;
  case 0xF825Cu:return 0xAC450000u;
  case 0xF8260u:return 0x10460009u;
  case 0xF8550u:return 0xAC650000u;
  case 0xF8554u:return 0x10660009u;
  case 0xF859Cu:return 0xAC450000u;
  case 0xF85A0u:return 0x10460009u;
  default:return address>=0xFEC00u && address<0xFECF0u ? 0u : value;
 }
}

/* Older saves may resume inside the six-word selector. Preserve the
 * entire old code image, including the zero extension, on reload. */
uint32_t lrps2_patch_manager_korea_prior_selector_word(uint32_t address,uint32_t value)
{
 switch(address)
 {
  case 0xFFF8Cu:return 0x1060E2EDu;
  case 0xFFF94u:return 0x0803E2CBu;
  default:return address>=0xFFF90u && address<0xFFFB0u ? 0u : value;
 }
}

static int ttt_korea_fps_word_valid(const unsigned char *ram, size_t size,
 const lrps2_patch_write_t *p, int native,int legacy)
{
 uint32_t v,w=p->value;
 if (p->address > size || size-p->address < 4u) return 0;
 memcpy(&v,ram+p->address,4u);
 if (native && p->address==0x357E88u) w=0x0C03E902u;
 if (native && (p->address==0xF84D8u || p->address==0xF8D80u)) w=0x0803E903u;
 if (legacy&4) w=lrps2_patch_manager_korea_prior_selector_word(p->address,w);
 if (legacy&1) w=lrps2_patch_manager_korea_legacy_fps_word(p->address,w);
 if (legacy&2) w=lrps2_patch_manager_korea_unguarded_fps_word(p->address,w);
 if (p->address==0x3A085Cu && v==0x8E020018u) return 1;
 if (p->address==0x3A0860u && v==0) return 1;
 return v==w;
}
static int ttt_fps_preflight(uint32_t crc, unsigned fps,
 const void *memory, size_t size,int boot,int legacy)
{
 const unsigned char *ram=(const unsigned char*)memory;
 const lrps2_patch_write_t *rows;
 size_t i,n;
 uint32_t entry,pair_a,pair_b,phase,real;
 int original=1,native,rate,zero=1;
 uint32_t v;
 if (crc!=0xD73A8856u) return !legacy;
 if (!ram || size<0x2000000u) return 0;
 memcpy(&pair_a,ram+0x3A085Cu,4u);
 memcpy(&pair_b,ram+0x3A0860u,4u);
 if(pair_a==0x8E020018u || pair_b==0)
 {
  if(pair_a!=0x8E020018u || pair_b!=0 || !ttt_display_korea() ||
     !s_display_active || s_output_active==LRPS2_DISPLAY_OUTPUT_STOCK) return 0;
 }
 else if(!((pair_a==0xDC620000u && pair_b==0x0002137Au) ||
           (pair_a==0x3C020010u && pair_b==0x8C42FF38u))) return 0;
 for (i=0;i<COUNT(ttt_korea_off);i++)
  if (!ttt_korea_fps_word_valid(ram,size,ttt_korea_off+i,0,0)) original=0;
 /* An unverified boot cannot safely retain active FPS hooks at stock cadence. */
 if (!original && !lrps2_patch_manager_ttt_fps_boot_verified(crc)) return 0;
 if (original)
 {
  for (i=0;i<COUNT(ttt_korea_120);i++)
   if (ttt_korea_120[i].address<0x100000u)
   {
    memcpy(&v,ram+ttt_korea_120[i].address,4u);
    if(v)zero=0;
   }
  if(zero)
  {
   if(legacy)return 0;
   for(i=0xFFF00u;i<0xFFF40u;i+=4u)
   {memcpy(&v,ram+i,4u);if(v)return 0;}
   for(i=0xFC4D0u;i<0xFDD00u;i+=4u)
   {memcpy(&v,ram+i,4u);if(v)return 0;}
   return 1;
  }
  memcpy(&entry,ram+0xF84D8u,4u);
  native=entry==0x0803E903u;
 }
 else
 {
  memcpy(&entry,ram+0x357E88u,4u);
  native=entry==0x0C03E902u;
 }
 for (rate=0;rate<2;rate++)
 {
  rows=rate?ttt_korea_120:ttt_korea_90;
  n=rate?COUNT(ttt_korea_120):COUNT(ttt_korea_90);
  for (i=0;i<n;i++)
   if ((!original || rows[i].address<0x100000u) &&
       !ttt_korea_fps_word_valid(ram,size,rows+i,native,legacy)) break;
  if (i==n)
  {
   memcpy(&phase,ram+0xFFF00u,4u);memcpy(&real,ram+0xFFF04u,4u);
   /* The helper stores phase+60 before subtracting its period; a state
    * can stop between those instructions. Preserve that bounded transient. */
   if(phase>(rate?180u:150u) || phase%30u || real>1u)return 0;
   return boot || fps==(rate?120u:90u);
  }
 }
 return 0;
}

int lrps2_patch_manager_korea_legacy_fps_state(uint32_t crc,unsigned fps,const void *ram,size_t size)
{
 uint32_t branch;
 if(crc!=0xD73A8856u || (fps!=90 && fps!=120) || !ram || size<0x2000000u)return 0;
 memcpy(&branch,(const unsigned char*)ram+0xF8B24u,4u);
 return branch==0x15600007u && (ttt_fps_preflight(crc,fps,ram,size,0,1) ||
  ttt_fps_preflight(crc,fps,ram,size,0,3));
}

int lrps2_patch_manager_korea_unguarded_fps_state(uint32_t crc,unsigned fps,const void *ram,size_t size)
{ return (fps==90 || fps==120) && (ttt_fps_preflight(crc,fps,ram,size,0,2) ||
        ttt_fps_preflight(crc,fps,ram,size,0,3) ||
        ttt_fps_preflight(crc,fps,ram,size,0,6)); }

int lrps2_patch_manager_korea_prior_selector_state(uint32_t crc,unsigned fps,const void *ram,size_t size)
{ return (fps==90 || fps==120) && (ttt_fps_preflight(crc,fps,ram,size,0,4) ||
        ttt_fps_preflight(crc,fps,ram,size,0,6)); }

int lrps2_patch_manager_ttt_fps_state_preflight(uint32_t crc,unsigned fps,const void *ram,size_t size)
{ if(lrps2_ttt_early_fps_supported(crc))return lrps2_ttt_early_fps_state_preflight(crc,lrps2_patch_manager_ttt_fps_boot_verified(crc)?fps:0,ram,size);
 return ttt_fps_preflight(crc,fps,ram,size,0,0) ||
        lrps2_patch_manager_korea_prior_selector_state(crc,fps,ram,size) ||
        lrps2_patch_manager_korea_legacy_fps_state(crc,fps,ram,size) ||
        lrps2_patch_manager_korea_unguarded_fps_state(crc,fps,ram,size); }

#include "ttt/early_jp_codeopt.h"
#include "ttt/display_patches.h"
#include "ttt/display_resume.h"
#include "ttt/pal_display_patches.h"
#include "ttt/pal_display_resume.h"
#include "ttt/usa1_display_patches.h"
#include "ttt/usa1_display_resume.h"
#include "ttt/jp3_display_patches.h"
typedef struct patch_manager_game
{
	const char *serial;
	int title;
	const lrps2_patch_write_t *off;
	const lrps2_patch_write_t *fps60;
	const lrps2_patch_write_t *fps90;
	const lrps2_patch_write_t *fps120;
	const lrps2_patch_write_t *gfx_off;
	const lrps2_patch_write_t *gfx;
	const lrps2_patch_write_t *interlaced;
	const lrps2_patch_write_t *progressive;
	const lrps2_patch_write_t *menus;
	const lrps2_patch_write_t *wide_off;
	const lrps2_patch_write_t *wide;
	uint32_t wide_factors;
	uint32_t crc;
	unsigned num_off;
	unsigned num60;
	unsigned num90;
	unsigned num120;
	unsigned num_gfx_off;
	unsigned num_gfx;
	unsigned num_interlaced;
	unsigned num_progressive;
	unsigned num_menus;
	unsigned num_wide_off;
	unsigned num_wide;
	const lrps2_patch_write_t *aa1_off;
	const lrps2_patch_write_t *aa1;
	unsigned num_aa1_off;
	unsigned num_aa1;
} patch_manager_game_t;

int lrps2_patch_manager_ttt_fps_boot_preflight(uint32_t crc,unsigned fps,const void *ram,size_t size)
{ if(lrps2_ttt_early_fps_supported(crc))return lrps2_ttt_early_fps_boot_preflight(crc,fps,ram,size);
 return ttt_fps_preflight(crc,fps,ram,size,1,0) ||
        ttt_fps_preflight(crc,fps,ram,size,1,1) ||
        ttt_fps_preflight(crc,fps,ram,size,1,2) ||
        ttt_fps_preflight(crc,fps,ram,size,1,3) ||
        ttt_fps_preflight(crc,fps,ram,size,1,4) ||
        ttt_fps_preflight(crc,fps,ram,size,1,6); }

static const patch_manager_game_t games[] = {
	{"SLPS-20001", LRPS2_PATCH_TITLE_RIDGE_RACER_V, slps20001_off, slps20001_60, slps20001_90, slps20001_120,
		slps20001_gfx_off, slps20001_gfx, slps20001_interlaced, slps20001_progressive, slps20001_menus,
		slps20001_wide_off, slps20001_wide, SLPS20001_WIDE_FACTORS, 0x4F9C7FCFu,
		COUNT(slps20001_off), COUNT(slps20001_60), COUNT(slps20001_90), COUNT(slps20001_120),
		COUNT(slps20001_gfx_off), COUNT(slps20001_gfx),
		COUNT(slps20001_interlaced), COUNT(slps20001_progressive), COUNT(slps20001_menus),
		COUNT(slps20001_wide_off), COUNT(slps20001_wide),
		slps20001_aa1_off, slps20001_aa1, COUNT(slps20001_aa1_off), COUNT(slps20001_aa1)},
	{"SLUS-20001", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, slus20001_off, slus20001_off, slus20001_90, slus20001_120,
		slus20001_gfx_off, slus20001_gfx, NULL, NULL, NULL, NULL, NULL, 0, 0x67454C1Eu,
		COUNT(slus20001_off), COUNT(slus20001_off), COUNT(slus20001_90), COUNT(slus20001_120),
		COUNT(slus20001_gfx_off), COUNT(slus20001_gfx), 0, 0, 0, 0, 0, NULL, NULL, 0, 0},
	{"SLUS-20002", LRPS2_PATCH_TITLE_RIDGE_RACER_V, slus20002_off, slus20002_60, slus20002_90, slus20002_120,
		slus20002_gfx_off, slus20002_gfx, slus20002_interlaced, slus20002_progressive, slus20002_menus,
		slus20002_wide_off, slus20002_wide, SLUS20002_WIDE_FACTORS, 0x06AD9CA0u,
		COUNT(slus20002_off), COUNT(slus20002_60), COUNT(slus20002_90), COUNT(slus20002_120),
		COUNT(slus20002_gfx_off), COUNT(slus20002_gfx),
		COUNT(slus20002_interlaced), COUNT(slus20002_progressive), COUNT(slus20002_menus),
		COUNT(slus20002_wide_off), COUNT(slus20002_wide),
		slus20002_aa1_off, slus20002_aa1, COUNT(slus20002_aa1_off), COUNT(slus20002_aa1)},
 {"SLUS-20001", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, ttt_usa1_off, ttt_usa1_off, ttt_usa1_90, ttt_usa1_120,
  ttt_usa1_gfx_off, ttt_usa1_gfx, NULL, NULL, NULL, NULL, NULL, 0, 0xE84C9242u,
  COUNT(ttt_usa1_off), COUNT(ttt_usa1_off), COUNT(ttt_usa1_90), COUNT(ttt_usa1_120),
  COUNT(ttt_usa1_gfx_off), COUNT(ttt_usa1_gfx), 0, 0, 0, 0, 0, NULL, NULL, 0, 0},
 {"SCES-50001", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, ttt_pal1_off, ttt_pal1_60, ttt_pal1_90, ttt_pal1_120,
  ttt_pal1_gfx_off, ttt_pal1_gfx, NULL, NULL, NULL, NULL, NULL, 0, 0x0DD8941Cu,
  COUNT(ttt_pal1_off), COUNT(ttt_pal1_60), COUNT(ttt_pal1_90), COUNT(ttt_pal1_120),
  COUNT(ttt_pal1_gfx_off), COUNT(ttt_pal1_gfx), 0, 0, 0, 0, 0, NULL, NULL, 0, 0},
 {"SCES-50001", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, ttt_pal2_off, ttt_pal2_60, ttt_pal2_90, ttt_pal2_120,
  ttt_pal2_gfx_off, ttt_pal2_gfx, NULL, NULL, NULL, NULL, NULL, 0, 0xD07E8F35u,
  COUNT(ttt_pal2_off), COUNT(ttt_pal2_60), COUNT(ttt_pal2_90), COUNT(ttt_pal2_120),
  COUNT(ttt_pal2_gfx_off), COUNT(ttt_pal2_gfx), 0, 0, 0, 0, 0, NULL, NULL, 0, 0},
 {"SLPS-20015", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, ttt_jp3_off, ttt_jp3_off, ttt_jp3_90, ttt_jp3_120,
 ttt_jp3_gfx_off, ttt_jp3_gfx, NULL, NULL, NULL, NULL, NULL, 0, 0x06979F19u,
 COUNT(ttt_jp3_off), COUNT(ttt_jp3_off), COUNT(ttt_jp3_90), COUNT(ttt_jp3_120),
 COUNT(ttt_jp3_gfx_off), COUNT(ttt_jp3_gfx), 0, 0, 0, 0, 0, NULL, NULL, 0, 0},
 /* Korean retail60Hz simulation with interpolated90/120 presentation. */
 {"SCPS-56002", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, ttt_korea_off, ttt_korea_off, ttt_korea_90, ttt_korea_120,
 ttt_korea_gfx_off, ttt_korea_gfx, NULL, NULL, NULL, NULL, NULL, 0, 0xD73A8856u,
 COUNT(ttt_korea_off), COUNT(ttt_korea_off), COUNT(ttt_korea_90), COUNT(ttt_korea_120),
 COUNT(ttt_korea_gfx_off), COUNT(ttt_korea_gfx), 0, 0, 0, 0, 0, NULL, NULL, 0, 0},
 {"SLPS-20015", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, NULL,NULL,NULL,NULL, ttt_jp120_lz_off,ttt_jp120_lz_on,NULL,NULL,NULL,NULL,NULL,0,0x40DA9BB8u, 0,0,0,0,8,8,0,0,0,0,0, NULL, NULL, 0, 0},
 {"SLPS-20015", LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT, NULL,NULL,NULL,NULL, ttt_jp200_lz_off,ttt_jp200_lz_on,NULL,NULL,NULL,NULL,NULL,0,0x844B58EEu, 0,0,0,0,8,8,0,0,0,0,0, NULL, NULL, 0, 0},
	{"SCES-50000", LRPS2_PATCH_TITLE_RIDGE_RACER_V, sces50000_off, sces50000_60, NULL, NULL,
		sces50000_gfx_off, sces50000_gfx, NULL, NULL, NULL, NULL, NULL, 0, 0x5bbc2f40u,
		COUNT(sces50000_off), COUNT(sces50000_60), 0, 0,
		COUNT(sces50000_gfx_off), COUNT(sces50000_gfx), 0, 0, 0, 0, 0,
		sces50000_aa1_off, sces50000_aa1, COUNT(sces50000_aa1_off), COUNT(sces50000_aa1)}
};

unsigned lrps2_patch_manager_fps(const char *value)
{
	if (!value)
		return 0;
	if (!strcmp(value, "60"))
		return 60;
	if (!strcmp(value, "90"))
		return 90;
	if (!strcmp(value, "120"))
		return 120;
	return 0;
}

unsigned lrps2_patch_manager_vblank_hz(unsigned fps)
{
	return (fps == 60 || fps == 90 || fps == 120) ? fps : 0;
}

int lrps2_patch_manager_ee_cycle_rate(int title, unsigned fps)
{
	if (fps == 120)
		return 3;
	/* a turn of this loop that draws a picture between two states and
	 * steps the logic too is a long one */
	if (fps == 90)
		return title == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT ? 3 : 2;
	return 0;
}

static int ttt_pal_game(int index)
{
 return index >= 0 && (size_t)index < COUNT(games) &&
  (games[index].crc == 0x0DD8941Cu || games[index].crc == 0xD07E8F35u);
}
unsigned lrps2_patch_manager_game_pal_hz(int index, unsigned fps)
{
 return ttt_pal_game(index) && (fps == 60 || fps == 90 || fps == 120) ? fps : 50;
}
int lrps2_patch_manager_game_ee_cycle_rate(int index, int title, unsigned fps)
{
 return ttt_pal_game(index) && fps == 60 ? 3 : lrps2_patch_manager_ee_cycle_rate(title, fps);
}
int lrps2_patch_manager_ee_cycle_rate_for_game(int index, unsigned fps)
{
	int title = lrps2_patch_manager_title(index);
	/* Measured on the PAL race path: its 50-Hz frame budget needs 20%
	 * more EE work at 60 Hz. The available 130% step meets that budget. */
	if (title == LRPS2_PATCH_TITLE_RIDGE_RACER_V && fps == 60 &&
		lrps2_patch_manager_native_fps(index) == 50)
		return 1;
	return lrps2_patch_manager_ee_cycle_rate(title, fps);
}

size_t lrps2_patch_manager_games(void)
{
	return COUNT(games);
}

const char *lrps2_patch_manager_game(size_t index, uint32_t *crc)
{
	if (index >= COUNT(games))
		return NULL;
	if (crc)
		*crc = games[index].crc;
	return games[index].serial;
}

int lrps2_patch_manager_find(const char *serial, uint32_t crc)
{
	size_t i;

	if (!serial)
		return -1;
	for (i = 0; i < COUNT(games); i++)
	{
		if (games[i].crc == crc && !strcmp(games[i].serial, serial))
			return (int)i;
	}
	return -1;
}

int lrps2_patch_manager_title(int index)
{
	if (index < 0 || (size_t)index >= COUNT(games))
		return -1;
	return games[index].title;
}

unsigned lrps2_patch_manager_native_fps(int index)
{
	if (index < 0 || (size_t)index >= COUNT(games))
		return 0;
	return games[index].crc == 0x5bbc2f40u &&
		!strcmp(games[index].serial, "SCES-50000") ? 50 : 60;
}

const lrps2_patch_write_t *lrps2_patch_manager_fps_unlock(int index,
		unsigned fps, size_t *count)
{
	const patch_manager_game_t *game;

	*count = 0;
	if (index < 0 || (size_t)index >= COUNT(games))
		return NULL;
	game = &games[index];
	switch (fps)
	{
		case 0:
			*count = game->num_off;
			return game->off;
		case 60:
			*count = game->num60;
			return game->fps60;
		case 90:
			*count = game->num90;
			return game->fps90;
		case 120:
			*count = game->num120;
			return game->fps120;
		default:
			break;
	}
	return NULL;
}

const lrps2_patch_write_t *lrps2_patch_manager_graphics(int index, int enabled, size_t *count)
{
	*count = 0;
	if (index < 0 || (size_t)index >= COUNT(games))
		return NULL;
	/* RR5's legacy bundle cannot bypass the independent option gates. */
	if (games[index].title == LRPS2_PATCH_TITLE_RIDGE_RACER_V)
		enabled = 0;
	if (enabled)
	{
		*count = games[index].num_gfx;
		return games[index].gfx;
	}
	*count = games[index].num_gfx_off;
	return games[index].gfx_off;
}

int lrps2_patch_manager_rr5_draw_distance_visible(int rr5, int graphics)
{
 return rr5 && graphics;
}

int lrps2_patch_manager_rr5_draw_distance_supported(int index)
{
 if (index < 0 || (size_t)index >= COUNT(games) ||
  games[index].title != LRPS2_PATCH_TITLE_RIDGE_RACER_V) return 0;
 return games[index].crc == 0x4f9c7fcfu || games[index].crc == 0x06ad9ca0u;
}

const lrps2_patch_write_t *lrps2_patch_manager_rr5_graphics(int index,
 int graphics, int draw_distance, int force_texture_lod0, size_t *count)
{
 *count = 0;
 if (index < 0 || (size_t)index >= COUNT(games) ||
  games[index].title != LRPS2_PATCH_TITLE_RIDGE_RACER_V) return NULL;
 if (force_texture_lod0 || (graphics && draw_distance &&
  lrps2_patch_manager_rr5_draw_distance_supported(index)))
 {
  *count = games[index].num_gfx;
  return games[index].gfx;
 }
 *count = games[index].num_gfx_off;
 return games[index].gfx_off;
}

uint32_t lrps2_patch_manager_rr5_graphics_word(uint32_t address, uint32_t value,
 int draw_distance, int car_detail)
{
 /* The course wrapper and car selector have distinct native entry sites. */
 if (!draw_distance && (address == 0x0021d8f8u || address == 0x0021d900u))
  return address == 0x0021d8f8u ? 0x0c08742cu : 0x0c08742eu;
 if (address >= 0x000fc084u && address < 0x000fc19cu)
 {
  unsigned offset = (unsigned)(address - 0x000fc084u);
  unsigned row = offset / 20u, column = (offset % 20u) / 4u;
  /* Seven detailed rows followed by seven original-detail safety rows.
   * First four detailed thresholds are exactly four times native values.
   * The last entry is the independent disappearance distance. */
  if (column == 4u) return draw_distance ? 0x41800000u : 0x41000000u;
  if (!car_detail && row < 7u && value) return value - 0x01000000u;
 }
 return value;
}

/* Regional Code Optimizations are independent of FPS/display support. */
int lrps2_patch_manager_ttt_graphics_supported(const char* serial,uint32_t crc)
{
 int index=lrps2_patch_manager_find(serial,crc);
 if(index>=0)return games[index].title==LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT && games[index].num_gfx!=0;
 return serial && ((!strcmp(serial,"SCPS-56002") && crc==0xD73A8856u) ||
  (!strcmp(serial,"SLPS-20015") && (crc==0x40DA9BB8u || crc==0x844B58EEu)));
}
int lrps2_patch_manager_ttt_native_vu1_supported(const char* serial,uint32_t crc)
{
 switch(crc){
  case 0x67454C1Eu:case 0xE84C9242u:case 0x0DD8941Cu:case 0xD07E8F35u:case 0x06979F19u:case 0xD73A8856u:
   return lrps2_patch_manager_ttt_graphics_supported(serial,crc);
  default:return 0;
 }
}
const lrps2_patch_write_t *lrps2_patch_manager_ttt_graphics(const char* serial,uint32_t crc,int enabled,size_t* count)
{
 int index=lrps2_patch_manager_find(serial,crc);
 if(index>=0 && games[index].title==LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT)return lrps2_patch_manager_graphics(index,enabled,count);
 *count=0;
 if(!lrps2_patch_manager_ttt_graphics_supported(serial,crc))return NULL;
 if(crc==0x40DA9BB8u){*count=COUNT(ttt_jp120_lz_on);return enabled?ttt_jp120_lz_on:ttt_jp120_lz_off;}
 if(crc==0x844B58EEu){*count=COUNT(ttt_jp200_lz_on);return enabled?ttt_jp200_lz_on:ttt_jp200_lz_off;}
 *count=enabled?COUNT(ttt_korea_gfx):COUNT(ttt_korea_gfx_off);
 return enabled?ttt_korea_gfx:ttt_korea_gfx_off;
}

int lrps2_patch_manager_aa1_enabled(int graphics_enabled, int suppressed)
{
 (void)graphics_enabled;
 (void)suppressed;
 return 0;
}

const lrps2_patch_write_t *lrps2_patch_manager_aa1(int index,
		int graphics_enabled, int suppressed, size_t *count)
{
	*count = 0;
	if (index < 0 || (size_t)index >= COUNT(games))
		return NULL;
	if (lrps2_patch_manager_aa1_enabled(graphics_enabled, suppressed))
	{
		*count = games[index].num_aa1;
		return games[index].aa1;
	}
	*count = games[index].num_aa1_off;
	return games[index].aa1_off;
}

const lrps2_patch_write_t *lrps2_patch_manager_interlace(int index, int mode, size_t *count)
{
	*count = 0;
	if (index < 0 || (size_t)index >= COUNT(games))
		return NULL;
	if (mode == LRPS2_PATCH_INTERLACE_ON)
	{
		*count = games[index].num_interlaced;
		return games[index].interlaced;
	}
	if (mode == LRPS2_PATCH_INTERLACE_MENUS)
	{
		*count = games[index].num_menus;
		return games[index].menus;
	}
	*count = games[index].num_progressive;
	return games[index].progressive;
}

const lrps2_patch_write_t *lrps2_patch_manager_widescreen(int index, int enabled, size_t *count)
{
	*count = 0;
	if (index < 0 || (size_t)index >= COUNT(games))
		return NULL;
	if (enabled)
	{
		*count = games[index].num_wide;
		return games[index].wide;
	}
	*count = games[index].num_wide_off;
	return games[index].wide_off;
}

size_t lrps2_patch_manager_widescreen_factors(int index, unsigned aspect, lrps2_patch_write_t *factors)
{
	/* 16:9, 16:10, 21:9 and 32:9 over 4:3. */
	static const float wider[4] = {
		(16.0f / 9.0f) / (4.0f / 3.0f), (16.0f / 10.0f) / (4.0f / 3.0f),
		(21.0f / 9.0f) / (4.0f / 3.0f), (32.0f / 9.0f) / (4.0f / 3.0f)
	};
	float distance;
	float height;

	if (index < 0 || (size_t)index >= COUNT(games) || aspect < 1 || aspect > 4
			|| !games[index].num_wide)
		return 0;
	height   = wider[aspect - 1];
	distance = 1.0f / height;
	factors[0].address = games[index].wide_factors;
	factors[1].address = games[index].wide_factors + 4;
	memcpy(&factors[0].value, &distance, sizeof(distance));
	memcpy(&factors[1].value, &height, sizeof(height));
	return 2;
}

static int ttt_expansion_supported(int index)
{
	return index >= 0 && (size_t)index < COUNT(games) && games[index].crc == 0x67454c1eu &&
		   !strcmp(games[index].serial, "SLUS-20001");
}
int lrps2_patch_manager_ttt_expansion_supported(const char* serial, uint32_t crc)
{
 return lrps2_patch_manager_ttt_widescreen_find(serial, crc) >= 0 && ttt_memory_profile(crc) != NULL;
}
int lrps2_patch_manager_ttt_expansion(const char* serial, uint32_t crc,
 const char* value, uint32_t ee_ram, uint32_t iop_ram)
{
 return lrps2_patch_manager_ttt_expansion_supported(serial, crc) && value &&
  !strcmp(value, "Auto") && ee_ram == 0x08000000u && iop_ram == 0x00800000u;
}
int lrps2_patch_manager_expansion(int index, const char* value,
 uint32_t ee_ram, uint32_t iop_ram)
{
 if (index < 0 || (size_t)index >= COUNT(games)) return 0;
 return lrps2_patch_manager_ttt_expansion(games[index].serial, games[index].crc, value, ee_ram, iop_ram);
}

const lrps2_patch_write_t* lrps2_patch_manager_expansion_boot(int index, size_t* count)
{
	*count = 0;
	if (!ttt_expansion_supported(index))
		return NULL;
	*count = COUNT(ttt_expansion_boot);
	return ttt_expansion_boot;
}

const lrps2_patch_write_t* lrps2_patch_manager_expansion_stack(int index, size_t* count)
{
	*count = 0;
	if (!ttt_expansion_supported(index))
		return NULL;
	*count = 2;
	return ttt_expansion_boot;
}

int lrps2_patch_manager_ttt_fast_io_supported(const char* serial, uint32_t crc)
{
 return lrps2_patch_manager_ttt_widescreen_find(serial, crc) >= 0 &&
  ttt_fastio_identity(crc) != NULL;
}
int lrps2_patch_manager_ttt_fast_io(const char* serial, uint32_t crc,
 const char* value, const char* image_path)
{
 return lrps2_patch_manager_ttt_fast_io_supported(serial, crc) &&
  image_path && *image_path && strncmp(image_path, "cdrom://", 8u) && value && !strcmp(value, "Auto");
}
int lrps2_patch_manager_fast_io(int index, const char* value, const char* image_path)
{
 if (index < 0 || (size_t)index >= COUNT(games)) return 0;
 return lrps2_patch_manager_ttt_fast_io(games[index].serial, games[index].crc,
  value, image_path);
}


static int ttt_display_supported_index(int index)
{
 return ttt_display_early_japan() || ttt_display_korea() || ttt_display_jp3() || ttt_display_pal() || ttt_display_usa1() ? index < 0 || ((size_t)index < COUNT(games) && games[index].crc == s_display_crc) : ttt_expansion_supported(index);
}

const lrps2_patch_write_t* lrps2_patch_manager_display_boot(int index, int mode, size_t* count)
{
	*count = 0;
	if (!ttt_display_supported_index(index))
		return NULL;
 if (ttt_display_early_japan())
 {
  const ttt_early_display_profile* early=ttt_display_early_profile();
  if (mode < LRPS2_PATCH_DISPLAY_AUTO || mode > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX) return NULL;
  *count=early->count;return early->on;
 }
 if (ttt_display_korea())
 {
  if (mode < LRPS2_PATCH_DISPLAY_AUTO || mode > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX) return NULL;
  *count = COUNT(ttt_korea_display_native448_on);
  return ttt_korea_display_native448_on;
 }
	if (mode == LRPS2_PATCH_DISPLAY_AUTO)
	{
		*count = ttt_display_jp3() ? COUNT(ttt_jp3_display_boot_1) : ttt_display_pal() ? COUNT(ttt_pal_display_boot_1) : ttt_display_usa1() ? COUNT(ttt_usa1_display_boot_1) : COUNT(ttt_display_boot_1);
		return ttt_display_jp3() ? ttt_jp3_display_boot_1 : ttt_display_pal() ? ttt_pal_display_boot_1 : ttt_display_usa1() ? ttt_usa1_display_boot_1 : ttt_display_boot_1;
	}
	if (mode == LRPS2_PATCH_DISPLAY_AUTO_MAX)
	{
		*count = ttt_display_jp3() ? COUNT(ttt_jp3_display_boot_2) : ttt_display_pal() ? COUNT(ttt_pal_display_boot_2) : ttt_display_usa1() ? COUNT(ttt_usa1_display_boot_2) : COUNT(ttt_display_boot_2);
		return ttt_display_jp3() ? ttt_jp3_display_boot_2 : ttt_display_pal() ? ttt_pal_display_boot_2 : ttt_display_usa1() ? ttt_usa1_display_boot_2 : ttt_display_boot_2;
	}
	if (mode == LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
	{
		*count = ttt_display_jp3() ? COUNT(ttt_jp3_display_boot_3) : ttt_display_pal() ? COUNT(ttt_pal_display_boot_3) : ttt_display_usa1() ? COUNT(ttt_usa1_display_boot_3) : COUNT(ttt_display_boot_3);
		return ttt_display_jp3() ? ttt_jp3_display_boot_3 : ttt_display_pal() ? ttt_pal_display_boot_3 : ttt_display_usa1() ? ttt_usa1_display_boot_3 : ttt_display_boot_3;
	}
	return NULL;
}

const lrps2_patch_write_t* lrps2_patch_manager_display_periodic(int index, int mode, size_t* count)
{
	*count = 0;
 if (ttt_display_korea() || ttt_display_early_japan()) return NULL;
	if (!ttt_display_supported_index(index) || mode < LRPS2_PATCH_DISPLAY_AUTO || mode > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
		return NULL;
	*count = ttt_display_jp3() ? COUNT(ttt_jp3_display_periodic) : ttt_display_pal() ? COUNT(ttt_pal_display_periodic) : ttt_display_usa1() ? COUNT(ttt_usa1_display_periodic) : COUNT(ttt_display_periodic);
	return ttt_display_jp3() ? ttt_jp3_display_periodic : ttt_display_pal() ? ttt_pal_display_periodic : ttt_display_usa1() ? ttt_usa1_display_periodic : ttt_display_periodic;
}

/* Both conversions operate on the engine's bounded 2D packet in place.
 * Stage VU packets do not pass through these scalar draw-list commits. */
static unsigned ttt_ui_flags(void)
{
 if (!s_display_active || s_output_active == LRPS2_DISPLAY_OUTPUT_STOCK || ttt_display_korea() || ttt_display_early_japan()) return 0;
 return (s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE ? 1u : 0u) |
  (s_display_active >= LRPS2_PATCH_DISPLAY_AUTO_MAX ? 2u : 0u) |
  (ttt_display_jp3() ? 4u : 0u);
}
static const ttt_ui_profile* ttt_ui_find(uint32_t crc)
{
 size_t i;
 for (i = 0; i < COUNT(ttt_ui_profiles); i++)
  if (ttt_ui_profiles[i].crc == crc) return &ttt_ui_profiles[i];
 return NULL;
}
static uint32_t ttt_ui_override(const ttt_ui_profile* ui, uint32_t address, uint32_t value)
{
 size_t i;
 if (ui) for (i = 0; i < ui->count; i++)
  if (ui->words[i].address == address) return ui->words[i].value;
 return value;
}
/* Old saved states carry the complete previous helper. Accept that exact
 * version, never a mixture of the two, before upgrading while paused. */
static int ttt_ui_matches(const lrps2_patch_write_t* words, size_t count,
 const unsigned char* ram, size_t size)
{
 size_t i;
 uint32_t value;
 for (i = 0; i < count; i++)
 {
  if (words[i].address > size || size - words[i].address < 4u) return 0;
  memcpy(&value, ram + words[i].address, 4);
  if (value != words[i].value) return 0;
 }
 return 1;
}
static int ttt_ui_bounds(const ttt_ui_profile* ui, size_t size)
{
 size_t i;
 if (!ui || size < 0x000FDE8Cu) return 0;
 for (i = 0; i < ui->count; i++)
  if (ui->words[i].address > size || size - ui->words[i].address < 4u) return 0;
 return 1;
}

static int ttt_display_apply_words(uint32_t crc, int boot,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t address, uint32_t value))
{
 const lrps2_patch_write_t* words;
 const ttt_cable_display_profile* cable;
 const ttt_ui_profile* ui;
 unsigned ui_flags;
 size_t count, i;
 uint32_t current, want;
 int index;
 if (!s_display_active || !s_display_crc || crc != s_display_crc) return 1;
 if (!ram || !write_word) return 0;
 if (ttt_display_early_japan())
 {
  const ttt_early_display_profile* early=ttt_display_early_profile();
  int original=1,installed=1;
  if (!boot) return 1;
  for (i=0;i<early->count;i++)
  {
   const lrps2_patch_write_t* p=&early->on[i];
   if (p->address>size || size-p->address<4u) return 0;
   memcpy(&current,ram+p->address,4u);
   if (current!=early->off[i].value) original=0;
   if (current!=lrps2_patch_manager_display_output_word(p->address,p->value)) installed=0;
  }
  /* The helper arena and every original site are verified as one owner.
   * Never complete a mixed, occupied or unknown installation. */
  if (!original && !installed) return 0;
  if (!original) return 1;
  for (i=0;i<early->count;i++)
   write_word(early->on[i].address,lrps2_patch_manager_display_output_word(early->on[i].address,early->on[i].value));
  return 1;
 }
 if (ttt_display_korea())
 {
  int original = 1, installed = 1;
  if (!boot) return 1;
  for (i = 0; i < COUNT(ttt_korea_display_native448_on); i++)
  {
   const lrps2_patch_write_t* p = &ttt_korea_display_native448_on[i];
   if (p->address > size || size - p->address < 4u) return 0;
   memcpy(&current, ram + p->address, 4u);
   if (current != ttt_korea_display_native448_off[i].value) original = 0;
   if (current != lrps2_patch_manager_display_output_word(p->address,p->value)) installed = 0;
  }
  /* Never complete a partial or unknown installation. */
  if (!original && !installed) return 0;
  if (!original) return 1;
  for (i = 0; i < COUNT(ttt_korea_display_native448_on); i++)
  {
   const lrps2_patch_write_t* p = &ttt_korea_display_native448_on[i];
   write_word(p->address,lrps2_patch_manager_display_output_word(p->address,p->value));
  }
  return 1;
 }
 cable = boot && s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE ? s_display_cable : NULL;
 ui_flags = boot ? ttt_ui_flags() : 0;
 ui = ui_flags ? ttt_ui_find(crc) : NULL;
 if (ui_flags && !ttt_ui_bounds(ui, size)) return 0;
 index = ttt_display_pal() ? -1 : lrps2_patch_manager_find("SLUS-20001", crc);
 words = boot ? lrps2_patch_manager_display_boot(index, s_display_active, &count) :
  lrps2_patch_manager_display_periodic(index, s_display_active, &count);
 if (!words || !count) return 0;
 for (i = 0; i < count; i++)
  if (words[i].address > size || size - words[i].address < 4u) return 0;
 /* Validate the extension before either table can write guest RAM. */
 if (cable)
  for (i = 0; i < cable->count; i++)
   if (cable->words[i].address > size ||
       size - cable->words[i].address < 4u) return 0;
 for (i = 0; i < count; i++)
 {
  want = boot ? ttt_ui_override(ui, words[i].address,
   lrps2_patch_manager_display_output_word(words[i].address, words[i].value)) : words[i].value;
  memcpy(&current, ram + words[i].address, 4);
  if (current != want) write_word(words[i].address, want);
 }
 if (cable)
  for (i = 0; i < cable->count; i++)
  {
   const lrps2_patch_write_t* p = &cable->words[i];
   if (p->address > size || size - p->address < 4u) return 0;
   want = ttt_ui_override(ui, p->address, p->value);
   memcpy(&current, ram + p->address, 4);
   if (current != want) write_word(p->address, want);
  }
 if (ui)
 {
  for (i = 0; i < ui->count; i++)
  {
   const lrps2_patch_write_t* p = &ui->words[i];
   memcpy(&current, ram + p->address, 4);
   if (current != p->value) write_word(p->address, p->value);
  }
  memcpy(&current, ram + 0x000FDE88u, 4);
  if (current != ui_flags) write_word(0x000FDE88u, ui_flags);
 }
 return 1;
}
int lrps2_patch_manager_display_apply_boot(uint32_t crc, const unsigned char* ram,
 size_t size, void (*write_word)(uint32_t address, uint32_t value))
{
 return ttt_display_apply_words(crc, 1, ram, size, write_word);
}
int lrps2_patch_manager_display_apply_periodic(uint32_t crc, const unsigned char* ram,
 size_t size, void (*write_word)(uint32_t address, uint32_t value))
{
 return ttt_display_apply_words(crc, 0, ram, size, write_word);
}

/* Crowd bounds already use the aspect-adjusted screen matrix. Cable
 * widens its raster to 720, so the template must use 2048 +/- 360 too.
 * Constructors copy it into two fixed owners; repair those copies once
 * on state load, before their normal per-frame scratchpad copy. Do not
 * touch vertical/depth bounds, unknown data or uninitialised owners.
 * There is no new guest instruction or work in ordinary frames. */
static void ttt_crowd_resume(unsigned char* ram, size_t size,
 void (*clear)(uint32_t address, uint32_t bytes))
{
 static const uint32_t profiles[][4] = {
  {0x67454C1Eu, 0x00454340u, 0x01FC0CC0u, 0x01FC2340u},
  {0xE84C9242u, 0x00454240u, 0x01FC0BC0u, 0x01FC2240u},
  {0x0DD8941Cu, 0x004586F0u, 0x01FC4BC0u, 0x01FC6240u},
  {0xD07E8F35u, 0x004586F0u, 0x01FC4BC0u, 0x01FC6240u},
  {0x06979F19u, 0x00452F20u, 0x01EE49C0u, 0x01EE6040u},
 };
 size_t i, j;
 uint32_t lo, hi, address;
 const uint32_t* profile = NULL;
 const uint32_t new_lo = 0x44D30000u, new_hi = 0x45168000u;
 if (s_output_active != LRPS2_DISPLAY_OUTPUT_CABLE) return;
 for (i = 0; i < COUNT(profiles); i++)
  if (profiles[i][0] == s_display_crc) profile = profiles[i];
 if (!profile) return;
 for (j = 1; j < 4; j++)
 {
  address = profile[j];
  if (address > size || size - address < 20u) continue;
  memcpy(&lo, ram + address, 4);
  memcpy(&hi, ram + address + 16u, 4);
  if (lo != 0x44D80000u || hi != 0x45140000u) continue;
  clear(address, 4u);
  clear(address + 16u, 4u);
  memcpy(ram + address, &new_lo, 4);
  memcpy(ram + address + 16u, &new_hi, 4);
 }
}

/* A loaded FMV may retain the old setup in RAM and in the GS. Return a
 * borrowed seven-qword, register-only packet for immediate synchronous
 * replay after the CPUs/ring are parked. Never insert into a partial tag.
 * Constructors use the display stride; coded texture widths stay original. */
const unsigned char* lrps2_patch_manager_display_movie_resume(unsigned char* ram,
 size_t size, int packet_boundary, void (*clear)(uint32_t, uint32_t))
{
 static const uint32_t profiles[][4] = {
  {0x67454C1Eu,0x0039D494u,0x008BF040u,0x005F5C20u},
  {0xE84C9242u,0x0039D40Cu,0x008BEF40u,0x005F5B20u},
  {0x0DD8941Cu,0x0039DF24u,0x008C2F40u,0x005F9B20u},
  {0xD07E8F35u,0x0039DF24u,0x008C2F40u,0x005F9B20u},
  {0x06979F19u,0x0039BEF4u,0x007E2D40u,0x005E5B20u}
 };
 static const uint32_t setup[28] = {
  0x00008006u,0x10000000u,14u,0u,1u,0u,26u,0u,
  0x010A0000u,0u,76u,0u,0u,0u,71u,0u,
  0x02CF0000u,0u,64u,0u,0u,0u,24u,0u,5u,0u,8u,0u
 };
 const uint32_t* p = NULL;
 unsigned i;
 uint32_t value, pitch = 0x010C0000u;
 uint16_t mode;
 if (!ram || !clear || !packet_boundary || !s_display_active ||
     s_output_active != LRPS2_DISPLAY_OUTPUT_CABLE) return NULL;
 for (i = 0; i < COUNT(profiles); i++)
  if (profiles[i][0] == s_display_crc) p = profiles[i];
 if (!p || p[1] > size || size - p[1] < 4u ||
     p[2] > size || size - p[2] < sizeof(setup) ||
     p[3] > size || size - p[3] < 2u) return NULL;
 memcpy(&value, ram + p[1], 4);
 memcpy(&mode, ram + p[3], 2);
 if (value != 0x2406000Cu || mode != 2u) return NULL;
 for (i = 0; i < COUNT(setup); i++)
 {
  memcpy(&value, ram + p[2] + i * 4u, 4);
  /* SCISSOR Y comes from the movie's coded height. Preserve that
   * bounded inclusive range; it is not the display's storage stride. */
  if (i == 17u)
  {
   if (value & 0xFC00FFFFu) return NULL;
  }
  else if (value != setup[i]) return NULL;
 }
 clear(p[2] + 32u, 4u);
 memcpy(ram + p[2] + 32u, &pitch, 4);
 return ram + p[2];
}

/* Mode 5 deliberately skips the second mesh group at character select.
 * Progressive output exposes that group's old waist boundary. The boot
 * instruction enables both groups only on that mode's existing path.
 * Repair its latched flag once for old selection savestates; leave other
 * modes and unknown flags alone. No new ordinary-frame work is needed. */
static void ttt_select_body_resume(unsigned char* ram, size_t size,
 void (*clear)(uint32_t address, uint32_t bytes))
{
 static const uint32_t profiles[][3] = {
  {0x67454C1Eu, 0x005F5C20u, 0x005F67C0u},
  {0xE84C9242u, 0x005F5B20u, 0x005F66C0u},
  {0x0DD8941Cu, 0x005F9B20u, 0x005FA6B8u},
  {0xD07E8F35u, 0x005F9B20u, 0x005FA6B8u},
  {0x06979F19u, 0x005E5B20u, 0x005E6628u},
 };
 size_t i;
 uint16_t mode;
 uint32_t flag, zero = 0;
 for (i = 0; i < COUNT(profiles); i++)
 {
  const uint32_t* p = profiles[i];
  if (p[0] != s_display_crc) continue;
  if (p[1] > size || size - p[1] < 2u ||
      p[2] > size || size - p[2] < 4u) return;
  memcpy(&mode, ram + p[1], 2);
  memcpy(&flag, ram + p[2], 4);
  if (mode == 5u && flag == 1u)
  {
   clear(p[2], 4u);
   memcpy(ram + p[2], &zero, 4);
  }
  return;
 }
}

int lrps2_patch_manager_display_resume(int index, int mode, unsigned char* ram,
 size_t size, void (*clear)(uint32_t address, uint32_t bytes))
{
 size_t i;
 uint32_t current, descriptor_low, descriptor_high;
 int cable_legacy = 0, ui_modern = 0, movie_pitch_legacy = 0;
 const ttt_ui_profile* ui;
 unsigned ui_flags;
 const ttt_display_resume_word* words = ttt_display_pal() ? ttt_pal_display_resume_words : ttt_display_usa1() ? ttt_usa1_display_resume_words : ttt_display_resume_words;
 const size_t count = ttt_display_pal() ? COUNT(ttt_pal_display_resume_words) : ttt_display_usa1() ? COUNT(ttt_usa1_display_resume_words) : COUNT(ttt_display_resume_words);
 /* Upgrade only the complete original logo quartet in an otherwise
  * exact early Japanese native installation. Mixed code stays invalid. */
 if (ttt_display_early_japan())
 {
  const ttt_early_display_profile* early=ttt_display_early_profile();
  int original_logo=1, installed_logo=1;
  if (mode < LRPS2_PATCH_DISPLAY_AUTO || mode > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX) return 1;
  if (!ram || !clear) return 0;
  for (i=0;i<early->count;i++)
  {
   const lrps2_patch_write_t* p=&early->on[i];
   uint32_t expected;
   if (p->address>size || size-p->address<4u) return 0;
   memcpy(&current,ram+p->address,4u);
   expected=lrps2_patch_manager_display_output_word(p->address,p->value);
   if (i<early->logo_count)
   {
    if (current!=early->off[i].value) original_logo=0;
    if (current!=expected) installed_logo=0;
   }
   else if (current!=expected) return 0;
  }
  if (!original_logo && !installed_logo) return 0;
  if (!installed_logo)
   for (i=0;i<early->logo_count;i++)
   {
    const lrps2_patch_write_t* p=&early->on[i];
    clear(p->address,4u);
    memcpy(ram+p->address,&p->value,4u);
   }
  return 1;
 }
 /* Korea has no legacy helper or data migration. Its entire immutable
  * native448 installation must match before a loaded state can run. */
 if (ttt_display_korea())
 {
  if (mode < LRPS2_PATCH_DISPLAY_AUTO || mode > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX) return 1;
  if (!ram || !clear) return 0;
  for (i = 0; i < COUNT(ttt_korea_display_native448_on); i++)
  {
   const lrps2_patch_write_t* p = &ttt_korea_display_native448_on[i];
   if (p->address > size || size - p->address < 4u) return 0;
   memcpy(&current,ram+p->address,4u);
   if (current != lrps2_patch_manager_display_output_word(p->address,p->value)) return 0;
  }
  return 1;
 }
 /* The old JP3 progressive logo retained both field shifts and origins.
  * Accept the entire original quartet or its complete replacement. */
 if (ttt_display_jp3())
 {
  const lrps2_patch_write_t* jp_words;
  static const lrps2_patch_write_t retail_logo[] = {
   {0x00365D2Cu,0x00052843u}, {0x00365D44u,0x24A57900u},
   {0x00365E04u,0x00031842u}, {0x00365E0Cu,0x24630790u}
  };
  size_t jp_count;
  int original_logo = 1, installed_logo = 1;
  const ttt_ui_profile* jp_ui;
  if (mode < LRPS2_PATCH_DISPLAY_AUTO || mode > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
   return 1;
  if (!ram || !clear) return 0;
  jp_words = lrps2_patch_manager_display_boot(index, mode, &jp_count);
  if (!jp_words || jp_count < COUNT(retail_logo)) return 0;
  jp_ui = ttt_ui_find(s_display_crc);
  if (!ttt_ui_bounds(jp_ui, size) ||
      !ttt_ui_matches(jp_ui->words, jp_ui->count, ram, size)) return 0;
  for (i = 0; i < jp_count; i++)
  {
   const lrps2_patch_write_t* p = &jp_words[i];
   uint32_t expected;
   if (p->address >= 0x00400000u && p->address != 0x0045B3E0u &&
       !(p->address >= 0x0043EC20u && p->address <= 0x0043EC50u && !(p->address & 15u)) &&
       !(p->address >= 0x0043EC68u && p->address <= 0x0043EC98u && (p->address & 15u) == 8u) &&
       p->address != 0x005109B8u && p->address != 0x005109D0u &&
       p->address != 0x005109E8u && p->address != 0x00510A00u &&
       p->address != 0x00510A18u) continue;
   if (p->address > size || size - p->address < 4u) return 0;
   expected = ttt_ui_override(jp_ui, p->address,
    lrps2_patch_manager_display_output_word(p->address, p->value));
   memcpy(&current, ram + p->address, 4u);
   if (i >= jp_count - COUNT(retail_logo))
   {
    const lrps2_patch_write_t* original = &retail_logo[i - (jp_count - COUNT(retail_logo))];
    if (p->address != original->address) return 0;
    if (current != original->value) original_logo = 0;
    if (current != expected) installed_logo = 0;
   }
   else if (current != expected) return 0;
  }
  if (!original_logo && !installed_logo) return 0;
  if (s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE)
  {
   if (!s_display_cable) return 0;
   for (i = 0; i < s_display_cable->code_count; i++)
   {
    const lrps2_patch_write_t* p = &s_display_cable->words[i];
    if (p->address > size || size - p->address < 4u) return 0;
    memcpy(&current, ram + p->address, 4u);
    if (current != ttt_ui_override(jp_ui, p->address, p->value)) return 0;
   }
  }
  if (size < 0x000FDE8Cu) return 0;
  memcpy(&current, ram + 0x000FDE88u, 4u);
  if (current != ttt_ui_flags()) return 0;
  if (!installed_logo)
   for (i = jp_count - COUNT(retail_logo); i < jp_count; i++)
   {
    const lrps2_patch_write_t* p = &jp_words[i];
    clear(p->address, 4u);
    memcpy(ram + p->address, &p->value, 4u);
   }
  ttt_crowd_resume(ram, size, clear);
  ttt_select_body_resume(ram, size, clear);
  return 1;
 }
 if (!ttt_display_supported_index(index) || mode < LRPS2_PATCH_DISPLAY_AUTO || mode > LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
  return 1;
 if (!ram || !clear) return 0;
 ui_flags = ttt_ui_flags();
 ui = ui_flags ? ttt_ui_find(s_display_crc) : NULL;
 if (ui_flags)
 {
  if (!ttt_ui_bounds(ui, size)) return 0;
  memcpy(&current, ram + ui->commit, 4);
  ui_modern = current == 0x0803DFF0u;
  if (ui_modern)
  {
   if (!ttt_ui_matches(ui->words, ui->count, ram, size) &&
       !ttt_ui_matches(ui->legacy_words, ui->legacy_count, ram, size) &&
       !ttt_ui_matches(ui->previous_words, ui->previous_count, ram, size)) return 0;
   memcpy(&current, ram + 0x000FDE88u, 4);
   if (current != ui_flags) return 0;
  }
  else
  {
   /* The old commit and common bridge are the only accepted migration
    * origins; no repair follows an unknown or partial installation. */
   memcpy(&current, ram + ui->commit, 4);
   if (current != 0x27BDFFA0u) return 0;
   memcpy(&current, ram + ui->commit + 4u, 4);
   if (current != 0xFFB40040u) return 0;
   memcpy(&current, ram + ui->common, 4);
   if (current != 0x14800003u && current != 0x0803F7A4u) return 0;
   memcpy(&current, ram + ui->common + 4u, 4);
   if (current) return 0;
  }
 }

 if (s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE)
 {
  if (!s_display_cable || size < 0x000FDF40u) return 0;
  memcpy(&descriptor_low, ram + 0x000FDF38u, 4);
  memcpy(&descriptor_high, ram + 0x000FDF3Cu, 4);
  cable_legacy = descriptor_low == 0x8D2C0008u && descriptor_high == 0x8D2D000Cu;
  if (!cable_legacy && (descriptor_low != 0xDD2C0008u || descriptor_high)) return 0;
  for (i = 0; i < s_display_cable->code_count; i++)
  {
   const lrps2_patch_write_t* p = &s_display_cable->words[i];
   if (p->address > size || size - p->address < 4u) return 0;
   memcpy(&current, ram + p->address, 4);
   if (current == p->value) continue;
   if (p->address == s_display_cable->movie_frame_code && current == 0x00063183u)
   {
    movie_pitch_legacy = 1;
    continue;
   }
   if (ui_modern && current == ttt_ui_override(ui, p->address, p->value)) continue;
   if (cable_legacy && ((p->address == 0x000FDF38u && current == 0x8D2C0008u) ||
       (p->address == 0x000FDF3Cu && current == 0x8D2D000Cu) ||
       (p->address == s_display_cable->panel_commit && current == s_display_cable->panel_original))) continue;
   return 0;
  }
 }
 if (ttt_display_pal() && mode == LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
 {
  if (size < 0x00356C3Cu) return 0;
  memcpy(&current, ram + 0x00356C38u, 4);
  if (current != 0x34E71B80u) return 0;
 }

 for (i = 0; i < count; i++)
 {
  const ttt_display_resume_word* p = &words[i];
  if (p->address > size || size - p->address < 4u) return 0;
  memcpy(&current, ram + p->address, 4);
  /* The first height fix used a 320-line logical bottom without the
   * GS's sixteen-line draw offset. Accept only that exact middle version. */
  if (current != p->original && current != p->value &&
      !(p->original == 0x27D10120u && p->value == 0x27D10150u &&
        current == 0x27D10140u)) return 0;
 }
 /* All immutable code and resume words have been checked. Upgrade only
  * the known old descriptor loads and panel tail call, while paused. */
 if (s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE && cable_legacy)
  for (i = 0; i < s_display_cable->code_count; i++)
  {
   const lrps2_patch_write_t* p = &s_display_cable->words[i];
   memcpy(&current, ram + p->address, 4);
   if (current == p->value) continue;
   clear(p->address, 4u);
   memcpy(ram + p->address, &p->value, 4);
  }
 if (s_output_active == LRPS2_DISPLAY_OUTPUT_CABLE && movie_pitch_legacy && !cable_legacy)
 {
  const uint32_t pitch_code = 0x2406000Cu;
  clear(s_display_cable->movie_frame_code, 4u);
  memcpy(ram + s_display_cable->movie_frame_code, &pitch_code, 4);
 }
 for (i = 0; i < count; i++)
 {
  const ttt_display_resume_word* p = &words[i];
  memcpy(&current, ram + p->address, 4);
  if (current == p->value) continue;
  clear(p->address, 4u);
  memcpy(ram + p->address, &p->value, 4);
 }
 if (ui)
 {
  for (i = 0; i < ui->count; i++)
  {
   const lrps2_patch_write_t* p = &ui->words[i];
   memcpy(&current, ram + p->address, 4);
   if (current == p->value) continue;
   clear(p->address, 4u);
   memcpy(ram + p->address, &p->value, 4);
  }
  memcpy(&current, ram + 0x000FDE88u, 4);
  if (current != ui_flags)
  {
   clear(0x000FDE88u, 4u);
   memcpy(ram + 0x000FDE88u, &ui_flags, 4);
  }
 }
 ttt_crowd_resume(ram, size, clear);
 ttt_select_body_resume(ram, size, clear);
 return 1;
}

uint32_t lrps2_patch_manager_display_fps_word(int mode, uint32_t address, uint32_t value)
{
	if (mode >= LRPS2_PATCH_DISPLAY_AUTO && mode <= LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
	{
  if (ttt_display_korea() && address == 0x003A085Cu) return 0x8E020018u;
  if (ttt_display_korea() && address == 0x003A0860u) return 0;
		if (address == (ttt_display_jp3() ? 0x0039CCF4u : ttt_display_pal() ? 0x0039ED24u : ttt_display_usa1() ? 0x0039E20Cu : 0x0039E294u))
			return 0x8E020018u;
		if (address == (ttt_display_jp3() ? 0x0039CCF8u : ttt_display_pal() ? 0x0039ED28u : ttt_display_usa1() ? 0x0039E210u : 0x0039E298u))
			return 0;
	}
	return value;
}

unsigned lrps2_patch_manager_display_hz(int mode, unsigned fps)
{
	if (!fps && mode >= LRPS2_PATCH_DISPLAY_AUTO && mode <= LRPS2_PATCH_DISPLAY_AUTO_MAX_FX)
		return ttt_display_pal() ? 50 : 60;
	return fps;
}

/* A game-side resource selector is independent of GS hardware mipmapping.
 * Validate the complete routine before changing either instruction. Imported
 * states may contain our complete pair, but never accept a partial pair. */
#include "ttt/ground_lod.h"
int lrps2_patch_manager_ttt_ground_lod(uint32_t crc, int force_lod0,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t address, uint32_t value))
{
 const struct ttt_ground_lod_profile* p = NULL;
 uint32_t current, want;
 size_t i;
 int original = 1, installed = 1;
 if (!ram || !write_word) return 0;
 for (i = 0; i < COUNT(ttt_ground_lod_profiles); i++)
  if (ttt_ground_lod_profiles[i].crc == crc) p = &ttt_ground_lod_profiles[i];
 if (!p || p->address > size || size - p->address < sizeof(p->words)) return 0;
 for (i = 0; i < COUNT(p->words); i++)
 {
  memcpy(&current, ram + p->address + 4u * i, 4u);
  want = i == p->patch_index ? 0x03E00008u : i == p->patch_index + 1u ? 0x24020001u : p->words[i];
  if (current != p->words[i]) original = 0;
  if (current != want) installed = 0;
 }
 if (!original && !installed) return 0;
 if ((force_lod0 && installed) || (!force_lod0 && original)) return 1;
 for (i = p->patch_index; i < p->patch_index + 2u; i++)
 {
  want = force_lod0 ? (i == p->patch_index ? 0x03E00008u : 0x24020001u) : p->words[i];
  write_word(p->address + 4u * i, want);
 }
 return 1;
}

#include "ttt/texture_detail.h"
int lrps2_patch_manager_ttt_texture_detail_supported(uint32_t crc)
{
 size_t i;
 for(i=0;i<COUNT(ttt_texture_profiles);i++)
  if(ttt_texture_profiles[i].crc==crc) return 1;
 return 0;
}
int lrps2_patch_manager_ttt_texture_detail(uint32_t crc, int enabled,
 const unsigned char* ram, size_t size, void (*write_word)(uint32_t,uint32_t))
{
 size_t i;
 for(i=0;i<COUNT(ttt_texture_profiles);i++)
  if(ttt_texture_profiles[i].crc==crc)
   return ttt_texture_apply(&ttt_texture_profiles[i],enabled,ram,size,write_word);
 return 0;
}

#include "ridge_racer_v/fps_resume.h"
