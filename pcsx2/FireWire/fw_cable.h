/* The i.LINK controller with other PlayStation 2s on its cable. FW.c uses
 * it in place of its stub while the port is on the frontend's link
 * (fw_bus.h); without one nothing here runs. C89. */
#ifndef LRPS2_FW_CABLE_H
#define LRPS2_FW_CABLE_H

#include "common/Pcsx2Types.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The machine opens with the port on the frontend's link. */
void fw_cable_open(void);
/* The machine is powered on or reset; the cable stays in. */
void fw_cable_power_on(void);
/* The IOP was reset, and its pending events with it. */
void fw_cable_iop_reset(void);

u32  fw_cable_read32(u32 offset);
void fw_cable_write32(u32 offset, u32 value);
/* The register word at offset with nothing read out of a FIFO. */
u32  fw_cable_peek32(u32 offset);

/* The IOP has written a control register of DMA channel 13. */
void fw_cable_dma(void);

/* The IOP event that meets the bus and does what has come due. */
void fw_cable_interrupt(void);

/* The number to tell this console's i.LINK ID from the others' by; number
 * is the one the user gave, zero for its place on the cable or, with none
 * there, one made from owner. Zero for the ID as it is. */
u32  fw_cable_id_salt(u32 number, u32 owner);

/* ---- for fw_bus.c, the EE parked ----------------------------------- */

/* How long the controller promises to send nothing, in ticks. */
u64  fw_cable_lookahead(void);
/* A message, len bytes at msg, that lands at tick. Copied. */
void fw_cable_receive(u64 tick, u32 from, const u8* msg, size_t len);

/* ---- savestate, the EE paused -------------------------------------- */

size_t fw_cable_state_size(void);
void   fw_cable_state_write(u8* dst);
/* Nonzero when src could be one; it is looked over before any of it is
 * taken. */
int    fw_cable_state_check(const u8* src);
void   fw_cable_state_read(const u8* src);

#ifdef __cplusplus
}
#endif

#endif
