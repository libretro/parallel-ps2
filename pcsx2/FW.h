/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2020  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The i.LINK (FireWire) link layer at 0x1f808400. With no device on the
 * bus it is the register file it always was; with one (FWsetDevice) it
 * runs the link: PHY registers and bus reset with self-ID, async
 * transmit through the user buffer, the PHT channels, and receive into
 * the user and DBUF buffers. With other consoles on its cable, through
 * the frontend's link, it is FireWire/fw_cable.h's controller. */
#pragma once

#include "../common/Pcsx2Types.h"
#include "FireWire/fw_device.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void FWopen(void);
void FWclose(void);
/* The machine's reset: with a device, a bus reset follows. */
void FWreset(void);

void PHYWrite(void);
void PHYRead(void);

u32 FWread32(u32 addr);
void FWwrite32(u32 addr, u32 value);

/* Nonzero with the port on the frontend's link, whether or not anything is
 * at the other end. Only then do byte and halfword accesses reach the
 * controller, through these: mask is the access's width, 0xff or 0xffff. */
int  FWcabled(void);
u32  FWreadNarrow(u32 addr);
void FWwriteNarrow(u32 addr, u32 value, u32 mask);

/* The IOP has started a DMA channel of the controller's (IopHwWrite.c). */
void FWdmaStart(void);

/* The IOP event the device or the cable scheduled (IopEvt_FW). */
void FWinterrupt(void);
/* The IOP was reset, and its pending events with it. */
void FWiopReset(void);

/* Consoles in one frontend read the same i.LINK ID from their NVRAM, and
 * a game tells the others by theirs: on the cable each ID is changed by
 * the console's number, or by its place on the cable for number 0. */
void FWsetIdNumber(u32 number);
/* Whose console it is, for a number where no cable gives one: the user's
 * name and the directory of their saves, either NULL. */
void FWsetIdOwner(const char* user, const char* dir);
void FWlinkId(u8 id[8]);

/* One SPU2 output sample, for the device to mix into. */
void FWmixSubboardAudio(s32* left, s32* right);

/* The savestate block: fixed for the session, the device's state in it
 * when there is one. */
size_t FWStateSize(void);
void FWStateWrite(void* dst);
size_t FWStateStrip(const void* state, size_t size);
void FWStateRead(const void* state, size_t size);

#ifdef __cplusplus
}
#endif
