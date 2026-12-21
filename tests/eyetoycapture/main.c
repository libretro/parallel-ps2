/* The EyeToy's camera and microphone from the frontend: which version of
 * each interface eyetoy-frontend.c asks for, what it falls back to, and
 * what it tells the player when the frontend gives nothing.
 *
 * A fake frontend answers as RetroArch does, in three kinds:
 *   denied:    knows version 2 of both; the camera is not allowed and the
 *              microphone is turned off. The game gets the test pattern
 *              and silence, and is told why, once each.
 *   v1:        knows version 1 only (refuses the camera's v2 call and the
 *              microphone's version 2). The core falls back to both and,
 *              with no reason to give, says nothing.
 *   available: knows version 2 and has both. The frontend's camera is
 *              started when the game opens it, its microphone opened, and
 *              nothing is said. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include "eyetoy-frontend.h"
#include "videodev.h"

retro_log_printf_t log_cb;

static char s_log[4096];
static void RETRO_CALLCONV test_log(enum retro_log_level level, const char* fmt, ...)
{
	va_list ap;
	size_t n = strlen(s_log);
	(void)level;
	va_start(ap, fmt);
	vsnprintf(s_log + n, sizeof(s_log) - n, fmt, ap);
	va_end(ap);
}

enum { MODE_DENIED, MODE_V1, MODE_AVAILABLE };
static int s_mode;
static int s_cam_v2_asks, s_cam_v1_asks, s_mic_v2_asks, s_mic_v1_asks;
static int s_messages, s_cam_starts, s_mic_opens;
static char s_last_message[256];
static int s_dummy_mic;
/* What the core asked of the camera */
static uint64_t s_cam_caps;
static retro_camera_frame_planar_t s_cam_planar;

static bool RETRO_CALLCONV cam_start(void) { s_cam_starts++; return true; }
static void RETRO_CALLCONV cam_stop(void) { }
static enum retro_capture_status RETRO_CALLCONV cam_status(void)
{
	if (s_mode == MODE_DENIED)
		return RETRO_CAPTURE_STATUS_DENIED;
	return s_cam_starts ? RETRO_CAPTURE_STATUS_ACTIVE : RETRO_CAPTURE_STATUS_STOPPED;
}

static retro_microphone_t* RETRO_CALLCONV mic_open(const retro_microphone_params_t* p)
{
	(void)p;
	s_mic_opens++;
	return (retro_microphone_t*)&s_dummy_mic;
}
static void RETRO_CALLCONV mic_close(retro_microphone_t* m) { (void)m; }
static bool RETRO_CALLCONV mic_params(const retro_microphone_t* m, retro_microphone_params_t* p)
{
	(void)m;
	p->rate = 48000;
	return true;
}
static bool RETRO_CALLCONV mic_set_state(retro_microphone_t* m, bool on) { (void)m; (void)on; return true; }
static bool RETRO_CALLCONV mic_get_state(const retro_microphone_t* m) { (void)m; return true; }
static int RETRO_CALLCONV mic_read(retro_microphone_t* m, int16_t* s, size_t n) { (void)m; (void)s; (void)n; return 0; }
static enum retro_capture_status RETRO_CALLCONV mic_status(const retro_microphone_t* m)
{
	if (s_mode == MODE_DENIED)
		return RETRO_CAPTURE_STATUS_DENIED;
	return m ? RETRO_CAPTURE_STATUS_ACTIVE : RETRO_CAPTURE_STATUS_STOPPED;
}

static void mic_functions(struct retro_microphone_interface* mic)
{
	mic->open_mic      = mic_open;
	mic->close_mic     = mic_close;
	mic->get_params    = mic_params;
	mic->set_mic_state = mic_set_state;
	mic->get_mic_state = mic_get_state;
	mic->read_mic      = mic_read;
}

static bool RETRO_CALLCONV test_env(unsigned cmd, void* data)
{
	switch (cmd)
	{
		case RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE_V2:
		{
			struct retro_camera_callback_v2* cb = (struct retro_camera_callback_v2*)data;
			s_cam_v2_asks++;
			if (s_mode == MODE_V1 || cb->interface_version < 2)
				return false;
			cb->interface_version = 2;
			s_cam_caps = cb->caps;
			s_cam_planar = cb->frame_planar;
			cb->start = cam_start;
			cb->stop = cam_stop;
			cb->get_status = cam_status;
			return true;
		}
		case RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE:
		{
			struct retro_camera_callback* cb = (struct retro_camera_callback*)data;
			s_cam_v1_asks++;
			cb->start = cam_start;
			cb->stop = cam_stop;
			return true;
		}
		case RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE:
		{
			struct retro_microphone_interface* mic = (struct retro_microphone_interface*)data;
			if (mic->interface_version == RETRO_MICROPHONE_INTERFACE_VERSION_2)
			{
				s_mic_v2_asks++;
				if (s_mode == MODE_V1)
					return false;
				memset(mic, 0, sizeof(*mic));
				mic->interface_version = RETRO_MICROPHONE_INTERFACE_VERSION_2;
				mic->get_mic_status = mic_status;
				if (s_mode == MODE_AVAILABLE)
					mic_functions(mic);
				return true;
			}
			s_mic_v1_asks++;
			/* (version 1: nothing past read_mic) */
			memset(mic, 0, offsetof(struct retro_microphone_interface, get_mic_status));
			mic->interface_version = RETRO_MICROPHONE_INTERFACE_VERSION;
			mic_functions(mic);
			return true;
		}
		case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION:
			*(unsigned*)data = 1;
			return true;
		case RETRO_ENVIRONMENT_SET_MESSAGE_EXT:
			s_messages++;
			strncpy(s_last_message, ((const struct retro_message_ext*)data)->msg, sizeof(s_last_message) - 1);
			return true;
		default:
			return false;
	}
}

static int s_fail;
#define CHECK(name, cond) do { if (!(cond)) { printf("FAIL %s: %s\n", name, #cond); s_fail = 1; } } while (0)

static void run_mode(int mode, const char* name)
{
	eyetoy_video_device* cam;
	eyetoy_mic* mic;
	int i;

	s_mode = mode;
	s_cam_v2_asks = s_cam_v1_asks = s_mic_v2_asks = s_mic_v1_asks = 0;
	s_messages = s_cam_starts = s_mic_opens = 0;
	s_log[0] = s_last_message[0] = '\0';

	eyetoy_frontend_load(test_env);
	cam = eyetoy_video_create();
	mic = eyetoy_mic_create();
	CHECK(name, cam != NULL);
	if (cam)
		cam->ops->open(cam, 320, 240, EYETOY_FORMAT_JPEG, 0);
	for (i = 0; i < 3; i++)
		eyetoy_frontend_run();

	CHECK(name, s_cam_v2_asks == 1);
	CHECK(name, s_mic_v2_asks == 1);
	switch (mode)
	{
		case MODE_DENIED:
			CHECK(name, s_cam_v1_asks == 0 && s_mic_v1_asks == 0);
			CHECK(name, strstr(s_log, "test pattern") != NULL);
			CHECK(name, mic == NULL);
			CHECK(name, s_cam_starts == 0);
			CHECK(name, s_messages == 2);
			CHECK(name, strstr(s_last_message, "turned off in the frontend's settings") != NULL);
			break;
		case MODE_V1:
			CHECK(name, s_cam_v1_asks == 1 && s_mic_v1_asks == 1);
			CHECK(name, strstr(s_log, "the frontend's camera") != NULL);
			CHECK(name, mic != NULL);
			CHECK(name, s_cam_starts == 1 && s_mic_opens == 1);
			CHECK(name, s_messages == 0);
			break;
		default:
			CHECK(name, s_cam_v1_asks == 0 && s_mic_v1_asks == 0);
			CHECK(name, strstr(s_log, "the frontend's camera") != NULL);
			CHECK(name, mic != NULL);
			CHECK(name, s_cam_starts == 1 && s_mic_opens == 1);
			CHECK(name, s_messages == 0);
			/* The camera's own planar frames are asked for, and one becomes
			 * the game's picture with nothing converted on the way */
			CHECK(name, (s_cam_caps & (1u << RETRO_CAMERA_BUFFER_PLANAR)) != 0 && s_cam_planar != NULL);
			if (cam && s_cam_planar)
			{
				static u8 y[640 * 480], c[320 * 240], img[640 * 480 * 3];
				struct retro_camera_planar_frame f;
				int got;
				memset(y, 90, sizeof(y));
				memset(c, 128, sizeof(c));
				memset(&f, 0, sizeof(f));
				f.planes[0] = y;
				f.planes[1] = f.planes[2] = c;
				f.strides[0] = 640;
				f.strides[1] = f.strides[2] = 320;
				f.chroma_step = 1;
				f.width = 640;
				f.height = 480;
				/* (the test pattern the open left, then the frame) */
				cam->ops->get_image(cam, img, sizeof(img));
				s_cam_planar(&f);
				got = cam->ops->get_image(cam, img, sizeof(img));
				CHECK(name, got > 4 && img[0] == 0xFF && img[1] == 0xD8 && img[got - 1] == 0xD9);
				CHECK(name, cam->ops->get_image(cam, img, sizeof(img)) == 0);
			}
			break;
	}

	if (mic)
		mic->ops->destroy(mic);
	if (cam)
		cam->ops->destroy(cam);
	eyetoy_frontend_run();
	eyetoy_frontend_unload();
	if (!s_fail)
		printf("eyetoycapture: %s ok\n", name);
}

int main(void)
{
	log_cb = test_log;
	run_mode(MODE_DENIED, "denied");
	run_mode(MODE_V1, "v1");
	run_mode(MODE_AVAILABLE, "available");
	printf(s_fail ? "FAIL\n" : "PASS\n");
	return s_fail;
}
