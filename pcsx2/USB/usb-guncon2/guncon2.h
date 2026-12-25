/* SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team */
/* SPDX-License-Identifier: GPL-2.0+ */

/* Namco's GunCon 2, the PlayStation 2's USB light gun. C89. */
#pragma once

#include "USB/libretro-usb/qusb.h"
#include "USB/libretro-usb/usb-state.h"
#include "libretro.h"

#ifdef __cplusplus
extern "C" {
#endif

USBDevice* usb_guncon2_create(void);

/* One frame of the frontend's light gun. */
void usb_guncon2_update(USBDevice* dev, retro_input_state_t input_cb, unsigned port);

/* The device's own state, beyond what every USB device has. */
void usb_guncon2_freeze(USBDevice* dev, UsbState* st);

#ifdef __cplusplus
}
#endif
