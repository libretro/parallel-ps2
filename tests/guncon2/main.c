/* The GunCon 2 (USB/usb-guncon2): how a game finds it, its report for the
 * frontend's aim and buttons, the offsets and mode a game sets, the
 * calibration shot, and its savestate. */
#include <stdio.h>
#include <string.h>

#include "USB/usb-guncon2/guncon2.h"
#include "USB/libretro-usb/USBinternal.h"
#include "USB/usb-host.h"

static void RETRO_CALLCONV quiet_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level; (void)fmt;
}
retro_log_printf_t log_cb = quiet_log;

static const char* s_serial = "";
const char* vm_game_serial(void) { return s_serial; }

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int s_x, s_y;
static unsigned s_held; /* by id */
static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	(void)index;
	if (port != 1 || device != RETRO_DEVICE_LIGHTGUN)
		return 0;
	if (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X)
		return (int16_t)s_x;
	if (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y)
		return (int16_t)s_y;
	return (int16_t)((s_held >> id) & 1);
}

static unsigned r_buttons, r_x, r_y;
static void poll(USBDevice* dev)
{
	USBPacket p;
	u8 buf[8];
	memset(&p, 0, sizeof(p));
	usb_packet_setup(&p, USB_TOKEN_IN, usb_ep_get(dev, USB_TOKEN_IN, 1), 0, 1, false, false);
	usb_packet_addbuf(&p, buf, sizeof(buf));
	dev->klass.handle_data(dev, &p);
	usb_packet_cleanup(&p);
	CHECK(p.status == USB_RET_SUCCESS && p.actual_length == 6);
	r_buttons = buf[0] | (buf[1] << 8);
	r_x       = buf[2] | (buf[3] << 8);
	r_y       = buf[4] | (buf[5] << 8);
}

static void aim(USBDevice* dev, int x, int y, unsigned held)
{
	s_x    = x;
	s_y    = y;
	s_held = held;
	usb_guncon2_update(dev, input_state, 1);
	poll(dev);
}

static int control(USBDevice* dev, int request, int value, int index, int length, u8* data)
{
	USBPacket p;
	memset(&p, 0, sizeof(p));
	p.status = USB_RET_SUCCESS;
	dev->klass.handle_control(dev, &p, request, value, index, length, data);
	return p.status == USB_RET_SUCCESS ? (int)p.actual_length : -1;
}

static void set(USBDevice* dev, int x, int y, unsigned mode)
{
	u8 d[6];
	d[0] = (u8)x; d[1] = (u8)(x >> 8);
	d[2] = (u8)y; d[3] = (u8)(y >> 8);
	d[4] = (u8)mode; d[5] = (u8)(mode >> 8);
	CHECK(control(dev, ClassInterfaceOutRequest | 0x09, 0x200, 0, 6, d) >= 0);
}

#define ID(name) (1u << RETRO_DEVICE_ID_LIGHTGUN_##name)

int main(void)
{
	static const struct { unsigned id, bit; } map[] = {
		{RETRO_DEVICE_ID_LIGHTGUN_TRIGGER, 0x2000}, {RETRO_DEVICE_ID_LIGHTGUN_AUX_A, 0x0008},
		{RETRO_DEVICE_ID_LIGHTGUN_AUX_B, 0x0004}, {RETRO_DEVICE_ID_LIGHTGUN_AUX_C, 0x0002},
		{RETRO_DEVICE_ID_LIGHTGUN_START, 0x8000}, {RETRO_DEVICE_ID_LIGHTGUN_SELECT, 0x4000},
		{RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP, 0x0010}, {RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT, 0x0020},
		{RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN, 0x0040}, {RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT, 0x0080}
	};
	USBDevice* dev = usb_guncon2_create();
	u8 data[64], state[64];
	UsbState st;
	size_t used;
	unsigned i;

	CHECK(dev != NULL);
	if (!dev)
		return 1;

	/* Namco's vendor and product, which is all the games' driver looks at */
	memset(data, 0, sizeof(data));
	CHECK(control(dev, DeviceRequest | USB_REQ_GET_DESCRIPTOR, USB_DT_DEVICE << 8, 0, 18, data) == 18);
	CHECK(data[8] == 0x9a && data[9] == 0x0b && data[10] == 0x6a && data[11] == 0x01);
	CHECK(control(dev, DeviceOutRequest | USB_REQ_SET_CONFIGURATION, 1, 0, 0, data) >= 0);

	/* A game without a row: the picture as it is. Never 0, which is no beam. */
	poll(dev);
	CHECK(r_buttons == 0xfeff && !r_x && !r_y);
	aim(dev, 0, 0, 0);
	CHECK(r_buttons == 0xfeff && r_x == 320 && r_y == 120);
	aim(dev, -32768, -32768, 0);
	CHECK(r_x == 1 && r_y == 1);
	aim(dev, 32767, 32767, 0);
	CHECK(r_x == 640 && r_y == 240);

	/* Time Crisis 2's: 90.25% about 390, 97.5% about 154. The disc may be
	 * known only after the gun is plugged in. */
	s_serial = "SLUS-20219";
	aim(dev, 0, 0, 0);
	CHECK(r_x == 390 && r_y == 154);
	aim(dev, -32768, -32768, 0);
	CHECK(r_x == 101 && r_y == 37);
	aim(dev, 32767, 32767, 0);
	CHECK(r_x == 679 && r_y == 271);

	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
	{
		aim(dev, 0, 0, 1u << map[i].id);
		CHECK(r_buttons == (0xfeffu & ~map[i].bit) && r_x == 390);
	}

	/* Off the picture, and a reload, which is a shot there */
	aim(dev, 0, 0, ID(IS_OFFSCREEN) | ID(TRIGGER));
	CHECK(!r_x && !r_y && r_buttons == 0xdeff);
	aim(dev, 0, 0, ID(RELOAD));
	CHECK(!r_x && !r_y && r_buttons == 0xdeff);

	/* The game's offsets, half of them in progressive */
	set(dev, 10, -20, 0);
	aim(dev, 0, 0, 0);
	CHECK(r_x == 380 && r_y == 174 && r_buttons == 0xfeff);
	set(dev, 10, -20, 0x100);
	aim(dev, 0, 0, 0);
	CHECK(r_x == 385 && r_y == 164 && r_buttons == 0xffff);

	/* The calibration shot: the place aimed at, seven times, then five
	 * times none, wherever the gun goes meanwhile */
	aim(dev, 0, 0, ID(START) | ID(SELECT));
	CHECK(r_x == 385 && r_y == 164 && r_buttons == 0xdfff);
	aim(dev, 9000, 9000, 0);
	CHECK(r_x == 385 && r_y == 164 && r_buttons == 0xdfff);

	/* A state in the middle of it, into a gun just plugged in */
	memset(&st, 0, sizeof(st));
	st.data = state;
	st.size = sizeof(state);
	usb_guncon2_freeze(dev, &st);
	CHECK(!st.error);
	used = st.pos;
	dev->klass.unrealize(dev);
	dev = usb_guncon2_create();
	memset(&st, 0, sizeof(st));
	st.data    = state;
	st.size    = used;
	st.reading = true;
	usb_guncon2_freeze(dev, &st);
	CHECK(!st.error && st.pos == used);
	for (i = 0; i < 5; i++)
	{
		aim(dev, 9000, 9000, 0);
		CHECK(r_x == 385 && r_y == 164 && r_buttons == 0xdfff);
	}
	for (i = 0; i < 5; i++)
	{
		aim(dev, 9000, 9000, 0);
		CHECK(!r_x && !r_y && r_buttons == 0xdfff);
	}
	aim(dev, 0, 0, 0);
	CHECK(r_x == 385 && r_buttons == 0xffff);

	/* A game that calibrates sets zeros, and any pull is then the shot,
	 * until it sets what it found. */
	set(dev, 0, 0, 0x100);
	aim(dev, 0, 0, 0);
	aim(dev, 0, 0, ID(TRIGGER));
	CHECK(r_x == 390 && r_buttons == 0xdfff);
	for (i = 0; i < 6; i++)
		aim(dev, 0, 0, ID(TRIGGER));
	CHECK(r_x == 390 && r_y == 154);
	for (i = 0; i < 5; i++)
	{
		aim(dev, 0, 0, i < 3 ? ID(TRIGGER) : 0);
		CHECK(!r_x && !r_y && r_buttons == 0xdfff);
	}
	aim(dev, 0, 0, 0);
	CHECK(r_x == 390 && r_buttons == 0xffff);
	set(dev, -64, 0, 0x100);
	for (i = 0; i < 20; i++)
	{
		aim(dev, 0, 0, ID(TRIGGER));
		CHECK(r_x == 422 && r_buttons == 0xdfff);
	}
	/* One that never sets any plays on after a few. */
	aim(dev, 0, 0, 0);
	set(dev, 0, 0, 0x100);
	for (i = 0; i < 8 * 20; i++)
		aim(dev, 0, 0, i % 20 ? 0 : ID(TRIGGER));
	for (i = 0; i < 20; i++)
	{
		aim(dev, 0, 0, ID(TRIGGER));
		CHECK(r_x == 390 && r_y == 154);
	}

	/* Unplugged and in again, it knows nothing of the game's settings. */
	dev->klass.handle_reset(dev);
	aim(dev, 0, 0, 0);
	CHECK(r_x == 390 && r_buttons == 0xfeff);
	dev->klass.unrealize(dev);

	printf(fails ? "guncon2: %d failed\n" : "guncon2: all pass\n", fails);
	return fails != 0;
}
