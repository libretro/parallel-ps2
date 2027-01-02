#include "../patch_manager/ttt/early_fps.h"
#ifdef WIN32
#include <windows.h>
#endif

#include <retro_atomic.h>
#include <faulthandler.h>
#include "common/Pcsx2Defs.h"
#include "audio_queue.h"
#include "state_ext.h"
#include "dvd_fallback.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <libretro.h>
#include <stdarg.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <vfs/vfs_hybrid.h>
#include <compat/strl.h>

#include "libretro_core_options.h"

#include <math.h>
#include "../pcsx2/GS.h"
#include "../pcsx2/MTGSOwner.h"
#include "../patch_manager/ttt/native_vu1.h"
#include "../patch_manager/ttt/cache_loader.h"
#include "../pcsx2/SPU2/Global.h"
#include "../pcsx2/ps2/BiosTools.h"
#include "../pcsx2/CDVD/CDVD.h"
#include "../pcsx2/CDVD/CDVD_host.h"
#include "../pcsx2/CDVD/Ps1CD.h"
#include "../pcsx2/CDVD/IsoFS/iso9660.h"
#include "../pcsx2/USB/USB.h"
#include "../pcsx2/USB/usb-eyetoy/eyetoy-frontend.h"
#include "../pcsx2/USB/usb-python2/py2desc.h"
#include "../pcsx2/USB/usb-python2/usb-python2.h"
#include "../pcsx2/USB/usb-host.h"
#include "../pcsx2/FireWire/py1desc.h"
#include "../pcsx2/FireWire/p1io.h"
#include "../pcsx2/FW.h"
#include "../pcsx2/MemoryCardFile.h"
#include "../pcsx2/DEV9/ATA/HddCreate.h"
#include "../pcsx2/DEV9/ATA/HddImage.h"
#include "../pcsx2/CDVD/CDVDnvram.h"
#include "../pcsx2/MTVU.h"
#include "../pcsx2/Counters.h"
#include "../pcsx2/COP0.h"
#include "../pcsx2/Elfheader.h"
#include "../pcsx2/R3000A.h"
#include "../pcsx2/IopBios.h"
#include "../pcsx2/R5900.h"
#include "../pcsx2/VUmicro.h"
#include "../pcsx2/vtlb.h"
#include "../pcsx2/Host.h"

#include "HostFS.h"

#include "../common/WindowInfo.h"
#include "../pcsx2/GS/GSVR.h"
#include "../pcsx2/GS/GSEntry.h"
#include "../pcsx2/Gif_Unit.h"
#include "../pcsx2/GS/GSLibretroHooks.h"
#include "../pcsx2/VMManager.h"
#include "../pcsx2/FireWire/fw_bus.h"
#include "../pcsx2/GameDatabase.h"
#include "patches.h"
#include "../patch_manager/patch_manager.h"
#include "../patch_manager/ttt/native_pose.h"
#include "vtlb.h"
#include "disk_list.h"
#include "../pcsx2/Patch.h"

#include "../pcsx2/SPU2/spu2.h"
#include "../pcsx2/PAD/PAD.h"
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>

retro_environment_t environ_cb;
retro_video_refresh_t video_cb;
/* stderr when the frontend offers no log interface: every log line in
 * the core calls log_cb unguarded, and a null one is a crash on the
 * first of them. */
static void fallback_log(enum retro_log_level level, const char* fmt, ...)
{
	va_list ap;
	(void)level;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}
retro_log_printf_t log_cb = fallback_log;
static retro_audio_sample_batch_t batch_cb;
struct retro_hw_render_callback hw_render;

/* The core options, as the config they set: the fields directly, with
 * Pcsx2Config's own defaults for whatever no option touches, and the
 * hardware-dependent defaults applied before the options. Four values
 * no Pcsx2Config field holds ride beside it. VMManager copies this at
 * every LoadSettings, then diffs old against new as it always did. */
static Pcsx2Config s_option_config;
/* Pcsx2Config is a C struct: its defaults are set, not constructed, by
 * option_config_defaults() on the first libretro entry point that can
 * reach it. */
static bool s_option_config_ready = false;
static void option_config_defaults(void)
{
	if (s_option_config_ready)
		return;
	emu_config_init(&s_option_config);
	s_option_config_ready = true;
}
static bool        s_option_fast_boot = true;
static int         s_option_camera    = USB_CAMERA_NONE;
static char        s_option_memcards[PCSX2_PATH_MAX];
const Pcsx2Config* host_option_config(void) { option_config_defaults(); return &s_option_config; }
bool               host_option_fast_boot(void) { return s_option_fast_boot; }

/* The frontend's calendar, asked for as content is loaded, and whether the
 * console has been set by it since. */
static struct retro_calendar_time_interface s_calendar;
static bool        s_calendar_have  = false;
static bool        s_calendar_taken = false;

int host_clock_at_reset(int64_t* utc)
{
	struct retro_calendar_time start;
	if (!s_calendar_have)
		return HOST_CLOCK_NONE;
	if (s_calendar_taken)
		return HOST_CLOCK_RUNNING;
	if (!s_calendar.get_start_time(&start))
		return HOST_CLOCK_NONE;
	s_calendar_taken = true;
	*utc             = start.sec;
	return HOST_CLOCK_START;
}
const char*        host_option_memcard_path(void) { return s_option_memcards; }

bool pending_update_av_info = false;
/* The content's name without its extension; empty for shared cards. */
static char s_content_name[PCSX2_PATH_MAX];
const char* host_content_name(void) { return s_content_name; }

static retro_atomic_int_t cpu_thread_state;
/* Boot handshake: 0 = Initialize() still running, 1 = VM up, -1 = failed.
 * Written by cpu_thread_entry, read by retro_load_game. vm_initialize()
 * never waits on MTGS (GS opens lazily from retro_run), so
 * blocking retro_load_game on this cannot deadlock. */
static retro_atomic_int_t cpu_thread_boot_result;
/* The boot result is set once by the EE and waited for once by the
 * frontend. An eventcount, not a poll: the frontend registers,
 * re-checks, and parks; the EE notifies after it stores. Created on
 * first use and kept for the process. */
static retro_eventcount_t cpu_thread_boot_ec;
static bool               cpu_thread_boot_ec_inited = false;
static sthread_t* cpu_thread = NULL;
/* The boot parameters the EE thread starts with. Copied here so the
 * thread's entry takes a plain pointer; it reads them once at start. */
static VMBootParameters cpu_thread_boot_params;
/* The disc it boots; the thread reads it before retro_load_game returns,
 * which waits on the boot. */
static char cpu_thread_boot_filename[PCSX2_PATH_MAX];
static void cpu_thread_entry(const VMBootParameters* boot_params);
static void state_backup_reserve(void);
static void cpu_thread_entry_trampoline(void* arg)
{
	(void)arg;
	/* The EE is the GS ring's producer for as long as this thread lives:
	 * MTGS_WAIT_DRAINS parks a producer and lets anyone else drain. Set
	 * here, around the entry, so every way out of it is covered; it is
	 * ahead of the boot handshake the entry publishes, which orders it
	 * before the frontend's first read, and cleared before the join. */
	mtgs_set_producer_thread(1);
	/* Registered for the whole entry, so every way out unregisters. */
	retro_faulthandler_register_thread();
	cpu_thread_entry(&cpu_thread_boot_params);
	retro_faulthandler_unregister_thread();
	mtgs_set_producer_thread(0);
}

/* The EE parks on this while Paused. The predicate is the state word
 * itself: every waker stores the new state and then notifies, and
 * prepare/commit makes a store that lands between the EE's check and its
 * park a wake rather than a lost one.
 *
 * Resumes are counted, and the EE records the count it has taken each
 * time it sees Running. A pause waits for the EE to take the latest
 * resume before it asks it to stop: a pause right behind a resume then
 * stops the EE where any other pause does, at the next drained vsync
 * (MTGSOwner.h), and not wherever it stood if its thread had not been
 * scheduled in between. */
static retro_atomic_int_t cpu_thread_resumes;
static retro_atomic_int_t cpu_thread_resumes_taken;
/* Initialised in retro_load_game, before the EE thread exists. */
static retro_eventcount_t cpu_thread_resume_ec;
static bool               cpu_thread_resume_ec_inited = false;
/* The other way: the EE thread notifies it when it stores
 * cpu_thread_state or takes a resume, for cpu_thread_pause() to wait on
 * with the GS closed. Initialised with the one above. */
static retro_eventcount_t cpu_thread_state_ec;
static bool               cpu_thread_state_ec_inited = false;

static freezeData fd;
static u8* fd_data = NULL;
static size_t fd_capacity = 0;
static bool defrost_requested = false;

enum PluginType
{
	PLUGIN_PGS = 0,
	PLUGIN_GSDX_HW,
	PLUGIN_GSDX_SW
};

/* One core option value per BIOS found; the option table holds no more. */
struct BiosInfo
{
	char filename[PCSX2_PATH_MAX];
	char description[256];
};

static struct BiosInfo bios_info[RETRO_NUM_CORE_OPTION_VALUES_MAX - 1];
static unsigned bios_info_count = 0;
static char setting_bios[PCSX2_PATH_MAX];
static char setting_renderer[64];
static int setting_upscale_multiplier          = 1;
static int setting_half_pixel_offset           = 0;
static int setting_native_scaling              = -1;
static u8 setting_plugin_type                  = 0;
static u8 setting_pgs_super_sampling           = 0;
static u8 setting_pgs_high_res_scanout         = 0;
static u8 setting_pgs_disable_mipmaps          = 0;
static u8 setting_pgs_ss_tex                   = 0;
static u8 setting_pgs_deblur                   = 0;
static u8 setting_deinterlace_mode             = 0;
static u8 setting_hw_download_mode             = 0; /* GS_DOWNLOAD_ENABLED */
static u8 setting_texture_filtering            = 0;
static u8 setting_anisotropic_filtering        = 0;
static u8 setting_dithering                    = 0;
static u8 setting_blending_accuracy            = 0;
static u8 setting_cpu_sprite_size              = 0;
static u8 setting_cpu_sprite_level             = 0;
static u8 setting_software_clut_render         = 0;
static u8 setting_round_sprite                 = 0;
static u8 setting_texture_inside_rt            = 0;
static u8 setting_ee_cycle_skip                = 0;
static s8 setting_ee_cycle_rate                = 0;
/* The Patch Manager (patch_manager.h). The game and its FPS Unlock are
 * taken where the VM names its disc, on the thread that runs the EE
 * while retro_run waits for its frame; retro_run reads them for the
 * option's display and the frontend's timing. */
#define PATCH_FPS_UNLOCK_KEY "pcsx2_patch_rr5_fps_unlock"
#define PATCH_PAL_FPS_UNLOCK_KEY "pcsx2_patch_rr5_pal_fps_unlock"
#define PATCH_TTT_FPS_UNLOCK_KEY "pcsx2_patch_ttt_fps_unlock"
#define PATCH_TTT_DISPLAY_KEY "pcsx2_patch_ttt_display_enhancements"
#define PATCH_TTT_GRAPHICS_KEY "pcsx2_patch_ttt_graphics"
static bool setting_ttt_graphics = false;
#define PATCH_TTT_EXPANSION_KEY "pcsx2_patch_ttt_expansion_ram"
static bool setting_ttt_expansion_auto = true;
#define PATCH_TTT_FAST_IO_KEY "pcsx2_patch_ttt_fast_io"
static bool setting_ttt_fast_io_auto = true;
#define PATCH_TTT_RENDERER_KEY "pcsx2_patch_ttt_renderer_optimizations"
#define PATCH_GRAPHICS_KEY   "pcsx2_patch_rr5_graphics"
#define PATCH_DRAW_DISTANCE_KEY "pcsx2_patch_rr5_draw_distance"
static bool setting_rr5_graphics;
static int patch_rr5_graphics_shown = -1;
#include "../patch_manager/ridge_racer_v/fast_io_hook.h"
#define PATCH_RR5_FAST_IO_KEY "pcsx2_patch_rr5_fast_io"
static bool setting_rr5_fast_io;
#define PATCH_RR5_CODE_KEY   "pcsx2_patch_rr5_code_optimizations"
static bool setting_rr5_code_optimizations;
#define PATCH_DISPLAY_KEY   "pcsx2_patch_rr5_display"
#define PATCH_WIDESCREEN_KEY "pcsx2_patch_rr5_widescreen"
#define PATCH_TTT_WIDESCREEN_KEY "pcsx2_patch_ttt_widescreen"
/* What the GS takes off its field rate for a non-interlaced picture. */
/* The running game's lrps2_patch_title and 1, 0 for a game without
 * patches. */
/* A recognized projection routine does not imply support for the USA
 * game-loop, display, or I/O patches. Keep their options hidden until
 * those per-build profiles are verified independently. */
#define PATCH_GAME_TTT_REGIONAL 3
#define PATCH_TTT_CAP_FAST_IO 1
#define PATCH_TTT_CAP_XRAM 2
#define PATCH_TTT_CAP_DISPLAY 4
#define PATCH_TTT_CAP_GRAPHICS 8
#define PATCH_TTT_CAP_TEXTURE_DETAIL 16
static retro_atomic_int_t patch_ttt_features;
static int patch_ttt_features_shown = -1;
static retro_atomic_int_t patch_game_found;
static retro_atomic_int_t patch_rr5_pal;
static retro_atomic_int_t patch_fps_unlock;
/* The aspect a game with a Widescreen patch is shown at, as the
 * Widescreen hint numbers them; 0 for 4:3. */
static retro_atomic_int_t patch_widescreen;

int lrps2_rrv_backdrop_pal(void)
{
	return retro_atomic_load_acquire_int(&patch_rr5_pal);
}

float lrps2_rrv_backdrop_columns(void)
{
	static const float columns[] = {6.0f, 8.0f, 7.2f, 10.5f, 16.0f};
	const unsigned aspect = (unsigned)retro_atomic_load_acquire_int(&patch_widescreen);
	return aspect < sizeof(columns) / sizeof(columns[0]) ? columns[aspect] : columns[0];
}
static int patch_option_shown             = -1;
static s8 patch_ee_cycle_rate             = 0;
static bool setting_fpu_softfloat              = false;
static bool setting_vu0_softfloat              = false;
static bool setting_vu1_softfloat              = false;
static bool setting_vu_exact_div = false;
static bool setting_vu_exact_mul               = false;
static bool setting_vu_accurate_addsub         = false;
static bool setting_ee_accurate_fpu            = true;
static s8 setting_hint_language_unlock         = 0;
s8 setting_hint_widescreen                     = 0;
/* The VR option (pcsx2/GS/GSVR.h), which the GS reads at each vsync. */
int   gs_vr_mode                               = GSVR_OFF;
float gs_vr_depth                              = 1.0f;
float gs_vr_aspect                             = 4.0f / 3.0f;
static s8 setting_hint_game_enhancements       = 0;
static s8 setting_hint_uncapped_framerate      = 0;
static s8 internal_setting_region              = RETRO_REGION_NTSC;
static s8 setting_trilinear_filtering          = 0;
static bool setting_hint_nointerlacing         = true;
static int setting_hint_display_output = LRPS2_DISPLAY_OUTPUT_VESA;
static bool setting_pcrtc_antiblur             = true;
static bool setting_enable_cheats              = false;
static bool setting_dev9_hdd                   = false;
static bool setting_dev9_eth                   = false;
/* A Konami Python 2 game (.py2) is loaded: its descriptor, not the DEV9
 * options, says what the HDD and network are. */
static bool s_python2_content                  = false;
/* A Konami Python 1 game (.py1): its I/O board is an i.LINK node, its
 * storage the board's, and the DEV9 HDD is not used. */
static bool s_python1_content                  = false;
static p1io* s_python1_board                   = NULL;
static int  s_python1_io_mode                  = P1IO_MODE_JVS;
static u32  setting_dev9_hdd_sectors           = 40u * (1024 * 1024 * 1024 / 512);
static bool setting_enable_hw_hacks            = false;
static int setting_sw_renderer_threads         = 2;
static bool setting_disable_depth_conversion   = false;
static bool setting_framebuffer_conversion     = false;
static bool setting_disable_partial_invalid    = false;
static bool setting_gpu_palette_conversion     = false;
static bool setting_preload_frame_data         = false;
static bool setting_use_external_gameindex     = false;

static bool setting_align_sprite               = false;
static bool setting_merge_sprite               = false;
static bool setting_unscaled_palette_draw      = false;
static bool setting_force_sprite_position      = false;
static bool setting_pcrtc_screen_offsets       = false;
static bool setting_disable_interlace_offset   = false;
static bool setting_shared_memory_cards        = true;

static bool setting_show_parallel_options      = true;
static bool setting_pgs_auto_sampling;
static bool pgs_auto_sampling(void)
{
#ifdef HAVE_PARALLEL_GS
	return pgs_frontend_upscaler_active() != 0;
#else
	return false;
#endif
}
static bool setting_show_gsdx_options          = true;
static bool setting_show_gsdx_hw_only_options  = true;
static bool setting_show_gsdx_sw_only_options  = true;
static bool setting_show_shared_options        = true;
static bool setting_show_hw_hacks              = false;

/* The Patch Manager's options are shown while a game they are for runs. */
static void update_patch_visibility(void)
{
	const int show = retro_atomic_load_acquire_int(&patch_game_found);
	const int features = retro_atomic_load_acquire_int(&patch_ttt_features);
	const int pal = retro_atomic_load_acquire_int(&patch_rr5_pal);

	if (show != patch_option_shown || features != patch_ttt_features_shown ||
		patch_rr5_graphics_shown != (int)setting_rr5_graphics)
	{
		struct retro_core_option_display option_display;
		option_display.key     = PATCH_TTT_FPS_UNLOCK_KEY;
		option_display.visible = show == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT + 1;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key = PATCH_TTT_GRAPHICS_KEY;
		option_display.visible = (features & PATCH_TTT_CAP_TEXTURE_DETAIL) != 0;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key = PATCH_TTT_DISPLAY_KEY;
		option_display.visible = (features & PATCH_TTT_CAP_DISPLAY) != 0;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key = PATCH_TTT_EXPANSION_KEY;
		option_display.visible = (features & PATCH_TTT_CAP_XRAM) != 0;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key = PATCH_TTT_FAST_IO_KEY;
		option_display.visible = (features & PATCH_TTT_CAP_FAST_IO) != 0;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key = PATCH_TTT_WIDESCREEN_KEY;
		option_display.visible = show == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT + 1 || show == PATCH_GAME_TTT_REGIONAL;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = PATCH_TTT_RENDERER_KEY;
		option_display.visible = (features & PATCH_TTT_CAP_GRAPHICS) != 0;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = PATCH_FPS_UNLOCK_KEY;
		option_display.visible = show == LRPS2_PATCH_TITLE_RIDGE_RACER_V + 1 && !pal;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = PATCH_PAL_FPS_UNLOCK_KEY;
		option_display.visible = show == LRPS2_PATCH_TITLE_RIDGE_RACER_V + 1 && pal;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = PATCH_GRAPHICS_KEY;
		option_display.visible = show == LRPS2_PATCH_TITLE_RIDGE_RACER_V + 1;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key = PATCH_DRAW_DISTANCE_KEY;
		option_display.visible = lrps2_patch_manager_rr5_draw_distance_visible(
			show == LRPS2_PATCH_TITLE_RIDGE_RACER_V + 1, setting_rr5_graphics);
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.visible = show == LRPS2_PATCH_TITLE_RIDGE_RACER_V + 1;
		option_display.key = PATCH_RR5_FAST_IO_KEY;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key = PATCH_RR5_CODE_KEY;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = PATCH_DISPLAY_KEY;
		option_display.visible = show == LRPS2_PATCH_TITLE_RIDGE_RACER_V + 1;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = PATCH_WIDESCREEN_KEY;
		option_display.visible = show == LRPS2_PATCH_TITLE_RIDGE_RACER_V + 1 && !pal;
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		patch_option_shown     = show;
		patch_rr5_graphics_shown = setting_rr5_graphics;
		patch_ttt_features_shown = features;
	}
}

/* The EE cycle rate the options ask for, and no less than a patch needs. */
static s8 effective_ee_cycle_rate(void)
{
	return (setting_ee_cycle_rate > patch_ee_cycle_rate) ? setting_ee_cycle_rate : patch_ee_cycle_rate;
}

static bool update_option_visibility(void)
{
	struct retro_variable var;
	struct retro_core_option_display option_display;
	bool updated                        = false;

	bool show_parallel_options_prev     = setting_show_parallel_options;
	bool show_gsdx_options_prev         = setting_show_gsdx_options;
	bool show_gsdx_hw_only_options_prev = setting_show_gsdx_hw_only_options;
	bool show_gsdx_sw_only_options_prev = setting_show_gsdx_sw_only_options;
	bool show_shared_options_prev       = setting_show_shared_options;
	bool show_hw_hacks_prev             = setting_show_hw_hacks;

	setting_show_parallel_options       = true;
	setting_show_gsdx_options           = true;
	setting_show_gsdx_hw_only_options   = true;
	setting_show_gsdx_sw_only_options   = true;
	setting_show_shared_options         = true;
	setting_show_hw_hacks               = true;

	/* Show/hide video options */
	var.key = "pcsx2_renderer";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool parallel_renderer = !strcmp(var.value, "paraLLEl-GS");
		const bool gsdx_sw_renderer  = !strcmp(var.value, "Software") ||
		                               !strcmp(var.value, "Software (HW)") ||
		                               !strcmp(var.value, "Software (SW)");
		const bool gsdx_hw_renderer  = !parallel_renderer && !gsdx_sw_renderer;
		const bool gsdx_renderer     = gsdx_hw_renderer || gsdx_sw_renderer;

		if (!gsdx_renderer)
			setting_show_gsdx_options         = false;
		if (!gsdx_hw_renderer)
			setting_show_gsdx_hw_only_options = false;
		if (!gsdx_sw_renderer)
			setting_show_gsdx_sw_only_options = false;
		if (!parallel_renderer)
			setting_show_parallel_options     = false;
	}

	/* Keep the saved manual choices intact across upscaler changes. */
	if (setting_show_parallel_options != show_parallel_options_prev ||
	    setting_pgs_auto_sampling != pgs_auto_sampling())
	{
		setting_pgs_auto_sampling = pgs_auto_sampling();
		option_display.visible = setting_show_parallel_options && !setting_pgs_auto_sampling;
		option_display.key     = "pcsx2_pgs_ssaa";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_pgs_high_res_scanout";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_pgs_ss_tex";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.visible = setting_show_parallel_options;
		option_display.key     = "pcsx2_pgs_deblur";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

		updated                = true;
	}

	/* GSdx HW/SW options */
	if (setting_show_gsdx_options != show_gsdx_options_prev)
	{
		option_display.visible = setting_show_gsdx_options;
		option_display.key     = "pcsx2_texture_filtering";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_upscale_multiplier";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

		updated                = true;
	}

	/* GSdx HW only options, not compatible with SW */
	if (setting_show_gsdx_hw_only_options != show_gsdx_hw_only_options_prev)
	{
		option_display.visible = setting_show_gsdx_hw_only_options;
		option_display.key     = "pcsx2_native_scaling";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_trilinear_filtering";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_anisotropic_filtering";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_dithering";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_blending_accuracy";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_vr_mode";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_vr_depth";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_enable_hw_hacks";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

		updated                = true;
	}

	/* GSdx SW only options, not compatible with HW */
	if (setting_show_gsdx_sw_only_options != show_gsdx_sw_only_options_prev)
	{
		option_display.visible = setting_show_gsdx_sw_only_options;
		option_display.key     = "pcsx2_sw_renderer_threads";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

		updated                = true;
	}

	/* Options compatible with both paraLLEl-GS and GSdx HW/SW */
	if (setting_show_shared_options != show_shared_options_prev)
	{
		option_display.visible = setting_show_shared_options;
		option_display.key     = "pcsx2_pgs_disable_mipmaps";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_deinterlace_mode";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_pcrtc_antiblur";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_display_output_hint";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_pcrtc_screen_offsets";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_disable_interlace_offset";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

		updated                = true;
	}

	/* Show/hide HW hacks */
	var.key = "pcsx2_enable_hw_hacks";
	if ((environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value && !strcmp(var.value, "disabled")) ||
			!setting_show_gsdx_hw_only_options)
		setting_show_hw_hacks = false;

	if (setting_show_hw_hacks != show_hw_hacks_prev)
	{
		option_display.visible = setting_show_hw_hacks;
		option_display.key     = "pcsx2_cpu_sprite_size";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_cpu_sprite_level";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_software_clut_render";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_texture_inside_rt";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_disable_depth_conversion";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_framebuffer_conversion";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_disable_partial_invalidation";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_gpu_palette_conversion";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_preload_frame_data";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_half_pixel_offset";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_round_sprite";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_align_sprite";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_merge_sprite";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_unscaled_palette_draw";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
		option_display.key     = "pcsx2_force_sprite_position";
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

		updated                = true;
	}

	return updated;
}

/* The i.LINK port on the frontend's link, when it has one. */
static bool s_option_ilink = true;

/* The EE thread, each time it stores cpu_thread_state or takes a resume:
 * wakes a cpu_thread_pause() parked on either eventcount. */
static void cpu_thread_state_notify(void)
{
	mtgs_kick();
	if (cpu_thread_state_ec_inited)
		retro_eventcount_notify(&cpu_thread_state_ec);
}

static bool cpu_thread_took_resume(void)
{
	return vm_get_state() != VM_STATE_RUNNING
		|| retro_atomic_load_acquire_int(&cpu_thread_resumes_taken)
		== retro_atomic_load_acquire_int(&cpu_thread_resumes);
}

static bool cpu_thread_is_paused(void)
{
	return (enum vm_state)retro_atomic_load_acquire_int(&cpu_thread_state) == VM_STATE_PAUSED;
}

/* Waits, without spinning, until done(). With the GS open the ring is
 * drained meanwhile (the EE may be held on it: mtgs_wait_until); with
 * it closed there is nothing to drain and the EE thread's own notify
 * is the wake. Both ways park on an eventcount, so Horizon, which
 * switches between a core's threads only when one of them waits or
 * yields, runs the EE thread: the spin this replaces hung closing
 * content at "(VMManager) Pausing..." on the Switch 2 (Craig). */
static void cpu_thread_wait_for(bool (*done)(void))
{
	while (!done())
	{
		int key;
		if (mtgs_is_open())
		{
			mtgs_wait_until(done);
			continue;
		}
		key = retro_eventcount_prepare_wait(&cpu_thread_state_ec);
		if (done() || mtgs_is_open())
		{
			retro_eventcount_cancel_wait(&cpu_thread_state_ec);
			continue;
		}
		retro_eventcount_commit_wait(&cpu_thread_state_ec, key);
	}
}

static void cpu_thread_pause(void)
{
	cpu_thread_wait_for(cpu_thread_took_resume);
	vm_set_paused(true);
	mtgs_frame_gate_stop(1);
	cpu_thread_wait_for(cpu_thread_is_paused);
}

/* ---- a retro_run paced by the frontend's link (FireWire/fw_bus.h) --- */

/* Where the audio of the span that ended last ends. */
static uint32_t s_link_audio_mark;

/* The EE thread, in an IOP event at the span's end: the IOP gives the rest
 * of its slice back, the EE leaves its loop once this event test is over,
 * and pauses until the next retro_run. The same steps every frame, so a
 * state taken there and one run on from there go on alike. */
static void link_span_stop(void)
{
	s_link_audio_mark = retro_audio_mark();
	if (psxRegs.iopCycleEE > 0)
	{
		psxRegs.iopBreak  += psxRegs.iopCycleEE;
		psxRegs.iopCycleEE = 0;
	}
	vm_set_state(VM_STATE_PAUSED);
	Cpu->ExitExecution();
}

/* The EE has taken this retro_run's resume and has stopped again. */
static bool link_ee_stopped(void)
{
	return retro_atomic_load_acquire_int(&cpu_thread_resumes_taken)
			== retro_atomic_load_acquire_int(&cpu_thread_resumes)
		&& (enum vm_state)retro_atomic_load_acquire_int(&cpu_thread_state) != VM_STATE_RUNNING;
}

static int link_run_done(void)
{
	return fw_bus_requested() || link_ee_stopped();
}

/* Counterpart to cpu_thread_pause(): count the resume, store the new
 * state, then notify. */
static void cpu_thread_resume(void)
{
	retro_atomic_fetch_add_int(&cpu_thread_resumes, 1);
	mtgs_frame_gate_stop(0);
	vm_set_paused(false);
	if (cpu_thread_resume_ec_inited)
		retro_eventcount_notify(&cpu_thread_resume_ec);
}

/* Renderer-setting helpers. The "Renderer" menu has two SW entries
 * that both run the PS2 GS in CPU rasterization (GSRendererSW) but
 * differ in which GSDevice is used for the post-rasterization
 * merge/interlace/present pipeline:
 *
 *   "Software (HW)" - uses the HW GSDevice (Vulkan/D3D11/D3D12/OpenGL/Metal)
 *     that the frontend offers, so merge/interlace/present happen on
 *     the GPU. Falls back to "Software (SW)" gracefully if no HW
 *     context is available (e.g. SDL2 frontend).
 *
 *   "Software (SW)" - uses GSDeviceSW, the all-CPU device path. No HW
 *     context is requested even when one is available.
 *
 * The legacy value "Software" is treated as "Software (HW)" so old
 * configs still work. */
static bool is_software_setting(const char* s)
{
	return !strcmp(s, "Software") || !strcmp(s, "Software (HW)") || !strcmp(s, "Software (SW)");
}

static bool is_software_sw_setting(const char* s)
{
	return !strcmp(s, "Software (SW)");
}

static bool renderer_is(const char* name)
{
	return !strcmp(setting_renderer, name);
}

/* The HDD image: DEV9hdd.chd or DEV9hdd.vhd when the user put one there
 * (a CHD's writes go to DEV9hdd.chd.overlay beside it), else
 * DEV9hdd.raw, created lazily so the option works without any file
 * management on the user's part; an image that already exists is used
 * as-is regardless of the size option. Returns the name chosen. */
static const char* dev9_ensure_hdd_image(u32 size_sectors)
{
	static const char* const names[] = { "DEV9hdd.chd", "DEV9hdd.vhd" };
	char* path = (char*)malloc(PCSX2_PATH_MAX);
	size_t i;

	if (!path)
		return "DEV9hdd.raw";
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
	{
		pcsx2_path_join(path, PCSX2_PATH_MAX, EmuFolders.Settings, names[i]);
		if (path_is_valid(path))
		{
			free(path);
			return names[i];
		}
	}
	pcsx2_path_join(path, PCSX2_PATH_MAX, EmuFolders.Settings, "DEV9hdd.raw");
	if (!path_is_valid(path))
	{
		log_cb(RETRO_LOG_INFO, "DEV9: creating HDD image '%s'\n", path);
		if (hdd_create(path, (u64)size_sectors * 512) != 0)
			log_cb(RETRO_LOG_ERROR, "DEV9: failed to create HDD image '%s'\n", path);
	}
	free(path);
	return "DEV9hdd.raw";
}

static void check_variables(bool first_run)
{
	struct retro_variable var;
	bool updated = false;
	char input_settings[32];
	int i;

	if (first_run)
	{
		var.key = "pcsx2_renderer";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			strlcpy(setting_renderer, var.value, sizeof(setting_renderer));
			if (renderer_is("paraLLEl-GS"))
				setting_plugin_type = PLUGIN_PGS;
			else if (is_software_setting(setting_renderer))
				setting_plugin_type = PLUGIN_GSDX_SW;
			else
				setting_plugin_type = PLUGIN_GSDX_HW;
		}

		var.key = "pcsx2_bios";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
#ifdef HAVE_NATIVE_DVD
			if (!bios_info_count && !strcmp(var.value, "none")) setting_bios[0] = 0;
			else
#endif
				strlcpy(setting_bios, var.value, sizeof(setting_bios));
			/* BaseFilenames.Bios, which BiosTools joins under
			 * EmuFolders.Bios. This is a Pcsx2Config field and always
			 * was: the settings map reached it through EntryBuf, which
			 * the conversion's mapping missed, and the selection went
			 * into a variable nothing read. */
			strlcpy(s_option_config.BaseFilenames.Bios, setting_bios,
					sizeof(s_option_config.BaseFilenames.Bios));
		}

		{
			int display = LRPS2_PATCH_DISPLAY_DEFAULT;
			int hint = setting_hint_nointerlacing;
			var.key = PATCH_TTT_DISPLAY_KEY;
			var.value = NULL;
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
				display = lrps2_patch_manager_display_mode(var.value);
			var.key = "pcsx2_display_output_hint";
			var.value = NULL;
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
				setting_hint_display_output = lrps2_patch_manager_output_mode(var.value);
			else
			{
				var.key = "pcsx2_nointerlacing_hint";
				var.value = NULL;
				if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
					setting_hint_display_output = !strcmp(var.value, "enabled") ? LRPS2_DISPLAY_OUTPUT_VESA : LRPS2_DISPLAY_OUTPUT_STOCK;
			}
			hint = setting_hint_display_output != LRPS2_DISPLAY_OUTPUT_STOCK;
			lrps2_patch_manager_output_request(setting_hint_display_output);
			lrps2_patch_manager_display_request(display, hint);
		}
		var.key = PATCH_GRAPHICS_KEY;
		var.value = NULL;
		setting_rr5_graphics = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
		 var.value && !strcmp(var.value,"enabled");
		var.key = PATCH_TTT_GRAPHICS_KEY;
		var.value = NULL;
		setting_ttt_graphics = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
		 var.value && !strcmp(var.value,"enabled");
		if (first_run) {
			var.key = PATCH_RR5_FAST_IO_KEY;
			var.value = NULL;
			setting_rr5_fast_io = !environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) ||
				!var.value || !strcmp(var.value, "Auto");
			var.key = PATCH_RR5_CODE_KEY;
			var.value = NULL;
			setting_rr5_code_optimizations = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
				var.value && !strcmp(var.value, "enabled");
		}
		var.key = PATCH_TTT_EXPANSION_KEY;
		setting_ttt_expansion_auto = true;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			setting_ttt_expansion_auto = !strcmp(var.value, "Auto");
		var.key = PATCH_TTT_FAST_IO_KEY;
		setting_ttt_fast_io_auto = true;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			setting_ttt_fast_io_auto = !strcmp(var.value, "Auto");
		irxSetTTTFastIO(false, false, false, 0);
		cdvdSetTTTCache(false, 0);
		lrps2_patch_manager_ttt_heap_configure(NULL, 0, 0);
		var.key = "pcsx2_system_memory";
		memSetExtraMemMode(environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
			var.value && !strcmp(var.value, "128MB + 8MB IOP (TOOL)"));

		var.key = "pcsx2_hle_emulation";
		irxSetHLEEnabled(environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
			var.value && !strcmp(var.value, "enabled"));

		var.key = "pcsx2_fastboot";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			bool fast_boot = !strcmp(var.value, "enabled");
			s_option_fast_boot = fast_boot;
		}

		var.key = "pcsx2_ilink";
		s_option_ilink = !(environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
			&& !strcmp(var.value, "disabled"));

		var.key = "pcsx2_link_console";
		var.value = NULL;
		environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);
		FWsetIdNumber(var.value ? (u32)atoi(var.value) : 0); /* 0 for Auto */
		{
			const char* user = NULL;
			const char* dir  = NULL;
			environ_cb(RETRO_ENVIRONMENT_GET_USERNAME, &user);
			environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir);
			FWsetIdOwner(user, dir);
		}

		var.key = "pcsx2_fastcdvd";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			bool fast_cdvd = !strcmp(var.value, "enabled");
			s_option_config.Speedhacks.fastCDVD = fast_cdvd;
		}

		var.key = "pcsx2_usb_camera";
		s_option_camera = USB_CAMERA_NONE;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			if (!strcmp(var.value, "eyetoy"))
				s_option_camera = USB_CAMERA_EYETOY;
			else if (!strcmp(var.value, "capture_eye"))
				s_option_camera = USB_CAMERA_CAPTURE_EYE;
		}
		USBSetCamera(s_option_camera);
	}

	if (setting_plugin_type == PLUGIN_PGS)
	{
		var.key = "pcsx2_pgs_ssaa";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 pgs_super_sampling_prev = setting_pgs_super_sampling;
			if (!strcmp(var.value, "Native"))
				setting_pgs_super_sampling = 0;
			else if (!strcmp(var.value, "2x SSAA"))
				setting_pgs_super_sampling = 1;
			else if (!strcmp(var.value, "4x SSAA (sparse grid)"))
				setting_pgs_super_sampling = 2;
			else if (!strcmp(var.value, "4x SSAA (ordered, can high-res)"))
				setting_pgs_super_sampling = 3;
			else if (!strcmp(var.value, "8x SSAA (can high-res)"))
				setting_pgs_super_sampling = 4;
			else if (!strcmp(var.value, "16x SSAA (can high-res)"))
				setting_pgs_super_sampling = 5;
			else if (!strcmp(var.value, "16x SSAA (ordered, can high-res 4x)"))
				setting_pgs_super_sampling = 6;
			else if (!strcmp(var.value, "32x SSAA (ordered, can high-res 4x full)"))
				setting_pgs_super_sampling = 7;

			if (first_run || setting_pgs_super_sampling != pgs_super_sampling_prev)
			{
				s_option_config.GS.PGSSuperSampling = (setting_pgs_super_sampling);
				updated = true;
			}
		}

		var.key = "pcsx2_pgs_ss_tex";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 pgs_ss_tex_prev = setting_pgs_ss_tex;
			setting_pgs_ss_tex = !strcmp(var.value, "enabled");

			if (first_run || setting_pgs_ss_tex != pgs_ss_tex_prev)
			{
				s_option_config.GS.PGSSuperSampleTextures = (setting_pgs_ss_tex);
				updated = true;
			}
		}

		var.key = "pcsx2_pgs_deblur";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 pgs_deblur_prev = setting_pgs_deblur;
			setting_pgs_deblur = !strcmp(var.value, "enabled");

			if (first_run || setting_pgs_deblur != pgs_deblur_prev)
			{
				s_option_config.GS.PGSSharpBackbuffer = (setting_pgs_deblur);
				updated = true;
			}
		}

		var.key = "pcsx2_pgs_high_res_scanout";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 pgs_high_res_scanout_prev = setting_pgs_high_res_scanout;
			/* 0 = off, 1 = 2x, 2 = 4x, 3 = 4x anti-aliased,
			 * 4 = 4x at the full field height, 5 = both. */
			if (!strcmp(var.value, "enabled (4x, anti-aliased, full field height)"))
				setting_pgs_high_res_scanout = 5;
			else if (!strcmp(var.value, "enabled (4x, full field height)"))
				setting_pgs_high_res_scanout = 4;
			else if (!strcmp(var.value, "enabled (4x, anti-aliased)"))
				setting_pgs_high_res_scanout = 3;
			else if (!strcmp(var.value, "enabled (4x)"))
				setting_pgs_high_res_scanout = 2;
			else
				setting_pgs_high_res_scanout = !strcmp(var.value, "enabled");

			if (first_run)
				s_option_config.GS.PGSHighResScanout = (setting_pgs_high_res_scanout);
			else if (setting_pgs_high_res_scanout != pgs_high_res_scanout_prev)
			{
				struct retro_system_av_info av_info;
				s_option_config.GS.PGSHighResScanout = (setting_pgs_high_res_scanout);

				retro_get_system_av_info(&av_info);
				environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av_info);
				updated = true;
			}
		}
	}

	/* Options for both paraLLEl-GS and GSdx HW/SW */
	{
		var.key = "pcsx2_pgs_disable_mipmaps";
		if (first_run && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			setting_pgs_disable_mipmaps = !strcmp(var.value, "enabled");

			{
				const u8 mipmap_mode = (u8)(setting_pgs_disable_mipmaps ? GS_MIPMAP_DISABLED : GS_MIPMAP_ENABLED);
				s_option_config.GS.HWMipmapMode = (mipmap_mode);
				s_option_config.GS.Mipmap = !setting_pgs_disable_mipmaps;
				s_option_config.GS.PGSDisableMipmaps = (setting_pgs_disable_mipmaps);
				updated = true;
			}
		}

		{
			bool hint_nointerlacing_prev = setting_hint_nointerlacing;
			setting_hint_nointerlacing = setting_hint_display_output != LRPS2_DISPLAY_OUTPUT_STOCK;
			if (first_run || setting_hint_nointerlacing != hint_nointerlacing_prev)
				updated = true;
		}

		var.key = "pcsx2_pcrtc_antiblur";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			bool pcrtc_antiblur_prev = setting_pcrtc_antiblur;
			setting_pcrtc_antiblur = !strcmp(var.value, "enabled");

			if (first_run || setting_pcrtc_antiblur != pcrtc_antiblur_prev)
			{
				s_option_config.GS.PCRTCAntiBlur = setting_pcrtc_antiblur;
				updated = true;
			}
		}

		var.key = "pcsx2_pcrtc_screen_offsets";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			bool pcrtc_screen_offsets_prev = setting_pcrtc_screen_offsets;
			setting_pcrtc_screen_offsets = !strcmp(var.value, "enabled");

			if (first_run || setting_pcrtc_screen_offsets != pcrtc_screen_offsets_prev)
			{
				s_option_config.GS.PCRTCOffsets = setting_pcrtc_screen_offsets;
				updated = true;
			}
		}

		var.key = "pcsx2_disable_interlace_offset";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			bool disable_interlace_offset_prev = setting_disable_interlace_offset;
			setting_disable_interlace_offset = !strcmp(var.value, "enabled");

			if (first_run || setting_disable_interlace_offset != disable_interlace_offset_prev)
			{
				s_option_config.GS.DisableInterlaceOffset = setting_disable_interlace_offset;
				updated = true;
			}
		}

		var.key = "pcsx2_deinterlace_mode";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 deinterlace_mode_prev = setting_deinterlace_mode;
			if (!strcmp(var.value, "Automatic"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_AUTOMATIC;
			else if (!strcmp(var.value, "Off"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_OFF;
			else if (!strcmp(var.value, "Weave TFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_WEAVE_TFF;
			else if (!strcmp(var.value, "Weave BFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_WEAVE_BFF;
			else if (!strcmp(var.value, "Bob TFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_BOB_TFF;
			else if (!strcmp(var.value, "Bob BFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_BOB_BFF;
			else if (!strcmp(var.value, "Blend TFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_BLEND_TFF;
			else if (!strcmp(var.value, "Blend BFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_BLEND_BFF;
			else if (!strcmp(var.value, "Adaptive TFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_ADAPTIVE_TFF;
			else if (!strcmp(var.value, "Adaptive BFF"))
				setting_deinterlace_mode = (u8)GS_INTERLACE_ADAPTIVE_BFF;

			if (first_run || setting_deinterlace_mode != deinterlace_mode_prev)
			{
				s_option_config.GS.InterlaceMode = (setting_deinterlace_mode);
				updated = true;
			}
		}

		var.key = "pcsx2_hw_download_mode";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 hw_download_mode_prev = setting_hw_download_mode;
			if (!strcmp(var.value, "Accurate"))
				setting_hw_download_mode = (u8)GS_DOWNLOAD_ENABLED;
			else if (!strcmp(var.value, "Disable Readbacks"))
				setting_hw_download_mode = (u8)GS_DOWNLOAD_NO_READBACKS;
			else if (!strcmp(var.value, "Unsynchronized"))
				setting_hw_download_mode = (u8)GS_DOWNLOAD_UNSYNCHRONIZED;
			else if (!strcmp(var.value, "Disabled"))
				setting_hw_download_mode = (u8)GS_DOWNLOAD_DISABLED;

			if (first_run || setting_hw_download_mode != hw_download_mode_prev)
			{
				s_option_config.GS.HWDownloadMode = (setting_hw_download_mode);
				updated = true;
			}
		}
	}

	/* The software renderer draws at 2x for any of the larger scales. */
	if (setting_plugin_type == PLUGIN_GSDX_HW || setting_plugin_type == PLUGIN_GSDX_SW)
	{
		var.key = "pcsx2_upscale_multiplier";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			/* Used only by the #if 0 on-the-fly re-apply block below
			 * (commented out pending the "crashes when changed live"
			 * fix). The (void) cast silences -Wunused-variable while
			 * the block is disabled, without dragging in C++17. */
			int upscale_multiplier_prev = setting_upscale_multiplier;
			(void)upscale_multiplier_prev;
			setting_upscale_multiplier = atoi(var.value);

			if (first_run)
				s_option_config.GS.UpscaleMultiplier = setting_upscale_multiplier;
#if 0
			/* TODO: ATM it crashes when changed on-the-fly, re-enable when fixed */
			/* also remove "(Restart)" from the core option label */

			/* Likely fixed by the set_image retract in libretro_context_destroy */
			/* (the reinit used to release a view onto a pool texture CloseGS had */
			/* already destroyed) - retest in a frontend before re-enabling. */
			else if (setting_upscale_multiplier != upscale_multiplier_prev)
			{
				struct retro_system_av_info av_info;
				s_option_config.GS.UpscaleMultiplier = setting_upscale_multiplier;

				retro_get_system_av_info(&av_info);
#if 1
				environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av_info);
#else
				environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &av_info.geometry);
#endif
				updated = true;
			}
#endif
		}
	}

	if (setting_plugin_type == PLUGIN_GSDX_HW)
	{
		/* Native scaling is read with the resolution, not with the hacks:
		 * a value the user sets applies whether or not the hacks are
		 * enabled, over the game database's fix; 'Automatic' (-1) leaves
		 * it to the database. */
		var.key = "pcsx2_native_scaling";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			int native_scaling_prev = setting_native_scaling;
			if (!strcmp(var.value, "disabled"))
				setting_native_scaling = GS_NATIVE_SCALING_OFF;
			else if (!strcmp(var.value, "Normal"))
				setting_native_scaling = GS_NATIVE_SCALING_NORMAL;
			else if (!strcmp(var.value, "Aggressive"))
				setting_native_scaling = GS_NATIVE_SCALING_AGGRESSIVE;
			else
				setting_native_scaling = -1;

			if (first_run || setting_native_scaling != native_scaling_prev)
			{
				s_option_config.GS.NativeScalingSet = setting_native_scaling >= 0;
				s_option_config.GS.UserHacks_NativeScaling = (setting_native_scaling >= 0 ? setting_native_scaling : (int)GS_NATIVE_SCALING_NORMAL);
				updated = true;
			}
		}

		var.key = "pcsx2_trilinear_filtering";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			s8 trilinear_filtering_prev = setting_trilinear_filtering;
			if (!strcmp(var.value, "Automatic"))
				setting_trilinear_filtering = (s8)GS_TRIFILTER_AUTOMATIC;
			else if (!strcmp(var.value, "disabled"))
				setting_trilinear_filtering = (s8)GS_TRIFILTER_OFF;
			else if (!strcmp(var.value, "Trilinear (PS2)"))
				setting_trilinear_filtering = (s8)GS_TRIFILTER_PS2;
			else if (!strcmp(var.value, "Trilinear (Forced)"))
				setting_trilinear_filtering = (s8)GS_TRIFILTER_FORCED;

			if (first_run || setting_trilinear_filtering != trilinear_filtering_prev)
			{
				s_option_config.GS.TriFilter = (setting_trilinear_filtering);
				updated = true;
			}
		}

		var.key = "pcsx2_anisotropic_filtering";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 anisotropic_filtering_prev = setting_anisotropic_filtering;
			setting_anisotropic_filtering = atoi(var.value);

			if (first_run || setting_anisotropic_filtering != anisotropic_filtering_prev)
			{
				s_option_config.GS.MaxAnisotropy = setting_anisotropic_filtering;
				updated = true;
			}
		}

		var.key = "pcsx2_dithering";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 dithering_prev = setting_dithering;
			if (!strcmp(var.value, "disabled"))
				setting_dithering = 0;
			else if (!strcmp(var.value, "Scaled"))
				setting_dithering = 1;
			else if (!strcmp(var.value, "Unscaled"))
				setting_dithering = 2;
			else if (!strcmp(var.value, "Force 32bit"))
				setting_dithering = 3;

			if (first_run || setting_dithering != dithering_prev)
			{
				s_option_config.GS.Dithering = setting_dithering;
				updated = true;
			}
		}

		var.key = "pcsx2_blending_accuracy";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 blending_accuracy_prev = setting_blending_accuracy;
			if (!strcmp(var.value, "Minimum"))
				setting_blending_accuracy = (u8)GS_BLEND_MINIMUM;
			else if (!strcmp(var.value, "Basic"))
				setting_blending_accuracy = (u8)GS_BLEND_BASIC;
			else if (!strcmp(var.value, "Medium"))
				setting_blending_accuracy = (u8)GS_BLEND_MEDIUM;
			else if (!strcmp(var.value, "High"))
				setting_blending_accuracy = (u8)GS_BLEND_HIGH;
			else if (!strcmp(var.value, "Full"))
				setting_blending_accuracy = (u8)GS_BLEND_FULL;
			else if (!strcmp(var.value, "Maximum"))
				setting_blending_accuracy = (u8)GS_BLEND_MAXIMUM;

			if (first_run || setting_blending_accuracy != blending_accuracy_prev)
			{
				s_option_config.GS.AccurateBlendingUnit = (setting_blending_accuracy);
				updated = true;
			}
		}

		var.key = "pcsx2_enable_hw_hacks";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			bool enable_hw_hacks_prev = setting_enable_hw_hacks;
			setting_enable_hw_hacks = !strcmp(var.value, "enabled");

			if (first_run || setting_enable_hw_hacks != enable_hw_hacks_prev)
			{
				s_option_config.GS.ManualUserHacks = setting_enable_hw_hacks;
				updated = true;
			}
		}

		if (setting_enable_hw_hacks)
		{
			var.key = "pcsx2_cpu_sprite_size";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				u8 cpu_sprite_size_prev = setting_cpu_sprite_size;
				setting_cpu_sprite_size = atoi(var.value);

				if (first_run || setting_cpu_sprite_size != cpu_sprite_size_prev)
				{
					s_option_config.GS.UserHacks_CPUSpriteRenderBW = setting_cpu_sprite_size;
					updated = true;
				}
			}

			var.key = "pcsx2_cpu_sprite_level";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				u8 cpu_sprite_level_prev = setting_cpu_sprite_level;
				if (!strcmp(var.value, "Sprites Only"))
					setting_cpu_sprite_level = 0;
				else if (!strcmp(var.value, "Sprites/Triangles"))
					setting_cpu_sprite_level = 1;
				else if (!strcmp(var.value, "Blended Sprites/Triangles"))
					setting_cpu_sprite_level = 2;

				if (first_run || setting_cpu_sprite_level != cpu_sprite_level_prev)
				{
					s_option_config.GS.UserHacks_CPUSpriteRenderLevel = setting_cpu_sprite_level;
					updated = true;
				}
			}

			var.key = "pcsx2_software_clut_render";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				u8 software_clut_render_prev = setting_software_clut_render;
				if (!strcmp(var.value, "disabled"))
					setting_software_clut_render = 0;
				else if (!strcmp(var.value, "Normal"))
					setting_software_clut_render = 1;
				else if (!strcmp(var.value, "Aggressive"))
					setting_software_clut_render = 2;

				if (first_run || setting_software_clut_render != software_clut_render_prev)
				{
					s_option_config.GS.UserHacks_CPUCLUTRender = setting_software_clut_render;
					updated = true;
				}
			}


			var.key = "pcsx2_texture_inside_rt";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				u8 texture_inside_rt_prev = setting_texture_inside_rt;
				if (!strcmp(var.value, "disabled"))
					setting_texture_inside_rt = (u8)GS_TEXINRT_DISABLED;
				else if (!strcmp(var.value, "Inside Target"))
					setting_texture_inside_rt = (u8)GS_TEXINRT_INSIDE_TARGETS;
				else if (!strcmp(var.value, "Merge Targets"))
					setting_texture_inside_rt = (u8)GS_TEXINRT_MERGE_TARGETS;

				if (first_run || setting_texture_inside_rt != texture_inside_rt_prev)
				{
					s_option_config.GS.UserHacks_TextureInsideRt = (setting_texture_inside_rt);
					updated = true;
				}
			}

			var.key = "pcsx2_disable_depth_conversion";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool disable_depth_conversion_prev = setting_disable_depth_conversion;
				setting_disable_depth_conversion = !strcmp(var.value, "enabled");

				if (first_run || setting_disable_depth_conversion != disable_depth_conversion_prev)
				{
					s_option_config.GS.UserHacks_DisableDepthSupport = setting_disable_depth_conversion;
					updated = true;
				}
			}

			var.key = "pcsx2_framebuffer_conversion";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool framebuffer_conversion_prev = setting_framebuffer_conversion;
				setting_framebuffer_conversion = !strcmp(var.value, "enabled");

				if (first_run || setting_framebuffer_conversion != framebuffer_conversion_prev)
				{
					s_option_config.GS.UserHacks_CPUFBConversion = setting_framebuffer_conversion;
					updated = true;
				}
			}

			var.key = "pcsx2_disable_partial_invalidation";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool disable_partial_invalid_prev = setting_disable_partial_invalid;
				setting_disable_partial_invalid = !strcmp(var.value, "enabled");

				if (first_run || setting_disable_partial_invalid != disable_partial_invalid_prev)
				{
					s_option_config.GS.UserHacks_DisablePartialInvalidation = setting_disable_partial_invalid;
					updated = true;
				}
			}

			var.key = "pcsx2_gpu_palette_conversion";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool gpu_palette_conversion_prev = setting_gpu_palette_conversion;
				setting_gpu_palette_conversion = !strcmp(var.value, "enabled");

				if (first_run || setting_gpu_palette_conversion != gpu_palette_conversion_prev)
				{
					s_option_config.GS.GPUPaletteConversion = setting_gpu_palette_conversion;
					updated = true;
				}
			}

			var.key = "pcsx2_preload_frame_data";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool preload_frame_data_prev = setting_preload_frame_data;
				setting_preload_frame_data = !strcmp(var.value, "enabled");

				if (first_run || setting_preload_frame_data != preload_frame_data_prev)
				{
					s_option_config.GS.PreloadFrameWithGSData = setting_preload_frame_data;
					updated = true;
				}
			}

			var.key = "pcsx2_half_pixel_offset";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				int half_pixel_offset_prev = setting_half_pixel_offset;
				if (!strcmp(var.value, "disabled"))
					setting_half_pixel_offset = GS_HPO_OFF;
				else if (!strcmp(var.value, "Normal (Vertex)"))
					setting_half_pixel_offset = GS_HPO_NORMAL;
				else if (!strcmp(var.value, "Special (Texture)"))
					setting_half_pixel_offset = GS_HPO_SPECIAL;
				else if (!strcmp(var.value, "Special (Texture - Aggressive)"))
					setting_half_pixel_offset = GS_HPO_SPECIAL_AGGRESSIVE;
				else if (!strcmp(var.value, "Align to Native"))
					setting_half_pixel_offset = GS_HPO_NATIVE;

				if (first_run || setting_half_pixel_offset != half_pixel_offset_prev)
				{
					s_option_config.GS.UserHacks_HalfPixelOffset = (setting_half_pixel_offset);
					updated = true;
				}
			}

			var.key = "pcsx2_round_sprite";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				u8 round_sprite_prev = setting_round_sprite;
				if (!strcmp(var.value, "disabled"))
					setting_round_sprite = 0;
				else if (!strcmp(var.value, "Normal"))
					setting_round_sprite = 1;
				else if (!strcmp(var.value, "Aggressive"))
					setting_round_sprite = 2;

				if (first_run || setting_round_sprite != round_sprite_prev)
				{
					s_option_config.GS.UserHacks_RoundSprite = setting_round_sprite;
					updated = true;
				}
			}

			var.key = "pcsx2_align_sprite";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool align_sprite_prev = setting_align_sprite;
				setting_align_sprite = !strcmp(var.value, "enabled");

				if (first_run || setting_align_sprite != align_sprite_prev)
				{
					s_option_config.GS.UserHacks_AlignSpriteX = setting_align_sprite;
					updated = true;
				}
			}

			var.key = "pcsx2_merge_sprite";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool merge_sprite_prev = setting_merge_sprite;
				setting_merge_sprite = !strcmp(var.value, "enabled");

				if (first_run || setting_merge_sprite != merge_sprite_prev)
				{
					s_option_config.GS.UserHacks_MergePPSprite = setting_merge_sprite;
					updated = true;
				}
			}

			var.key = "pcsx2_unscaled_palette_draw";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool unscaled_palette_draw_prev = setting_unscaled_palette_draw;
				setting_unscaled_palette_draw = !strcmp(var.value, "enabled");

				if (first_run || setting_unscaled_palette_draw != unscaled_palette_draw_prev)
				{
					s_option_config.GS.UserHacks_NativePaletteDraw = setting_unscaled_palette_draw;
					updated = true;
				}
			}

			var.key = "pcsx2_force_sprite_position";
			if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			{
				bool force_sprite_position_prev = setting_force_sprite_position;
				setting_force_sprite_position = !strcmp(var.value, "enabled");

				if (first_run || setting_force_sprite_position != force_sprite_position_prev)
				{
					s_option_config.GS.UserHacks_ForceEvenSpritePosition = setting_force_sprite_position;
					updated = true;
				}
			}
		}
	}

	if (setting_plugin_type == PLUGIN_GSDX_SW)
	{
		var.key = "pcsx2_sw_renderer_threads";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			int sw_renderer_threads_prev = setting_sw_renderer_threads;
			int sw_renderer_threads      = atoi(var.value);

			/* SWExtraThreads is a u16: clamp before the narrowing cast so
			 * a stray negative value cannot wrap into thousands of threads. */
			if (sw_renderer_threads < 0)
				sw_renderer_threads = 0;
			else if (sw_renderer_threads > 11)
				sw_renderer_threads = 11;
			setting_sw_renderer_threads = sw_renderer_threads;

			if (first_run || setting_sw_renderer_threads != sw_renderer_threads_prev)
			{
				s_option_config.GS.SWExtraThreads = (u16)setting_sw_renderer_threads;
				updated = true;
			}
		}

	}

	if (setting_plugin_type == PLUGIN_GSDX_HW || setting_plugin_type == PLUGIN_GSDX_SW)
	{
		var.key = "pcsx2_texture_filtering";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			u8 texture_filtering_prev = setting_texture_filtering;
			if (!strcmp(var.value, "Nearest"))
				setting_texture_filtering = (u8)GS_BIFILTER_NEAREST;
			else if (!strcmp(var.value, "Bilinear (Forced)"))
				setting_texture_filtering = (u8)GS_BIFILTER_FORCED;
			else if (!strcmp(var.value, "Bilinear (PS2)"))
				setting_texture_filtering = (u8)GS_BIFILTER_PS2;
			else if (!strcmp(var.value, "Bilinear (Forced excluding sprite)"))
				setting_texture_filtering = (u8)GS_BIFILTER_FORCED_BUT_SPRITE;

			if (first_run || setting_texture_filtering != texture_filtering_prev)
			{
				s_option_config.GS.TextureFiltering = (setting_texture_filtering);
				updated = true;
			}
		}
	}

	var.key = "pcsx2_dev9_hdd_size";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		u32 gib = 40;
		if (!strcmp(var.value, "8 GiB"))
			gib = 8;
		else if (!strcmp(var.value, "16 GiB"))
			gib = 16;
		else if (!strcmp(var.value, "20 GiB"))
			gib = 20;
		else if (!strcmp(var.value, "40 GiB"))
			gib = 40;
		else if (!strcmp(var.value, "80 GiB"))
			gib = 80;
		else if (!strcmp(var.value, "120 GiB"))
			gib = 120;
		setting_dev9_hdd_sectors = gib * (1024 * 1024 * 1024 / 512);
		s_option_config.DEV9.HddSizeSectors = setting_dev9_hdd_sectors;
	}

	var.key = "pcsx2_dev9_hdd";
	if (!s_python2_content && !s_python1_content && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool dev9_hdd_prev = setting_dev9_hdd;
		setting_dev9_hdd = !strcmp(var.value, "enabled");

		if (first_run || setting_dev9_hdd != dev9_hdd_prev)
		{
			if (setting_dev9_hdd)
				strlcpy(s_option_config.DEV9.HddFile, dev9_ensure_hdd_image(setting_dev9_hdd_sectors), sizeof(s_option_config.DEV9.HddFile));
			s_option_config.DEV9.HddEnable = setting_dev9_hdd;
			updated = true;
		}
	}

	var.key = "pcsx2_dev9_eth";
	if (!s_python2_content && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool dev9_eth_prev = setting_dev9_eth;
		setting_dev9_eth = !strcmp(var.value, "enabled");

		if (first_run || setting_dev9_eth != dev9_eth_prev)
		{
			s_option_config.DEV9.EthEnable = setting_dev9_eth;
			if (setting_dev9_eth)
			{
				s_option_config.DEV9.EthApi = EMU_NETAPI_SOCKETS;
				strlcpy(s_option_config.DEV9.EthDevice, "Auto", sizeof(s_option_config.DEV9.EthDevice));
			}
			updated = true;
		}
	}

	var.key = "pcsx2_enable_cheats";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		bool enable_cheats_prev = setting_enable_cheats;
		setting_enable_cheats = !strcmp(var.value, "enabled");

		if (first_run || setting_enable_cheats != enable_cheats_prev)
		{
			s_option_config.EnableCheats = setting_enable_cheats;
			updated = true;
		}
	}

	var.key = "pcsx2_shared_memory_cards";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		setting_shared_memory_cards = !strcmp(var.value, "enabled");
	}

	var.key = "pcsx2_hint_language_unlock";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		if (!strcmp(var.value, "enabled"))
			setting_hint_language_unlock = 1;
		else
			setting_hint_language_unlock = 0;
	}

	var.key = "pcsx2_vu_accurate_addsub";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool vu_addsub = !strcmp(var.value, "enabled");
		if (vu_addsub != setting_vu_accurate_addsub)
		{
			setting_vu_accurate_addsub = vu_addsub;
			updated = true;
		}
		s_option_config.Cpu.Recompiler.EnableVuAccurateAddSub = vu_addsub;
	}

	var.key = "pcsx2_ee_accurate_fpu";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool ee_acc = !strcmp(var.value, "enabled");
		if (ee_acc != setting_ee_accurate_fpu)
		{
			setting_ee_accurate_fpu = ee_acc;
			updated = true;
		}
		s_option_config.Cpu.Recompiler.EnableFpuAccurateArith = ee_acc;
	}

	var.key = "pcsx2_vu_exact_mul";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool vu_exact = !strcmp(var.value, "enabled");
		if (vu_exact != setting_vu_exact_mul)
		{
			setting_vu_exact_mul = vu_exact;
			updated = true;
		}
		s_option_config.Cpu.Recompiler.EnableVuExactMul = vu_exact;
	}

	var.key = "pcsx2_vu_exact_div";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool vu_exact = !strcmp(var.value, "enabled");
		if (vu_exact != setting_vu_exact_div)
		{
			setting_vu_exact_div = vu_exact;
			updated = true;
		}
		s_option_config.Cpu.Recompiler.EnableVuExactDiv = vu_exact;
	}

	var.key = "pcsx2_fpu_softfloat";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool fpu_soft = !strcmp(var.value, "enabled");
		if (fpu_soft != setting_fpu_softfloat)
		{
			setting_fpu_softfloat = fpu_soft;
			updated = true;
		}
		s_option_config.Cpu.Recompiler.EnableFpuSoftFloat = fpu_soft;
	}

	var.key = "pcsx2_vu0_softfloat";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool vu0_soft = !strcmp(var.value, "enabled");
		if (vu0_soft != setting_vu0_softfloat)
		{
			setting_vu0_softfloat = vu0_soft;
			updated = true;
		}
		s_option_config.Cpu.Recompiler.EnableVu0SoftFloat = vu0_soft;
	}

	var.key = "pcsx2_vu1_softfloat";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		const bool vu1_soft = !strcmp(var.value, "enabled");
		if (vu1_soft != setting_vu1_softfloat)
		{
			setting_vu1_softfloat = vu1_soft;
			updated = true;
		}
		s_option_config.Cpu.Recompiler.EnableVu1SoftFloat = vu1_soft;
	}

	var.key = "pcsx2_ee_cycle_rate";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		s8 ee_cycle_rate_prev = setting_ee_cycle_rate;
		if (!strcmp(var.value, "50% (Underclock)"))
			setting_ee_cycle_rate = -3;
		else if (!strcmp(var.value, "60% (Underclock)"))
			setting_ee_cycle_rate = -2;
		else if (!strcmp(var.value, "75% (Underclock)"))
			setting_ee_cycle_rate = -1;
		else if (!strcmp(var.value, "100% (Normal Speed)"))
			setting_ee_cycle_rate = 0;
		else if (!strcmp(var.value, "130% (Overclock)"))
			setting_ee_cycle_rate = 1;
		else if (!strcmp(var.value, "180% (Overclock)"))
			setting_ee_cycle_rate = 2;
		else if (!strcmp(var.value, "300% (Overclock)"))
			setting_ee_cycle_rate = 3;

		if (first_run || setting_ee_cycle_rate != ee_cycle_rate_prev)
		{
			s_option_config.Speedhacks.EECycleRate = effective_ee_cycle_rate();
			updated = true;
		}
	}

	/* MTVU / Instant VU1: restart-only (THREAD_VU1 must not flip while the
	 * MTGS ring is live - see the MainLoop handoff-mutex comment). On arm64
	 * VMManager rewrites vuThread at boot from its hardware-default hook, which
	 * runs after the settings layer is reset -- so the option also feeds
	 * vm_mtvu_menu_default, which survives that reset. */
	if (first_run)
	{
		var.key = "pcsx2_mtvu";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			const bool mtvu_on = !strcmp(var.value, "enabled");
			/* Apply the same hardware gate as VMManager's boot hook.
			 * check_variables(true) runs after CPUThreadInitialize, so
			 * an ungated write here would overwrite the gated value and
			 * raise THREAD_VU1 with no MTVU worker spawned - MainLoop
			 * then waits forever on the handoff (boot hang on <3
			 * hardware threads with pcsx2_mtvu=enabled). */
			s_option_config.Speedhacks.vuThread = mtvu_on && vm_mtvu_hardware_allowed();
			vm_mtvu_menu_default = mtvu_on;
		}

		var.key = "pcsx2_instant_vu1";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			s_option_config.Speedhacks.vu1Instant = !strcmp(var.value, "enabled");

		/* Fastmem was the one core subsystem with no toggle: every
		 * config a user can build still runs it, which makes a bug in
		 * the fastmem/backpatch path invisible to option-space
		 * bisection. Restart-scoped like MTVU, and like MTVU the value
		 * must ride a VMManager default: the hardware-dependent
		 * default setter can run again on a later settings reset and
		 * wipe a bare SetBoolValue made here before the recompilers
		 * ever read it. */
		var.key = "pcsx2_fastmem";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			const bool fastmem_on = !strcmp(var.value, "enabled");
			s_option_config.Cpu.Recompiler.EnableFastmem = fastmem_on;
			vm_fastmem_menu_default = fastmem_on;
		}

		/* Restart-scoped: read when the GS device is created. */
		var.key = "pcsx2_disable_shader_cache";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			s_option_config.GS.DisableShaderCache = !strcmp(var.value, "enabled");

		/* EE CPU provider. The interpreter is far slower than the
		 * recompiler and is not meant for play; it is here so that a
		 * misbehaviour can be attributed to (or cleared of) the EE
		 * recompiler in one run, without a special build. Restart-scoped
		 * because VMManager binds the provider once in
		 * UpdateCPUImplementations. Fastmem is a recompiler-only path, so
		 * selecting the interpreter turns it off as well rather than
		 * leaving a live setting the provider cannot honour. */
		var.key = "pcsx2_ee_cpu";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			const bool ee_interpreter = !strcmp(var.value, "Interpreter");
			s_option_config.Cpu.Recompiler.EnableEE = !ee_interpreter;
			if (ee_interpreter)
			{
				s_option_config.Cpu.Recompiler.EnableFastmem = false;
				vm_fastmem_menu_default = false;
			}
		}
	}

	var.key = "pcsx2_widescreen_hint";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		s8 setting_hint_widescreen_prev = setting_hint_widescreen;
		if (!strcmp(var.value, "disabled"))
			setting_hint_widescreen = 0;
		else if (!strcmp(var.value, "enabled (16:9)"))
			setting_hint_widescreen = 1;
		else if (!strcmp(var.value, "enabled (16:10)"))
			setting_hint_widescreen = 2;
		else if (!strcmp(var.value, "enabled (21:9)"))
			setting_hint_widescreen = 3;
		else if (!strcmp(var.value, "enabled (32:9)"))
			setting_hint_widescreen = 4;

		if (setting_hint_widescreen != setting_hint_widescreen_prev)
		{
			struct retro_system_av_info av_info;
			updated = true;
			retro_get_system_av_info(&av_info);
			environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &av_info.geometry);
		}
	}

	/* VR needs the hardware renderer's depth buffers; the software and
	 * paraLLEl renderers show the frame as it is. The eyes are side by
	 * side in one frame, which the geometry has to allow. */
	{
		const int vr_mode_prev = gs_vr_mode;
		gs_vr_mode = GSVR_OFF;
		var.key = "pcsx2_vr_mode";
		if (setting_plugin_type == PLUGIN_GSDX_HW && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			if (!strcmp(var.value, "stereoscopic"))
				gs_vr_mode = GSVR_STEREOSCOPIC;
		}

		var.key = "pcsx2_vr_depth";
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			const int percent = atoi(var.value);
			gs_vr_depth = (percent > 0) ? percent / 100.0f : 1.0f;
		}

		if (!first_run && gs_vr_mode != vr_mode_prev)
			pending_update_av_info = true;
	}

	var.key = "pcsx2_uncapped_framerate_hint";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		s8 uncapped_framerate_hint_prev = setting_hint_uncapped_framerate;
		if (!strcmp(var.value, "disabled"))
			setting_hint_uncapped_framerate = 0;
		else if (!strcmp(var.value, "enabled"))
			setting_hint_uncapped_framerate = 1;
		else if (!strcmp(var.value, "60fps PAL-to-NTSC"))
			setting_hint_uncapped_framerate = 2;

		if (setting_hint_uncapped_framerate != uncapped_framerate_hint_prev)
			updated = true;
	}

	var.key = "pcsx2_game_enhancements_hint";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		u8 game_enhancements_hint_prev = setting_hint_game_enhancements;
		if (!strcmp(var.value, "disabled"))
			setting_hint_game_enhancements = 0;
		else if (!strcmp(var.value, "enabled"))
			setting_hint_game_enhancements = 1;

		if (setting_hint_game_enhancements != game_enhancements_hint_prev)
			updated = true;
	}

	var.key = "pcsx2_ee_cycle_skip";
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	{
		u8 ee_cycle_skip_prev = setting_ee_cycle_skip;
		if (!strcmp(var.value, "disabled"))
			setting_ee_cycle_skip = 0;
		else if (!strcmp(var.value, "Mild Underclock"))
			setting_ee_cycle_skip = 1;
		else if (!strcmp(var.value, "Moderate Underclock"))
			setting_ee_cycle_skip = 2;
		else if (!strcmp(var.value, "Maximum Underclock"))
			setting_ee_cycle_skip = 3;

		if (first_run || setting_ee_cycle_skip != ee_cycle_skip_prev)
		{
			s_option_config.Speedhacks.EECycleSkip = setting_ee_cycle_skip;
			updated = true;
		}
	}

	for (i = 0; i < 2; ++i)
	{
		var.key = input_settings;
		snprintf(input_settings, sizeof(input_settings), "pcsx2_axis_scale%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			/* Integer percent -> 16.16, exact; no float parse. */
			pad_settings[i].axis_scale_q16 = (u32)atoi(var.value) * 65536u / 100u;

		snprintf(input_settings, sizeof(input_settings), "pcsx2_axis_deadzone%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			pad_settings[i].axis_deadzone = atoi(var.value) * 32767 / 100;

		snprintf(input_settings, sizeof(input_settings), "pcsx2_button_deadzone%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			pad_settings[i].button_deadzone = atoi(var.value) * 32767 / 100;

		snprintf(input_settings, sizeof(input_settings), "pcsx2_enable_rumble%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			pad_settings[i].rumble_scale_q8 = (u32)atoi(var.value) * 256u / 100u;

		snprintf(input_settings, sizeof(input_settings), "pcsx2_invert_left_stick%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			if (!strcmp(var.value, "disabled"))
			{
				pad_settings[i].axis_invert_lx = 1;
				pad_settings[i].axis_invert_ly = 1;
			}
			else if (!strcmp(var.value, "x_axis"))
			{
				pad_settings[i].axis_invert_lx = -1;
				pad_settings[i].axis_invert_ly = 1;
			}
			else if (!strcmp(var.value, "y_axis"))
			{
				pad_settings[i].axis_invert_lx = 1;
				pad_settings[i].axis_invert_ly = -1;
			}
			else if (!strcmp(var.value, "all"))
			{
				pad_settings[i].axis_invert_lx = -1;
				pad_settings[i].axis_invert_ly = -1;
			}
		}

		snprintf(input_settings, sizeof(input_settings), "pcsx2_invert_right_stick%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			if (!strcmp(var.value, "disabled"))
			{
				pad_settings[i].axis_invert_rx = 1;
				pad_settings[i].axis_invert_ry = 1;
			}
			else if (!strcmp(var.value, "x_axis"))
			{
				pad_settings[i].axis_invert_rx = -1;
				pad_settings[i].axis_invert_ry = 1;
			}
			else if (!strcmp(var.value, "y_axis"))
			{
				pad_settings[i].axis_invert_rx = 1;
				pad_settings[i].axis_invert_ry = -1;
			}
			else if (!strcmp(var.value, "all"))
			{
				pad_settings[i].axis_invert_rx = -1;
				pad_settings[i].axis_invert_ry = -1;
			}
		}

		snprintf(input_settings, sizeof(input_settings), "pcsx2_analog_mode%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			pad_settings[i].force_analog = !strcmp(var.value, "enabled");

		/* The buttons that press ANALOG together. */
		snprintf(input_settings, sizeof(input_settings), "pcsx2_analog_combo%d", i + 1);
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			const u16 l1r1 = (1u << RETRO_DEVICE_ID_JOYPAD_L) | (1u << RETRO_DEVICE_ID_JOYPAD_R);
			const u16 l3r3 = (1u << RETRO_DEVICE_ID_JOYPAD_L3) | (1u << RETRO_DEVICE_ID_JOYPAD_R3);
			if (!strcmp(var.value, "L1 + R1 + Select"))
				pad_settings[i].analog_combo = l1r1 | (1u << RETRO_DEVICE_ID_JOYPAD_SELECT);
			else if (!strcmp(var.value, "L1 + R1 + Start"))
				pad_settings[i].analog_combo = l1r1 | (1u << RETRO_DEVICE_ID_JOYPAD_START);
			else if (!strcmp(var.value, "L1 + R1 + L3 + R3"))
				pad_settings[i].analog_combo = l1r1 | l3r3;
			else if (!strcmp(var.value, "L3 + R3"))
				pad_settings[i].analog_combo = l3r3;
			else
				pad_settings[i].analog_combo = 0;
		}
	}

	update_option_visibility();
	update_patch_visibility();

	if (!first_run && updated)
	{
		cpu_thread_pause();
		vm_apply_settings();
	}
}

#ifdef ENABLE_VULKAN
static struct retro_hw_render_interface_vulkan *vulkan;
void vk_libretro_init_wraps(void);
void vk_libretro_init(VkInstance instance, VkPhysicalDevice gpu, const char **required_device_extensions,
	unsigned num_required_device_extensions, const char **required_device_layers,
	unsigned num_required_device_layers, const VkPhysicalDeviceFeatures *required_features);
void vk_libretro_shutdown(void);
void vk_libretro_set_hwrender_interface(struct retro_hw_render_interface_vulkan *hw_render_interface);
#endif

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { batch_cb = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
/* The core only ever uses batch_cb (audio_queue.h). The libretro API
 * still requires this symbol to exist, so accept the callback and
 * discard. */
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }

void retro_set_environment(retro_environment_t cb)
{
	bool no_game = true;
	struct retro_core_options_update_display_callback update_display_cb;

	option_config_defaults();
	environ_cb = cb;
	environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);

	update_display_cb.callback = update_option_visibility;
	environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK, &update_display_cb);

#ifndef STATIC_LINKING
	/*
	   Hybrid VFS replaces the wholesale v1 adoption: plain paths (ISOs,
	   BIOS, memcards, saves) serve through the local implementation
	   with no per-read frontend indirection, and the local VFS can map
	   disc images - which the CDVD readers turn into zero-copy reads
	   and, for flat ISOs, into dropping their worker thread outright.
	   The frontend covers URI paths and sandboxed-platform fallback
	   plus dirent/stat coverage the old wiring lacked.  Compiled out
	   for statically linked frontends, which share one libretro-common
	   with the core.
	*/
	vfs_hybrid_init(environ_cb, NULL);
#endif
}

/* The playlist is disk_list.c; inserting and ejecting stays here, where
 * the VM is. */
static bool disk_ejected = false;

static bool RETRO_CALLCONV get_eject_state(void) { return disk_ejected; }
static unsigned RETRO_CALLCONV get_image_index(void) { return (unsigned)disk_list_index(); }
static unsigned RETRO_CALLCONV get_num_images(void) { return disk_list_count(); }

static bool RETRO_CALLCONV set_eject_state(bool ejected)
{
	bool vm_live;
	int image_index;
	if (lrps2_dvd_active()) return false;
	if (get_eject_state() == ejected)
		return false;

	/* Everything below runs on the frontend thread and reaches straight
	 * into a live VM: cdvdCtrlTrayOpen/Close raise an IOP interrupt, and
	 * ChangeDisc closes the CDVD reader and opens another one - while
	 * the EE thread is executing recompiled code that reads those very
	 * registers and streams from that very reader.
	 *
	 * ThreadSanitizer, on three load cycles with three disc swaps each:
	 *
	 *   Write of size 4 by main thread
	 *     iopIntcIrq -> cdvdCtrlTrayOpen -> set_eject_state
	 *   Previous read of size 4 by thread T5
	 *     iopEventTest -> _cpuEventTest_Shared -> recEventTest
	 *   Location is global 'iopHw'
	 *
	 * plus four more of the same shape across iopTestIntc,
	 * iopHwRead32_Page1 and cdvdWrite.  The interrupt controller is the
	 * visible half; swapping the reader underneath a thread that is
	 * reading through it is the half that does not need a sanitizer to
	 * be a problem.
	 *
	 * Park the EE for the swap, the way retro_serialize does for the
	 * same reason; the next retro_run lets it go.  Guarded on there
	 * being a VM at all, because
	 * cpu_thread_pause waits for a thread that has to exist to answer -
	 * a frontend may eject before content is loaded. */
	vm_live = vm_has_valid_vm();
	if (vm_live)
		cpu_thread_pause();

	image_index = disk_list_index();
	if (ejected || image_index < 0 || image_index >= (int)disk_list_count())
	{
		cdvdCtrlTrayOpen();
		vm_change_disc(CDVD_SOURCE_NODISC, "");
	}
	else if (!disk_list_path((unsigned)image_index)[0])
	{
		/* add_image_index() appends an empty slot for the frontend to
		 * fill in later.  Closing the tray on one of those asked the VM
		 * to mount "", which is not a disc. */
		cdvdCtrlTrayOpen();
		vm_change_disc(CDVD_SOURCE_NODISC, "");
	}
	else
	{
		if (!vm_change_disc(CDVD_SOURCE_ISO, disk_list_path((unsigned)image_index)))
			return false;
		cdvdCtrlTrayClose();
	}

	disk_ejected = ejected;
	return true;
}

static bool RETRO_CALLCONV set_image_index(unsigned index)
{
	return disk_list_set_index(index);
}

/* libretro.h: "Passing NULL to this function indicates that the frontend
 * has removed this disk image from its internal list", and its own
 * example of doing so is replace_image_index(1, NULL). */
static bool RETRO_CALLCONV replace_image_index(unsigned index, const struct retro_game_info* info)
{
	return disk_list_replace(index, info ? info->path : NULL);
}

static bool RETRO_CALLCONV add_image_index(void)
{
	return disk_list_append(NULL);
}

/* The frontend calls set_initial_image() immediately before
 * retro_load_game, which is before the playlist has been read: both
 * arguments are kept for retro_load_game to check once it knows what the
 * playlist contains. */
static bool RETRO_CALLCONV set_initial_image(unsigned index, const char* path)
{
	disk_list_set_initial(index, path);
	return true;
}

static bool RETRO_CALLCONV get_image_path(unsigned index, char* path, size_t len)
{
	const char* p = disk_list_path(index);
	if (!p || !p[0])
		return false;
	strlcpy(path, p, len);
	return true;
}

static bool RETRO_CALLCONV get_image_label(unsigned index, char* label, size_t len)
{
	return get_image_path(index, label, len);
}

void pcsx2_jithash_dump(void);

void retro_deinit(void)
{
	lrps2_dvd_unload();
	pcsx2_jithash_dump();
	free(fd_data);
	fd_data     = NULL;
	fd_capacity = 0;
	if (audio_queue_dropped)
		log_cb(RETRO_LOG_WARN, "%u audio samples dropped: the frontend stopped taking audio\n",
			(unsigned)audio_queue_dropped);
	audio_queue_free();
	mtvu_shutdown();
}

void retro_get_system_info(struct retro_system_info* info)
{
#ifndef GIT_VERSION
#define GIT_VERSION ""
#endif
	memset(info, 0, sizeof(*info));
	/* the version is checked by retroachievements, it should be semver */
	info->library_version  = "v2.0.0-" GIT_VERSION;
	info->library_name     = "ParaLLEl PS2";
	info->valid_extensions = "elf|iso|ciso|cue|bin|gz|chd|cso|zso|m3u|py1|py2"
#ifdef HAVE_NATIVE_DVD
		"|ifo"
#endif
		;
	info->need_fullpath    = true;
	/* A member inside an archive needs a real path for the disc reader.
	 * Native compressed disc formats are opened by the core as usual. */
	info->block_extract    = false;
}

void retro_set_region(unsigned val)
{
	internal_setting_region = val;
}
unsigned retro_get_region(void)
{
	return internal_setting_region;
}

void retro_get_system_av_info(struct retro_system_av_info* info)
{
	unsigned pgs_scanout_log2  = setting_pgs_high_res_scanout >= 3 ? 2 : setting_pgs_high_res_scanout;
	unsigned upscale_mul       = (renderer_is("paraLLEl-GS") && pgs_scanout_log2) ? (1u << pgs_scanout_log2) : setting_upscale_multiplier;
	if (lrps2_dvd_active()) { lrps2_dvd_av_info(info); return; }

	switch (gsVideoMode)
	{
		case GS_VIDEOMODE_PAL:
		case GS_VIDEOMODE_DVD_PAL:
		case GS_VIDEOMODE_SDTV_576P:
			retro_set_region(RETRO_REGION_PAL);
			break;
		default:
			retro_set_region(RETRO_REGION_NTSC);
			break;
	}

	info->geometry.base_width  = 640;
	info->geometry.base_height = (retro_get_region() == RETRO_REGION_NTSC) ? 448 : 512;

	/* The software renderer draws at 2x for any upscale of two or more. */
	if (is_software_setting(setting_renderer) && upscale_mul > 2)
		upscale_mul = 2;

	if (!renderer_is("paraLLEl-GS") || setting_pgs_high_res_scanout)
	{
		info->geometry.base_width  *= upscale_mul;
		info->geometry.base_height *= upscale_mul;
	}

	/* Max always at PAL height to prevent video reinits */
	info->geometry.max_width  = info->geometry.base_width;
	info->geometry.max_height = 512 * upscale_mul;

	/* The VR eyes side by side (GSVR.h): two frames across, on the
	 * contexts whose devices make them. */
	if (gs_vr_mode == GSVR_STEREOSCOPIC
	      && (   hw_render.context_type == RETRO_HW_CONTEXT_VULKAN
#ifdef ENABLE_DEKO3D
	          || hw_render.context_type == RETRO_HW_CONTEXT_DEKO3D
#endif
#ifdef ENABLE_METAL
	          || hw_render.context_type == RETRO_HW_CONTEXT_METAL
#endif
	          || hw_render.context_type == RETRO_HW_CONTEXT_OPENGL
	          || hw_render.context_type == RETRO_HW_CONTEXT_OPENGL_CORE
	          || hw_render.context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION))
		info->geometry.max_width *= 2;

	/* A game with a Widescreen patch of its own is shown at that one's
	 * aspect. */
	switch (retro_atomic_load_acquire_int(&patch_game_found)
				> 0
			? retro_atomic_load_acquire_int(&patch_widescreen)
			: setting_hint_widescreen)
	{
		case 1:
			info->geometry.aspect_ratio = 16.0f / 9.0f;
			break;
		case 2:
			info->geometry.aspect_ratio = 16.0f / 10.0f;
			break;
		case 3:
			info->geometry.aspect_ratio = 21.0f / 9.0f;
			break;
		case 4:
			info->geometry.aspect_ratio = 32.0f / 9.0f;
			break;
		case 0:
		default:
			info->geometry.aspect_ratio = 4.0f / 3.0f;
			break;
	}

	gs_vr_aspect = info->geometry.aspect_ratio;

	info->timing.fps         = (retro_get_region() == RETRO_REGION_NTSC) ? (60.0f / 1.001f) : 50.0f;
	/* An FPS Unlock patch has the vertical blank at its own rate. */
	if (retro_atomic_load_acquire_int(&patch_fps_unlock))
		info->timing.fps      = (float)retro_atomic_load_acquire_int(&patch_fps_unlock);
	/* On the frontend's link a retro_run is a span of its own. */
	if (fw_bus_attached())
		info->timing.fps      = fw_bus_fps();
	info->timing.sample_rate = 48000;
}

void retro_reset(void)
{
	if (lrps2_dvd_active()) { lrps2_dvd_reset(environ_cb); return; }
	cpu_thread_pause();
	vm_reset();
	/* The frame and the audio the EE had ready are the old machine's.
	 * The next retro_run starts the new one. */
	mtgs_pending.pending = 0;
	audio_queue_discard();
}

/* The GS's state across a context the frontend takes away and gives
 * back. Through GSfreeze, which calls whichever renderer is open through
 * its table (gs_renderer_ops, GS.h): this file has no need to know which
 * one that is. */
static bool freeze(void)
{
	if (GSfreeze(FREEZE_SIZE, &fd) != 0)
	{
		log_cb(RETRO_LOG_ERROR, "(context_destroy) Failed to get GS freeze size\n");
		return false;
	}

	/* Kept across context losses: a new block only when the GS state
	 * grew, which a renderer or resolution change can do. */
	if ((size_t)fd.size > fd_capacity)
	{
		free(fd_data);
		fd_data     = (u8*)malloc(fd.size);
		fd_capacity = fd_data ? (size_t)fd.size : 0;
		if (!fd_data)
			return false;
	}
	memset(fd_data, 0, fd.size);
	fd.data = fd_data;

	if (GSfreeze(FREEZE_SAVE, &fd) != 0)
	{
		log_cb(RETRO_LOG_ERROR, "(context_destroy) Failed to freeze GS\n");
		return false;
	}

	return true;
}

static void defrost(void)
{
	if (GSfreeze(FREEZE_LOAD, &fd) != 0)
		log_cb(RETRO_LOG_ERROR, "(context_reset) Failed to defrost\n");
}

/* The frontend gave a Vulkan context and no interface to present through:
 * there is no renderer to open until the next context_reset. */
static bool hw_interface_missing;

#ifdef ENABLE_METAL
/* paraLLEl-GS cannot draw here (a GPU before the A14's and M1's, or no
 * context of either kind): the core's other Metal renderer does. */
static void libretro_metal_without_pgs(void)
{
	log_cb(RETRO_LOG_WARN, "paraLLEl-GS cannot use this GPU, and the frontend gives no Vulkan; using the Metal renderer.\n");
	strlcpy(setting_renderer, "Metal", sizeof(setting_renderer));
	setting_plugin_type         = PLUGIN_GSDX_HW;
	s_option_config.GS.Renderer = ((int)GS_RENDERER_METAL);
	/* (in context_reset, what the GS opens with has been taken of the
	 * options already) */
	EmuConfig.GS.Renderer       = ((int)GS_RENDERER_METAL);
}
#endif

static void libretro_context_reset(void)
{
	hw_interface_missing = false;
#ifdef ENABLE_VULKAN
	if (hw_render.context_type == RETRO_HW_CONTEXT_VULKAN)
	{
		if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void **)&vulkan) || !vulkan)
		{
			/* Nothing to present through, so nothing is opened on it. */
			vulkan = NULL;
			hw_interface_missing = true;
			log_cb(RETRO_LOG_ERROR, "Failed to get HW rendering interface!\n");
			return;
		}
		if (vulkan->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION)
			log_cb(RETRO_LOG_ERROR, "HW render interface mismatch, expected %u, got %u!\n",
			RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION, vulkan->interface_version);
		vk_libretro_set_hwrender_interface(vulkan);
#ifdef HAVE_PARALLEL_GS
		pgs_set_hwrender_interface(vulkan);
#endif
	}
#if defined(_WIN32) && defined(HAVE_PARALLEL_GS)
	if (hw_render.context_type == RETRO_HW_CONTEXT_D3D12 && renderer_is("paraLLEl-GS") && !pgs_open_d3d12_device())
	{
		hw_interface_missing = true;
		return;
	}
#endif
#endif
#if defined(ENABLE_METAL) && defined(HAVE_PARALLEL_GS)
	if (hw_render.context_type == RETRO_HW_CONTEXT_METAL && renderer_is("paraLLEl-GS") && !pgs_open_metal_device())
		libretro_metal_without_pgs();
#endif
#ifdef HAVE_PARALLEL_GS
	/* (an upscaler is a Vulkan or D3D12 frontend's) */
	pgs_frontend_upscaler_attach(renderer_is("paraLLEl-GS") && hw_render.context_type != RETRO_HW_CONTEXT_METAL ?
			environ_cb : NULL);
#endif
	if (!mtgs_is_open())
		mtgs_try_open_gs();
	if (mtgs_is_open())
		state_backup_reserve();

	if (defrost_requested)
	{
		defrost_requested = false;
		GS_HW_CONTEXT_BEGIN();
		defrost();
		GS_HW_CONTEXT_END();
	}
	/* The EE stays paused: the next retro_run presents the frame the
	 * teardown's drain kept and lets it go. */
}

static void libretro_context_destroy(void)
{
	/* Some frontends destroy a requested context after a failed load.
	 * The EE has already been joined and cannot acknowledge a pause. */
	if (!cpu_thread)
		return;

	/* Pausing drains the GS ring, and the frame the EE had ready is kept
	 * for the next retro_run (MTGSOwner.h): nothing is presented from
	 * inside the frontend's own context teardown. */
	cpu_thread_pause();

#ifdef ENABLE_VULKAN
	/* The frontend keeps replaying the last set_image (cached-frame
	 * replay: pause, menu background, its own context-teardown blit) and
	 * releases that view during the reinit that follows this callback.
	 * The registered image points at a pool texture that CloseGS() below
	 * destroys, so retract it and drain the frontend's GPU work first -
	 * otherwise the reinit samples/releases a dangling VkImageView
	 * (crashes observed when SET_SYSTEM_AV_INFO retriggers video init,
	 * e.g. the disabled on-the-fly upscale switch). */
	if (hw_render.context_type == RETRO_HW_CONTEXT_VULKAN && vulkan)
	{
		vulkan->set_image(vulkan->handle, NULL, 0, NULL, vulkan->queue_index);
		vulkan->wait_sync_index(vulkan->handle);
	}
#endif

#ifdef ENABLE_DEKO3D
	/* (the frontend replays its last image, one of the device's textures,
	 * for as long as it has it) */
	if (hw_render.context_type == RETRO_HW_CONTEXT_DEKO3D)
		gs_dk_withdraw_image();
#endif

#ifdef ENABLE_METAL
	/* (likewise) */
	if (hw_render.context_type == RETRO_HW_CONTEXT_METAL)
	{
		gs_mtl_withdraw_texture();
#ifdef HAVE_PARALLEL_GS
		pgs_withdraw_metal_image();
#endif
	}
#endif

	GS_HW_CONTEXT_BEGIN();
	if (freeze())
		defrost_requested = true;
	GS_HW_CONTEXT_END();

	mtgs_close_gs();
#ifdef ENABLE_VULKAN
	if (hw_render.context_type == RETRO_HW_CONTEXT_VULKAN)
		vk_libretro_shutdown();
#ifdef HAVE_PARALLEL_GS
	pgs_destroy_device();
#endif
#endif
}

static bool libretro_set_hw_render(enum retro_hw_context_type type)
{
	hw_render.context_type       = type;
	hw_render.context_reset      = libretro_context_reset;
	hw_render.context_destroy    = libretro_context_destroy;
	hw_render.bottom_left_origin = true;
	hw_render.depth              = true;
	hw_render.cache_context      = false;

	switch (type)
	{
#ifdef _WIN32
		case RETRO_HW_CONTEXT_D3D11:
			hw_render.version_major = 11;
			hw_render.version_minor = 0;
			break;
		case RETRO_HW_CONTEXT_D3D12:
			hw_render.version_major = 12;
			hw_render.version_minor = 0;
			break;
#endif
#ifdef ENABLE_VULKAN
		case RETRO_HW_CONTEXT_VULKAN:
			hw_render.version_major = VK_API_VERSION_1_1;
			hw_render.version_minor = 0;
			break;
#endif
#ifdef ENABLE_DEKO3D
		case RETRO_HW_CONTEXT_DEKO3D:
			if (!gs_dk_have_library())
				return false;
			/* The device's targets have the picture's top row first */
			hw_render.version_major      = 1;
			hw_render.version_minor      = 0;
			hw_render.bottom_left_origin = false;
			break;
#endif
#ifdef ENABLE_METAL
		case RETRO_HW_CONTEXT_METAL:
			/* (as deko3d's have) */
			hw_render.version_major      = 1;
			hw_render.version_minor      = 0;
			hw_render.bottom_left_origin = false;
			break;
#endif
		case RETRO_HW_CONTEXT_OPENGL_CORE:
			hw_render.version_major = 3;
			hw_render.version_minor = 3;
			break;

		case RETRO_HW_CONTEXT_OPENGL:
			hw_render.version_major = 3;
			hw_render.version_minor = 0;
			break;

		/* OpenGL ES: GSDeviceOGL needs 3.1 (GLSL ES 3.10 takes the layout
		 * bindings its shaders use) and checks what it was given when it
		 * comes up. The version reaches eglCreateContext as asked, and a
		 * driver hands back the newest version compatible with it, so 3.1
		 * is asked for and not 3.2: 3.2 from a 3.1 driver is no context at
		 * all. Bare RETRO_HW_CONTEXT_OPENGLES3 is never asked for: it is
		 * 3.0 by definition, a frontend accepts it, and the device then
		 * refuses what it was given with no way back to the software
		 * renderer. A frontend that refuses the versioned request gets
		 * none instead. */
		case RETRO_HW_CONTEXT_OPENGLES3:
		case RETRO_HW_CONTEXT_OPENGLES_VERSION:
			hw_render.context_type  = RETRO_HW_CONTEXT_OPENGLES_VERSION;
			hw_render.version_major = 3;
			hw_render.version_minor = 1;
			break;

		case RETRO_HW_CONTEXT_NONE:
			return true;
		default:
			return false;
	}

#ifdef HAVE_PARALLEL_GS
	/* paraLLEl-GS can feed a temporal upscaler of the frontend's (DLSS and
	 * the like): asked for beside SET_HW_RENDER, the frontend makes the
	 * context for one. There is none to have before context_reset. */
	if (renderer_is("paraLLEl-GS") && (type == RETRO_HW_CONTEXT_VULKAN || type == RETRO_HW_CONTEXT_D3D12))
	{
		const struct retro_hw_render_upscaler_interface *upscaler = NULL;
		environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler);
	}
#endif
	if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
		return false;

	/* A GL context of the core's own, sharing objects with the frontend's:
	 * the GL renderer caches what it binds, and the frontend draws between
	 * its frames, so neither can work in a context the other one uses.
	 * Asked for only once the GL context was accepted, so a refused GL
	 * attempt leaves nothing behind for the context tried next. */
	if (     hw_render.context_type == RETRO_HW_CONTEXT_OPENGL
	      || hw_render.context_type == RETRO_HW_CONTEXT_OPENGL_CORE
	      || hw_render.context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION)
		environ_cb(RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT, NULL);
	return true;
}

static bool libretro_select_hw_render(void)
{
	/* "Software (SW)" forces the all-CPU GSDeviceSW path even when a
	 * HW context is available. Tell the frontend NONE up front so we
	 * don't burn a Vulkan/D3D/GL context creation we won't use. */
	if (is_software_sw_setting(setting_renderer))
		return libretro_set_hw_render(RETRO_HW_CONTEXT_NONE);

	if (renderer_is("Auto") || is_software_setting(setting_renderer))
	{
		enum retro_hw_context_type context_type = RETRO_HW_CONTEXT_NONE;
		environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &context_type);
		if (context_type != RETRO_HW_CONTEXT_NONE && libretro_set_hw_render(context_type))
			return true;
#ifdef ENABLE_METAL
		if (libretro_set_hw_render(RETRO_HW_CONTEXT_METAL))
			return true;
#endif
#if defined(__APPLE__)
		if (libretro_set_hw_render(RETRO_HW_CONTEXT_VULKAN))
			return true;
#endif
		/* "Software (HW)" wanted a HW context but none was available
		 * (e.g. SDL2 frontend). Fall back gracefully to GSDeviceSW.
		 * "Auto" doesn't fall back here - it continues into the
		 * default fallback chain below, mirroring previous behavior. */
		if (is_software_setting(setting_renderer))
			return libretro_set_hw_render(RETRO_HW_CONTEXT_NONE);
	}
#ifdef _WIN32
	if (renderer_is("D3D11"))
		return libretro_set_hw_render(RETRO_HW_CONTEXT_D3D11);
	if (renderer_is("D3D12"))
		return libretro_set_hw_render(RETRO_HW_CONTEXT_D3D12);
#endif
#ifdef ENABLE_METAL
	/* paraLLEl-GS draws with either: on the driver the frontend has, and
	 * where it has another, with Vulkan if it can be had. Whether the GPU
	 * is one for it on Metal is seen in context_reset, and the other Metal
	 * renderer draws if it is not. */
	if (renderer_is("paraLLEl-GS"))
	{
#if defined(ENABLE_VULKAN) && defined(HAVE_PARALLEL_GS)
		enum retro_hw_context_type context_type = RETRO_HW_CONTEXT_NONE;
		environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &context_type);
		if (context_type == RETRO_HW_CONTEXT_METAL && libretro_set_hw_render(RETRO_HW_CONTEXT_METAL))
			return true;
		if (libretro_set_hw_render(RETRO_HW_CONTEXT_VULKAN))
			return true;
		if (libretro_set_hw_render(RETRO_HW_CONTEXT_METAL))
			return true;
#endif
		libretro_metal_without_pgs();
	}
#endif
#ifdef ENABLE_VULKAN
#if defined(_WIN32) && defined(HAVE_PARALLEL_GS)
	/* paraLLEl-GS draws with either: on the driver the frontend has, and
	 * where it has another, with Vulkan if it can be had. */
	if (renderer_is("paraLLEl-GS"))
	{
		enum retro_hw_context_type context_type = RETRO_HW_CONTEXT_NONE;
		environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &context_type);
		if (context_type == RETRO_HW_CONTEXT_D3D12 && libretro_set_hw_render(RETRO_HW_CONTEXT_D3D12))
			return true;
		if (libretro_set_hw_render(RETRO_HW_CONTEXT_VULKAN))
			return true;
		return libretro_set_hw_render(RETRO_HW_CONTEXT_D3D12);
	}
#endif
	if (               renderer_is("Vulkan") 
			|| renderer_is("paraLLEl-GS"))
		return libretro_set_hw_render(RETRO_HW_CONTEXT_VULKAN);
#endif
#ifdef ENABLE_DEKO3D
	/* (Auto took the frontend's preferred driver above, if it named one) */
	if (renderer_is("deko3d") || renderer_is("Auto"))
	{
		if (libretro_set_hw_render(RETRO_HW_CONTEXT_DEKO3D))
			return true;
	}
#endif
#ifdef ENABLE_METAL
	if (renderer_is("Metal"))
		return libretro_set_hw_render(RETRO_HW_CONTEXT_METAL);
#endif
	if (renderer_is("OpenGL"))
	{
		if (libretro_set_hw_render(RETRO_HW_CONTEXT_OPENGL_CORE))
			return true;
		else if (libretro_set_hw_render(RETRO_HW_CONTEXT_OPENGL))
			return true;
		else if (libretro_set_hw_render(RETRO_HW_CONTEXT_OPENGLES_VERSION))
			return true;
	}

#ifdef _WIN32
	if (libretro_set_hw_render(RETRO_HW_CONTEXT_D3D12))
		return true;
	if (libretro_set_hw_render(RETRO_HW_CONTEXT_D3D11))
		return true;
#endif
	if (libretro_set_hw_render(RETRO_HW_CONTEXT_OPENGL_CORE))
		return true;
	if (libretro_set_hw_render(RETRO_HW_CONTEXT_OPENGL))
		return true;
	if (libretro_set_hw_render(RETRO_HW_CONTEXT_OPENGLES_VERSION))
		return true;
#ifdef ENABLE_VULKAN
	if (libretro_set_hw_render(RETRO_HW_CONTEXT_VULKAN))
		return true;
#endif
	/* No context a hardware renderer can draw into, e.g. an OpenGL ES 2
	 * frontend: the software renderer needs none. */
	log_cb(RETRO_LOG_WARN, "No usable hardware context; using the software renderer.\n");
	return libretro_set_hw_render(RETRO_HW_CONTEXT_NONE);
}

/* RAII registration with the lock-free fault filter: this thread
 * executes fastmem-faulting EE JIT (and microVU1 when MTVU is off).
 * Unregistered threads' faults chain to the previously installed
 * handler.  Scope-based so every return path unregisters. */

static void cpu_thread_entry(const VMBootParameters* boot_params)
{
	if (!vm_initialize(boot_params))
	{
		/* Initialize() flipped s_state to Shutdown on its way out.
		 * Do NOT stomp it back to Running: HasValidVM() would come
		 * true again and the loop below would reach
		 * vm_execute() -> Cpu->Execute() with Cpu == NULL -
		 * an access violation reading offset 0x18 (offsetof(R5900cpu,
		 * Execute)) on this raw thread.  Publish the result so
		 * retro_load_game's boot handshake can fail the load. */
		retro_atomic_store_release_int(&cpu_thread_state, (int)VM_STATE_SHUTDOWN);
		retro_atomic_store_release_int(&cpu_thread_boot_result, -1);
		retro_eventcount_notify(&cpu_thread_boot_ec);
		return;
	}
	retro_atomic_store_release_int(&cpu_thread_boot_result, 1);
	retro_eventcount_notify(&cpu_thread_boot_ec);
	/* Initialize() left the VM in Paused.  Deliberately do NOT flip it
	 * to Running here: retro_run opens the GS (mtgs_try_open_gs) before
	 * its Paused->resume check, so keeping the EE parked until then
	 * means GSopen/ResetPCRTC reads SMODE/PMODE with no concurrent
	 * gsWrite from this thread (TSan: GSState::GetVideoMode vs
	 * gsWrite64_page_00).  First retro_run resumes us. */

	while (vm_get_state() != VM_STATE_SHUTDOWN)
	{
		if (vm_has_valid_vm())
		{
			for (;;)
			{
				enum vm_state _st = vm_get_state();
				retro_atomic_store_release_int(&cpu_thread_state, (int)_st);
				cpu_thread_state_notify();
				switch (_st)
				{
					case VM_STATE_INITIALIZING:
						mtgs_main_loop(false);
						continue;

					case VM_STATE_RUNNING:
						retro_atomic_store_release_int(&cpu_thread_resumes_taken,
							retro_atomic_load_acquire_int(&cpu_thread_resumes));
						cpu_thread_state_notify();
						vm_execute();
						continue;

					case VM_STATE_RESETTING:
						vm_reset();
						continue;

					case VM_STATE_STOPPING:
						return;

					case VM_STATE_SHUTDOWN:
						/* vm_shutdown() flips s_state to Stopping
						 * and then to Shutdown internally before returning.
						 * The cv.notify_one in retro_unload_game fires
						 * AFTER vm_shutdown() has returned, so by
						 * the time cpu_thread wakes from its cv wait, state
						 * is already Shutdown - never Stopping. Without an
						 * explicit case here, cpu_thread would fall to
						 * 'default: continue;' and spin forever, hanging
						 * cpu_thread.join(). That notify is issued under
						 * cpu_thread_mtx, so the 'case Paused' wait observes
						 * the Shutdown state and exits here immediately. */
						return;

					case VM_STATE_PAUSED:
					{
						/* Park until the libretro thread transitions us out of
						 * Paused.  Every waker stores the new state and then
						 * notifies; registering before the re-check is what
						 * keeps that from being lost.  A full sleep lets a
						 * paused core idle instead of waking to re-poll. */
						while (vm_get_state() == VM_STATE_PAUSED)
						{
							int key = retro_eventcount_prepare_wait(&cpu_thread_resume_ec);
							if (vm_get_state() != VM_STATE_PAUSED)
							{
								retro_eventcount_cancel_wait(&cpu_thread_resume_ec);
								break;
							}
							retro_eventcount_commit_wait(&cpu_thread_resume_ec, key);
						}
						continue;
					}
					default:
						continue;
				}
			}
		}
	}
}

#ifdef ENABLE_VULKAN
/* Forward declarations */
bool create_device_vulkan(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu,
	VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **required_device_extensions,
	unsigned num_required_device_extensions, const char **required_device_layers, unsigned num_required_device_layers,
	const VkPhysicalDeviceFeatures *required_features);
bool create_device2_vulkan(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu,
	VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
	retro_vulkan_create_device_wrapper_t create_device_wrapper, void *opaque);
const VkApplicationInfo *get_application_info_vulkan(void);

/* A frontend without the support query takes version 1 only; RetroArch
 * 1.14 and older reject any other version outright. */
static unsigned libretro_vulkan_negotiation_version(void)
{
	struct retro_hw_render_context_negotiation_interface probe;
	probe.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
	probe.interface_version = 0;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe))
		return 1;
	return RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION;
}
#endif

void retro_init(void)
{
	struct retro_log_callback log;
   	bool option_categories          = false;
	enum retro_pixel_format xrgb888 = RETRO_PIXEL_FORMAT_XRGB8888;
	static struct retro_disk_control_ext_callback disk_control = {
		set_eject_state,
		get_eject_state,
		get_image_index,
		set_image_index,
		get_num_images,
		replace_image_index,
		add_image_index,
		set_initial_image,
		get_image_path,
		get_image_label,
	};

	/* EmuConfig is a C struct with no constructor: the defaults go in
	 * before anything reads it, and again on each init after a deinit. */
	option_config_defaults();
	emu_config_init(&EmuConfig);
	environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &xrgb888);
	if (environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
		log_cb = log.log;
	else
		log_cb = fallback_log;

	mtvu_init();
	mtvu_reset();
	/* Before any thread that reads it: read-only from here on. */
	vm_initialize_cpu_info();

	if (!setting_bios[0])
	{
		const char* system_base = NULL;
		FILESYSTEM_FIND_RESULTS results;
		char bios_dir[PCSX2_PATH_MAX];
		environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_base);

		memset(&results, 0, sizeof(results));

		pcsx2_path_join(bios_dir, sizeof(bios_dir), system_base, "pcsx2/bios");
		if (FileSystem_FindFiles(bios_dir, "*", FILESYSTEM_FIND_FILES, &results))
		{
			u32 version, region;
			char description[BIOS_DESCRIPTION_MAX];
			char zone[BIOS_ZONE_MAX];
			size_t fi;
			unsigned i;
			bios_info_count = 0;
			for (fi = 0; fi < results.count && bios_info_count < ARRAY_SIZE(bios_info); fi++)
			{
				const FILESYSTEM_FIND_DATA* bfd = &results.items[fi];
				if (bfd->Size < 4 * _1mb || bfd->Size > 8 * _1mb)
					continue;

				if (IsBIOS(bfd->FileName, &version, description, sizeof(description), &region, zone, sizeof(zone)))
				{
					strlcpy(bios_info[bios_info_count].filename, path_basename(bfd->FileName),
						sizeof(bios_info[bios_info_count].filename));
					strlcpy(bios_info[bios_info_count].description, description,
						sizeof(bios_info[bios_info_count].description));
					bios_info_count++;
				}
			}

			/* Find the BIOS core option and fill its values/labels/default_values */
			for (i = 0; option_defs_us[i].key != NULL; i++)
			{
				if (!strcmp(option_defs_us[i].key, "pcsx2_bios"))
				{
					unsigned j;
					for (j = 0; j < bios_info_count; j++)
					{
						option_defs_us[i].values[j].value = bios_info[j].filename;
						option_defs_us[i].values[j].label = bios_info[j].description;
					}

					/* Make sure the next array is NULL 
					 * and set the first BIOS found as the default value */
					option_defs_us[i].values[j].value = NULL;
					option_defs_us[i].values[j].label = NULL;
					option_defs_us[i].default_value = option_defs_us[i].values[0].value;
					break;
				}
			}
		}
		FileSystem_FreeFindResults(&results);
	}

#ifdef HAVE_NATIVE_DVD
	/* An empty BIOS option invalidates the entire option set in frontends.
	 * Native DVDs need their player option even with no firmware installed. */
	if (!bios_info_count)
	{
		unsigned i;
		for (i = 0; option_defs_us[i].key; i++)
			if (!strcmp(option_defs_us[i].key, "pcsx2_bios"))
			{
				option_defs_us[i].values[0].value = "none";
				option_defs_us[i].values[0].label = "Not installed (native DVD available)";
				option_defs_us[i].values[1].value = NULL;
				option_defs_us[i].values[1].label = NULL;
				option_defs_us[i].default_value = "none";
				break;
			}
	}
#endif
   	libretro_set_core_options(environ_cb, &option_categories);


	environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &disk_control);

	audio_queue_init();
}


/* What retro_load_game() has to undo when it fails.
 *
 * The frontend does not call retro_unload_game() after retro_load_game()
 * returns false - there is nothing loaded to unload - so every early
 * return past CPUThreadInitialize() used to leave the whole VM-thread
 * allocation behind: SysMainMemory's EE/IOP/VU RAM and vtlb
 * reservations, the recompiler caches from InitializeCPUProviders, plus
 * GSinit/SPU2_Initialize/USBinit.  The core stayed resident holding
 * all of it, which is what a failed load looked like from the outside -
 * RetroArch still running, memory never coming back.
 *
 * Flagged rather than merely ordered, so it is safe to call from a
 * failure path and again from retro_unload_game without either one
 * having to know whether the other ran. */
static bool s_cpu_thread_initialized = false;
static bool s_input_initialized      = false;
static bool s_vulkan_library_loaded  = false;

/* The board of the last Python 1 game, off the bus and let go. */
static void libretro_python1_release(void)
{
	/* Closed already unless the VM failed on its way up. */
	FWclose();
	FWsetDevice(NULL);
	p1io_destroy(s_python1_board);
	s_python1_board = NULL;
	FileMcd_SetIdPath(0, NULL);
}

static void libretro_teardown_cpu_thread(void)
{
	if (s_input_initialized)
	{
		pad_input_shutdown();
		s_input_initialized = false;
	}

#ifdef ENABLE_VULKAN
	if (s_vulkan_library_loaded)
	{
		vk_unload_library();
		s_vulkan_library_loaded = false;
	}
#endif

	if (s_cpu_thread_initialized)
	{
		vm_cpu_thread_shutdown();
		s_cpu_thread_initialized = false;

	}
	/* After the VM, which has closed the bus. */
	fw_bus_detach();
	mtgs_link_pace(NULL);
	libretro_python1_release();
}

/* A Python game boots only on its board's own BIOS: the selected BIOS
 * when it is a COH-H one, else the first COH-H BIOS beside it. */
static void libretro_pick_arcade_bios(void)
{
	char name[sizeof(s_option_config.BaseFilenames.Bios)];
	if (!FindArcadeBios(EmuFolders.Bios, s_option_config.BaseFilenames.Bios, name, sizeof(name)))
	{
		log_cb(RETRO_LOG_WARN, "Python: no COH-H BIOS in %s; the selected BIOS is used\n", EmuFolders.Bios);
		return;
	}
	if (strcmp(name, s_option_config.BaseFilenames.Bios))
		log_cb(RETRO_LOG_INFO, "Python: booting the arcade BIOS %s\n", name);
	strlcpy(s_option_config.BaseFilenames.Bios, name, sizeof(s_option_config.BaseFilenames.Bios));
}

/* A Konami Python 2 game: its descriptor names the HDD, the machine's
 * identity files and the I/O board's dongles and cards. Sets up the board,
 * the HDD, the NVRAM and the patches; false when the descriptor is not
 * one. */
static bool libretro_load_python2(const char* path)
{
	py2_desc* d    = (py2_desc*)calloc(1, sizeof(py2_desc));
	char* dir      = (char*)malloc(PCSX2_PATH_MAX);
	void* text     = NULL;
	int64_t len    = 0;
	p2io_config cfg;
	unsigned missing;
	bool ok = false;

	if (!d || !dir)
		goto done;
	strlcpy(dir, path, PCSX2_PATH_MAX);
	path_basedir(dir);
	if (!filestream_read_file(path, &text, &len) || !py2_parse((const char*)text, (size_t)len, dir, d))
	{
		log_cb(RETRO_LOG_ERROR, "Python 2: %s is not a game descriptor with an HddImagePath\n", path);
		goto done;
	}
	if (!path_is_valid(d->hdd_image))
	{
		log_cb(RETRO_LOG_ERROR, "Python 2: HDD image not found: %s\n", d->hdd_image);
		goto done;
	}

	missing = py2_make_config(d, &cfg);
	if (missing)
		log_cb(RETRO_LOG_WARN, "Python 2: dongle or card files could not be read (mask %u)\n", missing);
	if (d->dongle[0][0] && !cfg.dongle_loaded[0] && !(missing & 1))
		log_cb(RETRO_LOG_WARN, "Python 2: the black dongle fails its CRC: %s\n", d->dongle[0]);
	if (d->dongle[1][0] && !cfg.dongle_loaded[1] && !(missing & 2))
		log_cb(RETRO_LOG_WARN, "Python 2: the white dongle fails its CRC: %s\n", d->dongle[1]);
	usb_python2_set_config(&cfg);

	s_option_config.DEV9.HddEnable = true;
	strlcpy(s_option_config.DEV9.HddFile, d->hdd_image, sizeof(s_option_config.DEV9.HddFile));
	strlcpy(s_option_config.DEV9.HddIdFile, d->hdd_id, sizeof(s_option_config.DEV9.HddIdFile));
	if (hdd_image_kind(d->hdd_image) == HDD_IMAGE_RAW)
	{
		/* A raw image is the drive it holds, not the size option's. */
		const int64_t size = path_get_size(d->hdd_image);
		if (size > 0)
			s_option_config.DEV9.HddSizeSectors = (uint)(size / 512);
	}
	s_option_config.DEV9.EthEnable = true;
	s_option_config.DEV9.EthApi    = EMU_NETAPI_SOCKETS;
	strlcpy(s_option_config.DEV9.EthDevice, "Auto", sizeof(s_option_config.DEV9.EthDevice));
	s_option_config.Gamefixes.OPHFlagHack = true;
	s_option_config.GS.PCRTCOverscan = true;

	cdvd_set_nvram_files(d->nvram, d->ilink_id);
	vm_set_python2_patch_file(d->patch);
	libretro_pick_arcade_bios();
	log_cb(RETRO_LOG_INFO, "Python 2: %s, input type %d\n", d->name[0] ? d->name : path, d->input_type);
	ok = true;
done:
	free(text);
	free(dir);
	free(d);
	return ok;
}

/* A Konami Python 1 game: its descriptor names the board's storage and
 * files and the memory card the game keeps. Puts the board on the i.LINK
 * bus and the card in slot 1; false when the descriptor is not one. */
static bool libretro_load_python1(const char* path)
{
	py1_desc* d = (py1_desc*)calloc(1, sizeof(py1_desc));
	char* dir   = (char*)malloc(PCSX2_PATH_MAX);
	void* text  = NULL;
	int64_t len = 0;
	bool ok     = false;

	if (!d || !dir)
		goto done;
	strlcpy(dir, path, PCSX2_PATH_MAX);
	path_basedir(dir);
	if (!filestream_read_file(path, &text, &len) || !py1_parse((const char*)text, (size_t)len, dir, d))
	{
		log_cb(RETRO_LOG_ERROR, "Python 1: %s is not a game descriptor with an HddImagePath or CfImagePath\n", path);
		goto done;
	}
	if (!(d->hdd_image[0] && path_is_valid(d->hdd_image)) && !(d->cf_image[0] && path_is_valid(d->cf_image)))
	{
		log_cb(RETRO_LOG_ERROR, "Python 1: storage image not found: %s\n", d->hdd_image[0] ? d->hdd_image : d->cf_image);
		goto done;
	}
	if (d->memcard[0] && !path_is_valid(d->memcard))
	{
		log_cb(RETRO_LOG_ERROR, "Python 1: memory card dongle not found: %s\n", d->memcard);
		goto done;
	}
	if (!d->memcard[0])
		log_cb(RETRO_LOG_WARN, "Python 1: no MemoryCardDonglePath; the game will look for its card in vain\n");
	if (!d->bbsram[0] || !d->bootrom[0])
		log_cb(RETRO_LOG_WARN, "Python 1: no BbsRamPath or IoBootRomPath; what the board keeps is lost at exit\n");

	s_python1_board = p1io_create(d, PADGetInputStateCallback);
	if (!s_python1_board)
		goto done;
	FWsetDevice(p1io_device(s_python1_board));
	s_python1_io_mode = d->io_mode;

	if (d->memcard[0])
	{
		s_option_config.Mcd[0].Enabled = true;
		strlcpy(s_option_config.Mcd[0].Filename, d->memcard, sizeof(s_option_config.Mcd[0].Filename));
	}
	FileMcd_SetIdPath(0, d->memcard_id);
	USBSetPerfectPool(d->io_mode == P1IO_MODE_PPOOL);
	s_option_config.DEV9.HddEnable = false;
	/* It helps every one of them but Perfect Pool. */
	s_option_config.Gamefixes.OPHFlagHack = d->io_mode != P1IO_MODE_PPOOL;
	libretro_pick_arcade_bios();
	log_cb(RETRO_LOG_INFO, "Python 1: %s, I/O mode %s\n", d->name[0] ? d->name : path, py1_io_mode_name(d->io_mode));
	ok = true;
done:
	free(text);
	free(dir);
	free(d);
	return ok;
}

bool retro_load_game(const struct retro_game_info* game)
{
	VMBootParameters boot_params;
	const char* system_base = NULL;
	int format;

	lrps2_rr5_read_hook = NULL;
	/* No game yet: its patches' options are hidden until it is named. */
	retro_atomic_store_release_int(&patch_game_found, 0);
	retro_atomic_store_release_int(&patch_ttt_features, 0);
	retro_atomic_store_release_int(&patch_rr5_pal, 0);
	retro_atomic_store_release_int(&patch_fps_unlock, 0);
	retro_atomic_store_release_int(&patch_widescreen, 0);
	patch_option_shown  = -1;
	patch_ee_cycle_rate = 0;
	lrps2_ttt_cache_loader_configure(0,0);
 lrps2_ttt_pose_configure(0, 0);
	lrps2_ttt_vu1_configure(0);
	lrps2_ttt_pose_write_range = mmap_UnprotectRamRange;

	option_config_defaults();
	/* No disc, no ELF, the source by the file name, fast boot by the
	 * option, until set below. */
	cpu_thread_boot_filename[0] = '\0';
	boot_params.filename     = cpu_thread_boot_filename;
	boot_params.elf_override = NULL;
	boot_params.source_type  = -1;
	boot_params.fast_boot    = -1;
	format = RETRO_PIXEL_FORMAT_XRGB8888;

	environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format);
	environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_base);

	pcsx2_path_join(EmuFolders.AppRoot, sizeof(EmuFolders.AppRoot),
			system_base, "pcsx2");
	pcsx2_path_join(EmuFolders.Resources, sizeof(EmuFolders.Resources),
			EmuFolders.AppRoot, "resources");
	strlcpy(EmuFolders.DataRoot, EmuFolders.AppRoot,
			sizeof(EmuFolders.DataRoot));
	/* Settings is where upstream resolves relative data-file paths like
	 * DEV9's HddFile; a libretro core keeps those in its system subdir. */
	strlcpy(EmuFolders.Settings, EmuFolders.AppRoot,
			sizeof(EmuFolders.Settings));

	memset(&s_calendar, 0, sizeof(s_calendar));
	s_calendar.interface_version = RETRO_CALENDAR_TIME_INTERFACE_VERSION;
	s_calendar_have  = environ_cb(RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE, &s_calendar);
	s_calendar_taken = false;

	/* The defaults, set in place. */
	emu_config_init(&s_option_config);
	vm_apply_hardware_defaults(&s_option_config);
	/* The two values that ride beside the config start over with it.
	 * The settings map did this at every load: SetDefaults put the
	 * memory-card folder back to "memcards" and SetDefaultSettings put
	 * fast boot back to on, before the options were read. Without it the
	 * per-content directory of the last game outlives the option being
	 * switched back to shared cards, for as long as the core stays
	 * loaded. */
	s_option_memcards[0] = '\0';
	s_option_fast_boot   = true;

	emu_folders_load_config(s_option_memcards);
	emu_folders_ensure_exist();
#ifdef HAVE_NATIVE_DVD
	{
		struct retro_variable bios = {"pcsx2_bios", NULL};
		int native_dvd;
		environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &bios);
		native_dvd = lrps2_dvd_try_load(game ? game->path : NULL, EmuFolders.Bios,
			bios.value ? bios.value : setting_bios, environ_cb);
		if (native_dvd) return native_dvd > 0;
	}
#endif
	/* vm_cpu_thread_initialize loads the database before check_variables.
	 * Select its source afresh for each content load. */
	{
		struct retro_variable index = {"pcsx2_use_external_gameindex", NULL};
		setting_use_external_gameindex =
			environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &index) &&
			index.value && !strcmp(index.value, "enabled");
	}
	s_cpu_thread_initialized = true;
	if (!vm_cpu_thread_initialize())
	{
		libretro_teardown_cpu_thread();
		return false;
	}
	vm_load_settings();

	/* Before check_variables, which leaves the DEV9 options alone for a
	 * Python 2 game. */
	s_python2_content = game && game->path && !strcmp(path_get_extension(game->path), "py2");
	s_python1_content = game && game->path && !strcmp(path_get_extension(game->path), "py1");
	usb_python2_clear_config();
	USBSetPerfectPool(false);
	libretro_python1_release();
	cdvd_set_nvram_files(NULL, NULL);
	vm_set_python2_patch_file(NULL);
	s_option_config.DEV9.HddIdFile[0] = '\0';

	check_variables(true);
	if (s_option_camera != USB_CAMERA_NONE)
		eyetoy_frontend_load(environ_cb);

	if (s_python2_content && !libretro_load_python2(game->path))
	{
		s_python2_content = false;
		libretro_teardown_cpu_thread();
		return false;
	}
	if (s_python1_content && !libretro_load_python1(game->path))
	{
		s_python1_content = false;
		libretro_teardown_cpu_thread();
		return false;
	}

	if (!setting_bios[0])
	{
		log_cb(RETRO_LOG_ERROR, "Could not find any valid PS2 BIOS File in \"%s\".\n", EmuFolders.Bios);
		libretro_teardown_cpu_thread();
		return false;
	}

	/* The cable to other consoles the frontend runs beside this one, when
	 * it runs any. A Python 1's port is its board's. */
	if (s_option_ilink && !s_python1_content
			&& fw_bus_attach(environ_cb, mtgs_kick, link_span_stop))
		mtgs_link_pace(link_run_done);

	pad_input_init();
	s_input_initialized = true;
	if (s_python2_content)
		environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
			(void*)usb_python2_input_descriptors(usb_python2_game()));
	else if (s_python1_content)
		environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
			(void*)p1io_input_descriptors(s_python1_io_mode));

	if (!libretro_select_hw_render())
	{
		libretro_teardown_cpu_thread();
		return false;
	}

	if (is_software_setting(setting_renderer))
		s_option_config.GS.Renderer = ((int)GS_RENDERER_SW);

	/* Whatever the last context needed taken, this one starts without;
	 * the case below that needs it installs it (see GS.h). */
	gs_hw_context_begin = NULL;
	gs_hw_context_end   = NULL;

	switch (hw_render.context_type)
	{
		case RETRO_HW_CONTEXT_D3D12:
#ifdef HAVE_PARALLEL_GS
			if (renderer_is("paraLLEl-GS"))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_PARALLEL_GS);
			else
#endif
			if (!is_software_setting(setting_renderer))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_DX12);
#ifdef _WIN32
			/* Ask for libretro_d3d12.h version 2, where the Vulkan case
			 * below sets its own negotiation interface: once D3D12 is the
			 * context that was accepted, and before the frontend builds
			 * its driver. See GSDevice12.cpp. */
			gs_d3d12_negotiate_hw_interface(environ_cb);
#endif
			break;
		case RETRO_HW_CONTEXT_D3D11:
			if (!is_software_setting(setting_renderer))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_DX11);
#ifdef _WIN32
			/* Ask for libretro_d3d11.h version 2, as the D3D12 case does
			 * for its own. See GSDevice11.cpp. */
			gs_d3d11_negotiate_hw_interface(environ_cb);
#endif
			break;
#ifdef ENABLE_VULKAN
		case RETRO_HW_CONTEXT_VULKAN:
#ifdef HAVE_PARALLEL_GS
			if (renderer_is("paraLLEl-GS"))
			{
				static const struct retro_hw_render_context_negotiation_interface_vulkan iface = {
					RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
					RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION,
					pgs_get_application_info,
					pgs_create_device,
					NULL,
					pgs_create_instance,
					pgs_create_device2,
				};
				s_option_config.GS.Renderer = ((int)GS_RENDERER_PARALLEL_GS);
				environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void*)&iface);
			}
			else
#endif
			{
				if (!is_software_setting(setting_renderer))
					s_option_config.GS.Renderer = ((int)GS_RENDERER_VK);
				{
					static struct retro_hw_render_context_negotiation_interface_vulkan iface = {
						RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
						RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION,
						get_application_info_vulkan,
						create_device_vulkan,
						NULL,
						NULL,
						create_device2_vulkan,
					};
					iface.interface_version = libretro_vulkan_negotiation_version();
					environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void*)&iface);
				}
				vk_load_library();
				s_vulkan_library_loaded = true;
				vk_libretro_init_wraps();
			}
			break;
#endif
#ifdef ENABLE_DEKO3D
		case RETRO_HW_CONTEXT_DEKO3D:
			if (!is_software_setting(setting_renderer))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_DEKO3D);
			break;
#endif
#ifdef ENABLE_METAL
		case RETRO_HW_CONTEXT_METAL:
#ifdef HAVE_PARALLEL_GS
			if (renderer_is("paraLLEl-GS"))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_PARALLEL_GS);
			else
#endif
			if (!is_software_setting(setting_renderer))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_METAL);
			break;
#endif
		case RETRO_HW_CONTEXT_NONE:
			if (!is_software_setting(setting_renderer))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_SW);
			break;
		default:
			if (!is_software_setting(setting_renderer))
				s_option_config.GS.Renderer = ((int)GS_RENDERER_OGL);
			break;
	}

	/* Per-game cards are named after the content; empty, the shared
	 * cards are used. */
	s_content_name[0] = '\0';

	/* Two consoles on a cable cannot write one card file: each takes its
	 * own from its save directory. */
	if ((!setting_shared_memory_cards || fw_bus_attached()) && game && game->path)
	{
		const char* save_base = NULL;
		const char* name;
		const char* ext;
		size_t len;

		environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &save_base);

		strlcpy(s_option_memcards, save_base, sizeof(s_option_memcards));
		vm_update_emu_folders();

		/* The content's name without its extension. */
		name = path_basename(game->path);
		ext = strrchr(name, '.');
		len = ext ? (size_t)(ext - name) : strlen(name);
		if (len >= sizeof(s_content_name))
			len = sizeof(s_content_name) - 1;
		memcpy(s_content_name, name, len);
		s_content_name[len] = '\0';
	}

	vm_apply_settings();

	disk_list_clear();

	/* A Python game has no disc: the BIOS boots it from its storage. */
	if (game && game->path && !s_python2_content && !s_python1_content)
	{
		static char game_path[PCSX2_PATH_MAX];
		strlcpy(game_path, game->path, sizeof(game_path));

		if (!strcmp(path_get_extension(game->path), "cue"))
			disk_list_cue_first_track(game_path, sizeof(game_path));

		if (!strcmp(path_get_extension(game->path), "m3u"))
			disk_list_load_m3u(game->path, cpu_thread_boot_filename, sizeof(cpu_thread_boot_filename));
		else
		{
			disk_list_append(game_path);
			strlcpy(cpu_thread_boot_filename, game_path, sizeof(cpu_thread_boot_filename));
		}
	}

	/* sthread_create_with_stack_size rather than a default thread for one
	 * substantive reason: the stack size.  This thread runs microVU0 always
	 * and microVU1 whenever MTVU is off - the exact code
	 * VM_EMU_THREAD_STACK_SIZE exists for ("uVU likes recursion") and that
	 * the MTVU worker already requests - while the Windows default for
	 * an unadorned thread is half that. */
	retro_atomic_store_release_int(&cpu_thread_boot_result, 0);
	if (!cpu_thread_boot_ec_inited)
	{
		retro_eventcount_init(&cpu_thread_boot_ec);
		cpu_thread_boot_ec_inited = true;
	}
	if (!cpu_thread_resume_ec_inited)
	{
		retro_eventcount_init(&cpu_thread_resume_ec);
		cpu_thread_resume_ec_inited = true;
	}
	if (!cpu_thread_state_ec_inited)
	{
		retro_eventcount_init(&cpu_thread_state_ec);
		cpu_thread_state_ec_inited = true;
	}
	cpu_thread_boot_params = boot_params;
	cpu_thread = sthread_create_with_stack_size(cpu_thread_entry_trampoline, NULL,
			VM_EMU_THREAD_STACK_SIZE);
	/* The EE pins itself during Initialize; the handle is for pins made
	 * from this thread later, with the EE paused. */
	vm_set_vm_thread(cpu_thread);

	/* Wait for vm_initialize() to succeed or fail so a bad
	 * BIOS path, unreadable disc image, or any other init failure is
	 * reported to the frontend as a failed load instead of a black
	 * screen (or, before the cpu_thread_entry guard above, a null
	 * R5900cpu dereference).  Initialize() is bounded: it performs no
	 * GS waits, so the EE reaches its store and this wakes. */
	for (;;)
	{
		int key;
		int r = retro_atomic_load_acquire_int(&cpu_thread_boot_result);
		if (r > 0)
			break;
		if (r < 0)
		{
			log_cb(RETRO_LOG_ERROR,
				"VM initialization failed (BIOS/disc/peripheral open); failing content load.\n");
			if (cpu_thread)
			{
				sthread_join(cpu_thread);
				cpu_thread = NULL;
			}
			libretro_teardown_cpu_thread();
			return false;
		}
		/* Nothing yet: register, re-check, park. The re-check is what
		 * makes a store that landed between the load above and the
		 * registration a wake rather than a lost one. */
		key = retro_eventcount_prepare_wait(&cpu_thread_boot_ec);
		if (retro_atomic_load_acquire_int(&cpu_thread_boot_result) != 0)
		{
			retro_eventcount_cancel_wait(&cpu_thread_boot_ec);
			continue;
		}
		retro_eventcount_commit_wait(&cpu_thread_boot_ec, key);
	}

	/* The span is the display's as the content boots, for the session. */
	if (fw_bus_attached())
		fw_bus_set_span(rcntBootIsPAL() ? FW_BUS_SPAN_PAL : FW_BUS_SPAN_NTSC);

	return true;
}


unsigned retro_api_version(void) { return RETRO_API_VERSION; }

bool retro_load_game_special(unsigned game_type,
	const struct retro_game_info* info, size_t num_info) { return false; }

/* The machine as it was before a load, put back if the load fails. Kept
 * from load to load and freed with the game: rollback loads a state every
 * frame, and fresh pages for tens of MB each time cost more than the copy
 * into them. */
static u8*    s_unserialize_backup;
static size_t s_unserialize_backup_size;

/* Sizes the rollback copy for this session's states. The state's size is
 * known once the GS is open (the renderer's block), and stays: made then,
 * not on the first load, mid-game. */
static void state_backup_reserve(void)
{
	const size_t size = retro_serialize_size();

	if (s_unserialize_backup_size == size)
		return;
	free(s_unserialize_backup);
	s_unserialize_backup      = (u8 *)malloc(size);
	s_unserialize_backup_size = s_unserialize_backup ? size : 0;
}

void retro_unload_game(void)
{
	if (lrps2_dvd_active()) { lrps2_dvd_unload(); return; }
	free(s_unserialize_backup);
	s_unserialize_backup      = NULL;
	s_unserialize_backup_size = 0;

	if (mtgs_is_open())
	{
		/* The frame the EE had ready is dropped with the game. */
		cpu_thread_pause();
		mtgs_pending.pending = 0;
		mtgs_close_gs();
	}

	vm_shutdown();
	eyetoy_frontend_unload();
	/* Shutdown() flipped state to Stopping; if cpu_thread is sleeping
	 * in its 'case Paused' wait (post cpu_thread_pause above), it
	 * needs a notify to observe the new state and run through to its
	 * 'case Stopping: return;' branch so cpu_thread.join() can
	 * complete.
	 *
	 * Shutdown() already stored the new state; the Post after it is
	 * counted, so whether cpu_thread has not yet checked (it will see
	 * the new state and not sleep) or is already in Wait() (the banked
	 * post wakes it), the wakeup cannot be lost.  The old mutex+condvar
	 * version needed a lock across the notify for the same guarantee. */
	if (cpu_thread_resume_ec_inited)
		retro_eventcount_notify(&cpu_thread_resume_ec);
	/* Input goes down before the join, as it always has: the ordering
	 * here is not this commit's to change.  The teardown helper is
	 * flagged, so it will not touch input a second time. */
	if (s_input_initialized)
	{
		pad_input_shutdown();
		s_input_initialized = false;
	}
	sthread_join(cpu_thread);
	cpu_thread = NULL;
	vm_set_vm_thread(NULL);
	libretro_teardown_cpu_thread();
	lrps2_ttt_cache_loader_configure(0,0);
 lrps2_ttt_pose_configure(0, 0);
	lrps2_ttt_vu1_configure(0);
	lrps2_ttt_pose_write_range = NULL;
	s_python1_content = false;

	retro_set_region(RETRO_REGION_NTSC); /* set back to default */
}

/* SET_SYSTEM_AV_INFO makes the frontend tear down and rebuild its whole video
 * driver - on the HW-render path that means context_destroy and a fresh
 * negotiation - so it is only worth sending for a change that actually needs
 * one. Announcing unconditionally cost a full video and audio driver reinit
 * every time the VM reported its mode, including reports identical to the last
 * one, and put that rebuild in the way of a GS thread still submitting to the
 * shared Vulkan queue.
 *
 * Two guards, both taken from the same fix in pcee2:
 *
 *  - Only announce on a real timing change. The fps compare needs a tolerance:
 *    NTSC reports 59.94005994 Hz against a 59.94 default and that 0.00006 Hz
 *    difference must not rebuild anything. Geometry does not need an announce
 *    at all on the HW-render path - SET_GEOMETRY carries it without a reinit,
 *    which is how the widescreen hint already does it.
 *  - Pause the EE before an announce that does go out, which drains the GS
 *    ring, so no queued work races the frontend's reinit. The frame the EE
 *    had ready is kept for this retro_run to present (MTGSOwner.h). */
static void update_av_info(void)
{
	struct retro_system_av_info av_info;
	static bool have_last          = false;
	static double last_fps         = 0.0;
	static double last_sample_rate = 0.0;
	static unsigned last_width     = 0;
	static unsigned last_height    = 0;
	static unsigned last_max_width  = 0;
	static unsigned last_max_height = 0;
	static float last_aspect       = 0.0f;
	bool hw_vulkan;
	bool timing_changed;
	bool geometry_changed;
	bool max_changed;
	retro_get_system_av_info(&av_info);
	pending_update_av_info = false;


	hw_vulkan = (hw_render.context_type == RETRO_HW_CONTEXT_VULKAN);
	timing_changed = !have_last
		|| fabs(av_info.timing.fps - last_fps) > 0.01
		|| av_info.timing.sample_rate != last_sample_rate;
	geometry_changed = !have_last
		|| av_info.geometry.base_width != last_width
		|| av_info.geometry.base_height != last_height
		|| fabs(av_info.geometry.aspect_ratio - last_aspect) > 0.001f;
	/* A larger frame than the frontend's framebuffer holds needs the
	 * framebuffer made again, which only a new av info does. */
	max_changed = have_last
		&& (av_info.geometry.max_width != last_max_width || av_info.geometry.max_height != last_max_height);

	have_last        = true;
	last_fps         = av_info.timing.fps;
	last_sample_rate = av_info.timing.sample_rate;
	last_width       = av_info.geometry.base_width;
	last_height      = av_info.geometry.base_height;
	last_max_width   = av_info.geometry.max_width;
	last_max_height  = av_info.geometry.max_height;
	last_aspect      = av_info.geometry.aspect_ratio;

	if (!timing_changed && (hw_vulkan || (!geometry_changed && !max_changed)))
	{
		if (geometry_changed)
			environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &av_info.geometry);
		return;
	}

	if (hw_vulkan && mtgs_is_open())
		cpu_thread_pause();

	environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av_info);
}

/* A retro_run paced by the link: the span is run whatever the video does,
 * on the input polled for it. This thread makes every call into the
 * frontend's link, for the EE too, and drains the GS ring meanwhile. */
static void link_run(void)
{
	mtgs_link_begin();
	fw_bus_frame_start();
	pad_input_latch();
	cpu_thread_resume();
	for (;;)
	{
		fw_bus_serve();
		if (link_ee_stopped() && mtgs_ring_empty())
			break;
		mtgs_link_drain();
	}
	fw_bus_frame_end();
	/* The span's vsync, shown as it came; one too many in an earlier span;
	 * or the last frame again. */
	if (!mtgs_link_presented() && !mtgs_present_pending())
		video_cb(NULL, 0, 0, 0);
	audio_queue_upload(s_link_audio_mark, batch_cb);
}

void retro_run(void)
{
	bool updated = false;
	if (lrps2_dvd_active())
	{
		lrps2_dvd_run(environ_cb, video_cb, batch_cb, PADGetInputPollCallback(), PADGetRawInputStateCallback());
		return;
	}

	/* Before anything that can wait on the GS: check_variables and
	 * update_av_info below both do. */
	mtgs_claim_ring();

	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
		check_variables(false);
	else if (setting_pgs_auto_sampling != pgs_auto_sampling())
		update_option_visibility();

	update_patch_visibility();

	if (pending_update_av_info)
		update_av_info();

	pad_input_update();
	eyetoy_frontend_run();

	/* No renderer, or a GS that lost its device and could make no other:
	 * the EE stays parked and the frame is the last. */
	if (hw_interface_missing || GSHasStopped())
	{
		/* The others on the cable run on beside it. */
		fw_bus_frame_start();
		fw_bus_frame_end();
		video_cb(NULL, 0, 0, 0);
		return;
	}

	if (!mtgs_is_open())
	{
		mtgs_try_open_gs();
		if (mtgs_is_open())
			state_backup_reserve();
	}

	if (fw_bus_attached())
	{
		link_run();
		return;
	}

	/* One frame, and that frame's audio. When something since the last
	 * retro_run drained the ring, the frame the EE had ready is pending
	 * and is this one (MTGSOwner.h), and the EE stays where it stopped.
	 * Otherwise the EE runs a frame on the input polled above - resumed
	 * if it is paused, let through the frame gate if it waits there -
	 * and this waits for the vsync that ends it. */
	if (mtgs_present_pending())
	{
		audio_queue_upload(mtgs_pending.audio_mark, batch_cb);
		return;
	}

	/* By the VM's state, which this thread sets (the load left it
	 * Paused, cpu_thread_pause sets it, cpu_thread_resume clears it), not
	 * by cpu_thread_state, the CPU thread's copy of it: on the first
	 * retro_run that thread may not have looked at the state yet, the
	 * copy is not Paused, the EE was not resumed, and nothing came but a
	 * dupe a second later -- every frame after it a retro_run late. */
	if (vm_get_state() == VM_STATE_PAUSED)
	{
		pad_input_latch();
		cpu_thread_resume();
	}
	else
		mtgs_frame_gate_open();

	if (!mtgs_main_loop(false))
	{
		/* Bounded-wait timeout: the EE thread delivered no vsync within
		 * the window.  Dupe the previous frame so the frontend's frame
		 * time iteration, input, and menu stay alive regardless of what
		 * the emulation threads are doing; the frame and its audio come
		 * with a later retro_run. */
		video_cb(NULL, 0, 0, 0);
		return;
	}
	audio_queue_upload(mtgs_presented_mark, batch_cb);
}

WindowInfo host_acquire_render_window(void)
{
	WindowInfo wi;
	struct retro_system_av_info av_info;

	retro_get_system_av_info(&av_info);

	wi.surface_width  = av_info.geometry.max_width;
	wi.surface_height = av_info.geometry.max_height;
	return wi;
}

size_t retro_serialize_size(void)
{
	freezeData fP = {0, NULL};

	/* The BIOS, CPU and subsystem blocks (SaveState_FreezeBios and
	 * SaveState_FreezeInternals) are not sized ahead: this is their room.
	 * Most of it goes to the GIF paths' buffered data (gifPathFreeze),
	 * whose size depends on the moment the state is taken. */
	size_t size   = _8mb;
	if (lrps2_dvd_active()) return 0;
	size         += ps2_exposed_ram;
	size         += ps2_exposed_iop_ram;
	size         += PS2MEM_HARDWARE;
	size         += PS2MEM_IOP_HARDWARE;
	size         += PS2MEM_SCRATCH;
	size         += VU0_MEMSIZE;
	size         += VU1_MEMSIZE;
	size         += VU0_PROGSIZE;
	size         += VU1_PROGSIZE;
	SPU2freeze(FREEZE_SIZE, &fP);
	size         += fP.size;
	PADfreeze(FREEZE_SIZE, &fP);
	size         += fP.size;
	GSfreeze(FREEZE_SIZE, &fP);
	size         += fP.size;
	size         += FWStateSize();
	size         += USBStateSize();
	size         += state_ext_size();

	return size;
}

/* One subsystem's block, sized by the subsystem and written in place.
 * Past the room, PrepBlock only marks the state failed (fixed): the
 * subsystem is not asked to write then, as its pointer would be past the
 * end of the buffer. */
static bool state_write_block(SaveStateBase* s, s32 (*freeze)(FreezeAction, freezeData*))
{
	freezeData fP;

	fP.size = 0;
	fP.data = NULL;
	if (freeze(FREEZE_SIZE, &fP) != 0)
		return false;
	SaveState_PrepBlock(s, fP.size);
	if (!SaveState_IsOkay(s))
		return false;
	fP.data = SaveState_BlockPtr(s);
	if (freeze(FREEZE_SAVE, &fP) != 0)
		return false;
	SaveState_CommitBlock(s, fP.size);
	return true;
}

/* Writes the whole machine into dst, size bytes, the size
 * retro_serialize_size() gives: the emulator's blocks from the start,
 * the extension block (state_ext.h) in the last bytes with the USB block
 * just before it and the i.LINK block (FW.h, only with a device on the
 * bus) before that. Between them go zeros when zero_gap is set, so the
 * same machine gives the same bytes; a state only the emulator reads back
 * leaves the gap as it was, as nothing reads it (state_read). Nothing is
 * written past size: a machine that does not fit fails the state.
 * The CPU thread must be paused and the VU1 and GS threads quiesced. */
static bool state_write(void* dst, size_t size, bool zero_gap)
{
	SaveStateBase state;
	SaveStateBase* saveme = &state;
	const size_t ext = state_ext_size();
	const size_t usb = USBStateSize();
	const size_t fw  = FWStateSize();

	if (size < ext + usb + fw)
		return false;
	SaveState_Init(saveme, (u8 *)dst, 0, size - ext - usb - fw, true);
	saveme->fixed = true;

	if (ps2_exposed_ram != PS2MEM_MAIN_RAM)
		SaveState_FreezeTag(saveme, cdvdTTTCacheEnabled() ? "TTTXRAM" : "TOOL128");
	SaveState_FreezeBios(saveme);
	SaveState_FreezeInternals(saveme);

	SaveState_FreezeMem(saveme, eeMem->Main, ps2_exposed_ram);
	SaveState_FreezeMem(saveme, iopMem->Main, ps2_exposed_iop_ram);
	SaveState_FreezeMem(saveme, eeHw, sizeof(eeHw));
	SaveState_FreezeMem(saveme, iopHw, sizeof(iopHw));
	SaveState_FreezeMem(saveme, eeMem->Scratch, sizeof(eeMem->Scratch));
	SaveState_FreezeMem(saveme, vuRegs[0].Mem, VU0_MEMSIZE);
	SaveState_FreezeMem(saveme, vuRegs[1].Mem, VU1_MEMSIZE);
	SaveState_FreezeMem(saveme, vuRegs[0].Micro, VU0_PROGSIZE);
	SaveState_FreezeMem(saveme, vuRegs[1].Micro, VU1_PROGSIZE);

	if (!state_write_block(saveme, SPU2freeze)
		|| !state_write_block(saveme, PADfreeze)
		|| !state_write_block(saveme, GSfreeze))
		return false;
	if (zero_gap)
		memset((u8 *)dst + saveme->idx, 0, size - ext - usb - fw - (size_t)saveme->idx);
	FWStateWrite((u8 *)dst + size - ext - usb - fw);
	USBStateWrite((u8 *)dst + size - ext - usb);
	state_ext_write((u8 *)dst + size - ext);
	return true;
}

/* The TLB as it was when the state being loaded was opened. */
static tlbs s_tlb_before_load[48];

/* Code memory from a state, page by page: a page that changes is
 * cleared of its compiled code and written, one that does not is left
 * with its code. The CPU threads are parked outside their recompilers. */
#define STATE_CODE_PAGE 4096u

static void state_clear_ee_ram(u32 addr, u32 bytes)
{
	mmap_UnprotectRamRange(addr, bytes);
	Cpu->Clear(addr, bytes / 4);
}
static void state_write_ee_patch(uint32_t address, uint32_t value)
{
 state_clear_ee_ram(address, 4u);
 memcpy(eeMem->Main + address, &value, 4);
}
static unsigned ttt_early_fps_requested;
static int ttt_early_fps_boot_ready;
static const char* patch_image_path(void)
{
 return CDVDsys_GetSourceType() == CDVD_SOURCE_ISO && !CDVDsys_IsPhysical()
  ? CDVDsys_GetFile(CDVD_SOURCE_ISO) : NULL;
}

static int ttt_korea_legacy_fps_patches;
static int ttt_korea_prior_selector_patches;
static int ttt_korea_unguarded_fps_patches;
#include "../patch_manager/ridge_racer_v/code_optimizations.h"
#include "../patch_manager/ridge_racer_v/fast_io.h"
static void patch_manager_apply_rr5_code(void)
{
 rr5_install_fast_io();
 if (rr5_code_apply(ElfCRC, setting_rr5_code_optimizations,
  eeMem->Main, ps2_exposed_ram, cpuRegs.pc,
  cpuRegs.CP0.n.Status.b.EXL ? cpuRegs.CP0.n.EPC : 0, state_write_ee_patch) != 2)
  SetPatchManagerApply(NULL);
}
#include "../patch_manager/ttt/ttt_theater_transition.h"
static void patch_manager_apply_ttt(void)
{
 /* Reconcile after state loads as well as at the normal EE patch boundary. */
 int fast_io = setting_ttt_fast_io_auto &&
  lrps2_patch_manager_ttt_fast_io(DiscSerial, ElfCRC, "Auto", patch_image_path());
 ttt_theater_transition(ElfCRC, eeMem->Main, ps2_exposed_ram, fast_io, cpuRegs.pc,
  cpuRegs.CP0.n.Status.b.EXL ? cpuRegs.CP0.n.EPC : 0, state_write_ee_patch);
 cdvdSetTTTTheater(fast_io && ttt_theater_loading(ElfCRC, eeMem->Main, ps2_exposed_ram)
  ? ElfCRC : 0);
 lrps2_patch_manager_ttt_texture_detail(ElfCRC, setting_ttt_graphics,
  eeMem->Main, ps2_exposed_ram, state_write_ee_patch);

 if(ttt_early_fps_boot_ready)
  lrps2_ttt_early_fps_apply(ElfCRC,ttt_early_fps_requested,eeMem->Main,ps2_exposed_ram,state_write_ee_patch,0);
 lrps2_patch_manager_ttt_ground_lod(ElfCRC, setting_pgs_disable_mipmaps,
  eeMem->Main, ps2_exposed_ram, state_write_ee_patch);

 if (!lrps2_patch_manager_ttt_heap_apply(ElfCRC, eeMem->Main,
  ps2_exposed_ram, state_write_ee_patch))
 {
  cdvdSetTTTCache(false, 0);
  lrps2_patch_manager_ttt_heap_configure(NULL, 0, 0);
  irxSetTTTFastIO(lrps2_patch_manager_ttt_fast_io_supported(DiscSerial, ElfCRC),
   lrps2_patch_manager_ttt_fast_io(DiscSerial, ElfCRC,
    setting_ttt_fast_io_auto ? "Auto" : "OFF", patch_image_path()), false, ElfCRC);
  log_cb(RETRO_LOG_WARN, "[PATCH] Cache disabled: unexpected heap startup code.\n");
 }

 lrps2_patch_manager_ttt_retail_stack_apply(ElfCRC, eeMem->Main,
  ps2_exposed_ram, state_write_ee_patch);
 lrps2_patch_manager_ttt_widescreen_apply(ElfCRC, eeMem->Main,
  ps2_exposed_ram, state_write_ee_patch);
}
static void patch_manager_apply_ttt_display(void)
{
 lrps2_patch_manager_display_apply_periodic(ElfCRC, eeMem->Main,
  ps2_exposed_ram, state_write_ee_patch);
 patch_manager_apply_ttt();
}

void host_on_game_boot(void)
{
 lrps2_patch_manager_ttt_ground_lod(ElfCRC, setting_pgs_disable_mipmaps,
  eeMem->Main, ps2_exposed_ram, state_write_ee_patch);

 lrps2_patch_manager_display_apply_boot(ElfCRC, eeMem->Main,
  ps2_exposed_ram, state_write_ee_patch);
 lrps2_patch_manager_display_apply_periodic(ElfCRC, eeMem->Main,
  ps2_exposed_ram, state_write_ee_patch);
 lrps2_ttt_early_fps_apply(ElfCRC,ttt_early_fps_requested,eeMem->Main,ps2_exposed_ram,state_write_ee_patch,1);
 ttt_early_fps_boot_ready=1;
}

static void state_clear_ee_scratch(u32 addr, u32 bytes) { Cpu->Clear(0x70000000u + addr, bytes / 4); }
static void state_clear_iop_ram(u32 addr, u32 bytes)    { psxCpu->Clear(addr, bytes / 4); }
static void state_clear_vu0_micro(u32 addr, u32 bytes)  { CpuVU0->Clear(addr, bytes); }
static void state_clear_vu1_micro(u32 addr, u32 bytes)  { CpuVU1->Clear(addr, bytes); }

static void state_read_code(SaveStateBase* s, u8* dst, u32 size, void (*clear)(u32 addr, u32 bytes))
{
	const u8* src;
	u32 off;

	SaveState_PrepBlock(s, (int)size);
	if (!SaveState_IsOkay(s))
		return;
	src = SaveState_BlockPtr(s);
	for (off = 0; off < size; off += STATE_CODE_PAGE)
	{
		if (memcmp(dst + off, src + off, STATE_CODE_PAGE) == 0)
			continue;
		clear(off, STATE_CODE_PAGE);
		memcpy(dst + off, src + off, STATE_CODE_PAGE);
	}
	SaveState_CommitBlock(s, size);
}

/* Loads the whole machine from a state, stopping at the first block that
 * does not load. Whatever came before that block has already been applied,
 * so a false return leaves the machine half-loaded: the caller restores it.
 * With keep_code, compiled code survives where the code memory under it
 * does not change; the recompilers are reset whole when what they build
 * into code from outside memory (the boot and game-start hooks) changes.
 * The CPU thread must be paused and the VU1 and GS threads quiesced. */
static bool state_read(const void* data, size_t size, bool keep_code)
{
	freezeData fP;
	SaveStateBase loadme;
	bool ok;
	int i;
	/* The emulator's blocks end where the USB block starts, or the
	 * extension block where a state has no USB block. */
	const size_t full_size = size;
	size_t usb_end;
	size_t fw_end;
	bool    started_before;
	_Bool loading_before;
	u32     entry_before;
	u32     crc_before_load;
	u32 eeload_main_before;
	u32 eeload_exec_before;
	bool restore_ttt_cache = false;
	const char* memory_tag = NULL;
	u32 asid_before_load;
	size = state_ext_strip(data, size);
	usb_end = size;
	size = USBStateStrip(data, size);
	fw_end = size;
	size = FWStateStrip(data, size);

	/* The live size is what PrepBlock and FreezeMem bound against, so the
	 * whole payload counts as present from the start: otherwise the first
	 * PrepBlock for SPU2, PAD or GS sets the error flag and every block
	 * after it loads as zeros.
	 *
	 * The frontend's buffer serves directly rather than being copied into
	 * one of ours: a loading SaveStateBase only ever reads from it, and so
	 * does every FREEZE_LOAD handler downstream -- SPU2Savestate_ThawIt
	 * copies to an aligned temp when it needs one rather than working in
	 * place, and the PAD and GS defrosts read through const pointers. The
	 * const_cast is discharged by that, and it saves copying the whole
	 * state on every load. */
	/* Reject incompatible allocation ownership before changing live RAM. */
	if (ps2_exposed_ram != PS2MEM_MAIN_RAM)
	{
		memory_tag = cdvdTTTCacheEnabled() ? "TTTXRAM" : "TOOL128";
		if (size < 32)
			return false;
		if (memcmp(data, memory_tag, 8))
		{
			/* An autoload can precede the game's cache setup. The live ELF
			 * must be unidentified or the supported game still loading. Its
			 * snapshot CPU block must also prove the game before RAM changes. */
			restore_ttt_cache = !cdvdTTTCacheEnabled() && !g_GameStarted &&
				(!ElfCRC || (g_GameLoading && lrps2_patch_manager_ttt_expansion(DiscSerial, ElfCRC, "Auto",
					ps2_exposed_ram, ps2_exposed_iop_ram))) &&
				setting_ttt_expansion_auto && ps2_exposed_ram == PS2MEM_TOTAL_RAM &&
				ps2_exposed_iop_ram == PS2MEM_TOTAL_IOP_RAM && !memcmp(data, "TTTXRAM", 8);
			if (!restore_ttt_cache)
				return false;
			memory_tag = "TTTXRAM";
		}
	}
	else if (size >= 8 && (!memcmp(data, "TOOL128", 8) || !memcmp(data, "TTTXRAM", 8)))
		return false;
	SaveState_Init(&loadme, (u8*)(void*)(data), size, size, false);
	if (ps2_exposed_ram != PS2MEM_MAIN_RAM &&
		!SaveState_FreezeTag(&loadme, memory_tag))
		return false;

	/* The virtual mappings follow the TLB: when the state brings entries
	 * other than the ones the guest has set up, those come out of the
	 * mappings and the state's go in. */
	memcpy(s_tlb_before_load, tlb, sizeof(s_tlb_before_load));
	asid_before_load = cpuRegs.CP0.n.EntryHi & 0xff;
	started_before = g_GameStarted;
	loading_before = g_GameLoading;
	entry_before = ElfEntry;
	crc_before_load = ElfCRC;
	eeload_main_before = g_eeloadMain;
	eeload_exec_before = g_eeloadExec;
	ok = SaveState_FreezeBios(&loadme) && SaveState_FreezeInternals(&loadme);
	if ((cpuRegs.CP0.n.EntryHi & 0xff) != asid_before_load ||
		memcmp(s_tlb_before_load, tlb, sizeof(s_tlb_before_load)) != 0)
		COP0_TLBRemap(s_tlb_before_load, asid_before_load);
	if (!ok)
	{
		log_cb(RETRO_LOG_ERROR, "%s: CPU or subsystem block rejected "
			"at offset %d (tag '%.31s')\n", __func__, loadme.idx, loadme.tagspace);
		return false;
	}

 /* Display tables belong to the verified executable, even where two
  * regional profiles have the same backing size and quality/output tag.
  * An unstarted BIOS backup remains valid for transactional rollback. */
 if ((g_GameStarted || (g_GameLoading && ElfCRC)) && !lrps2_patch_manager_display_crc_compatible(ElfCRC))
 {
  log_cb(RETRO_LOG_ERROR, "%s: state executable differs from the verified display profile.\n", __func__);
  return false;
 }

	if ((restore_ttt_cache || (memory_tag && !strcmp(memory_tag, "TTTXRAM"))) && (!(g_GameStarted || g_GameLoading) ||
		!lrps2_patch_manager_ttt_expansion(DiscSerial, ElfCRC, "Auto", ps2_exposed_ram, ps2_exposed_iop_ram)))
		return false;

 /* An uncached game snapshot owns its live heap. Autoload must not turn
  * Auto on over that heap just because the current session is still BIOS.
  * A running, unchanged fallback session may keep its uncached snapshot. */
 if (memory_tag && !strcmp(memory_tag, "TOOL128") && setting_ttt_expansion_auto &&
  (g_GameStarted || g_GameLoading) &&
  lrps2_patch_manager_ttt_expansion(DiscSerial, ElfCRC, "Auto",
   ps2_exposed_ram, ps2_exposed_iop_ram) &&
  (!started_before || ElfCRC != crc_before_load || ElfEntry != entry_before))
  return false;

	if (keep_code && (g_GameStarted != started_before || g_GameLoading != loading_before
			|| ElfEntry != entry_before || g_eeloadMain != eeload_main_before
			|| g_eeloadExec != eeload_exec_before))
		keep_code = false;
	if (!keep_code)
		vm_clear_cpu_execution_caches();
	if (keep_code)
		state_read_code(&loadme, eeMem->Main, ps2_exposed_ram, state_clear_ee_ram);
	else
		SaveState_FreezeMem(&loadme, eeMem->Main, ps2_exposed_ram);
	if (keep_code)
		state_read_code(&loadme, iopMem->Main, ps2_exposed_iop_ram, state_clear_iop_ram);
	else
		SaveState_FreezeMem(&loadme, iopMem->Main, ps2_exposed_iop_ram);
	SaveState_FreezeMem(&loadme, eeHw, sizeof(eeHw));
	SaveState_FreezeMem(&loadme, iopHw, sizeof(iopHw));
	if (keep_code)
		state_read_code(&loadme, eeMem->Scratch, sizeof(eeMem->Scratch), state_clear_ee_scratch);
	else
		SaveState_FreezeMem(&loadme, eeMem->Scratch, sizeof(eeMem->Scratch));
	SaveState_FreezeMem(&loadme, vuRegs[0].Mem, VU0_MEMSIZE);
	SaveState_FreezeMem(&loadme, vuRegs[1].Mem, VU1_MEMSIZE);
	if (keep_code)
	{
		state_read_code(&loadme, vuRegs[0].Micro, VU0_PROGSIZE, state_clear_vu0_micro);
		state_read_code(&loadme, vuRegs[1].Micro, VU1_PROGSIZE, state_clear_vu1_micro);
	}
	else
	{
		SaveState_FreezeMem(&loadme, vuRegs[0].Micro, VU0_PROGSIZE);
		SaveState_FreezeMem(&loadme, vuRegs[1].Micro, VU1_PROGSIZE);
	}
	if (!SaveState_IsOkay(&loadme))
	{
		log_cb(RETRO_LOG_ERROR, "%s: memory blocks short (size=%zu)\n", __func__, size);
		return false;
	}

	fP.size = 0;
	fP.data = NULL;
	SPU2freeze(FREEZE_SIZE, &fP);
	SaveState_PrepBlock(&loadme, fP.size);
	fP.data = SaveState_BlockPtr(&loadme);
	if (!SaveState_IsOkay(&loadme) || SPU2freeze(FREEZE_LOAD, &fP) != 0)
	{
		log_cb(RETRO_LOG_ERROR, "%s: SPU2 block rejected.\n", __func__);
		return false;
	}
	SaveState_CommitBlock(&loadme, fP.size);

	fP.size = 0;
	fP.data = NULL;
	PADfreeze(FREEZE_SIZE, &fP);
	SaveState_PrepBlock(&loadme, fP.size);
	fP.data = SaveState_BlockPtr(&loadme);
	if (!SaveState_IsOkay(&loadme) || PADfreeze(FREEZE_LOAD, &fP) != 0)
	{
		log_cb(RETRO_LOG_ERROR, "%s: PAD block rejected.\n", __func__);
		return false;
	}
	SaveState_CommitBlock(&loadme, fP.size);

	/* GS is the final block: hand Defrost the actual remaining payload
	 * rather than this session's freeze-size expectation. The saved GS
	 * block's length depends on the version and configuration of the
	 * session that wrote it; Defrost walks the payload by the version
	 * header inside it, and its own size guard judges the real bytes
	 * present. */
	fP.size = (int)(size) - loadme.idx;
	if (fP.size <= 0)
	{
		log_cb(RETRO_LOG_ERROR, "%s: no GS payload left "
			"(offset=%d size=%zu)\n", __func__, loadme.idx, size);
		return false;
	}
	fP.data = SaveState_BlockPtr(&loadme);
	/* The state's EE time, loaded above: the key of what the GS kept on
	 * the GPU when this instance took it (retro_serialize). */
	GSSnapshotKey = cpuRegs.cycle;
	if (GSfreeze(FREEZE_LOAD, &fP) != 0)
	{
		log_cb(RETRO_LOG_ERROR, "%s: GS block rejected "
			"(payload=%d bytes)\n", __func__, fP.size);
		return false;
	}
	SaveState_CommitBlock(&loadme, fP.size);
	if (!SaveState_IsOkay(&loadme))
		return false;

	USBStateRead(data, usb_end);
	FWStateRead(data, fw_end);
	/* (the IOP's clock follows the mode its registers, now loaded, say) */
	cdrStateLoaded();
	state_ext_read(data, full_size);
	if (restore_ttt_cache && !cdvdRestoreTTTCache(ElfCRC))
		return false;
	return true;
}

/* Quiesce everything a state touches: the EE/main thread, and the MTVU
 * worker and GS thread, which otherwise keep operating on the VU memory,
 * micro programs and GS state being captured or replaced. WaitVU() is a
 * no-op when the multithreaded VU1 is not active. */
static void state_quiesce(void)
{
	cpu_thread_pause();
	mtvu_wait_vu();
	mtgs_wait_gs(false);
}

/* The frontend says the state stays in this instance, to be loaded
 * here again. */
static bool state_same_instance(void)
{
	enum retro_savestate_context ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;

	if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &ctx))
		return false;
	return ctx == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
}

bool retro_serialize(void* data, size_t size)
{
	enum retro_savestate_context ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;
	bool ok;

	/* A GS that stopped (GSHasStopped) has no state to give. */
	if (lrps2_dvd_active()) return false;
	if (GSHasStopped())
		return false;
	state_quiesce();
	/* A state this instance will load again (runahead) has the GS keep
	 * its targets on the GPU, under the EE's time, which the state holds. */
	if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &ctx))
		ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;
	GSSnapshotSave = ctx == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
	GSSnapshotKey  = cpuRegs.cycle;
	/* Straight into the frontend's buffer, which is bounded by size: a
	 * state that would not fit is refused rather than grown into. A
	 * runahead state never leaves the emulator (libretro.h), so its gap
	 * is not cleared, several MB a frame. */
	ok = state_write(data, size,
		ctx != RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
		&& ctx != RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY);
	GSSnapshotSave = false;
	if (!ok)
		log_cb(RETRO_LOG_ERROR, "%s: the state does not fit "
			"the %zu bytes given.\n", __func__, size);

	/* The EE stays paused: the next retro_run presents the frame the
	 * pause left pending and lets it go, so taking a state does not
	 * move the machine on. */
	return ok;
}

/* Whether a load needs the rollback copy. A same-instance state was
 * written by this session, whose block layout is fixed from load to
 * unload (the renderer is chosen on the first run only), so reading it
 * cannot be rejected partway. */
static bool state_load_needs_rollback(size_t size)
{
	return !state_same_instance() || size != retro_serialize_size();
}

static int rr5_resume_display(void);

bool retro_unserialize(const void* data, size_t size)
{
	const size_t backup_size = retro_serialize_size();
	u8* backup = NULL;
	bool have_backup = false, ok;
	bool same_instance;
	unsigned state_fps=0;
	if (lrps2_dvd_active()) return false;
	if (!state_ext_rr5_display_compatible(data, size))
	{
		log_cb(RETRO_LOG_ERROR, "State uses a different Display Enhancements layout; restart with matching options.\n");
		return false;
	}

	if (!state_ext_display_compatible(data, size, lrps2_patch_manager_display_state_mode()))
	{
		log_cb(RETRO_LOG_ERROR, "%s: state display mode differs from the boot configuration.\n", __func__);
		return false;
	}

	state_quiesce();

	/* A state is applied block by block, so one that fails partway has
	 * already replaced the registers and subsystems before the failing
	 * block, and every block after it would read as zeros. Running on from
	 * that wipes main memory under live CPU state. Snapshot the machine
	 * first and put it back if the load does not complete. */
	same_instance = !state_load_needs_rollback(size);
	if (!same_instance)
	{
		/* (made with the GS; a size that changed since is made again) */
		if (s_unserialize_backup_size != backup_size)
			state_backup_reserve();
		backup      = s_unserialize_backup;
		have_backup = backup && state_write(backup, backup_size, false);
	}

	/* A state this session wrote, loaded without the rollback copy, keeps
	 * the compiled code its memory did not change; runahead loads one
	 * every frame. */
	GSSnapshotLoad = same_instance;
	ok = state_read(data, size, same_instance);
	GSSnapshotLoad = false;
 if (ok)
 {
  struct retro_variable requested;
  /* A pre-entry autoload still has BIOS timing. Validate against the
   * requested game option, before identity refresh can rebuild patches. */
  requested.key=PATCH_TTT_FPS_UNLOCK_KEY;
  requested.value=NULL;
  if(environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE,&requested))
   state_fps=lrps2_patch_manager_fps(requested.value);
  ok=lrps2_patch_manager_ttt_fps_state_preflight(ElfCRC,state_fps,
   eeMem->Main,ps2_exposed_ram);
  if(ok && lrps2_ttt_early_fps_supported(ElfCRC))ttt_early_fps_requested=state_fps;
  if(!ok)log_cb(RETRO_LOG_ERROR,
   "[PATCH] FPS state code or requested rate is incompatible with this boot.\n");
 }
 /* Existing enhanced states keep their game progress and mutable templates.
  * Upgrade only verified immutable display code while both CPUs are parked. */
 if (ok && lrps2_patch_manager_display_active() && ElfCRC && g_GameStarted)
  ok = lrps2_patch_manager_display_resume(
   lrps2_patch_manager_find("SLUS-20001", ElfCRC),
   lrps2_patch_manager_display_active(), eeMem->Main, ps2_exposed_ram,
   state_clear_ee_ram);

 if (ok)
	 ok = rr5_resume_display();
 if (ok && g_GameStarted)
  ok = lrps2_patch_manager_rr5_fps_resume(ElfCRC,ttt_early_fps_requested,
   eeMem->Main,ps2_exposed_ram,state_write_ee_patch);
 if (ok)
  ok = lrps2_patch_manager_ttt_heap_apply(ElfCRC, eeMem->Main,
   ps2_exposed_ram, state_write_ee_patch);
 if(ok)ok=lrps2_ttt_early_fps_apply(ElfCRC,ttt_early_fps_requested,eeMem->Main,ps2_exposed_ram,state_write_ee_patch,0);
 if (ok)
 {
  if (rr5_code_base(ElfCRC)) {
   SetPatchManagerApply(patch_manager_apply_rr5_code);
   patch_manager_apply_rr5_code();
  }
  if (lrps2_patch_manager_display_active()) patch_manager_apply_ttt_display();
  else patch_manager_apply_ttt();
 }

	if (!ok)
	{
		if (have_backup && state_read(backup, backup_size, false))
			log_cb(RETRO_LOG_ERROR, "%s: state not loaded; "
				"the running game is unchanged.\n", __func__);
		else
			log_cb(RETRO_LOG_ERROR, "%s: state not loaded "
				"and the running game could not be restored.\n", __func__);
	}

	if (ok)
	{
		/* If the state was loaded before the game booted far enough for
		 * the normal boot path to apply GameDB settings (e.g. RetroArch
		 * Auto Load State), the game identity VMManager caches is still
		 * the BIOS one (issue #127). The state has restored ElfCRC and
		 * the game-started flags, so re-derive the identity from them;
		 * it early-returns when the identity is unchanged.
		 *
		 * This must run while the CPU thread is still paused: the
		 * identity change runs ApplySettings, whose config diff can reset
		 * the EE recompiler and execution caches. */
		vm_refresh_running_game_after_state_load();
		/* Same-game restores may leave the continuous patch list untouched.
		 * Select the validated legacy image before the next EE VSync. */
		if (ElfCRC == 0xD73A8856u &&
		    (ttt_korea_legacy_fps_patches != lrps2_patch_manager_korea_legacy_fps_state(
		        ElfCRC, state_fps, eeMem->Main, ps2_exposed_ram) ||
		     ttt_korea_prior_selector_patches != lrps2_patch_manager_korea_prior_selector_state(
		         ElfCRC, state_fps, eeMem->Main, ps2_exposed_ram) ||
		     ttt_korea_unguarded_fps_patches != lrps2_patch_manager_korea_unguarded_fps_state(
		         ElfCRC, state_fps, eeMem->Main, ps2_exposed_ram)))
			vm_reload_patches();
		irxRestoreTTTFastIO();
  {
   const unsigned char* movie = lrps2_patch_manager_display_movie_resume(
    eeMem->Main, ps2_exposed_ram,
    !gifUnit.gifPath[0].gifTag.isValid && !gifUnit.gifPath[1].gifTag.isValid &&
    !gifUnit.gifPath[2].gifTag.isValid, state_clear_ee_ram);
   /* state_read/GSfreeze and the ring drain have parked both producers.
    * This complete register-only packet is consumed synchronously, with
    * no draw, pipeline creation, extra snapshot or retained RAM borrow. */
   if (movie) GSgifTransfer(movie, 7u);
  }
	}

	/* Paused until the next retro_run, which presents the frame the
	 * state left pending. */
	return ok;
}

size_t retro_get_memory_size(unsigned id)
{
	if (lrps2_dvd_active()) return 0;
	/* Expose only contiguous active RAM; Scratch follows the 128MB backing. */
	if (RETRO_MEMORY_SYSTEM_RAM == id)
		return ps2_exposed_ram;
	return 0;
}

void* retro_get_memory_data(unsigned id)
{
	if (lrps2_dvd_active()) return NULL;
	if (RETRO_MEMORY_SYSTEM_RAM == id)
		return eeMem->Main;
	return 0;
}

void retro_cheat_reset(void) { }

void retro_cheat_set(unsigned index, bool enabled, const char* code) { }

void* host_read_resource_file(const char* filename, int64_t* size)
{
	char path[PCSX2_PATH_MAX];
	void* fbuf = NULL;

	pcsx2_path_join(path, sizeof(path), EmuFolders.Resources, filename);
	*size = 0;
	/* The buffer the stream read into is the caller's, not a copy. */
	if (filestream_read_file(path, &fbuf, size))
		return fbuf;
	log_cb(RETRO_LOG_ERROR, "Failed to read resource file \"%s\", path \"%s\".\n", filename, path);
	return NULL;
}

/* GameDatabase.c reads GameIndex.yaml from the resources folder only
 * when this option is on, and falls back to its built-in copy. */
bool emu_config_external_gameindex(void)
{
	return setting_use_external_gameindex;
}

/* The Patch Manager's part of a game change: whether the disc has
 * patches, and its FPS Unlock as the option stands now. The vertical
 * blank's rate and the EE cycle rate the patch needs go into the option
 * config, which the VM's settings are made from, and the patch's writes
 * join the game's other patches. */
extern int gs_local_memory_set_boot_size(u32 bytes);
static lrps2_rr5_display rr5_boot_display;
static int rr5_resume_display(void)
{
	if (!rr5_boot_display.mode || !g_GameStarted || ElfCRC != rr5_boot_display.crc)
		return 1;
	return lrps2_rr5_display_resume(&rr5_boot_display, eeMem->Main,
		ps2_exposed_ram, state_write_ee_patch);
}


void host_prepare_boot_display(const char *elf_override)
{
	static const char *names[] = {"SLPS_200.01;1", "SLUS_200.02;1", "SCES_500.00;1"};
	static const char *serials[] = {"SLPS-20001", "SLUS-20002", "SCES-50000"};
	static const u32 crcs[] = {0x4f9c7fcfu, 0x06ad9ca0u, 0x5bbc2f40u};
	struct retro_variable var;
	char mode[16], path[512];
	const char *output;
	const char *base;
	isofs_file_t *file;
	elf_word_fingerprint words[7];
	lrps2_rr5_display request;
	unsigned i;
	int region;
	bool valid;
	memset(&rr5_boot_display, 0, sizeof(rr5_boot_display));
	state_ext_set_display_layout(0, 0, 0);
	s_option_config.GS.RR5DisplayWidth = 0;
	s_option_config.GS.RR5DisplayMode = 0;
	s_option_config.GS.VesaVblankMilliHz = 0;
	EmuConfig.GS.RR5DisplayWidth = 0;
	EmuConfig.GS.RR5DisplayMode = 0;
	if (setting_hint_display_output == LRPS2_DISPLAY_OUTPUT_STOCK ||
		(elf_override && *elf_override))
		return;
	var.key = PATCH_DISPLAY_KEY; var.value = NULL;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) || !var.value)
		return;
	strlcpy(mode, var.value, sizeof(mode));
	if (strcmp(mode, "AUTO") && strcmp(mode, "AUTO (MAX)"))
		return;
	output = setting_hint_display_output == LRPS2_DISPLAY_OUTPUT_CABLE ?
		"Progressive (Cable)" : "Progressive (VESA)";
	if (cdvdProbeBootElf(path, sizeof(path), &region) != 2)
		return;
	base = strrchr(path, '\\');
	if (!base) base = strrchr(path, '/');
	if (!base) return;
	base++;
	for (i = 0; i < 3; i++)
		if (!strcmp(base, names[i])) break;
	if (i == 3 || !lrps2_rr5_display_request(serials[i], crcs[i], mode,
		1, output, &request))
		return;
	words[0].address = request.flip_entry; words[0].value = request.flip_word[0];
	words[1].address = request.flip_entry + 4; words[1].value = request.flip_word[1];
	words[2].address = request.half_line; words[2].value = 0x10600004u;
	words[3].address = request.overlay_entry;
	words[3].value = 0x00023140u;
	words[4].address = request.overlay_entry + 0x38;
	words[4].value = 0x3c031d35u;
	words[5].address = request.overlay_entry + 0xb4;
	words[5].value = 0x29022800u;
	words[6].address = request.overlay_entry + 0x160;
	words[6].value = 0x28620e00u;
	file = (isofs_file_t *)malloc(sizeof(*file));
	if (!file) return;
	valid = isofs_file_open(file, NULL, path) &&
			elf_verify_iso_words(file, request.crc, words, 7);
	free(file);
	if (!valid) return;
	if (!renderer_is("paraLLEl-GS") && !gs_local_memory_set_boot_size(request.memory_bytes))
		return;
	rr5_boot_display = request;
	state_ext_set_display_layout(request.width, request.mode, request.crc);
	s_option_config.GS.RR5DisplayWidth = request.width;
	s_option_config.GS.RR5DisplayMode = request.mode;
	EmuConfig.GS.RR5DisplayWidth = request.width;
	EmuConfig.GS.RR5DisplayMode = request.mode;
	log_cb(RETRO_LOG_INFO, "[RR5] Verified %s: %ux480 progressive, mode %u.\n",
		request.serial, request.width, request.mode);
}
static void patch_manager_game_changed(const char *serial, u32 game_crc)
{
	const int index       = lrps2_patch_manager_find(serial, game_crc);
	const int ttt_wide = lrps2_patch_manager_ttt_widescreen_find(serial, game_crc);
	const int ttt_title = lrps2_patch_manager_ttt_widescreen_title(serial);
	const int title       = ttt_title ? LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT : lrps2_patch_manager_title(index);
	const int pal = title == LRPS2_PATCH_TITLE_RIDGE_RACER_V && lrps2_patch_manager_native_fps(index) == 50;
	unsigned fps          = 0;
	int graphics          = 0;
	int draw_distance     = 0;
	int widescreen        = 0;
	const int display = title == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT ? lrps2_patch_manager_display_active() : 0;
	unsigned vesa_mhz;
	size_t count          = 0;
	size_t i;
	const lrps2_patch_write_t *writes;
	lrps2_patch_write_t factors[2];
	float vblank_hz, pal_hz;
	s8 cycle_rate;

	if (title == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT)
	{
		struct retro_variable var;
		var.key   = PATCH_TTT_FPS_UNLOCK_KEY;
		var.value = NULL;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			fps = lrps2_patch_manager_fps(var.value);
		var.key   = PATCH_TTT_RENDERER_KEY;
		var.value = NULL;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			graphics = !strcmp(var.value, "enabled");
		var.key = PATCH_TTT_WIDESCREEN_KEY;
		var.value = NULL;
		if (!environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var))
			var.value = NULL;
		widescreen = (int)lrps2_patch_manager_ttt_widescreen_aspect(serial,
			game_crc, var.value, (unsigned)setting_hint_widescreen);

	}
	else if (title == LRPS2_PATCH_TITLE_RIDGE_RACER_V)
	{
		struct retro_variable var;
		var.key   = pal ? PATCH_PAL_FPS_UNLOCK_KEY : PATCH_FPS_UNLOCK_KEY;
		var.value = NULL;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			fps = lrps2_patch_manager_fps(var.value);
		if (pal && fps != 60)
			fps = 0;
		var.key   = PATCH_GRAPHICS_KEY;
		var.value = NULL;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			graphics = !strcmp(var.value, "enabled");
		var.key = PATCH_DRAW_DISTANCE_KEY;
		var.value = NULL;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
			draw_distance = !strcmp(var.value, "enabled");
		/* The boot-validated Display Enhancements profile owns progressive output. */
		/* Auto follows the Widescreen hint. */
		widescreen = setting_hint_widescreen;
		var.key    = PATCH_WIDESCREEN_KEY;
		var.value  = NULL;
		if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
		{
			if (!strcmp(var.value, "disabled"))
				widescreen = 0;
			else if (!strcmp(var.value, "16:9"))
				widescreen = 1;
			else if (!strcmp(var.value, "16:10"))
				widescreen = 2;
			else if (!strcmp(var.value, "21:9"))
				widescreen = 3;
			else if (!strcmp(var.value, "32:9"))
				widescreen = 4;
		}
		if (pal)
		{
			widescreen = setting_hint_widescreen;
		}
	}

 /* An unverified regional executable/arena never changes cadence. */
 if (!lrps2_patch_manager_ttt_fps_boot_verified(game_crc))
 {
  if(fps)log_cb(RETRO_LOG_WARN,"[PATCH] [%s]: FPS Unlock disabled: unverified boot executable or reserved code memory.\n",serial);
  fps=0;
 }
 /* Independently verified regional Code Optimizations do not imply FPS. */
	if (index < 0)
	{
		fps = 0;
		if (!lrps2_patch_manager_ttt_graphics_supported(serial,game_crc))graphics = 0;
	}
 lrps2_rr5_read_hook = NULL;
 rr5_loader = title == LRPS2_PATCH_TITLE_RIDGE_RACER_V ? rr5_loader_for_crc(game_crc) : NULL;
 ttt_early_fps_requested=fps;
 ttt_early_fps_boot_ready=0;
	lrps2_patch_manager_ttt_retail_stack_configure(serial, game_crc, ps2_exposed_ram == PS2MEM_TOTAL_RAM);
	lrps2_patch_manager_ttt_widescreen_configure(serial, game_crc, (unsigned)widescreen);
	SetPatchManagerApply(ttt_wide >= 0 ?
  (display ? patch_manager_apply_ttt_display : patch_manager_apply_ttt) :
  (title == LRPS2_PATCH_TITLE_RIDGE_RACER_V ? patch_manager_apply_rr5_code : NULL));


	vblank_hz  = fps ? (float)lrps2_patch_manager_vblank_hz(fps) : EMU_GS_DEFAULT_FRAME_RATE_NTSC;
	vesa_mhz = display ? lrps2_patch_manager_display_hz(display, fps) * 1000u : 0;
	if (rr5_boot_display.mode && game_crc == rr5_boot_display.crc &&
		!strcmp(serial, rr5_boot_display.serial))
		vesa_mhz = (pal ? (fps ? fps : 50) : (fps ? fps : 60)) * 1000u;
	pal_hz = pal && fps ? (float)fps : (float)lrps2_patch_manager_game_pal_hz(index, fps);
	retro_atomic_store_release_int(&patch_rr5_pal, pal);
	cycle_rate = (s8)(title == LRPS2_PATCH_TITLE_RIDGE_RACER_V ? lrps2_patch_manager_ee_cycle_rate_for_game(index, fps) : lrps2_patch_manager_game_ee_cycle_rate(index, title, fps));
	retro_atomic_store_release_int(&patch_ttt_features,
  (lrps2_patch_manager_ttt_fast_io_supported(serial, game_crc) ? PATCH_TTT_CAP_FAST_IO : 0) |
  (lrps2_patch_manager_ttt_expansion_supported(serial, game_crc) ? PATCH_TTT_CAP_XRAM : 0) |
  (lrps2_patch_manager_display_supported(serial, game_crc) ? PATCH_TTT_CAP_DISPLAY : 0) |
  (lrps2_patch_manager_ttt_graphics_supported(serial, game_crc) ? PATCH_TTT_CAP_GRAPHICS : 0) |
  (lrps2_patch_manager_ttt_texture_detail_supported(game_crc) ? PATCH_TTT_CAP_TEXTURE_DETAIL : 0));
	retro_atomic_store_release_int(&patch_game_found, index < 0 && ttt_title ? PATCH_GAME_TTT_REGIONAL : title + 1);
	/* Publish the VESA default as well as an explicit FPS Unlock rate. */
	retro_atomic_store_release_int(&patch_fps_unlock, (int)lrps2_patch_manager_display_hz(display, fps));
	if (retro_atomic_load_acquire_int(&patch_widescreen) != widescreen)
	{
		retro_atomic_store_release_int(&patch_widescreen, widescreen);
		pending_update_av_info = true;
	}

	if (s_option_config.GS.FramerateNTSC != vblank_hz || s_option_config.GS.FrameratePAL != pal_hz || patch_ee_cycle_rate != cycle_rate ||
		s_option_config.GS.VesaVblankMilliHz != vesa_mhz)
	{
		patch_ee_cycle_rate                    = cycle_rate;
		s_option_config.GS.FramerateNTSC       = vblank_hz;
		s_option_config.GS.FrameratePAL        = pal_hz;
		s_option_config.GS.VesaVblankMilliHz   = vesa_mhz;
		s_option_config.Speedhacks.EECycleRate = effective_ee_cycle_rate();
		vm_apply_settings();
		pending_update_av_info = true;
	}

	/* Latch the option at content load; actual memory, not a pending UI
  * value, decides whether the expansion exists. The heap reservation is
  * applied at the ELF entry as well as after state loads. */
	cdvdSetTTTCache(lrps2_patch_manager_ttt_expansion(serial, game_crc,
		setting_ttt_expansion_auto ? "Auto" : "Off", ps2_exposed_ram, ps2_exposed_iop_ram), game_crc);
	lrps2_patch_manager_ttt_heap_configure(serial, game_crc, cdvdTTTCacheEnabled());

	irxSetTTTFastIO(lrps2_patch_manager_ttt_fast_io_supported(serial, game_crc),
		lrps2_patch_manager_ttt_fast_io(serial, game_crc, setting_ttt_fast_io_auto ? "Auto" : "OFF",
			patch_image_path()), cdvdTTTCacheEnabled() &&
		ps2_exposed_ram == PS2MEM_TOTAL_RAM && ps2_exposed_iop_ram == PS2MEM_TOTAL_IOP_RAM, game_crc);
 lrps2_ttt_cache_loader_configure(game_crc,cdvdTTTCacheEnabled());
 {uint32_t address,value;
  if(lrps2_ttt_cache_loader_patch(game_crc,&address,&value)){
   char line[48];snprintf(line,sizeof(line),"patch=1,EE,%08X,word,%08X",(unsigned)address,(unsigned)value);
   LoadPatchesFromString(line);
  }
 }
	lrps2_ttt_vu1_configure(title == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT && graphics &&
  lrps2_patch_manager_ttt_native_vu1_supported(serial, game_crc));
	lrps2_ttt_pose_profile(game_crc);
	lrps2_ttt_pose_configure(((game_crc == 0x67454C1Eu || game_crc == 0xE84C9242u || game_crc == 0x06979F19u || game_crc == 0xD73A8856u) &&
  (fps == 90 || fps == 120)) || ((game_crc == 0x0DD8941Cu || game_crc == 0xD07E8F35u) &&
  (fps == 60 || fps == 90 || fps == 120)), graphics);
	/* Typed display writes are owned by the actual game-entry hook and
	 * recurring callback, so a pre-entry autoload cannot lose them when
	 * the ordinary pnach list is rebuilt during entry compilation. */
	if (display)
  log_cb(RETRO_LOG_INFO, "[PATCH] [%s]: Display Enhancements mode %d, %s %s at %u mHz.\n", serial, display,
   lrps2_patch_manager_output_active() == LRPS2_DISPLAY_OUTPUT_CABLE ? "DTV progressive" : "VESA",
   game_crc == 0xD73A8856u ? "native 640x448 (MAX depth/shadows disabled)" : "640x480", vesa_mhz);
	count=0;
 writes=lrps2_patch_manager_ttt_fps_boot_verified(game_crc)?
  lrps2_patch_manager_fps_unlock(index,fps,&count):NULL;
 ttt_korea_legacy_fps_patches=writes &&
  lrps2_patch_manager_korea_legacy_fps_state(game_crc,fps,eeMem->Main,ps2_exposed_ram);
 ttt_korea_prior_selector_patches=writes &&
  lrps2_patch_manager_korea_prior_selector_state(game_crc,fps,eeMem->Main,ps2_exposed_ram);
 ttt_korea_unguarded_fps_patches=writes &&
  lrps2_patch_manager_korea_unguarded_fps_state(game_crc,fps,eeMem->Main,ps2_exposed_ram);
	for (i = 0; i < count; i++)
	{
		char line[48];
		uint32_t word = writes[i].value;
		if (ttt_korea_legacy_fps_patches)
			word = lrps2_patch_manager_korea_legacy_fps_word(writes[i].address, word);
		if (ttt_korea_prior_selector_patches)
			word = lrps2_patch_manager_korea_prior_selector_word(writes[i].address, word);
		if (ttt_korea_unguarded_fps_patches)
			word = lrps2_patch_manager_korea_unguarded_fps_word(writes[i].address, word);
		snprintf(line, sizeof(line), "patch=1,EE,%08X,word,%08X",
				(unsigned)writes[i].address, (unsigned)lrps2_patch_manager_display_fps_word(display, writes[i].address,
					lrps2_ttt_pose_patch_word(writes[i].address, word)));
		LoadPatchesFromString(line);
	}
	if (fps)
		log_cb(RETRO_LOG_INFO, "[PATCH] [%s]: FPS Unlock at %u.\n", serial, fps);

	writes = title == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT ?
  lrps2_patch_manager_ttt_graphics(serial, game_crc, graphics, &count) :
  lrps2_patch_manager_rr5_graphics(index, graphics, draw_distance, setting_pgs_disable_mipmaps, &count);
	for (i = 0; i < count; i++)
	{
		char line[48];
		snprintf(line, sizeof(line), "patch=1,EE,%08X,word,%08X",
				(unsigned)writes[i].address, (unsigned)(title == LRPS2_PATCH_TITLE_RIDGE_RACER_V ?
     lrps2_patch_manager_rr5_graphics_word(writes[i].address, writes[i].value,
      graphics && draw_distance && lrps2_patch_manager_rr5_draw_distance_supported(index), setting_pgs_disable_mipmaps) : writes[i].value));
		LoadPatchesFromString(line);
	}
	if (graphics && count)
		log_cb(RETRO_LOG_INFO, "[PATCH] [%s]: %s.\n", serial,
				title == LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT ? "Code Optimizations" : "Graphics Enhancements");
	if (title == LRPS2_PATCH_TITLE_RIDGE_RACER_V && setting_pgs_disable_mipmaps && count)
		log_cb(RETRO_LOG_INFO, "[PATCH] [%s]: Car detail (Force Texture LOD0).\n", serial);

	/* AA1 enabling was removed. Restore old patched states to native builders. */
	writes = lrps2_patch_manager_aa1(index, 0, 0, &count);
	for (i = 0; i < count; i++)
	{
		char line[48];
		snprintf(line, sizeof(line), "patch=1,EE,%08X,word,%08X",
				(unsigned)writes[i].address, (unsigned)writes[i].value);
		LoadPatchesFromString(line);
	}

	/* Restore the native instructions in states made by the removed
	 * Interlaced Output option before installing the verified profile. */
	writes = lrps2_patch_manager_interlace(index, LRPS2_PATCH_INTERLACE_ON, &count);
	for (i = 0; i < count; i++)
	{
		char line[48];
		snprintf(line, sizeof(line), "patch=1,EE,%08X,word,%08X",
				(unsigned)writes[i].address, (unsigned)writes[i].value);
		LoadPatchesFromString(line);
	}
	lrps2_patch_fields_shown_whole = 0;
	if (rr5_boot_display.mode && game_crc == rr5_boot_display.crc &&
		!strcmp(serial, rr5_boot_display.serial))
	{
		writes = lrps2_rr5_display_boot(&rr5_boot_display, &count);
		for (i = 0; i < count; i++)
		{
			char line[48];
			snprintf(line, sizeof(line), "patch=1,EE,%08X,word,%08X",
				(unsigned)writes[i].address, (unsigned)writes[i].value);
			LoadPatchesFromString(line);
		}
		/* The renderer now draws a full progressive raster, so the legacy
		 * half-line reconstruction for 224-line fields must stay disabled. */
		lrps2_patch_fields_shown_whole = 0;
	}

	writes = lrps2_patch_manager_widescreen(index, widescreen, &count);
	for (i = 0; i < count; i++)
	{
		char line[48];
		snprintf(line, sizeof(line), "patch=1,EE,%08X,word,%08X",
				(unsigned)writes[i].address, (unsigned)writes[i].value);
		LoadPatchesFromString(line);
	}
	count = lrps2_patch_manager_widescreen_factors(index, (unsigned)widescreen, factors);
	for (i = 0; i < count; i++)
	{
		char line[48];
		snprintf(line, sizeof(line), "patch=1,EE,%08X,word,%08X",
				(unsigned)factors[i].address, (unsigned)factors[i].value);
		LoadPatchesFromString(line);
	}
	if (count)
		log_cb(RETRO_LOG_INFO, "[PATCH] [%s]: Widescreen.\n", serial);
}

void host_on_game_changed(const char* disc_path, const char* elf_override,
	const char* game_serial, u32 game_crc)
{
	int ret = 0;
	const char *serial = game_serial;

	if (!serial[0])
		return;

	log_cb(RETRO_LOG_INFO, "[GameDB] Serial: \"%s\"\n", serial);

	{
		struct retro_variable var;
		bool fastcdvd;
		var.key   = "pcsx2_fastcdvd";
		var.value = NULL;
		fastcdvd  = !CDVDsys_IsPhysical() && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
			&& var.value && !strcmp(var.value, "enabled");
		ret = lrps2_ingame_patches(game_serial,
				game_crc,
				setting_renderer,
				setting_hint_nointerlacing,
				setting_pgs_disable_mipmaps,
				setting_hint_game_enhancements,
				/* A game with a Widescreen patch of its own takes that one. */
				lrps2_patch_manager_title(lrps2_patch_manager_find(game_serial, game_crc))
					== LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT ||
				(lrps2_patch_manager_title(lrps2_patch_manager_find(game_serial, game_crc)) == LRPS2_PATCH_TITLE_RIDGE_RACER_V &&
				 lrps2_patch_manager_native_fps(lrps2_patch_manager_find(game_serial, game_crc)) != 50)
					? 0 : setting_hint_widescreen,
				setting_hint_uncapped_framerate,
				setting_hint_language_unlock,
				fastcdvd);
	}

	patch_manager_game_changed(serial, game_crc);

#if 0
	if (
			(
			   !strncmp("SLES-", serial, strlen("SLES-"))
			|| !strncmp("SCES-", serial, strlen("SCES-")))
			&& ret != 1
	   )
	{
		retro_set_region(RETRO_REGION_PAL);
		ret = 1;
	}
#endif

	if (ret == 1)
		pending_update_av_info = true;
}
