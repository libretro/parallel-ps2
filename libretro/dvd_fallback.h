/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LRPS2_DVD_FALLBACK_H
#define LRPS2_DVD_FALLBACK_H
#include <libretro.h>
#include <boolean.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifdef HAVE_NATIVE_DVD
/* Load-time metadata/key preflight only. 0: PS2, 1: native, -1: failed. */
int lrps2_dvd_try_load(const char* path, const char* bios_dir, const char* bios_name,
	retro_environment_t environment);
bool lrps2_dvd_active(void);
void lrps2_dvd_unload(void);
void lrps2_dvd_reset(retro_environment_t environment);
void lrps2_dvd_av_info(struct retro_system_av_info* info);
void lrps2_dvd_run(retro_environment_t environment, retro_video_refresh_t video,
	retro_audio_sample_batch_t audio, retro_input_poll_t poll, retro_input_state_t input);
#else
#define lrps2_dvd_try_load(path, dir, name, env) 0
#define lrps2_dvd_active() false
#define lrps2_dvd_unload() ((void)0)
#define lrps2_dvd_reset(env) ((void)0)
#define lrps2_dvd_av_info(info) ((void)0)
#define lrps2_dvd_run(env, video, audio, poll, input) ((void)0)
#endif
#ifdef __cplusplus
}
#endif
#endif
