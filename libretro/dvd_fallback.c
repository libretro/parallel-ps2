/* SPDX-License-Identifier: LGPL-3.0-or-later
 * Native DVD selection happens at content setup, before renderer negotiation.
 * Guest execution and native playback never own the same disc concurrently.
 */
#include "dvd_fallback.h"
#include "common/Pcsx2Defs.h"
#include "pcsx2/CDVD/MechaMg.h"
#include <media/dvd_media.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <string.h>

static bool selected;
static retro_environment_t frontend_environment;
/* Restart destroys the player's owned path. Retain the content name across
 * that lifetime; never retain the frontend's transient game_info pointer. */
static char restart_path[1024];

static bool media_environment(unsigned command, void* data)
{
	if (command == RETRO_ENVIRONMENT_SET_MESSAGE)
		log_cb(RETRO_LOG_ERROR, "[DVD] %s\n", ((const struct retro_message*)data)->msg);
	return frontend_environment(command, data);
}

static bool companion_present(const char* dir, const char* name)
{
	char path[PCSX2_PATH_MAX];
	RFILE* file;
	int i;
	bool present;
	if (!name || !*name || strlen(dir) + strlen(name) + 8 > sizeof(path)) return false;
	fill_pathname_join(path, dir, name, sizeof(path));
	file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	if (!file) return false;
	present = filestream_get_size(file) > 0;
	if (filestream_close(file)) present = false;
	if (!present) return false;
	for (i = 0; i < 4; i++)
	{
		fill_pathname_join(path, dir, name, sizeof(path));
		if (i & 1) path_remove_extension(path);
		strlcat(path, i < 2 ? ".rom1" : ".ROM1", sizeof(path));
		file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
		if (!file) continue;
		present = filestream_get_size(file) > 0;
		if (filestream_close(file)) present = false;
		if (present) return true;
	}
	return false;
}

int lrps2_dvd_try_load(const char* path, const char* bios_dir, const char* bios_name,
	retro_environment_t environment)
{
	struct retro_variable option = {"pcsx2_dvd_player", NULL};
	const char* extension;
	bool force_native, keys_ready;
	MechaMgIds ids;
	if (!path || !bios_dir) return 0;
	environment(RETRO_ENVIRONMENT_GET_VARIABLE, &option);
	if (option.value && !strcmp(option.value, "sony")) return 0;
	force_native = option.value && !strcmp(option.value, "native");
	extension = path_get_extension(path);
	if (string_is_equal_noncase(extension, "ifo")) force_native = true;
	if (strncmp(path, "cdrom://", 8) && !string_is_equal_noncase(extension, "iso") &&
		!string_is_equal_noncase(extension, "ifo")) return 0;
	if (!dvd_media_probe(path)) return 0;
	if (!force_native)
	{
		/* Validate file syntax/length without pretending these zero IDs are
		 * the console identity. The real reset loads keys again after NVRAM. */
		memset(&ids, 0, sizeof(ids));
		keys_ready = mecha_mg_load_keys_for_disc(bios_dir, MECHA_MG_MODE_RETAIL, &ids, true);
		mecha_mg_reset();
		if (keys_ready && companion_present(bios_dir, bios_name)) return 0;
	}
	frontend_environment = environment;
	if (!dvd_media_load_joinable(path, media_environment)) return -1;
	strlcpy(restart_path, path, sizeof(restart_path));
	selected = true;
	log_cb(RETRO_LOG_INFO, "[DVD] Native libretro-common playback selected; Sony player is not running\n");
	return 1;
}

bool lrps2_dvd_active(void)
{
	return selected;
}

void lrps2_dvd_unload(void)
{
	if (!selected) return;
	/* Lifecycle boundary: join before the frontend can dlclose this core. */
	dvd_media_shutdown();
	selected = false;
	restart_path[0] = 0;
}

void lrps2_dvd_reset(retro_environment_t environment)
{
	if (!selected) return;
	frontend_environment = environment;
	if (!dvd_media_load_joinable(restart_path, media_environment))
		log_cb(RETRO_LOG_ERROR, "[DVD] Could not restart native playback\n");
}

void lrps2_dvd_av_info(struct retro_system_av_info* info)
{
	if (dvd_media_active()) dvd_media_av_info(info);
	else
	{
		memset(info, 0, sizeof(*info));
		info->geometry.base_width = info->geometry.max_width = 720;
		info->geometry.base_height = info->geometry.max_height = 576;
		info->geometry.aspect_ratio = 4.0f / 3.0f;
		info->timing.fps = 60;
		info->timing.sample_rate = 48000;
	}
}

void lrps2_dvd_run(retro_environment_t environment, retro_video_refresh_t video,
	retro_audio_sample_batch_t audio, retro_input_poll_t poll, retro_input_state_t input)
{
	(void)environment;
	if (dvd_media_active()) dvd_media_run(media_environment, video, audio, poll, input);
	else video(NULL, 720, 576, 720 * 4);
}
