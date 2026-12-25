/* SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team */
/* SPDX-License-Identifier: GPL-2.0+ */

/* Namco's GunCon 2, after PCSX2's.
 *
 * The gun sends six bytes: its buttons, low when pressed, and where on the
 * picture it saw the beam, x in dots and y in lines, both zero when it saw
 * none. A game sets six with a class request: an offset it wants taken off
 * x and y, and a mode, whose bit 8 is on for a progressive picture and is
 * sent back in the buttons.
 *
 * The beam's place is a matter of the game's own video timing, which the
 * frontend's pointer knows nothing of, so each game has a row in a table
 * (PCSX2's, from nuvee) that takes the picture to the gun's numbers. */
#include <stdlib.h>
#include <string.h>

#include "USB/libretro-usb/USBinternal.h"
#include "USB/libretro-usb/desc.h"
#include "USB/usb-guncon2/guncon2.h"
#include "USB/usb-host.h"

#define GUNCON2_C           0x0002u
#define GUNCON2_B           0x0004u
#define GUNCON2_A           0x0008u
#define GUNCON2_UP          0x0010u
#define GUNCON2_RIGHT       0x0020u
#define GUNCON2_DOWN        0x0040u
#define GUNCON2_LEFT        0x0080u
#define GUNCON2_PROGRESSIVE 0x0100u
#define GUNCON2_TRIGGER     0x2000u
#define GUNCON2_SELECT      0x4000u
#define GUNCON2_START       0x8000u

/* A calibration shot: a game that calibrates takes the place aimed at when
 * the trigger is pulled, then blanks the picture for a frame, four frames
 * on, and wants the gun to see nothing. What is on the picture is the GPU's
 * to know, so the gun goes dark by count. */
#define GUNCON2_SHOT_REPORTS 12
#define GUNCON2_SHOT_DARK    5
/* A game about to calibrate sets offsets of zero, and the ones it wants
 * after. Until then a pull of the trigger is a calibration shot; a game that
 * has let this many go by is playing without. */
#define GUNCON2_SHOTS        8

typedef struct
{
	const char* serial;
	u16 scale_x, scale_y;   /* hundredths of a percent */
	u16 center_x, center_y;
	u16 width, height;
} guncon2_game;

static const guncon2_game s_guncon2_games[] = {
	{"SLES-50930",  9025,  9450, 390, 132, 640, 256}, /* Dino Stalker (E, English) */
	{"SLES-51095",  9025,  9450, 390, 132, 640, 256}, /* Dino Stalker (E, French) */
	{"SLES-51096",  9025,  9450, 390, 132, 640, 256}, /* Dino Stalker (E, German) */
	{"SLUS-20485",  9025,  9250, 390, 132, 640, 240}, /* Dino Stalker (U) */
	{"SLUS-20389",  8925,  9350, 422, 141, 640, 240}, /* Endgame (U) */
	{"SLES-50936", 11200, 10000, 320, 120, 512, 256}, /* Endgame (E), which wants it in USB port 2 */
	{"SLPM-65139",  9000,  9150, 320, 120, 640, 240}, /* Gun Survivor 3: Dino Crisis (J) */
	{"SLES-52620",  8950, 11230, 390, 147, 640, 256}, /* Guncom 2 (E) */
	{"SLES-51289",  8450,  8900, 456, 164, 640, 256}, /* Gunfighter 2 - Jesse James (E) */
	{"SLPS-25165",  9025,  9800, 390, 138, 640, 240}, /* Gunvari Collection (J) */
	{"SCES-50889",  9025,  9450, 390, 169, 640, 256}, /* Ninja Assault (E) */
	{"SLPS-20218",  9000,  9200, 320, 134, 640, 240}, /* Ninja Assault (J) */
	{"SLUS-20492",  9025,  9250, 390, 132, 640, 240}, /* Ninja Assault (U) */
	{"SLES-50650",  8475,  9600, 454, 164, 640, 240}, /* Resident Evil Survivor 2 (E) */
	{"SLES-51448",  9025,  9500, 420, 132, 640, 240}, /* Resident Evil - Dead Aim (E) */
	{"SLUS-20669",  9025,  9350, 420, 132, 640, 240}, /* Resident Evil - Dead Aim (U) */
	{"SLUS-20619",  9025,  9175, 453, 154, 640, 256}, /* Starsky & Hutch (U) */
	{"SCES-50300",  9025, 10275, 390, 138, 640, 256}, /* Time Crisis II (E) */
	{"SLUS-20219",  9025,  9750, 390, 154, 640, 240}, /* Time Crisis 2 (U) */
	{"SCES-51844",  9025, 10275, 390, 138, 640, 256}, /* Time Crisis 3 (E) */
	{"SLUS-20645",  9025,  9750, 390, 154, 640, 240}, /* Time Crisis 3 (U) */
	{"SCES-52530",  9025,  9900, 390, 153, 640, 256}, /* Crisis Zone (E) */
	{"SLUS-20927",  9025,  9900, 390, 153, 640, 240}, /* Time Crisis - Crisis Zone (U) */
	{"SCES-50411",  8980,  9990, 421, 138, 640, 256}, /* Vampire Night (E) */
	{"SLPS-25077",  9000,  9750, 422, 118, 640, 240}, /* Vampire Night (J) */
	{"SLUS-20221",  8980, 10250, 422, 124, 640, 228}, /* Vampire Night (U) */
	{"SLES-51229", 11015, 10000, 433, 159, 512, 256}  /* Virtua Cop - Elite Edition (E, J) */
};
/* A game without a row: the picture as it is */
static const guncon2_game s_guncon2_plain = {"", 10000, 10000, 320, 120, 640, 240};

typedef struct
{
	USBDevice dev;
	USBDesc desc;
	USBDescDevice desc_dev;
	const guncon2_game* game;
	char serial[16];             /* the one game was looked up for */
	/* The frontend's gun this frame */
	s32 aim_x, aim_y;            /* -32768 to 32767 across the picture */
	u16 pressed;
	bool dark;                   /* aimed off the picture */
	bool shot;                   /* a calibration shot asked for */
	bool pulled;                 /* the trigger, since the last report */
	/* The guest's: these are saved */
	s16 offset_x, offset_y;
	u16 mode;
	u16 shots;                   /* pulls that are calibration shots yet */
	u16 shot_reports;            /* of a calibration shot, still to send */
	u16 shot_x, shot_y;
} guncon2_state;

static const USBDescStrings s_guncon2_strings = {
	"Namco GunCon2"
};

static const u8 s_guncon2_device_desc[] = {
	0x12, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08,
	0x9a, 0x0b, 0x6a, 0x01, 0x00, 0x01, 0x00, 0x00,
	0x00, 0x01
};

static const u8 s_guncon2_config_desc[] = {
	0x09, 0x02, 0x19, 0x00, 0x01, 0x01, 0x00, 0x80, 0x19, /* 50 mA */
	0x09, 0x04, 0x00, 0x00, 0x01, 0xff, 0x6a, 0x00, 0x00,
	0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x08              /* IN 1, 8 bytes, 8 ms */
};

static void guncon2_find_game(guncon2_state* s)
{
	const char* serial = vm_game_serial();
	size_t i;
	if (!strncmp(serial, s->serial, sizeof(s->serial) - 1))
		return;
	strncpy(s->serial, serial, sizeof(s->serial) - 1);
	s->game = &s_guncon2_plain;
	for (i = 0; i < sizeof(s_guncon2_games) / sizeof(s_guncon2_games[0]); i++)
		if (!strcmp(serial, s_guncon2_games[i].serial))
			s->game = &s_guncon2_games[i];
	if (s->game == &s_guncon2_plain)
		log_cb(RETRO_LOG_WARN, "GunCon 2: no calibration for %s; aim in the game's own calibration screen\n", serial);
}

/* aim across size units of the picture, from its middle, scaled about the
 * gun's center and rounded to the nearest. */
static s32 guncon2_axis(s32 aim, u32 size, u32 scale, s32 center)
{
	const s64 unit = (s64)65535 * 10000;
	s64 v = ((s64)(aim + 32768) * size - (s64)65535 * (size / 2)) * scale;
	v += v < 0 ? -(unit / 2) : unit / 2;
	return (s32)(v / unit) + center;
}

static u16 guncon2_place(s32 v, s32 offset, bool progressive)
{
	v -= progressive ? offset / 2 : offset;
	return (u16)(v < 1 ? 1 : v > 32767 ? 32767 : v); /* zero is no beam */
}

static void guncon2_report(guncon2_state* s, u8 report[6])
{
	const bool progressive = (s->mode & GUNCON2_PROGRESSIVE) != 0;
	u16 pressed = s->pressed, buttons, x = 0, y = 0;

	guncon2_find_game(s);
	if (!s->dark)
	{
		x = guncon2_place(guncon2_axis(s->aim_x, s->game->width, s->game->scale_x, s->game->center_x),
			s->offset_x, progressive);
		y = guncon2_place(guncon2_axis(s->aim_y, s->game->height, s->game->scale_y, s->game->center_y),
			s->offset_y, progressive);
	}
	if ((s->shot || (s->pulled && s->shots && !s->dark)) && !s->shot_reports)
	{
		if (s->shots)
			s->shots--;
		s->shot_reports = GUNCON2_SHOT_REPORTS;
		s->shot_x       = x;
		s->shot_y       = y;
	}
	if (s->shot_reports)
	{
		s->shot_reports--;
		pressed |= GUNCON2_TRIGGER;
		x = s->shot_reports < GUNCON2_SHOT_DARK ? 0 : s->shot_x;
		y = s->shot_reports < GUNCON2_SHOT_DARK ? 0 : s->shot_y;
	}

	s->pulled = false;
	buttons   = (u16)((~(u32)pressed & 0xffffu & ~GUNCON2_PROGRESSIVE) | (progressive ? GUNCON2_PROGRESSIVE : 0));
	report[0] = (u8)buttons;
	report[1] = (u8)(buttons >> 8);
	report[2] = (u8)x;
	report[3] = (u8)(x >> 8);
	report[4] = (u8)y;
	report[5] = (u8)(y >> 8);
}

static void guncon2_handle_control(USBDevice* dev, USBPacket* p, int request, int value, int index,
	int length, uint8_t* data)
{
	guncon2_state* s = USB_CONTAINER_OF(dev, guncon2_state, dev);
	if (usb_desc_handle_control(dev, p, request, value, index, length, data) >= 0)
		return;
	if (request == (ClassInterfaceOutRequest | 0x09) && length >= 6)
	{
		s->offset_x = (s16)(data[0] | (data[1] << 8));
		s->offset_y = (s16)(data[2] | (data[3] << 8));
		s->mode     = (u16)(data[4] | (data[5] << 8));
		s->shots    = s->offset_x || s->offset_y ? 0 : GUNCON2_SHOTS;
		return;
	}
	p->status = USB_RET_STALL;
}

static void guncon2_handle_data(USBDevice* dev, USBPacket* p)
{
	guncon2_state* s = USB_CONTAINER_OF(dev, guncon2_state, dev);
	u8 report[6];
	if (p->pid != USB_TOKEN_IN || !p->ep || p->ep->nr != 1)
	{
		p->status = USB_RET_STALL;
		return;
	}
	guncon2_report(s, report);
	usb_packet_copy(p, report, p->buffer_size < sizeof(report) ? p->buffer_size : sizeof(report));
}

static void guncon2_handle_reset(USBDevice* dev)
{
	guncon2_state* s = USB_CONTAINER_OF(dev, guncon2_state, dev);
	s->offset_x = s->offset_y = 0;
	s->mode     = s->shots = s->shot_reports = 0;
}

static void guncon2_unrealize(USBDevice* dev)
{
	guncon2_state* s = USB_CONTAINER_OF(dev, guncon2_state, dev);
	usb_desc_device_free(&s->desc_dev);
	free(s);
}

USBDevice* usb_guncon2_create(void)
{
	guncon2_state* s = (guncon2_state*)calloc(1, sizeof(*s));
	if (!s)
		return NULL;
	s->game      = &s_guncon2_plain;
	s->dark      = true;
	s->desc.full = &s->desc_dev;
	s->desc.str  = s_guncon2_strings;
	if (usb_desc_parse_dev(s_guncon2_device_desc, sizeof(s_guncon2_device_desc), &s->desc, &s->desc_dev) < 0
		|| usb_desc_parse_config(s_guncon2_config_desc, sizeof(s_guncon2_config_desc), &s->desc_dev) < 0)
	{
		guncon2_unrealize(&s->dev);
		return NULL;
	}
	s->dev.speed                = USB_SPEED_FULL;
	s->dev.klass.handle_attach  = usb_desc_attach;
	s->dev.klass.handle_reset   = guncon2_handle_reset;
	s->dev.klass.handle_control = guncon2_handle_control;
	s->dev.klass.handle_data    = guncon2_handle_data;
	s->dev.klass.unrealize      = guncon2_unrealize;
	s->dev.klass.usb_desc       = &s->desc;
	s->dev.klass.product_desc   = s->desc.str[0];
	usb_desc_init(&s->dev);
	usb_ep_init(&s->dev);
	return &s->dev;
}

void usb_guncon2_update(USBDevice* dev, retro_input_state_t input_cb, unsigned port)
{
	static const struct { u16 id, bit; } map[] = {
		{RETRO_DEVICE_ID_LIGHTGUN_TRIGGER,    GUNCON2_TRIGGER},
		{RETRO_DEVICE_ID_LIGHTGUN_AUX_A,      GUNCON2_A},
		{RETRO_DEVICE_ID_LIGHTGUN_AUX_B,      GUNCON2_B},
		{RETRO_DEVICE_ID_LIGHTGUN_AUX_C,      GUNCON2_C},
		{RETRO_DEVICE_ID_LIGHTGUN_START,      GUNCON2_START},
		{RETRO_DEVICE_ID_LIGHTGUN_SELECT,     GUNCON2_SELECT},
		{RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP,    GUNCON2_UP},
		{RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT, GUNCON2_RIGHT},
		{RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN,  GUNCON2_DOWN},
		{RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT,  GUNCON2_LEFT}
	};
	guncon2_state* s = USB_CONTAINER_OF(dev, guncon2_state, dev);
	const u16 was = s->pressed;
	unsigned i;
	if (!input_cb)
		return;
	s->pressed = 0;
	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (input_cb(port, RETRO_DEVICE_LIGHTGUN, 0, map[i].id))
			s->pressed |= map[i].bit;
	s->aim_x = input_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
	s->aim_y = input_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
	s->dark  = input_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) != 0;
	/* Reload is a shot at nothing. */
	if (input_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD))
	{
		s->pressed |= GUNCON2_TRIGGER;
		s->dark     = true;
	}
	if (s->pressed & ~was & GUNCON2_TRIGGER)
		s->pulled = true;
	/* Start and Select at once: a calibration shot whenever it is wanted,
	 * in their place. */
	s->shot = (s->pressed & (GUNCON2_START | GUNCON2_SELECT)) == (GUNCON2_START | GUNCON2_SELECT);
	if (s->shot)
		s->pressed &= (u16)~(GUNCON2_START | GUNCON2_SELECT);
}

void usb_guncon2_freeze(USBDevice* dev, UsbState* st)
{
	guncon2_state* s = USB_CONTAINER_OF(dev, guncon2_state, dev);
	USB_STATE_DO(st, s->offset_x);
	USB_STATE_DO(st, s->offset_y);
	USB_STATE_DO(st, s->mode);
	USB_STATE_DO(st, s->shots);
	USB_STATE_DO(st, s->shot_reports);
	USB_STATE_DO(st, s->shot_x);
	USB_STATE_DO(st, s->shot_y);
	if (st->reading && s->shot_reports > GUNCON2_SHOT_REPORTS)
		s->shot_reports = 0;
}
