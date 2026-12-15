#ifndef LRPS2_PATCH_MANAGER_H
#define LRPS2_PATCH_MANAGER_H

#include <stddef.h>
#include <stdint.h>
#include "ridge_racer_v/display.h"

#ifdef __cplusplus
extern "C" {
#endif

void lrps2_patch_manager_ttt_fps_boot_profile(uint32_t crc);
int lrps2_patch_manager_ttt_fps_boot_verified(uint32_t crc);
/* Guards Korean immutable FPS code; other profiles currently pass through. */
int lrps2_patch_manager_ttt_fps_state_preflight(uint32_t crc, unsigned fps, const void *ram, size_t size);
int lrps2_patch_manager_korea_legacy_fps_state(uint32_t crc, unsigned fps, const void *ram, size_t size);
uint32_t lrps2_patch_manager_korea_unguarded_fps_word(uint32_t address, uint32_t value);
uint32_t lrps2_patch_manager_korea_prior_selector_word(uint32_t address, uint32_t value);
int lrps2_patch_manager_korea_unguarded_fps_state(uint32_t crc, unsigned fps, const void *ram, size_t size);
int lrps2_patch_manager_korea_prior_selector_state(uint32_t crc, unsigned fps, const void *ram, size_t size);
uint32_t lrps2_patch_manager_korea_legacy_fps_word(uint32_t address, uint32_t value);
int lrps2_patch_manager_ttt_fps_boot_preflight(uint32_t crc, unsigned fps, const void *ram, size_t size);

/* The Patch Manager: enhancement patches built into the core for the
 * games it knows, offered as core options while one of them runs. */

/* The low memory a patch keeps code and variables of its own in: below
 * the executable, where neither the kernel nor the game has anything.
 * A patch that keeps more than fits says where in its own comment. */
#define LRPS2_PATCH_CAVE_BEGIN 0x000F8000u
#define LRPS2_PATCH_CAVE_END   0x00100000u

/* One word written while it differs, at each vertical blank. */
typedef struct lrps2_patch_write
{
	uint32_t address;
	uint32_t value;
} lrps2_patch_write_t;

const lrps2_patch_write_t *lrps2_rr5_display_boot(const lrps2_rr5_display *display, size_t *count);

/* The pictures a second of an FPS Unlock option's value: 60, 90, 120,
 * or 0 for off and for anything else. */
unsigned lrps2_patch_manager_fps(const char *value);

/* The emulated vertical blank's rate in Hz for an FPS Unlock setting,
 * 0 for the console's own. */
unsigned lrps2_patch_manager_game_pal_hz(int index, unsigned fps);
int lrps2_patch_manager_game_ee_cycle_rate(int index, int title, unsigned fps);
unsigned lrps2_patch_manager_vblank_hz(unsigned fps);

/* The least EE cycle rate setting (EmuConfig.Speedhacks.EECycleRate) a
 * rate needs for a title (lrps2_patch_manager_title): the game runs one
 * turn of its loop each vertical blank, in less time. */
int lrps2_patch_manager_ee_cycle_rate(int title, unsigned fps);
/* A PAL 50-Hz executable needs the next EE clock step for a 60-Hz race.
 * The native rate and unknown games retain the configured clock. */
int lrps2_patch_manager_ee_cycle_rate_for_game(int index, unsigned fps);

/* How many discs have patches, and the serial and executable CRC of
 * disc index. */
size_t lrps2_patch_manager_games(void);
const char *lrps2_patch_manager_game(size_t index, uint32_t *crc);

/* The games with patches. A game's options are its own. */
enum lrps2_patch_title
{
	LRPS2_PATCH_TITLE_RIDGE_RACER_V = 0,
	LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT
};

/* The index of the disc with this serial and CRC, -1 for a disc without
 * patches or another pressing of one. */
int lrps2_patch_manager_find(const char *serial, uint32_t crc);

/* The game disc index is a pressing of, -1 for no disc. */
int lrps2_patch_manager_title(int index);

/* The game's original simulation cadence, or zero for no supported disc.
 * A PAL 60-Hz unlock must retain fifty whole ticks per second. */
unsigned lrps2_patch_manager_native_fps(int index);

/* The writes of disc index's FPS Unlock at fps (0 for off) and how many
 * they are. Off, they are the game's own words at the places the option
 * patches; NULL and 0 for a rate there is none for. */
const lrps2_patch_write_t *lrps2_patch_manager_fps_unlock(int index,
		unsigned fps, size_t *count);

/* The options below are a game's own: for a disc of a game without the
 * one asked for there are no writes, NULL and 0. */

/* Legacy graphics selector: Tekken Code Optimizations, or restoration of
 * RR5's old bundled hooks. RR5 enabling uses the independent gates below. */
const lrps2_patch_write_t *lrps2_patch_manager_graphics(int index,
		int enabled, size_t *count);

/* RR5 options compose at patch-list construction time. The shared immutable
 * payload contains independent course and car hooks. Force Texture LOD0 is
 * the sole option gate for car detail in Japan, US and PAL; distance is opt-in. */
int lrps2_patch_manager_rr5_draw_distance_visible(int rr5, int graphics);
int lrps2_patch_manager_rr5_draw_distance_supported(int index);
const lrps2_patch_write_t *lrps2_patch_manager_rr5_graphics(int index,
 int graphics, int draw_distance, int force_texture_lod0, size_t *count);
uint32_t lrps2_patch_manager_rr5_graphics_word(uint32_t address, uint32_t value,
 int draw_distance, int car_detail);

/* Restoration only: AA1 enabling has been removed. Legacy arguments cannot
 * enable it; original builder words also clear patches from old states. */
int lrps2_patch_manager_aa1_enabled(int graphics_enabled, int suppressed);
const lrps2_patch_write_t *lrps2_patch_manager_aa1(int index,
		int graphics_enabled, int suppressed, size_t *count);

/* Interlaced Output: off on every screen, on, or off but for the
 * menus. */
#define LRPS2_PATCH_INTERLACE_OFF   0
#define LRPS2_PATCH_INTERLACE_ON    1
#define LRPS2_PATCH_INTERLACE_MENUS 2

/* The writes of disc index's Interlaced Output in one of the modes
 * above, and how many they are. */
const lrps2_patch_write_t *lrps2_patch_manager_interlace(int index,
		int mode, size_t *count);

/* Nonzero while the running game draws fields and Interlaced Output
 * shows each of them whole: a renderer that draws several rows to a
 * line then gives a sprite's rows between two lines what the field half
 * a line down would read (paraLLEl-GS with super sampling, the hardware
 * renderers above native size), so that a picture drawn across two
 * fields is whole in one. */
extern int lrps2_patch_fields_shown_whole;

/* The writes of disc index's Widescreen, enabled or not, and how many
 * they are. Not enabled, they are the game's own words at the places
 * the option patches. */
const lrps2_patch_write_t *lrps2_patch_manager_widescreen(int index,
		int enabled, size_t *count);

/* Tekken widescreen has its own verified per-executable sites. Configure
 * on the paused game-change owner; apply on the EE patch owner or paused
 * state-load owner. write_word must invalidate changed EE code. A known
 * CRC with unexpected instructions returns 0 without any writes. */
int lrps2_patch_manager_ttt_widescreen_find(const char* serial, uint32_t crc);
/* Recognized title serial is distinct from a supported executable. Auto
 * follows a valid hint; unsupported executable/aspect requests stay stock. */
int lrps2_patch_manager_ttt_widescreen_title(const char* serial);
unsigned lrps2_patch_manager_ttt_widescreen_aspect(const char* serial,
 uint32_t crc, const char* value, unsigned hint);
void lrps2_patch_manager_ttt_widescreen_configure(const char* serial,
 uint32_t crc, unsigned aspect);
int lrps2_patch_manager_ttt_widescreen_apply(uint32_t crc,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t address, uint32_t value));

/* CPU/paused-owner TOOL compatibility. Validates the complete known SDK
 * startup sequence before changing the two stack-argument instructions.
 * A live stack and the heap policy are never changed by this helper. */
void lrps2_patch_manager_ttt_retail_stack_configure(const char* serial,
 uint32_t crc, int tool);
int lrps2_patch_manager_ttt_retail_stack_apply(uint32_t crc,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t address, uint32_t value));

/* Restart-time display request. AUTO variants require the global hint,
 * an exactly verified boot executable and a supported renderer. */
#define LRPS2_PATCH_DISPLAY_OFF 0
#define LRPS2_PATCH_DISPLAY_AUTO 1
#define LRPS2_PATCH_DISPLAY_AUTO_MAX 2
#define LRPS2_PATCH_DISPLAY_AUTO_MAX_FX 3
#define LRPS2_PATCH_DISPLAY_DEFAULT LRPS2_PATCH_DISPLAY_AUTO
/* ELF-entry writes (matching-mode states already carry them), and the
 * empty DMA descriptors maintained
 * at vblank. OFF and unsupported discs return no writes. */
const lrps2_patch_write_t* lrps2_patch_manager_display_boot(int index, int mode, size_t* count);
const lrps2_patch_write_t* lrps2_patch_manager_display_periodic(int index, int mode, size_t* count);
/* Paused state-load owner only. Validate every immutable word before any
 * write; invalidate changed code through clear before replacing it. */
/* Paused state repair only. A non-NULL seven-qword packet borrows RAM;
 * consume it synchronously before resuming the EE or reusing its storage. */
const unsigned char* lrps2_patch_manager_display_movie_resume(unsigned char* ram,
 size_t size, int packet_boundary, void (*clear)(uint32_t, uint32_t));
int lrps2_patch_manager_display_resume(int index, int mode, unsigned char* ram,
 size_t size, void (*clear)(uint32_t address, uint32_t bytes));

/* Compose the FPS movie waits with progressive output, not duplicate writes. */
uint32_t lrps2_patch_manager_display_fps_word(int mode, uint32_t address, uint32_t value);
/* Display AUTO is 60 Hz even when the separate FPS Unlock is off. */
unsigned lrps2_patch_manager_display_hz(int mode, unsigned fps);
int lrps2_patch_manager_display_mode(const char* value);
int lrps2_patch_manager_display_select(int requested, int hint,
	int verified_boot, int supported_renderer);
/* Configured before boot; active is latched by the paused boot owner. */
enum lrps2_display_output_hint {
 LRPS2_DISPLAY_OUTPUT_STOCK = 0,
 LRPS2_DISPLAY_OUTPUT_CABLE = 1,
 LRPS2_DISPLAY_OUTPUT_VESA = 2
};
#define LRPS2_DISPLAY_STATE_CABLE 8
#define LRPS2_DISPLAY_STATE_CABLE720 16
int lrps2_patch_manager_display_supported(const char* serial, uint32_t crc);
void lrps2_patch_manager_display_profile(uint32_t crc);
int lrps2_patch_manager_display_pal_movie_rows(void);
int lrps2_patch_manager_display_crc_compatible(uint32_t crc);
/* Boot and recurring ownership are separate: initialization is never
 * repeated by a frame callback, including after a pre-entry autoload. */
int lrps2_patch_manager_display_apply_boot(uint32_t crc, const unsigned char* ram,
 size_t size, void (*write_word)(uint32_t address, uint32_t value));
int lrps2_patch_manager_display_apply_periodic(uint32_t crc, const unsigned char* ram,
 size_t size, void (*write_word)(uint32_t address, uint32_t value));

int lrps2_patch_manager_output_mode(const char* value);
void lrps2_patch_manager_output_request(int output);
int lrps2_patch_manager_output_active(void);
int lrps2_patch_manager_display_state_mode(void);
uint32_t lrps2_patch_manager_display_output_word(uint32_t address, uint32_t value);
void lrps2_patch_manager_display_request(int mode, int no_interlacing_hint);
int lrps2_patch_manager_display_hint(void);
int lrps2_patch_manager_display_requested(void);
void lrps2_patch_manager_display_latch(int mode);
int lrps2_patch_manager_display_active(void);

/* Restart-only, exact disc plus active TOOL RAM. Unknown values stay off. */
int lrps2_patch_manager_expansion(int index, const char* value,
	uint32_t ee_ram, uint32_t iop_ram);
int lrps2_patch_manager_ttt_expansion_supported(const char* serial, uint32_t crc);
int lrps2_patch_manager_ttt_expansion(const char* serial, uint32_t crc,
 const char* value, uint32_t ee_ram, uint32_t iop_ram);
/* Guarded startup heap/GetMemorySize composition with the regional cache. */
void lrps2_patch_manager_ttt_heap_configure(const char* serial, uint32_t crc, int enabled);
int lrps2_patch_manager_ttt_heap_apply(uint32_t crc, const unsigned char* ram,
 size_t size, void (*write_word)(uint32_t address, uint32_t value));
/* Restart-only, exact disc and active Fast CD/DVD Access setting. */
int lrps2_patch_manager_fast_io(int index, const char* value, const char* image_path);
/* Code Optimizations may be verified before FPS/display for a region. */
int lrps2_patch_manager_ttt_graphics_supported(const char* serial,uint32_t crc);
/* Native VU1 requires an independently verified program layout. */
int lrps2_patch_manager_ttt_native_vu1_supported(const char* serial,uint32_t crc);
const lrps2_patch_write_t *lrps2_patch_manager_ttt_graphics(const char* serial,uint32_t crc,int enabled,size_t* count);
int lrps2_patch_manager_ttt_fast_io_supported(const char* serial, uint32_t crc);
int lrps2_patch_manager_ttt_fast_io(const char* serial, uint32_t crc,
 const char* value, const char* image_path);
/* Retail BIOS stack compatibility in TOOL mode, independent of caching. */
const lrps2_patch_write_t* lrps2_patch_manager_expansion_stack(int index, size_t* count);
/* Boot writes reserve the cache from the game's EE heap. */
const lrps2_patch_write_t* lrps2_patch_manager_expansion_boot(int index, size_t* count);

/* The two writes that set disc index's Widescreen to an aspect: 1 for
 * 16:9, 2 for 16:10, 3 for 21:9, 4 for 32:9. Returns how many it put
 * in factors, 0 for no disc or another aspect. */
size_t lrps2_patch_manager_widescreen_factors(int index, unsigned aspect,
		lrps2_patch_write_t *factors);

/* Force game-side ground resource LOD independently of display/code options.
 * Exact CRC and complete original/installed routine required; reversible. */
/* Authored higher-detail stage materials, guarded and reversible. */
int lrps2_patch_manager_ttt_texture_detail_supported(uint32_t crc);
int lrps2_patch_manager_ttt_texture_detail(uint32_t crc, int enabled,
 const unsigned char* ram, size_t size, void (*write_word)(uint32_t,uint32_t));
int lrps2_patch_manager_ttt_ground_lod(uint32_t crc, int force_lod0,
 const unsigned char* ram, size_t size,
 void (*write_word)(uint32_t address, uint32_t value));

int lrps2_patch_manager_rr5_fps_resume(uint32_t crc, unsigned fps, const unsigned char* ram, size_t size, void (*write_word)(uint32_t, uint32_t));

#ifdef __cplusplus
}
#endif

#endif
