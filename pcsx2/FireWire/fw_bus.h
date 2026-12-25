/* The i.LINK port on the frontend's link bus
 * (RETRO_ENVIRONMENT_GET_LINK_INTERFACE): the console's place in emulated
 * time among the consoles it is cabled to, and the messages between them.
 * fw_cable.c is the controller that talks over it.
 *
 * Time is the IOP's nominal clock, FW_BUS_HZ. While the port is attached
 * every retro_run covers the same span of it and ends by emulated time,
 * not on a vsync, as the interface asks.
 *
 * Every call into the frontend is made on the thread running retro_run.
 * The EE thread, which runs the IOP, hands its advances over and parks
 * until they are answered; what it sends waits in the outbox until then.
 * The two sides never run at once here: the EE is parked on a hand-over
 * or paused at the span's end whenever the other touches this state, and
 * the hand-over's atomics order it. No locks, no allocation after the
 * attach. C89. */
#ifndef LRPS2_FW_BUS_H
#define LRPS2_FW_BUS_H

#include "common/Pcsx2Types.h"

#include <stddef.h>
#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The port's clock: the IOP's. */
#define FW_BUS_HZ        36864000u
/* What a retro_run covers: a field at 60000/1001 Hz, as near as a whole
 * number of ticks comes, and one at 50 Hz. */
#define FW_BUS_SPAN_NTSC 615014u
#define FW_BUS_SPAN_PAL  737280u

/* ---- the thread running the core's entry points ------------------- */

/* retro_load_game: asks the frontend for a link and attaches the port;
 * zero when it has none, which is nothing plugged in. wake is called by
 * the EE after it posts a hand-over, stop by the EE at the span's end, to
 * pause itself. */
int  fw_bus_attach(retro_environment_t cb, void (*wake)(void), void (*stop)(void));
void fw_bus_detach(void);
int  fw_bus_attached(void);
/* Before the first retro_run. */
void fw_bus_set_span(u32 ticks);
/* The retro_runs a second the span makes. */
double fw_bus_fps(void);

/* retro_run: before the EE runs; when fw_bus_requested; once the EE has
 * stopped at the span's end. */
void fw_bus_frame_start(void);
int  fw_bus_requested(void);
void fw_bus_serve(void);
void fw_bus_frame_end(void);

/* ---- the EE thread ------------------------------------------------- */

/* The port's clock, counted on from psxRegs.cycle. */
u64  fw_bus_clock(void);
/* psxRegs.cycle starts again: the clock counts on from it. */
void fw_bus_clock_restart(void);
/* The next tick fw_bus_poll has work at. */
u64  fw_bus_deadline(void);
/* Asks for more time where the grant has run out. Zero at the span's end:
 * the EE has been stopped, and the caller arms its event again and
 * returns. */
int  fw_bus_poll(void);
/* The earliest tick a message can be stamped at now. */
u64  fw_bus_floor(void);
/* Queues a message of n words for every other console, stamped at tick or
 * the floor. */
void fw_bus_send(u64 tick, const u32* words, u32 n);

/* This console's place on the cable, -1 with nothing at the other end,
 * and the consoles on it, as the last advance left them. */
int  fw_bus_self(void);
u32  fw_bus_count(void);
/* Changes with every advance. */
u32  fw_bus_advances(void);

/* ---- savestate, the EE paused -------------------------------------- */

size_t fw_bus_state_size(void);
void   fw_bus_state_write(u8* dst);
/* Nonzero when the block could be one and was taken. */
int    fw_bus_state_read(const u8* src);

#ifdef __cplusplus
}
#endif

#endif
