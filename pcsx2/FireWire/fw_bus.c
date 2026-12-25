/* See fw_bus.h. */
#include <string.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_endianness.h>
#include <rthreads/retro_eventcount.h>

#include "fw_bus.h"
#include "fw_cable.h"
#include "R3000A.h"

extern retro_log_printf_t log_cb;

/* Words of messages the EE may queue between two hand-overs. One more
 * makes a hand-over of its own, so nothing is dropped. */
#define FW_BUS_OUT_WORDS 16384u
#define FW_BUS_REC_WORDS 3u /* stamp, low and high; words that follow */

static const struct retro_link_port_info fw_bus_port = {
	0, RETRO_LINK_PROTOCOL_PS2_ILINK_1394, "i.LINK", FW_BUS_HZ, 0, 0, 0
};
static const struct retro_link_port_info* const fw_bus_ports[] = {
	&fw_bus_port, NULL
};

/* Where the port stands: all of it is in the savestate. */
typedef struct fw_bus_pos
{
	u64 now;         /* the clock at the last look at it                */
	u64 frame_start; /* this retro_run's span                           */
	u64 frame_end;
	u64 safe;        /* the promise published                           */
	u64 last_stamp;
	u64 grant;       /* RETRO_LINK_UNBOUNDED, or how far the IOP may run */
	s32 self;
	u32 count;
	u32 advances;
	u32 span;
} fw_bus_pos;

static struct
{
	struct retro_link_interface iface;
	retro_link_port_t* handle;
	void (*wake)(void);
	void (*stop)(void);
	fw_bus_pos pos;
	u32 raw;         /* psxRegs.cycle at that look */
	u32 out_used;
	u32 out[FW_BUS_OUT_WORDS];

	/* The hand-over. The EE writes ask_tick and counts posted up; the
	 * other side makes the advance and brings answered to it. */
	u64 ask_tick;
	retro_atomic_int_t posted;
	retro_atomic_int_t answered;
	retro_eventcount_t answer_ec;
	int answer_ec_ok;
} fw_bus;

/* ---- the thread running the core's entry points ------------------- */

int fw_bus_attach(retro_environment_t cb, void (*wake)(void), void (*stop)(void))
{
	if (fw_bus.handle)
		return 1;
	memset(&fw_bus.iface, 0, sizeof(fw_bus.iface));
	fw_bus.iface.interface_version = RETRO_LINK_INTERFACE_VERSION;
	fw_bus.iface.ports             = fw_bus_ports;
	if (!cb(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &fw_bus.iface))
		return 0;
	if (!fw_bus.answer_ec_ok)
		fw_bus.answer_ec_ok = retro_eventcount_init(&fw_bus.answer_ec);
	if (!fw_bus.answer_ec_ok)
		return 0;
	fw_bus.handle = fw_bus.iface.attach(fw_bus_port.port, fw_bus_port.protocol_id,
			fw_bus_port.clock_rate);
	if (!fw_bus.handle)
	{
		log_cb(RETRO_LOG_WARN, "i.LINK: the frontend refused the port\n");
		return 0;
	}
	memset(&fw_bus.pos, 0, sizeof(fw_bus.pos));
	fw_bus.pos.grant = RETRO_LINK_UNBOUNDED;
	fw_bus.pos.self  = -1;
	fw_bus.raw       = 0;
	fw_bus.out_used  = 0;
	fw_bus.wake      = wake;
	fw_bus.stop      = stop;
	retro_atomic_store_release_int(&fw_bus.posted, 0);
	retro_atomic_store_release_int(&fw_bus.answered, 0);
	fw_bus_set_span(FW_BUS_SPAN_NTSC);
	log_cb(RETRO_LOG_INFO, "i.LINK: on the frontend's link\n");
	return 1;
}

void fw_bus_detach(void)
{
	if (!fw_bus.handle)
		return;
	fw_bus.iface.detach(fw_bus.handle);
	fw_bus.handle    = NULL;
	fw_bus.out_used  = 0;
	fw_bus.pos.self  = -1;
	fw_bus.pos.count = 0;
	fw_bus.pos.grant = RETRO_LINK_UNBOUNDED;
}

int fw_bus_attached(void)
{
	return fw_bus.handle != NULL;
}

void fw_bus_set_span(u32 ticks)
{
	fw_bus.pos.span      = ticks;
	fw_bus.pos.frame_end = fw_bus.pos.frame_start + ticks;
}

double fw_bus_fps(void)
{
	return (double)FW_BUS_HZ / (double)fw_bus.pos.span;
}

static void fw_bus_refresh_peers(void)
{
	unsigned count = 0;
	const int self = fw_bus.iface.peers(fw_bus.handle, &count);
	fw_bus.pos.self  = self < 0 ? -1 : self;
	fw_bus.pos.count = self < 0 ? 0 : count;
}

/* The outbox to the frontend, each message from where it lies. */
static void fw_bus_flush(void)
{
	u32 at = 0;
	while (at < fw_bus.out_used)
	{
		const u32* rec = &fw_bus.out[at];
		const u32  n   = rec[2];
		fw_bus.iface.send_msg(fw_bus.handle, ((u64)rec[1] << 32) | rec[0],
			RETRO_LINK_BROADCAST, rec + FW_BUS_REC_WORDS, n * 4u);
		at += FW_BUS_REC_WORDS + n;
	}
	fw_bus.out_used = 0;
}

/* One advance: the port stands at local and asks to run to request.
 * Everything it makes receivable goes straight from the frontend's memory
 * into the controller's queue, to be taken at its landing tick. */
static void fw_bus_advance(u64 local, u64 request)
{
	uint32_t wake = 0;
	u64 promise = local + fw_cable_lookahead();
	const void* msg;
	uint64_t tick;
	unsigned from;
	size_t len;

	/* What still waits to go out is not promised away. */
	if (fw_bus.out_used)
	{
		const u64 first = ((u64)fw_bus.out[1] << 32) | fw_bus.out[0];
		if (promise > first)
			promise = first;
	}
	if (fw_bus.pos.safe < promise)
		fw_bus.pos.safe = promise;
	if (request > fw_bus.pos.safe)
		request = fw_bus.pos.safe;
	if (request > fw_bus.pos.frame_end)
		request = fw_bus.pos.frame_end;
	fw_bus.pos.grant = fw_bus.iface.advance(fw_bus.handle, local, fw_bus.pos.safe,
			request, &wake);
	fw_bus.pos.advances++;
	if (wake & RETRO_LINK_WAKE_TOPOLOGY)
		fw_bus_refresh_peers();

	for (;;)
	{
		tick = 0;
		from = 0;
		len  = 0;
		msg  = fw_bus.iface.peek(fw_bus.handle, &tick, &from, &len);
		if (!msg)
			break;
		fw_cable_receive(tick, from, (const u8*)msg, len);
		fw_bus.iface.recv_msg(fw_bus.handle, NULL, NULL, NULL, &len);
	}
}

/* Half the promise at a time, so that consoles a little apart on the
 * cable run together rather than in turns. */
static u64 fw_bus_grain(void)
{
	return fw_cable_lookahead() / 2;
}

void fw_bus_frame_start(void)
{
	if (!fw_bus.handle)
		return;
	/* Nothing goes out before the port has said where it stands: what a
	 * reset queued since the last frame waits for the first hand-over. */
	fw_bus.pos.frame_end = fw_bus.pos.frame_start + fw_bus.pos.span;
	fw_bus_advance(fw_bus.pos.frame_start, fw_bus.pos.frame_start + fw_bus_grain());
	/* A loaded state's membership comes back with no report. */
	fw_bus_refresh_peers();
}

int fw_bus_requested(void)
{
	return retro_atomic_load_acquire_int(&fw_bus.posted)
		!= retro_atomic_load_acquire_int(&fw_bus.answered);
}

void fw_bus_serve(void)
{
	const int posted = retro_atomic_load_acquire_int(&fw_bus.posted);
	if (!fw_bus.handle || posted == retro_atomic_load_acquire_int(&fw_bus.answered))
		return;
	fw_bus_flush();
	fw_bus_advance(fw_bus.ask_tick, fw_bus.ask_tick + fw_bus_grain());
	retro_atomic_store_release_int(&fw_bus.answered, posted);
	retro_eventcount_notify(&fw_bus.answer_ec);
}

void fw_bus_frame_end(void)
{
	if (!fw_bus.handle)
		return;
	/* The span's end, even where the IOP finished a block past it. */
	fw_bus_flush();
	fw_bus_advance(fw_bus.pos.frame_end, fw_bus.pos.frame_end);
	fw_bus.pos.frame_start = fw_bus.pos.frame_end;
}

/* ---- the EE thread ------------------------------------------------- */

u64 fw_bus_clock(void)
{
	const u32 raw   = psxRegs.cycle;
	const s32 delta = (s32)(raw - fw_bus.raw);
	if (delta > 0)
	{
		fw_bus.pos.now += (u32)delta;
		fw_bus.raw      = raw;
	}
	return fw_bus.pos.now;
}

void fw_bus_clock_restart(void)
{
	fw_bus.raw = psxRegs.cycle;
}

u64 fw_bus_deadline(void)
{
	return fw_bus.pos.grant < fw_bus.pos.frame_end ? fw_bus.pos.grant : fw_bus.pos.frame_end;
}

/* The other side makes the advance while this thread is parked. It is in
 * retro_run and stays there until the EE stops at the span's end, so the
 * answer always comes. */
static void fw_bus_hand_over(u64 local)
{
	const int ask = retro_atomic_load_acquire_int(&fw_bus.posted) + 1;
	fw_bus.ask_tick = local;
	retro_atomic_store_release_int(&fw_bus.posted, ask);
	fw_bus.wake();
	while (retro_atomic_load_acquire_int(&fw_bus.answered) != ask)
	{
		const int key = retro_eventcount_prepare_wait(&fw_bus.answer_ec);
		if (retro_atomic_load_acquire_int(&fw_bus.answered) == ask)
		{
			retro_eventcount_cancel_wait(&fw_bus.answer_ec);
			break;
		}
		retro_eventcount_commit_wait(&fw_bus.answer_ec, key);
	}
}

int fw_bus_poll(void)
{
	const u64 now = fw_bus_clock();
	while (now >= fw_bus_deadline())
	{
		if (fw_bus.pos.grant >= fw_bus.pos.frame_end)
		{
			fw_bus.stop();
			return 0;
		}
		/* The IOP stops at the end of a block, a little past the grant:
		 * to the bus it stands at the grant. */
		fw_bus_hand_over(fw_bus.pos.grant);
	}
	return 1;
}

u64 fw_bus_floor(void)
{
	u64 t = fw_bus_clock();
	if (t < fw_bus.pos.safe)
		t = fw_bus.pos.safe;
	if (t < fw_bus.pos.last_stamp)
		t = fw_bus.pos.last_stamp;
	return t;
}

void fw_bus_send(u64 tick, const u32* words, u32 n)
{
	u32* rec;
	u64 floor;
	u32 i;

	if (!fw_bus.handle || fw_bus.pos.self < 0 || n > RETRO_LINK_MAX_PAYLOAD / 4)
		return;
	if (fw_bus.out_used + FW_BUS_REC_WORDS + n > FW_BUS_OUT_WORDS)
	{
		const u64 now = fw_bus_clock();
		const u64 end = fw_bus_deadline();
		fw_bus_hand_over(now < end ? now : end);
	}
	floor = fw_bus_floor();
	if (tick < floor)
		tick = floor;
	fw_bus.pos.last_stamp = tick;
	rec    = &fw_bus.out[fw_bus.out_used];
	rec[0] = (u32)tick;
	rec[1] = (u32)(tick >> 32);
	rec[2] = n;
	for (i = 0; i < n; i++)
		rec[FW_BUS_REC_WORDS + i] = retro_cpu_to_le32(words[i]);
	fw_bus.out_used += FW_BUS_REC_WORDS + n;
}

int fw_bus_self(void)
{
	return fw_bus.pos.count >= 2 ? fw_bus.pos.self : -1;
}

u32 fw_bus_count(void)
{
	return fw_bus.pos.count;
}

u32 fw_bus_advances(void)
{
	return fw_bus.pos.advances;
}

/* ---- savestate ----------------------------------------------------- */

/* The outbox is in it too: a reset between two frames leaves messages
 * there. */
size_t fw_bus_state_size(void)
{
	return sizeof(fw_bus_pos) + 4 + sizeof(fw_bus.out);
}

void fw_bus_state_write(u8* dst)
{
	fw_bus_clock();
	memcpy(dst, &fw_bus.pos, sizeof(fw_bus_pos));
	memcpy(dst + sizeof(fw_bus_pos), &fw_bus.out_used, 4);
	memcpy(dst + sizeof(fw_bus_pos) + 4, fw_bus.out, fw_bus.out_used * 4);
}

int fw_bus_state_read(const u8* src)
{
	fw_bus_pos pos;
	const u8* out = src + sizeof(fw_bus_pos) + 4;
	u32 used, at = 0;

	memcpy(&pos, src, sizeof(pos));
	memcpy(&used, src + sizeof(pos), 4);
	if (used > FW_BUS_OUT_WORDS || pos.frame_end - pos.frame_start > pos.span
		|| (pos.span != FW_BUS_SPAN_NTSC && pos.span != FW_BUS_SPAN_PAL))
		return 0;
	while (at < used)
	{
		u32 n;
		if (used - at < FW_BUS_REC_WORDS)
			return 0;
		memcpy(&n, out + (at + 2) * 4, 4);
		if (n > RETRO_LINK_MAX_PAYLOAD / 4 || n > used - at - FW_BUS_REC_WORDS)
			return 0;
		at += FW_BUS_REC_WORDS + n;
	}
	/* The span is the content's, set as it was loaded. */
	pos.span        = fw_bus.pos.span;
	fw_bus.pos      = pos;
	fw_bus.out_used = used;
	memcpy(fw_bus.out, out, used * 4);
	fw_bus_clock_restart();
	return 1;
}
