/* Native-selection policy with injected I/O; no firmware or keys. */
#include <assert.h>
#include <stdarg.h>
#include <ctype.h>
#include "../../libretro/dvd_fallback.c"

static const char* option;
static bool is_dvd, valid_keys, load_ok, playing;
static bool bios_available = true;
static int companion, opened, probes, loads, stops, resets;
static char last_path[1024];

static void quiet(enum retro_log_level level, const char* format, ...)
{
	(void)level; (void)format;
}
retro_log_printf_t log_cb = quiet;

static bool environment(unsigned cmd, void* data)
{
	assert(cmd == RETRO_ENVIRONMENT_GET_VARIABLE);
	((struct retro_variable*)data)->value = option;
	return option != NULL;
}

const char* path_get_extension(const char* path)
{
	const char* dot = strrchr(path, '.');
	return dot ? dot + 1 : "";
}
size_t fill_pathname_join(char* out, const char* dir, const char* name, size_t size)
{
	assert(strlen(dir) + strlen(name) + 2 < size);
	strcpy(out, dir); strcat(out, "/"); strcat(out, name);
	return strlen(out);
}
char* path_remove_extension(char* path)
{
	char* dot = strrchr(path, '.');
	if (dot) *dot = 0;
	return path;
}
RFILE* filestream_open(const char* path, unsigned mode, unsigned hints)
{
	static const char* expected[] = {"bios/console.bin.rom1", "bios/console.rom1",
		"bios/console.bin.ROM1", "bios/console.ROM1"};
	(void)mode; (void)hints;
	if (!strcmp(path, "bios/console.bin")) return bios_available ? (RFILE*)1 : NULL;
	assert(opened < 4 && !strcmp(path, expected[opened]));
	return opened++ == companion ? (RFILE*)1 : NULL;
}
int64_t filestream_get_size(RFILE* stream) { assert(stream); return 4096; }
int filestream_close(RFILE* stream) { assert(stream); return 0; }
bool mecha_mg_load_keys_for_disc(const char* dir, int mode, const MechaMgIds* ids, bool dvd)
{
	MechaMgIds zero;
	memset(&zero, 0, sizeof(zero));
	assert(!strcmp(dir, "bios") && mode == MECHA_MG_MODE_RETAIL && dvd);
	assert(!memcmp(ids, &zero, sizeof(zero)));
	return valid_keys;
}
void mecha_mg_reset(void) { resets++; }
bool dvd_media_probe(const char* path) { assert(path); probes++; return is_dvd; }
bool dvd_media_load_joinable(const char* path, retro_environment_t env)
{
	assert(env != NULL);
	loads++; strlcpy(last_path, path, sizeof(last_path)); playing = load_ok;
	return load_ok;
}
bool dvd_media_active(void) { return playing; }
void dvd_media_shutdown(void) { stops++; playing = false; }
void dvd_media_av_info(struct retro_system_av_info* info) { memset(info, 0, sizeof(*info)); }
void dvd_media_run(retro_environment_t env, retro_video_refresh_t video,
	retro_audio_sample_batch_t audio, retro_input_poll_t poll, retro_input_state_t input)
{
	(void)env; (void)video; (void)audio; (void)poll; (void)input;
}

int main(void)
{
	int i;
	struct retro_system_av_info info;
	load_ok = true;
	assert(lrps2_dvd_try_load(NULL, "bios", "console.bin", environment) == 0);
	assert(lrps2_dvd_try_load("content.py2", "bios", "console.bin", environment) == 0);
	assert(probes == 0);
	option = "sony"; is_dvd = true;
	assert(lrps2_dvd_try_load("movie.iso", "bios", "console.bin", environment) == 0 && probes == 0);
	option = NULL; is_dvd = false;
	assert(lrps2_dvd_try_load("game.iso", "bios", "console.bin", environment) == 0 && resets == 0);
	is_dvd = true;
	assert(lrps2_dvd_try_load("movie.iso", "bios", "console.bin", environment) == 1);
	assert(lrps2_dvd_active() && resets == 1);
	lrps2_dvd_reset(environment);
	assert(loads == 2 && !strcmp(last_path, "movie.iso"));
	lrps2_dvd_unload(); lrps2_dvd_unload(); assert(stops == 1 && !lrps2_dvd_active());
	valid_keys = true;
	for (i = 0; i < 4; i++)
	{
		companion = i; opened = 0;
		assert(lrps2_dvd_try_load("movie.iso", "bios", "console.bin", environment) == 0);
		assert(opened == i + 1 && !lrps2_dvd_active());
	}
	companion = -1; opened = 0;
	assert(lrps2_dvd_try_load("movie.iso", "bios", "console.bin", environment) == 1 && opened == 4);
	lrps2_dvd_unload();
	bios_available = false; opened = 0;
	assert(lrps2_dvd_try_load("movie.iso", "bios", "console.bin", environment) == 1 && opened == 0);
	lrps2_dvd_unload(); bios_available = true;
	option = "native"; opened = 0;
	assert(lrps2_dvd_try_load("movie.iso", "bios", "console.bin", environment) == 1 && opened == 0);
	lrps2_dvd_unload(); option = "auto";
	assert(lrps2_dvd_try_load("VIDEO_TS.IFO", "bios", "console.bin", environment) == 1);
	load_ok = false;
	lrps2_dvd_reset(environment);
	lrps2_dvd_av_info(&info);
	assert(info.geometry.base_width == 720 && info.timing.fps == 60);
	lrps2_dvd_unload();
	assert(lrps2_dvd_try_load("movie.iso", "bios", "console.bin", environment) == -1);
	assert(!lrps2_dvd_active());
	puts("dvdfallback: selection, firmware variants, lifecycle and failure policy pass");
	return 0;
}
