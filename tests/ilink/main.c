/* ilink: the i.LINK controller with other consoles on the cable
 * (pcsx2/FireWire/fw_cable.c) and its port on the frontend's link
 * (fw_bus.c), driven through FW.c's registers as the IOP does, against a
 * frontend written here that plays the other consoles.
 *
 * Checked: the stub is as it was with no link or with nothing attached;
 * the self-IDs and node numbers after a bus reset; the bytes of each
 * message (they are a protocol shared with other cores: PROTOCOLS.md in
 * RetroArch); the acks; blocks written by PHT0, answered, unanswered and
 * refused; a burst of packets larger than the receive FIFO, all of which
 * come out in order; the console's i.LINK ID; the state, taken back whole,
 * and refused when it is damaged. On every call the frontend checks the
 * interface's rules: ticks and promises never go back, nothing is asked
 * for past the promise or the frame's end, no stamp is below the promise.
 *
 * The EE's hand-overs are answered in its own wake callback: one thread. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>

#include "FW.h"
#include "FireWire/fw_bus.h"
#include "FireWire/fw_cable.h"
#include "IopHw.h"
#include "IopDma.h"
#include "IopMem.h"
#include "R3000A.h"

/* ---- what the units take from the core ----------------------------- */

PCSX2_ALIGN(16) psxRegisters psxRegs;
static R3000Acpu s_cpu;
static unsigned s_cleared;
static void cpu_clear(u32 addr, u32 size) { (void)addr; s_cleared += size; }
R3000Acpu* psxCpu = &s_cpu;
static IopVM_MemoryAllocMess s_iop;
IopVM_MemoryAllocMess* iopMem = &s_iop;
u8 iopHw[PS2MEM_IOP_HARDWARE];
u32 ps2_exposed_iop_ram = 0x200000;
static unsigned s_irqs;
static unsigned s_warnings;

static void test_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)fmt;
	if (level >= RETRO_LOG_WARN)
		s_warnings++;
}
retro_log_printf_t log_cb = test_log;

void iopIntcIrq(uint irqType)
{
	if (irqType == 24)
		s_irqs++;
}

void PSX_INT(IopEventId n, s32 ecycle)
{
	psxRegs.interrupt |= 1u << n;
	psxRegs.sCycle[n]  = psxRegs.cycle;
	psxRegs.eCycle[n]  = ecycle;
}

static int s_failed;
static void check(int ok, const char* what)
{
	if (!ok)
	{
		printf("  FAIL: %s\n", what);
		s_failed++;
	}
}

/* ---- the frontend -------------------------------------------------- */

#define MAX_MSG 512
typedef struct fmsg
{
	u64 tick;
	u32 from;
	size_t len;
	u8 data[2200];
} fmsg;

static struct
{
	int provide;
	int attached;
	int self;
	unsigned count;
	int topology;
	int in_frame;
	u64 local, safe, frame_end;
	fmsg in[MAX_MSG];   /* to the console, in landing order */
	unsigned in_head, in_tail;
	fmsg out[MAX_MSG];  /* from it */
	unsigned outs;
	u64 grant;
} fe;

static retro_link_port_t* RETRO_CALLCONV fe_attach(unsigned port, const char* id, uint64_t rate)
{
	check(port == 0 && !strcmp(id, "ps2-ilink-1394") && rate == FW_BUS_HZ, "attach: the port and its protocol");
	fe.attached = 1;
	return (retro_link_port_t*)&fe;
}
static void RETRO_CALLCONV fe_detach(retro_link_port_t* h)
{
	(void)h;
	fe.attached = 0;
}
static int RETRO_CALLCONV fe_peers(retro_link_port_t* h, unsigned* count)
{
	(void)h;
	*count = fe.count;
	return fe.self;
}
static bool RETRO_CALLCONV fe_send(retro_link_port_t* h, uint64_t tick, unsigned to, const void* buf, size_t len)
{
	fmsg* m = &fe.out[fe.outs++ % MAX_MSG];
	(void)h;
	check(fe.in_frame, "send: only inside a retro_run, after its first advance");
	check(tick >= fe.safe, "send: no stamp below the promise");
	check(to == RETRO_LINK_BROADCAST && len && !(len & 3) && len <= sizeof(m->data), "send: a whole number of words to everyone");
	m->tick = tick;
	m->len  = len;
	memcpy(m->data, buf, len);
	return true;
}
static uint64_t RETRO_CALLCONV fe_advance(retro_link_port_t* h, uint64_t local, uint64_t safe, uint64_t request,
	uint32_t* wake)
{
	(void)h;
	check(local >= fe.local, "advance: the port's tick never goes back");
	check(safe >= fe.safe && safe >= local, "advance: nor does its promise");
	check(request <= safe && request <= fe.frame_end, "advance: nothing past the promise or the frame's end");
	fe.in_frame = 1;
	fe.local    = local;
	fe.safe     = safe;
	*wake       = fe.topology ? RETRO_LINK_WAKE_TOPOLOGY : 0;
	fe.topology = 0;
	fe.grant    = request;
	return fe.count >= 2 ? request : RETRO_LINK_UNBOUNDED;
}
static void RETRO_CALLCONV fe_advance_multi(struct retro_link_wait* const* w, unsigned n)
{
	(void)w;
	(void)n;
}
static const void* RETRO_CALLCONV fe_peek(retro_link_port_t* h, uint64_t* tick, unsigned* from, size_t* len)
{
	const fmsg* m = &fe.in[fe.in_head % MAX_MSG];
	(void)h;
	if (fe.in_head == fe.in_tail || m->tick >= fe.grant)
		return NULL;
	*tick = m->tick;
	*from = m->from;
	*len  = m->len;
	return m->data;
}
static bool RETRO_CALLCONV fe_recv(retro_link_port_t* h, uint64_t* tick, unsigned* from, void* buf, size_t* len)
{
	(void)h;
	check(!tick && !from && !buf && len, "recv: takes what it peeked at");
	fe.in_head++;
	return true;
}

static bool RETRO_CALLCONV fe_env(unsigned cmd, void* data)
{
	struct retro_link_interface* l = (struct retro_link_interface*)data;
	if (cmd != RETRO_ENVIRONMENT_GET_LINK_INTERFACE || !fe.provide)
		return false;
	check(l->interface_version == 1 && l->ports && l->ports[0] && !l->ports[1], "the port list");
	l->attach        = fe_attach;
	l->detach        = fe_detach;
	l->peers         = fe_peers;
	l->send_msg      = fe_send;
	l->recv_msg      = fe_recv;
	l->advance       = fe_advance;
	l->advance_multi = fe_advance_multi;
	l->peek          = fe_peek;
	return true;
}

/* ---- the console --------------------------------------------------- */

#define FW(off) (0x1f808400u + (off))
static int s_stopped;

static void ee_wake(void) { fw_bus_serve(); }
static void ee_stop(void) { s_stopped = 1; }

static void run_events(void)
{
	while ((psxRegs.interrupt & (1u << IopEvt_FW))
		&& (s32)(psxRegs.cycle - psxRegs.sCycle[IopEvt_FW] - psxRegs.eCycle[IopEvt_FW]) >= 0 && !s_stopped)
	{
		psxRegs.interrupt &= ~(1u << IopEvt_FW);
		FWinterrupt();
	}
}

/* The IOP runs n cycles, a block of 40 at a time, across frames. */
static void run(u32 n)
{
	u32 at;
	for (at = 0; at < n; at += 40)
	{
		psxRegs.cycle += 40;
		run_events();
		if (s_stopped)
		{
			fw_bus_frame_end();
			fe.in_frame   = 0;
			fe.frame_end += FW_BUS_SPAN_NTSC;
			s_stopped     = 0;
			fw_bus_frame_start();
		}
	}
}

static void open_console(int self, unsigned count)
{
	memset(&fe, 0, sizeof(fe));
	memset(&psxRegs, 0, sizeof(psxRegs));
	s_stopped    = 0;
	fe.provide   = 1;
	fe.self      = self;
	fe.count     = count;
	fe.topology  = 1;
	fe.frame_end = FW_BUS_SPAN_NTSC;
	check(fw_bus_attach(fe_env, ee_wake, ee_stop), "the port attaches");
	FWopen();
	FWreset();
	FWiopReset();
	fw_bus_frame_start();
}

static void close_console(void)
{
	FWclose();
	fw_bus_detach();
	check(!fe.attached, "the port detaches");
}

static void words_in(u64 tick, u32 from, const u32* w, u32 n)
{
	fmsg* m = &fe.in[fe.in_tail++ % MAX_MSG];
	u32 i;
	m->tick = tick;
	m->from = from;
	m->len  = n * 4;
	for (i = 0; i < n; i++)
	{
		m->data[i * 4]     = (u8)w[i];
		m->data[i * 4 + 1] = (u8)(w[i] >> 8);
		m->data[i * 4 + 2] = (u8)(w[i] >> 16);
		m->data[i * 4 + 3] = (u8)(w[i] >> 24);
	}
}

static void peer_state(u32 from, u32 flags)
{
	u32 w[3];
	w[0] = 1;
	w[1] = flags;
	w[2] = 0;
	words_in(fe.grant + 1000, from, w, 3);
	run(FW_BUS_HZ / 250);
}

/* The last message sent of a kind, as words. */
static const fmsg* last_out(u32 kind, u32* w)
{
	unsigned i;
	for (i = fe.outs; i > 0; i--)
	{
		const fmsg* m = &fe.out[(i - 1) % MAX_MSG];
		if (m->data[0] == kind)
		{
			u32 k;
			for (k = 0; k < m->len / 4; k++)
				w[k] = m->data[k * 4] | (m->data[k * 4 + 1] << 8) | (m->data[k * 4 + 2] << 16)
					| ((u32)m->data[k * 4 + 3] << 24);
			return m;
		}
	}
	return NULL;
}

/* The link up as a driver brings it, PHT1 receiving or not. */
static void driver_up(int pht1)
{
	FWwrite32(FW(0x08), 0x0c200000u);
	FWwrite32(FW(0x24), 0xffffffffu);
	FWwrite32(FW(0x2c), 0xffffffffu);
	FWwrite32(FW(0x100), pht1 ? 0x00401000u : 0);
	FWwrite32(FW(0x14), 0x40000000u | (4u << 24) | (0x80u << 16));
	run(FW_BUS_HZ / 100);
}

static void ubuf_send(const u32* q, u32 n)
{
	u32 i;
	for (i = 0; i + 1 < n; i++)
		FWwrite32(FW(0x40), q[i]);
	FWwrite32(FW(0x44), q[n - 1]);
}

/* ---- the checks ---------------------------------------------------- */

static void test_stub(void)
{
	printf("nothing on the link\n");
	memset(&fe, 0, sizeof(fe));
	check(!fw_bus_attach(fe_env, ee_wake, ee_stop), "no interface, no port");
	FWopen();
	FWreset();
	check(!FWcabled() && FWStateSize() == 0, "no controller, no state");
	check(FWread32(FW(0)) == 0xffc00001u && FWread32(FW(0x7c)) == 0x10000001u, "the stub's registers");
	FWwrite32(FW(0x14), 0x80000000u | (2u << 24));
	check(!(FWread32(FW(0x14)) & 0x80000000u), "the stub's PHY");
	FWclose();
}

static void test_alone(void)
{
	printf("a port with nothing at the other end\n");
	open_console(-1, 0);
	check(FWcabled(), "the controller is on");
	driver_up(1);
	run(FW_BUS_HZ / 10);
	check(FWread32(FW(0x00)) == 0xffc00001u, "node 0");
	check((FWread32(FW(0x08)) & 0x80000u) != 0, "and root");
	check(FWread32(FW(0xc8)) == 0xe1 && FWread32(FW(0xc8)) == 0x807f8850u && FWread32(FW(0xc8)) == 1,
		"one self-ID, no port connected");
	check(fe.outs == 0, "nothing is sent");
	close_console();
}

static void test_bus_and_packets(void)
{
	u32 w[600], q[8], irqs;
	const fmsg* m;

	printf("two consoles: resets, packets, acks\n");
	open_console(1, 2);
	run(FW_BUS_HZ / 100);
	m = last_out(1, w);
	check(m && m->len == 12 && w[1] == 0 && w[2] == 1, "says its link is off and asks for the other's");
	peer_state(0, 3);
	m = last_out(1, w);
	check(m && w[2] == 0, "has heard the other");
	irqs = s_irqs;
	while (FWread32(FW(0xc0)) >> 16)
		FWread32(FW(0xc8));
	driver_up(1);
	m = last_out(1, w);
	check(m && w[1] == 3, "says its link is on and PHT1 receives");
	m = last_out(2, w);
	check(m && m->len == 4, "a bus reset is one word");
	check(s_irqs > irqs && (FWread32(FW(0x20)) & 0x60000001u) == 0x60000001u, "PhyRst, PhyRRx, DRFR");
	check(FWread32(FW(0x00)) == 0xffc10001u, "node 1, valid");
	check((FWread32(FW(0x14)) & 0xfff) == 0x007, "the PHY reports its ID and root");
	check(FWread32(FW(0xc8)) == 0xe1 && FWread32(FW(0xc8)) == 0x807f8890u && FWread32(FW(0xc8)) == 0x817f88d0u
			&& FWread32(FW(0xc8)) == 1 && !(FWread32(FW(0xc0)) >> 16),
		"both self-IDs");

	FWwrite32(FW(0x20), 0xffffffffu);
	FWwrite32(FW(0x28), 0xffffffffu);
	q[0] = (2u << 16) | (5u << 10) | (4u << 4);
	q[1] = 0xffc0ffffu;
	q[2] = 0xf0000400u;
	ubuf_send(q, 3);
	check(!(FWread32(FW(0x28)) & 2), "a packet takes time to go out");
	run(FW_BUS_HZ / 1000);
	check((FWread32(FW(0x28)) & 2) && (FWread32(FW(0x20)) & 0x4000) && FWread32(FW(0x3c)) >> 28 == 2,
		"a request is sent and acked pending");
	m = last_out(3, w);
	check(m && m->len == 24 && w[1] == 2 && w[2] == 3 && w[3] == 0xffc01440u + (0x20000u & 0)
			&& w[4] == 0xffc1ffffu && w[5] == 0xf0000400u,
		"in wire form, the destination first and the source second");

	FWwrite32(FW(0x20), 0xffffffffu);
	q[1] = 0xffc5ffffu;
	irqs = fe.outs;
	ubuf_send(q, 3);
	run(FW_BUS_HZ / 1000);
	check((FWread32(FW(0x20)) & 0x6000) == 0x2000 && fe.outs == irqs, "nobody at node 5: missed, nothing sent");

	/* Its answer. */
	w[0] = 3; w[1] = 2; w[2] = 4;
	w[3] = 0xffc11560u; w[4] = 0xffc00000u; w[5] = 0; w[6] = 0x31333934u;
	words_in(fe.grant + 100, 0, w, 7);
	run(FW_BUS_HZ / 1000);
	check((FWread32(FW(0x20)) & 0x400000) && FWread32(FW(0x54)) == 5, "URx, four quadlets and the speed");
	check(FWread32(FW(0x50)) == 0xffc11560u && FWread32(FW(0x50)) == 0xffc00000u && FWread32(FW(0x50)) == 0
			&& FWread32(FW(0x50)) == 0x31333934u && FWread32(FW(0x50)) == 0x20000u,
		"as they came");
	w[3] = 0xffc21560u;
	words_in(fe.grant + 100, 0, w, 7);
	run(FW_BUS_HZ / 1000);
	check(FWread32(FW(0x54)) == 0, "a packet for another node is not taken");
	close_console();
}

static void pht_block(u32 bytes, u32 packet)
{
	u32 i;
	FWwrite32(FW(0x88), 0xffc00000u);
	FWwrite32(FW(0x8c), 0x2000);
	FWwrite32(FW(0x90), (0x3fu << 19) | (2u << 16) | packet);
	FWwrite32(FW(0xa4), bytes);
	FWwrite32(FW(0x80), 0x18000u);
	for (i = 0; i < bytes / 4; i++)
		FWwrite32(FW(0xc4), 0xab000000u | i);
}

static void test_pht(void)
{
	u32 w[600];
	const fmsg* m;
	unsigned n;
	u32 i, k, bad = 0;

	printf("block writes\n");
	open_console(1, 2);
	peer_state(0, 1); /* the other's PHT1 is off: it answers each write */
	driver_up(0);
	FWwrite32(FW(0x20), 0xffffffffu);
	n = fe.outs;
	pht_block(1024, 512);
	run(FW_BUS_HZ / 1000);
	m = last_out(3, w);
	check(m && fe.outs == n + 1 && m->len == (3 + 4 + 128) * 4 && w[3] == 0xffc0fd10u && w[5] == 0x2000
			&& w[6] == 512u << 16 && w[7] == 0xab000000u && w[134] == 0xab00007fu,
		"the first packet waits for its answer");
	w[0] = 3; w[1] = 2; w[2] = 3;
	w[3] = 0xffc1fd20u; w[4] = 0xffc00000u; w[5] = 0;
	words_in(fe.grant + 100, 0, w, 6);
	run(FW_BUS_HZ / 500);
	m = last_out(3, w);
	check(m && fe.outs == n + 2 && w[5] == 0x2200 && w[7] == 0xab000080u, "then the second goes");
	check(!(FWread32(FW(0x20)) & 0x200), "not done yet");
	w[0] = 3; w[1] = 2; w[2] = 3;
	w[3] = 0xffc1fd20u; w[4] = 0xffc00000u; w[5] = 0;
	words_in(fe.grant + 100, 0, w, 6);
	run(FW_BUS_HZ / 500);
	check((FWread32(FW(0x20)) & 0x200) && !(FWread32(FW(0xa4)) & 0xffff), "PBCntR after the last");
	check(FWread32(FW(0x54)) == 0, "the answers are the PHT's, not the driver's");

	FWwrite32(FW(0x20), 0xffffffffu);
	FWwrite32(FW(0x84), 80); /* 10 ms */
	pht_block(512, 512);
	run(FW_BUS_HZ / 200);
	check(!(FWread32(FW(0x20)) & 0x400), "a split timeout is waited out");
	run(FW_BUS_HZ / 100);
	check((FWread32(FW(0x20)) & 0x400) && (FWread32(FW(0x80)) & 0x4ff) == 0x42f, "then STO, pending with no response");

	FWwrite32(FW(0x20), 0xffffffffu);
	pht_block(512, 512);
	w[4] = 0xffc06000u;
	w[3] = 0xffc1fd20u;
	words_in(fe.grant + 100, 0, w, 6);
	run(FW_BUS_HZ / 500);
	check((FWread32(FW(0x20)) & 0x800) && (FWread32(FW(0x80)) & 0x4ff) == 0x426, "a refused write stops with its code");

	peer_state(0, 3); /* now it takes them in hardware */
	FWwrite32(FW(0x20), 0xffffffffu);
	n = fe.outs;
	pht_block(2048, 512);
	run(FW_BUS_HZ / 1000);
	check(fe.outs == n + 4 && (FWread32(FW(0x20)) & 0x200), "four packets at once, complete");

	/* As ILINK.IRX reads: the count in bytes, two requests of 64. */
	FWwrite32(FW(0x20), 0xffffffffu);
	FWwrite32(FW(0xc0), 0x80008000u);
	n = fe.outs;
	FWwrite32(FW(0x88), 0xffc00000u);
	FWwrite32(FW(0x8c), 0x2000);
	FWwrite32(FW(0x90), (0x3fu << 19) | (2u << 16) | 64);
	FWwrite32(FW(0xa4), 128);
	FWwrite32(FW(0x80), 0x28000u);
	for (k = 0; k < 2; k++)
	{
		run(FW_BUS_HZ / 1000);
		m = last_out(3, w);
		bad |= !m || fe.outs != n + 1 + k || w[3] != 0xffc0fd50u || w[5] != 0x2000 + k * 64
			|| w[6] != 64u << 16;
		w[0] = 3; w[1] = 2; w[2] = 20;
		w[3] = 0xffc1fd70u; w[4] = 0xffc00000u; w[5] = 0; w[6] = 64u << 16;
		for (i = 0; i < 16; i++)
			w[7 + i] = 0xcd000000u | (k << 8) | i;
		words_in(fe.grant + 100, 0, w, 23);
		run(FW_BUS_HZ / 500);
		bad |= FWread32(FW(0xc0)) != (k + 1) * 64u << 16;
	}
	for (k = 0; k < 32; k++)
		bad |= FWread32(FW(0xc8)) != (0xcd000000u | ((k / 16) << 8) | (k & 15));
	check(!bad && (FWread32(FW(0x20)) & 0x201) == 0x201 && !FWread32(FW(0x54)),
		"a read counted in bytes is in DBUF0, the block alone");

	/* And answers one, header and all through DBUF1. */
	n = fe.outs;
	FWwrite32(FW(0x140), 0x8000u);
	FWwrite32(FW(0x144), 0x00021570u);
	FWwrite32(FW(0x144), 0xffc00000u);
	FWwrite32(FW(0x144), 0);
	FWwrite32(FW(0x144), 126u << 16);
	for (i = 0; i < 32; i++)
	{
		bad |= fe.outs != n;
		FWwrite32(FW(0x144), 0xef000000u | i);
	}
	run(FW_BUS_HZ / 1000);
	m = last_out(3, w);
	check(!bad && m && fe.outs == n + 1 && w[1] == 2 && w[2] == 36 && w[3] == 0xffc01570u && w[4] == 0xffc10000u
			&& w[6] == 126u << 16 && w[38] == 0xef00001fu && !(FWread32(FW(0x140)) & 0x1fff),
		"an answer through DBUF1 goes with its last quadlet");
	close_console();
}

#define DMA(off) (*(u32*)&iopHw[0x1580 + (off)])

/* A block write or read of the other console's, n quadlets. */
static void block_in(u32 tcode, u32 offset, u32 bytes, u32 quads)
{
	u32 w[3 + 4 + 16], i;
	w[0] = 3; w[1] = 2; w[2] = 4 + quads;
	w[3] = 0xffc10100u | (9u << 10) | (tcode << 4);
	w[4] = 0xffc00000u; w[5] = offset; w[6] = bytes << 16;
	for (i = 0; i < quads; i++)
		w[7 + i] = 0x01020304u + i;
	words_in(fe.grant + 100, 0, w, 7 + quads);
	run(FW_BUS_HZ / 500);
}

static void test_dma(void)
{
	static const u8 le[8] = {4, 3, 2, 1, 5, 3, 2, 1}, be[8] = {1, 2, 3, 4, 1, 2, 3, 5};
	u32 w[600];
	u8* ram = s_iop.Main;
	const fmsg* m;
	unsigned n;

	printf("the DMA channels\n");
	memset(iopHw, 0, sizeof(iopHw));
	open_console(1, 2);
	peer_state(0, 3);
	driver_up(1);
	DMA(0x4c) = 0x80000200u;
	DMA(0x54) = 0x800; DMA(0x58) = 0x1000;
	DMA(0x5c) = 0x2000; DMA(0x60) = 0x3000;
	FWwrite32(FW(0x138), 0x001d0000u);
	s_cleared = 0;
	block_in(1, 0x2000, 8, 2);
	check(s_cleared == 2, "code compiled from where it lands is dropped");
	check(!memcmp(ram + 0x2000, le, 8) && !FWread32(FW(0x54)) && !(FWread32(FW(0x140)) >> 16),
		"a write in the window lands in RAM and nowhere else");
	memset(ram + 0x2ff0, 0xee, 32);
	block_in(1, 0x2ff8, 8, 2);
	check(!memcmp(ram + 0x2ff8, le, 8) && ram[0x3000] == 0xee, "up to its last byte");
	block_in(1, 0x2ff9, 8, 2);
	check(ram[0x3000] == 0xee && FWread32(FW(0x54)) == 7, "one past it is the driver's");
	FWwrite32(FW(0x4c), 0);
	block_in(1, 0x1fff, 8, 2);
	block_in(1, 0xfffffffcu, 8, 2);
	check(FWread32(FW(0x54)) == 14 && !ram[0x1fff], "and so is one before it, or over the end of memory");
	FWwrite32(FW(0x4c), 0);
	memset(ram + 0x2100, 0xee, 64);
	block_in(1, 0x2100, 64, 2);
	check(!memcmp(ram + 0x2100, le, 8) && ram[0x2108] == 0xee, "a length past the packet writes what came");
	FWwrite32(FW(0x138), 0x000d0000u);
	block_in(1, 0x2000, 8, 2);
	check(!memcmp(ram + 0x2000, be, 8), "big endian when it is set so");

	n = fe.outs;
	memcpy(ram + 0x800, be, 8);
	block_in(5, 0x800, 8, 0);
	m = last_out(3, w);
	check(m && fe.outs == n + 1 && w[2] == 6 && w[3] == 0xffc02570u && w[4] == 0xffc10000u && w[6] == 8u << 16
			&& w[7] == 0x01020304u && w[8] == 0x01020305u,
		"a read in its window is answered");
	n = fe.outs;
	block_in(5, 0xffc, 8, 0);
	check(fe.outs == n && FWread32(FW(0x54)) == 5, "one past it is the driver's");
	DMA(0x4c) = 0;
	FWwrite32(FW(0x4c), 0);
	block_in(1, 0x2000, 8, 2);
	check(FWread32(FW(0x140)) >> 16 == 28, "with the channel off a write is in DBUF1");

	FWwrite32(FW(0x20), 0xffffffffu);
	FWwrite32(FW(0xb8), 0x001d0000u);
	FWwrite32(FW(0x88), 0xffc00000u);
	FWwrite32(FW(0x8c), 0x2000);
	FWwrite32(FW(0x90), (0x3fu << 19) | (2u << 16) | 8);
	FWwrite32(FW(0xa4), 2);
	FWwrite32(FW(0x80), 0x110000u);
	n = fe.outs;
	memcpy(ram + 0x5000, le, 8);
	DMA(0x00) = 0x5000; DMA(0x04) = 8; DMA(0x0c) = 0x01000200u;
	FWdmaStart();
	run(FW_BUS_HZ / 1000);
	m = last_out(3, w);
	check(m && fe.outs == n + 1 && w[7] == 0x01020304u && !(DMA(0x0c) & 0x01000000u) && !(FWread32(FW(0x20)) & 0x200),
		"channel 13 feeds PHT0, and has ended");
	DMA(0x00) = 0x5000; DMA(0x04) = 8; DMA(0x0c) = 0x01000200u;
	FWdmaStart();
	run(FW_BUS_HZ / 1000);
	check(fe.outs == n + 2 && (FWread32(FW(0x20)) & 0x200), "the second packet ends the count of two");
	close_console();
}

static void test_burst(void)
{
	u32 w[3 + 4 + 128], i, k, bad = 0;

	printf("more than the FIFO holds\n");
	open_console(1, 2);
	peer_state(0, 3);
	driver_up(1);
	s_warnings = 0;
	for (k = 0; k < 40; k++)
	{
		w[0] = 3; w[1] = 2; w[2] = 132;
		w[3] = 0xffc10110u; w[4] = 0xffc00000u; w[5] = k * 512; w[6] = 512u << 16;
		for (i = 0; i < 128; i++)
			w[7 + i] = (k << 16) | i;
		words_in(fe.grant + 200, 0, w, 135);
	}
	run(FW_BUS_HZ / 500); /* the driver is busy elsewhere: the FIFO fills */
	check(FWread32(FW(0x140)) >> 16 == 7 * 133 * 4, "seven are in");
	for (k = 0; k < 40; k++)
	{
		u32 waited = 0;
		while (!(FWread32(FW(0x140)) >> 16) && waited++ < 100)
			run(1024);
		bad |= FWread32(FW(0x148)) != 0xffc10110u;
		FWread32(FW(0x148));
		bad |= FWread32(FW(0x148)) != k * 512;
		FWread32(FW(0x148));
		for (i = 0; i < 128; i++)
			bad |= FWread32(FW(0x148)) != ((k << 16) | i);
		FWread32(FW(0x148));
		if (k % 3 == 0)
			run(3000);
	}
	check(!bad, "all forty come out, in order");
	check(!(FWread32(FW(0x140)) >> 16) && !s_warnings, "and nothing else");
	close_console();
}

static void test_id(void)
{
	static const u8 nvram[8] = {0x00, 0xac, 0xff, 0xff, 0xff, 0xff, 0xb9, 0x86};
	u8 a[8], b[8], c[8];

	printf("the i.LINK ID\n");
	FWsetIdNumber(0);
	open_console(0, 2);
	run(1000);
	memcpy(a, nvram, 8);
	FWlinkId(a);
	fe.self     = 1;
	fe.topology = 1;
	run(FW_BUS_HZ / 10);
	memcpy(c, nvram, 8);
	FWlinkId(c);
	close_console();
	open_console(1, 2);
	run(1000);
	memcpy(b, nvram, 8);
	FWlinkId(b);
	check(memcmp(a, b, 8) && memcmp(a, nvram, 8), "each place on the cable has its own");
	check(!memcmp(a, c, 8), "which stays as the cable changes");
	FWsetIdNumber(1);
	FWlinkId(memcpy(c, nvram, 8));
	check(!memcmp(a, c, 8), "number 1 is the first place's");
	FWsetIdNumber(0);
	close_console();
	/* Started before there is anything on the cable */
	FWsetIdOwner("ann", "/saves");
	open_console(-1, 0);
	run(1000);
	FWlinkId(memcpy(a, nvram, 8));
	fe.self     = 0;
	fe.count    = 2;
	fe.topology = 1;
	run(FW_BUS_HZ / 10);
	FWlinkId(memcpy(c, nvram, 8));
	close_console();
	FWsetIdOwner("bob", "/saves");
	open_console(-1, 0);
	run(1000);
	FWlinkId(memcpy(b, nvram, 8));
	close_console();
	FWsetIdOwner(NULL, NULL);
	check(memcmp(a, b, 8) && memcmp(a, nvram, 8) && !memcmp(a, c, 8),
		"a console alone has its owner's, and keeps it on a cable");
	FWopen();
	memcpy(c, nvram, 8);
	FWlinkId(c);
	check(!memcmp(c, nvram, 8), "without a cable it is the console's");
	FWclose();
}

static void test_state(void)
{
	size_t size, i;
	u8 *a, *b;
	unsigned refused = 0, taken = 0, seed = 12345;
	u32 w[8];

	printf("savestates\n");
	open_console(1, 2);
	peer_state(0, 1);
	driver_up(0);
	pht_block(1024, 512);
	w[0] = 3; w[1] = 2; w[2] = 3;
	w[3] = 0xffc1fd20u; w[4] = 0xffc00000u; w[5] = 0;
	words_in(fe.grant + 100, 0, w, 6);
	size = 100 + FWStateSize();
	a    = (u8*)calloc(1, size);
	b    = (u8*)calloc(1, size);
	FWStateWrite(a + 100);
	check(FWStateStrip(a, size) == 100, "the block is found at the end");
	FWStateRead(a, size);
	FWStateWrite(b + 100);
	check(!memcmp(a, b, size), "and comes back whole");
	for (i = 0; i < 4000; i++)
	{
		size_t at;
		seed = seed * 1103515245u + 12345u;
		memcpy(b, a, size);
		at = 100 + (seed >> 3) % (i & 1 ? size - 100 : 900);
		b[at] ^= (u8)(1u << (seed >> 28 & 7));
		b[at ^ 1] = (u8)(seed >> 16);
		s_warnings = 0;
		FWStateRead(b, size);
		if (s_warnings)
			refused++;
		else
			taken++;
		fe.safe = fe.local = 0;
		fe.frame_end = (u64)-1;
		FWread32(FW(0x50));
		FWread32(FW(0x54));
		FWread32(FW(0xc8));
	}
	printf("  %u damaged states refused, %u taken with their damage\n", refused, taken);
	check(refused > 0, "a damaged state is refused");
	close_console();
	FWopen();
	check(FWStateStrip(a, size) == 100, "a console without the cable skips the block");
	FWStateRead(a, size);
	FWclose();
	free(a);
	free(b);
}

int main(void)
{
	s_cpu.Clear = cpu_clear;
	test_stub();
	test_alone();
	test_bus_and_packets();
	test_pht();
	test_dma();
	test_burst();
	test_id();
	test_state();
	printf(s_failed ? "%d failed\n" : "ilink: all pass\n", s_failed);
	return s_failed != 0;
}
