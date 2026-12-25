/* The i.LINK (IEEE 1394) controller with other consoles on the cable.
 *
 * The controller's model, and the messages that cross the cable, are
 * RetroXR's (RetroXR/ps2, pcsx2/FW.cpp), which defined "ps2-ilink-1394"
 * and worked the hardware out from the drivers on game discs, Sony's
 * ILINK.IRX above all, and from the ps2sdk's iLinkman:
 *
 *   - PHY registers go through PHYAccess: register in 27:24, data to
 *     write in 23:16, bit 31 to read and bit 30 to write. A read answers
 *     with the register in 11:8 and the data in 7:0 and raises PhyRRx.
 *     The PHY also reports register 0, the node's ID, on its own after
 *     every bus reset.
 *   - A bus reset raises PhyRst. The self-ID phase then lands in DBUF0:
 *     0xe1, a quadlet for each node, 1; DRFR says so, and NodeID bit 0 is
 *     set again.
 *   - Packets go out through the UBUF, the last quadlet to a register of
 *     its own, with the destination in quadlet 1. They arrive in wire
 *     form, destination in quadlet 0 and source in quadlet 1, closed by a
 *     quadlet with the speed in 18:16. URx says so. UTD and AckRcvd or
 *     AckMiss close the transmit.
 *   - PHT0 writes blocks: described once, fed through DBUF0 and cut into
 *     write requests; and reads them, back out of DBUF0. PHT1, set to receive, takes the other end's block
 *     writes into DBUF1 and acknowledges them complete. Sony's driver
 *     also sends its longer answers to block reads through DBUF1, header
 *     and all; their length says where they end.
 *   - The IOP's DMA channels 13 and 15 (iLinkman's use of them): 13 feeds
 *     PHT0 from RAM; with 15 armed to respond by itself, the other end's
 *     block writes into the window it gives land in RAM and its block
 *     reads there are answered from RAM, with nothing for the IOP to do.
 *
 * Each console is a node: its place on the link is its physical ID and
 * the highest is root. The ack a packet earns is known where it is sent,
 * every node being this controller: a request taken into the UBUF is
 * pending, a response or a write PHT1 takes complete, and a packet to an
 * ID nobody holds is missed.
 *
 * A message is 32-bit words, little-endian:
 *   1, flags, ask     the sender's link layer: flags bit 0 its link is on,
 *                     bit 1 its PHT1 takes block writes; ask is 1 when it
 *                     has not heard every other console yet
 *   2                 a bus reset, at every node at the landing tick
 *   3, speed, n, ...  a packet of n quadlets, in wire form
 * Everything goes to every other console, stamped on the IOP's clock and
 * taken at its landing tick. */
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_endianness.h>

#include "fw_cable.h"
#include "fw_bus.h"
#include "fw_device.h"
#include "IopHw.h"
#include "IopDma.h"
#include "IopMem.h"
#include "R3000A.h"

extern retro_log_printf_t log_cb;

/* ---- registers, by their offset from 0x1f808400 -------------------- */

#define FWC_REG_BYTES      0x180u
#define FWC_NODEID         0x000u
#define FWC_CYCLETIME      0x004u
#define FWC_CTRL0          0x008u
#define FWC_CTRL2          0x010u
#define FWC_PHYACC         0x014u
#define FWC_INTR0          0x020u
#define FWC_INTR0MASK      0x024u
#define FWC_INTR1          0x028u
#define FWC_INTR1MASK      0x02cu
#define FWC_INTR2          0x030u
#define FWC_INTR2MASK      0x034u
#define FWC_ACKSTATUS      0x03cu
#define FWC_UBUF_TXNEXT    0x040u
#define FWC_UBUF_TXLAST    0x044u
#define FWC_UBUF_TXCLEAR   0x048u
#define FWC_UBUF_RXCLEAR   0x04cu
#define FWC_UBUF_RX        0x050u
#define FWC_UBUF_RXLEVEL   0x054u
#define FWC_POWER          0x07cu
#define FWC_PHT0_CTRL      0x080u
#define FWC_PHT0_SPLITTO   0x084u
#define FWC_PHT0_HDR0      0x088u
#define FWC_PHT0_HDR1      0x08cu
#define FWC_PHT0_HDR2      0x090u
#define FWC_PHT0_COUNT     0x0a4u
#define FWC_PHT0_DMA       0x0b8u
#define FWC_DBUF0_LEVEL    0x0c0u
#define FWC_DBUF0_TX       0x0c4u
#define FWC_DBUF0_RX       0x0c8u
#define FWC_PHT1_CTRL      0x100u
#define FWC_PHT1_DMA       0x138u
#define FWC_DBUF1_LEVEL    0x140u
#define FWC_DBUF1_TX       0x144u
#define FWC_DBUF1_RX       0x148u

#define INTR0_DRFR         0x00000001u
#define INTR0_PBCNTR       0x00000200u
#define INTR0_STO          0x00000400u
#define INTR0_RETEX        0x00000800u
#define INTR0_ACKMISS      0x00002000u
#define INTR0_ACKRCVD      0x00004000u
#define INTR0_CYCSEC       0x00100000u
#define INTR0_URX          0x00400000u
#define INTR0_PHYRST       0x20000000u
#define INTR0_PHYRRX       0x40000000u
#define INTR1_UTD          0x00000002u

#define CTRL0_ROOT         0x00080000u
#define CTRL0_CYCTMREN     0x00200000u
#define CTRL0_BUSIDRST     0x00800000u
#define CTRL0_RXRST        0x01000000u
#define CTRL0_TXRST        0x02000000u
#define CTRL0_RXEN         0x04000000u
#define CTRL2_SOK          0x00000008u

#define NODEID_BUS         0xffc00000u
#define NODEID_VALID       0x00000001u
#define NODEID_PHY_SHIFT   16

#define PHT_STATUS         0x000000ffu /* ack in 7:4, response code in 3:0 */
#define PHT_PRBR           0x00000200u /* stopped by a bus reset           */
#define PHT_PSTK           0x00000400u /* stopped                          */
#define PHT_EBCNT          0x00008000u /* the count is of bytes            */
#define PHT_EWREQ          0x00010000u
#define PHT_ERREQ          0x00020000u
#define PHT_EPCNT          0x00100000u /* the count is of packets, not bytes */
#define PHT_RST            0x00200000u
/* EnDMAS with the header kept (IHdr): how Sony's driver arms PHT1 to
 * receive after every bus reset. */
#define PHT_RECEIVES       0x00401000u

/* A PHT's DMA: on, and quadlets in RAM in the IOP's byte order. */
#define PHTDMA_ON          0x00080000u
#define PHTDMA_LITTLE      0x00100000u

/* The IOP's DMA controller. Channel 13 is PHT0's, 15 PHT1's. */
#define DMA13_MADR         0x1f801580u
#define DMA13_LENGTH       0x1f801584u
#define DMA13_CHCR         0x1f80158cu
#define DMA15_CHCR         0x1f8015ccu
#define DMA15_READ_START   0x1f8015d4u
#define DMA15_READ_END     0x1f8015d8u
#define DMA15_WRITE_START  0x1f8015dcu
#define DMA15_WRITE_END    0x1f8015e0u
#define DMA_CHCR_START     0x01000000u
#define DMA_CHCR_RESPOND   0x80000000u

#define DBUF_RESET_TX      0x00008000u
#define DBUF_RESET_RX      0x80000000u

#define PHYACC_READ        0x80000000u
#define PHYACC_WRITE       0x40000000u
#define PHY1_IBR           0x40u
#define PHY4_LCTRL         0x80u
#define PHY5_ISBR          0x40u

#define TCODE_WRITEB       1u
#define TCODE_WRITE_RESP   2u
#define TCODE_READB        5u
#define TCODE_READB_RESP   7u
#define PHY_BROADCAST      63u

#define ACK_NONE           0u
#define ACK_COMPLETE       1u
#define ACK_PENDING        2u
#define ACK_MISSING        0x100u

/* ---- timing, in ticks ---------------------------------------------- */

/* How long a packet is on the wire, and a bus reset takes to the end of
 * its self-ID phase: well under what a driver times out on, well over an
 * instruction. */
#define FWC_TX_TICKS       1024u
#define FWC_SELFID_TICKS   2048u
/* The promise, which is the longest a packet takes to cross. With the link
 * on, half a millisecond keeps a request and its answer far inside the
 * 100 ms split timeout. While no driver has turned it on only a bus reset
 * can go out, and the consoles meet less often. */
#define FWC_AHEAD_ON       (FW_BUS_HZ / 2000u)
#define FWC_AHEAD_OFF      (FW_BUS_HZ / 250u)
/* The cycle timer runs at 24.576 MHz, two thirds of the clock; its count
 * of 125 us cycles is in 24:12, of seconds in 31:25. */
#define CYC_OFFSETS        3072u
#define CYC_PER_SECOND     8000u
#define FWC_CYCLE_TICKS    4608u
#define FWC_NEVER          (~(u64)0)
/* How often a packet is sent to a full FIFO: 100 ms of it. */
#define FWC_TRIES          (FW_BUS_HZ / 10u / FWC_TX_TICKS)

/* ---- state --------------------------------------------------------- */

#define FWC_FIFO_QUADS     1024u
/* A block of 2048 bytes, the most S400 carries, and its header. */
#define FWC_PACKET_QUADS   516u
/* Things that have not come due. What the cable brings leaves room for the
 * controller's own. */
#define FWC_EVENTS         128u
#define FWC_EVENTS_OWN     8u
#define FWC_NODES          63u

enum fwc_event_type
{
	FWC_EV_BUS_RESET = 1,
	FWC_EV_SELF_ID,     /* the self-ID phase is over        */
	FWC_EV_TX_DONE,     /* arg: the ack                     */
	FWC_EV_PHT_TIMEOUT, /* arg: the request it is for       */
	FWC_EV_PACKET,      /* arg: speed, tries; the packet    */
	FWC_EV_PEER_STATE   /* arg: from; flags and ask         */
};

enum fwc_message
{
	FWC_MSG_STATE = 1,
	FWC_MSG_RESET,
	FWC_MSG_PACKET
};
#define FWC_STATE_LINK_ON  1u
#define FWC_STATE_PHT1     2u

typedef struct fwc_fifo
{
	u32 head, count;
	u32 q[FWC_FIFO_QUADS];
} fwc_fifo;

typedef struct fwc_event
{
	u64 tick;
	u32 type;
	u32 arg;
	u32 quads;
	u32 turn;  /* a packet's place in line for a full FIFO, 0 for none */
	u32 q[FWC_PACKET_QUADS];
} fwc_event;

typedef struct fwc_state
{
	u32 regs[FWC_REG_BYTES / 4];
	u8  phy[16];
	u8  phy_vendor[8]; /* page 1 of the PHY's paged registers */

	fwc_fifo ubuf_rx, ubuf_tx, dbuf0_rx, dbuf1_rx, dbuf0_tx, dbuf1_tx;

	/* PHT0's block write, or read. */
	struct
	{
		u32 reads;
		u32 active, waiting; /* a request is out, its response is not back */
		u32 dest;
		u32 offset_high, offset_low;
		u32 label, speed;
		u32 packet_bytes;    /* the most in one request */
		u32 sent_bytes;      /* in the one that is out  */
		u32 remaining;
		u32 request;         /* counts them, for the timeouts */
	} pht;

	/* Packets that found their FIFO full: the last one in line and the
	 * next one served. */
	u32 turn_last, turn_next;

	u32 phy_id, root, id_valid;
	s64 cycle_base;          /* the cycle timer is clock * 2 / 3 + this */
	u64 next_second;

	/* The other consoles, by their place on the link. */
	s32 self;
	u32 nodes;
	u32 announced;
	u32 seen_advance;        /* the advance this one last said its state after */
	u32 id_place;            /* the place its ID was made from, 1 up; 0 none */
	u8  peer_flags[FWC_NODES + 1];
	u8  peer_heard[FWC_NODES + 1];

	/* The events' slots, in the order they come due; the rest are free. */
	u32 events;
	u32 order[FWC_EVENTS];
	fwc_event event[FWC_EVENTS];
} fwc_state;

static fwc_state fwc;
static u32 fwc_packet[3 + FWC_PACKET_QUADS]; /* a packet message being made */

#define FWC_REG(off) (fwc.regs[(off) >> 2])

static void fwc_schedule(void);
static void fwc_pht_stop(u32 status, u32 intr0);

/* ---- FIFOs --------------------------------------------------------- */

static void fwc_fifo_clear(fwc_fifo* f)
{
	f->head = f->count = 0;
}

static void fwc_fifo_push(fwc_fifo* f, u32 v)
{
	if (f->count >= FWC_FIFO_QUADS)
		return; /* full: the newest is lost */
	f->q[(f->head + f->count) % FWC_FIFO_QUADS] = v;
	f->count++;
}

static u32 fwc_fifo_pop(fwc_fifo* f)
{
	u32 v;
	if (!f->count)
		return 0;
	v = f->q[f->head];
	f->head = (f->head + 1) % FWC_FIFO_QUADS;
	f->count--;
	return v;
}

/* A received packet and the quadlet that closes it, whole or not at all. */
static int fwc_fifo_take_packet(fwc_fifo* f, const u32* q, u32 n, u32 speed)
{
	u32 i;
	if (f->count + n + 1 > FWC_FIFO_QUADS)
		return 0;
	for (i = 0; i < n; i++)
		fwc_fifo_push(f, q[i]);
	fwc_fifo_push(f, (speed & 7) << 16);
	return 1;
}

/* ---- the cycle timer ----------------------------------------------- */

static u64 fwc_cycle_offsets(void)
{
	return fw_bus_clock() * 2 / 3 + (u64)fwc.cycle_base;
}

static u32 fwc_cycle_time(void)
{
	const u64 t      = fwc_cycle_offsets();
	const u64 cycles = t / CYC_OFFSETS;
	return ((u32)((cycles / CYC_PER_SECOND) & 0x7f) << 25)
		| ((u32)(cycles % CYC_PER_SECOND) << 12) | (u32)(t % CYC_OFFSETS);
}

/* The tick at which it next rolls into a new second. */
static void fwc_next_second(void)
{
	const u64 second = (u64)CYC_PER_SECOND * CYC_OFFSETS;
	const u64 next   = (fwc_cycle_offsets() / second + 1) * second;
	fwc.next_second  = (next - (u64)fwc.cycle_base) * 3 / 2 + 1;
}

static void fwc_set_cycle_time(u32 v)
{
	const u64 want = ((u64)(v >> 25) * CYC_PER_SECOND + ((v >> 12) & 0x1fff)) * CYC_OFFSETS
		+ (v & 0xfff);
	fwc.cycle_base = (s64)want - (s64)(fw_bus_clock() * 2 / 3);
	fwc_next_second();
}

/* ---- interrupts ---------------------------------------------------- */

/* A bit already set makes no new interrupt, but for the ones that say
 * another packet has come or gone. */
static void fwc_raise(u32 bits0, u32 bits1)
{
	const u32 new0 = (bits0 & ~FWC_REG(FWC_INTR0)) | (bits0 & (INTR0_URX | INTR0_DRFR));
	const u32 new1 = (bits1 & ~FWC_REG(FWC_INTR1)) | (bits1 & INTR1_UTD);
	FWC_REG(FWC_INTR0) |= bits0;
	FWC_REG(FWC_INTR1) |= bits1;
	if ((new0 & FWC_REG(FWC_INTR0MASK)) || (new1 & FWC_REG(FWC_INTR1MASK)))
		iopIntcIrq(24);
}

/* ---- events -------------------------------------------------------- */

/* A slot for something due at tick, after what is due by then already. */
static fwc_event* fwc_queue(u64 tick, u32 type, u32 arg)
{
	fwc_event* e;
	u32 at, slot;
	if (fwc.events >= FWC_EVENTS)
	{
		log_cb(RETRO_LOG_WARN, "i.LINK: too much pending, dropped\n");
		return NULL;
	}
	slot = fwc.order[fwc.events];
	for (at = fwc.events; at && fwc.event[fwc.order[at - 1]].tick > tick; at--)
		fwc.order[at] = fwc.order[at - 1];
	fwc.order[at] = slot;
	fwc.events++;
	e        = &fwc.event[slot];
	e->tick  = tick;
	e->type  = type;
	e->arg   = arg;
	e->quads = 0;
	e->turn  = 0;
	return e;
}

/* The first event out of the order. Its slot is the last to be used again. */
static fwc_event* fwc_unqueue(void)
{
	const u32 slot = fwc.order[0];
	u32 i;
	fwc.events--;
	for (i = 0; i < FWC_EVENTS - 1; i++)
		fwc.order[i] = fwc.order[i + 1];
	fwc.order[FWC_EVENTS - 1] = slot;
	return &fwc.event[slot];
}

/* ---- the bus as this node sees it ---------------------------------- */

static u32 fwc_link_on(void)
{
	return (fwc.phy[4] & PHY4_LCTRL) != 0;
}

static u32 fwc_pht1_receives(void)
{
	return (FWC_REG(FWC_PHT1_CTRL) & PHT_RECEIVES) == PHT_RECEIVES;
}

static u32 fwc_flags(void)
{
	return (fwc_link_on() ? FWC_STATE_LINK_ON : 0) | (fwc_pht1_receives() ? FWC_STATE_PHT1 : 0);
}

static int fwc_cabled(void)
{
	return fwc.self >= 0;
}

static int fwc_heard_all(void)
{
	u32 i;
	for (i = 0; i < fwc.nodes; i++)
		if ((s32)i != fwc.self && !fwc.peer_heard[i])
			return 0;
	return 1;
}

static void fwc_announce(void)
{
	u32 msg[3];
	if (!fwc_cabled())
		return;
	msg[0] = FWC_MSG_STATE;
	msg[1] = fwc_flags();
	msg[2] = !fwc_heard_all();
	fw_bus_send(fw_bus_clock(), msg, 3);
	fwc.announced = 1;
}

/* Every node goes into reset at the same tick: the earliest the others can
 * still be told of. */
static void fwc_start_bus_reset(void)
{
	u64 at = fw_bus_clock();
	if (fwc_cabled())
	{
		const u32 msg = FWC_MSG_RESET;
		at = fw_bus_floor();
		fw_bus_send(at, &msg, 1);
	}
	fwc_queue(at, FWC_EV_BUS_RESET, 0);
	fwc_schedule();
}

static void fwc_bus_reset(u64 tick)
{
	if (fwc.pht.active)
		fwc_pht_stop(PHT_PRBR, INTR0_RETEX);
	fwc.id_valid = 0;
	FWC_REG(FWC_NODEID) &= ~NODEID_VALID;
	fwc_raise(INTR0_PHYRST, 0);
	fwc_queue(tick + FWC_SELFID_TICKS, FWC_EV_SELF_ID, 0);
}

/* Self-ID packet 0 of a node in a chain with the root at its top. A port
 * is 3 to a child, 2 to the parent, 1 with nothing on it. */
static u32 fwc_self_id(u32 id, u32 nodes, u32 link_on)
{
	u32 p0 = 1, p1 = 1;
	if (nodes > 1)
	{
		p0 = id == nodes - 1 ? 3 : 2;
		if (id && id != nodes - 1)
			p1 = 3;
	}
	return 0x80000000u | (id << 24) | (link_on << 22) | (0x3fu << 16) /* gap count */
		| (2u << 14) /* S400 */ | (1u << 11) /* contender */ | (p0 << 6) | (p1 << 4);
}

static void fwc_self_id_done(void)
{
	const u32 nodes = fwc_cabled() ? fwc.nodes : 1;
	const u32 self  = fwc_cabled() ? (u32)fwc.self : 0;
	u32 i;

	fwc.phy_id   = self;
	fwc.root     = self == nodes - 1;
	fwc.id_valid = 1;
	FWC_REG(FWC_NODEID) = (FWC_REG(FWC_NODEID) & NODEID_BUS) | (self << NODEID_PHY_SHIFT)
		| NODEID_VALID;
	fwc.phy[0] = (u8)((self << 2) | (fwc.root << 1) | 1);

	fwc_fifo_push(&fwc.dbuf0_rx, 0xe1);
	for (i = 0; i < nodes; i++)
	{
		/* One not heard yet is taken to be on. */
		const u32 on = i == self ? fwc_link_on()
			: !fwc.peer_heard[i] || (fwc.peer_flags[i] & FWC_STATE_LINK_ON);
		fwc_fifo_push(&fwc.dbuf0_rx, fwc_self_id(i, nodes, on));
	}
	fwc_fifo_push(&fwc.dbuf0_rx, 1);
	FWC_REG(FWC_PHYACC) = (FWC_REG(FWC_PHYACC) & ~0xfffu) | fwc.phy[0];
	fwc_raise(INTR0_DRFR | INTR0_PHYRRX, 0);
	log_cb(RETRO_LOG_INFO, "i.LINK: node %u of %u\n", (unsigned)self, (unsigned)nodes);
}

/* Who is on the cable, as the last advance left it. A change resets the
 * bus. */
static void fwc_sync(void)
{
	s32 self  = fw_bus_self();
	u32 nodes = fw_bus_count();

	if (nodes > FWC_NODES)
		nodes = FWC_NODES;
	if (self < 0 || self >= (s32)nodes)
	{
		self  = -1;
		nodes = 0;
	}
	if (self == fwc.self && nodes == fwc.nodes)
		return;
	fwc.self      = self;
	fwc.nodes     = nodes;
	fwc.announced = 0;
	memset(fwc.peer_heard, 0, sizeof(fwc.peer_heard));
	memset(fwc.peer_flags, 0, sizeof(fwc.peer_flags));
	fwc_queue(fw_bus_floor(), FWC_EV_BUS_RESET, 0);
}

/* A console that joins hears nothing said before it did: this one says
 * where it stands after each advance until all the others have answered. */
static void fwc_announce_until_heard(void)
{
	if (!fwc_cabled() || fwc.seen_advance == fw_bus_advances())
		return;
	fwc.seen_advance = fw_bus_advances();
	if (!fwc.announced || !fwc_heard_all())
		fwc_announce();
}

/* ---- transmit ------------------------------------------------------ */

static int fwc_is_response(u32 tcode)
{
	return tcode == TCODE_WRITE_RESP || tcode == 6 || tcode == 7 || tcode == 0xb;
}

/* The packet in fwc_packet, in wire form, onto the cable; the ack it
 * earns. A node does not hear itself: a packet to its own ID is missed. */
static u32 fwc_send_packet(u32 quads, u32 speed)
{
	const u32* q    = fwc_packet + 3;
	const u32 tcode = (q[0] >> 4) & 0xf;
	const u32 dest  = (q[0] >> 16) & 0x3f;

	if (dest != PHY_BROADCAST && (!fwc_cabled() || dest >= fwc.nodes || dest == (u32)fwc.self))
		return ACK_MISSING;
	fwc_packet[0] = FWC_MSG_PACKET;
	fwc_packet[1] = speed;
	fwc_packet[2] = quads;
	fw_bus_send(fw_bus_clock() + FWC_TX_TICKS, fwc_packet, 3 + quads);
	if (dest == PHY_BROADCAST)
		return ACK_NONE;
	if (fwc_is_response(tcode))
		return ACK_COMPLETE;
	/* A console not heard yet is taken to be set up as this one is. */
	if (tcode == TCODE_WRITEB && (fwc.peer_heard[dest] ? fwc.peer_flags[dest] & FWC_STATE_PHT1
			: fwc_pht1_receives()))
		return ACK_COMPLETE;
	return ACK_PENDING;
}

static u32 fwc_transmit(fwc_fifo* f)
{
	u32* q  = fwc_packet + 3;
	u32 n   = f->count;
	u32 ack = ACK_NONE;
	u32 i, tcode;

	if (n > FWC_PACKET_QUADS)
		n = FWC_PACKET_QUADS;
	for (i = 0; i < n; i++)
		q[i] = fwc_fifo_pop(f);
	fwc_fifo_clear(f);
	if (!n)
		return ACK_NONE;
	tcode = (q[0] >> 4) & 0xf;
	/* Streams and PHY packets have no destination and earn no ack; nothing
	 * here listens to them. */
	if (n >= 2 && (tcode <= 2 || (tcode >= 4 && tcode <= 7) || tcode == 9 || tcode == 0xb))
	{
		const u32 speed = (q[0] >> 16) & 7;
		q[0] = (q[1] & 0xffff0000u) | (q[0] & 0xffff);
		q[1] = (FWC_REG(FWC_NODEID) & 0xffff0000u) | (q[1] & 0xffff);
		ack  = fwc_send_packet(n, speed);
	}
	return ack;
}

static void fwc_ubuf_transmit(void)
{
	if (!fwc.ubuf_tx.count)
		return;
	fwc_queue(fw_bus_clock() + FWC_TX_TICKS, FWC_EV_TX_DONE, fwc_transmit(&fwc.ubuf_tx));
	fwc_schedule();
}

/* A quadlet into DBUF1: a block's packet goes when all of it is there. The
 * controller has nothing to say about how it went. */
static void fwc_dbuf1_transmit(u32 value)
{
	const fwc_fifo* f = &fwc.dbuf1_tx;
	fwc_fifo_push(&fwc.dbuf1_tx, value);
	if (f->count >= 4
		&& f->count >= 4 + ((f->q[(f->head + 3) % FWC_FIFO_QUADS] >> 16) + 3) / 4)
		fwc_transmit(&fwc.dbuf1_tx);
}

static void fwc_tx_done(u32 ack)
{
	if (ack == ACK_MISSING)
		fwc_raise(INTR0_ACKMISS, INTR1_UTD);
	else if (ack != ACK_NONE)
	{
		FWC_REG(FWC_ACKSTATUS) = ack << 28;
		fwc_raise(INTR0_ACKRCVD, INTR1_UTD);
	}
	else
		fwc_raise(0, INTR1_UTD);
}

/* ---- PHT0 ---------------------------------------------------------- */

static void fwc_pht_status(u32 status)
{
	FWC_REG(FWC_PHT0_CTRL) = (FWC_REG(FWC_PHT0_CTRL) & ~PHT_STATUS) | status;
}

static void fwc_pht_stop(u32 status, u32 intr0)
{
	fwc.pht.active  = 0;
	fwc.pht.waiting = 0;
	fwc_pht_status(PHT_PSTK | status);
	fwc_raise(intr0, 0);
}

/* The request that was out is done with; so is the write when it was the
 * last. */
static void fwc_pht_advance(u32 status)
{
	const u32 done = fwc.pht.sent_bytes;
	fwc.pht.waiting    = 0;
	fwc.pht.remaining -= done;
	if (fwc.pht.offset_low + done < fwc.pht.offset_low)
		fwc.pht.offset_high = (fwc.pht.offset_high + 1) & 0xffff;
	fwc.pht.offset_low += done;
	FWC_REG(FWC_PHT0_COUNT) = (FWC_REG(FWC_PHT0_COUNT) & ~0xffffu)
		| ((FWC_REG(FWC_PHT0_CTRL) & PHT_EPCNT) && fwc.pht.packet_bytes
			? (fwc.pht.remaining + fwc.pht.packet_bytes - 1) / fwc.pht.packet_bytes : fwc.pht.remaining);
	fwc_pht_status(status);
	if (!fwc.pht.remaining)
	{
		fwc.pht.active = 0;
		fwc_raise(INTR0_PBCNTR, 0);
	}
}

static void fwc_swap(u32* q, u32 quads)
{
	u32 i;
	for (i = 0; i < quads; i++)
		q[i] = SWAP32(q[i]);
}

/* A write request's payload into the packet: what DBUF0 holds, then
 * straight from RAM where channel 13 points. Zero, with nothing taken,
 * until there is enough. */
static int fwc_pht_payload(u32* q, u32 quads)
{
	const u32 held   = fwc.dbuf0_tx.count < quads ? fwc.dbuf0_tx.count : quads;
	const u32 bytes  = (quads - held) * 4;
	u32 i;

	if (bytes)
	{
		const u32 left = psxHu32(DMA13_LENGTH);
		if (!(FWC_REG(FWC_PHT0_DMA) & PHTDMA_ON) || !(psxHu32(DMA13_CHCR) & DMA_CHCR_START)
			|| ((left + 3) & ~3u) < bytes
			|| !fw_host_iop_read(psxHu32(DMA13_MADR), q + held, bytes))
			return 0;
		if (!(FWC_REG(FWC_PHT0_DMA) & PHTDMA_LITTLE))
			fwc_swap(q + held, quads - held);
		psxHu32(DMA13_MADR)  += bytes;
		psxHu32(DMA13_LENGTH) = left > bytes ? left - bytes : 0;
		if (left <= bytes)
			psxHu32(DMA13_CHCR) &= ~DMA_CHCR_START;
	}
	for (i = 0; i < held; i++)
		q[i] = fwc_fifo_pop(&fwc.dbuf0_tx);
	return 1;
}

/* The next request, once what goes in it is there and the one before is
 * answered. */
static void fwc_pht_step(void)
{
	while (fwc.pht.active && !fwc.pht.waiting && fwc.pht.remaining)
	{
		u32* q = fwc_packet + 3;
		u32 bytes = fwc.pht.packet_bytes;
		u32 quads, ack;

		if (!bytes || bytes > fwc.pht.remaining)
			bytes = fwc.pht.remaining;
		quads = (bytes + 3) / 4;
		if (quads + 4 > FWC_PACKET_QUADS)
		{
			log_cb(RETRO_LOG_WARN, "i.LINK: a packet of %u bytes is more than the bus carries\n",
				(unsigned)bytes);
			fwc_pht_stop(0, INTR0_RETEX);
			return;
		}
		if (!fwc.pht.reads && !fwc_pht_payload(q + 4, quads))
			return;
		q[0] = (fwc.pht.dest << 16) | (fwc.pht.label << 10) | (1u << 8)
			| ((fwc.pht.reads ? TCODE_READB : TCODE_WRITEB) << 4);
		q[1] = (FWC_REG(FWC_NODEID) & 0xffff0000u) | fwc.pht.offset_high;
		q[2] = fwc.pht.offset_low;
		q[3] = bytes << 16;
		fwc.pht.sent_bytes = bytes;

		ack = fwc_send_packet(fwc.pht.reads ? 4 : 4 + quads, fwc.pht.speed);
		if (ack == ACK_COMPLETE)
			fwc_pht_advance(ACK_COMPLETE << 4);
		else if (ack == ACK_PENDING)
		{
			const u32 split = FWC_REG(FWC_PHT0_SPLITTO) & 0xffff;
			fwc.pht.waiting = 1;
			fwc.pht.request++;
			fwc_queue(fw_bus_clock() + (u64)(split ? split : 0x320) * FWC_CYCLE_TICKS,
				FWC_EV_PHT_TIMEOUT, fwc.pht.request);
			fwc_schedule();
		}
		else
		{
			/* Nobody there: the driver finds no ack in the status. */
			fwc_pht_stop(0, INTR0_RETEX);
			return;
		}
	}
}

/* Whether the packet is the response PHT0 waits for: one to its kind of
 * request, with its label, from where it was sent. */
static int fwc_pht_awaits(const u32* q, u32 n)
{
	return fwc.pht.waiting && n >= 2
		&& ((q[0] >> 4) & 0xf) == (fwc.pht.reads ? TCODE_READB_RESP : TCODE_WRITE_RESP)
		&& ((q[0] >> 10) & 0x3f) == fwc.pht.label && (q[1] >> 16) == fwc.pht.dest;
}

static void fwc_pht_response(const u32* q)
{
	const u32 rcode = (q[1] >> 12) & 0xf;
	if (rcode)
		fwc_pht_stop((ACK_PENDING << 4) | rcode, INTR0_RETEX);
	else
	{
		fwc_pht_advance(ACK_PENDING << 4);
		fwc_pht_step();
	}
}

static void fwc_pht_start(u32 ctrl)
{
	fwc.pht.dest         = FWC_REG(FWC_PHT0_HDR0) >> 16;
	fwc.pht.offset_high  = FWC_REG(FWC_PHT0_HDR0) & 0xffff;
	fwc.pht.offset_low   = FWC_REG(FWC_PHT0_HDR1);
	fwc.pht.label        = (FWC_REG(FWC_PHT0_HDR2) >> 19) & 0x3f;
	fwc.pht.speed        = (FWC_REG(FWC_PHT0_HDR2) >> 16) & 3;
	fwc.pht.packet_bytes = FWC_REG(FWC_PHT0_HDR2) & 0xffff;
	fwc.pht.remaining    = FWC_REG(FWC_PHT0_COUNT) & 0xffff;
	if (ctrl & PHT_EPCNT)
		fwc.pht.remaining *= fwc.pht.packet_bytes;
	fwc.pht.reads        = (ctrl & PHT_ERREQ) != 0;
	fwc.pht.waiting      = 0;
	fwc.pht.active       = 1;
	fwc_pht_step();
}

/* ---- receive ------------------------------------------------------- */

/* Whether channel 15 deals with a block request by itself: armed to, PHT1
 * receiving through it, and the block inside the window it was given. */
static int fwc_dma_takes(const u32* q, u32 n, u32 start, u32 end)
{
	const u32 bytes = n >= 4 ? q[3] >> 16 : 0;
	return bytes && (psxHu32(DMA15_CHCR) & DMA_CHCR_RESPOND) && (FWC_REG(FWC_PHT1_DMA) & PHTDMA_ON)
		&& fwc_pht1_receives() && !(q[1] & 0xffff)
		&& q[2] >= psxHu32(start) && q[2] < psxHu32(end) && bytes <= psxHu32(end) - q[2];
}

static void fwc_dma_write(u32* q, u32 n)
{
	u32 bytes = q[3] >> 16;
	if (bytes > (n - 4) * 4)
		bytes = (n - 4) * 4;
	if (!(FWC_REG(FWC_PHT1_DMA) & PHTDMA_LITTLE))
		fwc_swap(q + 4, n - 4);
	fw_host_iop_write(q[2], q + 4, bytes);
}

/* The answer is made in the message it goes out in. */
static int fwc_dma_read(const u32* q, u32 speed)
{
	u32* a = fwc_packet + 3;
	const u32 bytes = q[3] >> 16;
	const u32 quads = (bytes + 3) / 4;
	if (quads + 4 > FWC_PACKET_QUADS)
		return 0;
	a[3 + quads] = 0;
	if (!fw_host_iop_read(q[2], a + 4, bytes))
		return 0;
	if (!(FWC_REG(FWC_PHT1_DMA) & PHTDMA_LITTLE))
		fwc_swap(a + 4, quads);
	a[0] = (q[1] & 0xffff0000u) | (q[0] & 0xfc00u) | (1u << 8) | (TCODE_READB_RESP << 4);
	a[1] = FWC_REG(FWC_NODEID) & 0xffff0000u;
	a[2] = 0;
	a[3] = bytes << 16;
	fwc_send_packet(4 + quads, speed);
	return 1;
}

/* Into the FIFO it belongs in: zero when that has no room for it. */
static int fwc_packet_in(u32* q, u32 n, u32 speed)
{
	const u32 dest  = n ? (q[0] >> 16) & 0x3f : 0;
	const u32 tcode = n ? (q[0] >> 4) & 0xf : 0;
	if (!n || !(FWC_REG(FWC_CTRL0) & CTRL0_RXEN)
		|| (dest != PHY_BROADCAST && (!fwc.id_valid || dest != fwc.phy_id)))
		return 1; /* not for this node */
	if (fwc_pht_awaits(q, n))
	{
		/* What a read brought: counted in bytes, how Sony's driver reads,
		 * the block alone is in DBUF0, one request's after the other's.
		 * iLinkman's, counted in packets, comes whole out of the UBUF. */
		if (fwc.pht.reads && (FWC_REG(FWC_PHT0_CTRL) & PHT_EBCNT))
		{
			if (!((q[1] >> 12) & 0xf) && n > 4)
			{
				u32 i;
				if (fwc.dbuf0_rx.count + n - 4 > FWC_FIFO_QUADS)
					return 0;
				for (i = 4; i < n; i++)
					fwc_fifo_push(&fwc.dbuf0_rx, q[i]);
				fwc_raise(INTR0_DRFR, 0);
			}
		}
		else if (fwc.pht.reads)
		{
			if (!fwc_fifo_take_packet(&fwc.ubuf_rx, q, n, speed))
				return 0;
			fwc_raise(INTR0_URX, 0);
		}
		fwc_pht_response(q);
		return 1;
	}
	if (dest != PHY_BROADCAST && tcode == TCODE_WRITEB
		&& fwc_dma_takes(q, n, DMA15_WRITE_START, DMA15_WRITE_END))
	{
		fwc_dma_write(q, n);
		return 1;
	}
	if (dest != PHY_BROADCAST && tcode == TCODE_READB
		&& fwc_dma_takes(q, n, DMA15_READ_START, DMA15_READ_END) && fwc_dma_read(q, speed))
		return 1;
	if (tcode == TCODE_WRITEB && dest != PHY_BROADCAST && fwc_pht1_receives()
		&& !((psxHu32(DMA15_CHCR) & DMA_CHCR_RESPOND) && (FWC_REG(FWC_PHT1_DMA) & PHTDMA_ON)))
	{
		if (!fwc_fifo_take_packet(&fwc.dbuf1_rx, q, n, speed))
			return 0;
		fwc_raise(INTR0_DRFR, 0);
		return 1;
	}
	if (!fwc_fifo_take_packet(&fwc.ubuf_rx, q, n, speed))
		return 0;
	fwc_raise(INTR0_URX, 0);
	return 1;
}

/* A receiver with a full FIFO answers busy and the packet is sent again:
 * here it comes back a packet's time later, behind the ones before it, for
 * as long as the split timeout. */
static void fwc_packet_due(fwc_event* e, u64 now)
{
	const u32 speed = e->arg & 7;
	const u32 tries = e->arg >> 8;
	u32 turn = e->turn;
	fwc_event* again;

	/* Nobody in line, or this one's turn. */
	if (turn ? turn == fwc.turn_next : fwc.turn_next > fwc.turn_last)
	{
		if (fwc_packet_in(e->q, e->quads, speed) || tries >= FWC_TRIES)
		{
			if (turn)
				fwc.turn_next++;
			return;
		}
	}
	if (!turn)
		turn = ++fwc.turn_last;
	again = fwc_queue(now + FWC_TX_TICKS, FWC_EV_PACKET, speed | ((tries + 1) << 8));
	if (!again)
		return;
	again->turn  = turn;
	again->quads = e->quads;
	memmove(again->q, e->q, e->quads * 4);
}

static void fwc_peer_state(u32 from, u32 flags, u32 asks)
{
	const int first = !fwc.peer_heard[from];
	fwc.peer_heard[from] = 1;
	fwc.peer_flags[from] = (u8)flags;
	if (first || asks)
		fwc_announce();
}

static u32 fwc_word(const u8* msg, u32 i)
{
	u32 v;
	memcpy(&v, msg + i * 4, 4);
	return retro_le_to_cpu32(v);
}

void fw_cable_receive(u64 tick, u32 from, const u8* msg, size_t len)
{
	const u32 n = (u32)(len / 4);
	fwc_event* e;
	u32 i;

	if (!n)
		return;
	if (fwc.events + FWC_EVENTS_OWN >= FWC_EVENTS)
	{
		log_cb(RETRO_LOG_WARN, "i.LINK: more on the cable than the console can take, dropped\n");
		return;
	}
	switch (fwc_word(msg, 0))
	{
		case FWC_MSG_STATE:
			if (n < 3 || from > FWC_NODES)
				break;
			e = fwc_queue(tick, FWC_EV_PEER_STATE, from);
			e->quads = 2;
			e->q[0]  = fwc_word(msg, 1);
			e->q[1]  = fwc_word(msg, 2);
			break;
		case FWC_MSG_RESET:
			fwc_queue(tick, FWC_EV_BUS_RESET, 0);
			break;
		case FWC_MSG_PACKET:
			if (n < 3 || fwc_word(msg, 2) > FWC_PACKET_QUADS || fwc_word(msg, 2) > n - 3)
				break;
			e = fwc_queue(tick, FWC_EV_PACKET, fwc_word(msg, 1) & 7);
			e->quads = fwc_word(msg, 2);
			for (i = 0; i < e->quads; i++)
				e->q[i] = fwc_word(msg, 3 + i);
			break;
		default:
			break;
	}
}

u64 fw_cable_lookahead(void)
{
	return fwc_link_on() ? FWC_AHEAD_ON : FWC_AHEAD_OFF;
}

/* ---- what comes due ------------------------------------------------ */

static void fwc_run(void)
{
	const u64 now = fw_bus_clock();

	fwc_sync();
	fwc_announce_until_heard();
	while (fwc.events && fwc.event[fwc.order[0]].tick <= now)
	{
		fwc_event* e = fwc_unqueue();
		switch (e->type)
		{
			case FWC_EV_BUS_RESET:
				fwc_bus_reset(e->tick);
				break;
			case FWC_EV_SELF_ID:
				fwc_self_id_done();
				break;
			case FWC_EV_TX_DONE:
				fwc_tx_done(e->arg);
				break;
			case FWC_EV_PHT_TIMEOUT:
				if (fwc.pht.waiting && fwc.pht.request == e->arg)
					fwc_pht_stop((ACK_PENDING << 4) | 0xf, INTR0_STO);
				break;
			case FWC_EV_PACKET:
				fwc_packet_due(e, now);
				break;
			case FWC_EV_PEER_STATE:
				fwc_peer_state(e->arg, e->q[0], e->q[1]);
				break;
			default:
				break;
		}
	}
	if ((FWC_REG(FWC_CTRL0) & CTRL0_CYCTMREN) && now >= fwc.next_second)
	{
		fwc_next_second();
		fwc_raise(INTR0_CYCSEC, 0);
	}
	fwc_schedule();
}

/* Arms the IOP's event for the next thing due, unless it is armed for one
 * sooner. */
static void fwc_schedule(void)
{
	const u64 now = fw_bus_clock();
	u64 next = fw_bus_deadline();
	s32 ticks;

	if (fwc.events && fwc.event[fwc.order[0]].tick < next)
		next = fwc.event[fwc.order[0]].tick;
	if ((FWC_REG(FWC_CTRL0) & CTRL0_CYCTMREN) && fwc.next_second < next)
		next = fwc.next_second;
	ticks = next > now + 16 ? (s32)(next - now) : 16; /* a span at most */
	if ((psxRegs.interrupt & (1u << IopEvt_FW))
		&& (s32)(psxRegs.sCycle[IopEvt_FW] + psxRegs.eCycle[IopEvt_FW] - psxRegs.cycle) <= ticks)
		return;
	PSX_INT(IopEvt_FW, ticks);
}

void fw_cable_interrupt(void)
{
	if (!fw_bus_poll())
	{
		/* The span is over and the EE stops here: this event comes again
		 * as the next one starts. */
		fwc_schedule();
		return;
	}
	fwc_run();
}

/* ---- the PHY ------------------------------------------------------- */

static u8 fwc_phy_read(u32 reg)
{
	const u32 page = fwc.phy[7] >> 5;
	if (reg < 8)
		return fwc.phy[reg];
	if (page == 1)
		return fwc.phy_vendor[reg - 8];
	/* The first port's status: whether anything is at the other end. */
	if (reg == 8 && !page && !(fwc.phy[7] & 0xf) && fwc_cabled())
		return 0xf4;
	return 0;
}

static void fwc_phy_write(u32 reg, u8 data)
{
	const u32 was_on = fwc_link_on();
	if (!reg || reg > 7)
		return; /* 0 is the node's ID, 8 up its ports */
	fwc.phy[reg] = data;
	switch (reg)
	{
		case 1:
			fwc.phy[1] &= (u8)~PHY1_IBR;
			if (data & PHY1_IBR)
				fwc_start_bus_reset();
			break;
		case 4:
			if (fwc_link_on() != was_on)
				fwc_announce();
			/* The PHY has run since power-on and the link has missed its
			 * reset: it learns the bus from one now. */
			if (fwc_link_on() && !was_on)
				fwc_start_bus_reset();
			break;
		case 5:
			fwc.phy[5] &= (u8)~PHY5_ISBR;
			if (data & PHY5_ISBR)
				fwc_start_bus_reset();
			break;
		default:
			break;
	}
}

static void fwc_phy_access(u32 value)
{
	const u32 reg = (value >> 24) & 0xf;
	if (value & PHYACC_WRITE)
	{
		FWC_REG(FWC_PHYACC) = value & ~(PHYACC_WRITE | PHYACC_READ);
		fwc_phy_write(reg, (u8)(value >> 16));
	}
	else if (value & PHYACC_READ)
	{
		FWC_REG(FWC_PHYACC) = (value & ~(PHYACC_READ | 0xfffu)) | (reg << 8) | fwc_phy_read(reg);
		fwc_raise(INTR0_PHYRRX, 0);
	}
	else
		FWC_REG(FWC_PHYACC) = value;
}

/* ---- power --------------------------------------------------------- */

void fw_cable_open(void)
{
	memset(&fwc, 0, sizeof(fwc));
	fwc.self = -1;
	fw_cable_power_on();
}

/* The registers and FIFOs as at power-on, the cable and what is on its way
 * over it as they are. */
void fw_cable_power_on(void)
{
	u32 i, kept = 0;

	memset(fwc.regs, 0, sizeof(fwc.regs));
	memset(fwc.phy, 0, sizeof(fwc.phy));
	memset(fwc.phy_vendor, 0, sizeof(fwc.phy_vendor));
	memset(&fwc.pht, 0, sizeof(fwc.pht));
	fwc_fifo_clear(&fwc.ubuf_rx);
	fwc_fifo_clear(&fwc.ubuf_tx);
	fwc_fifo_clear(&fwc.dbuf0_rx);
	fwc_fifo_clear(&fwc.dbuf1_rx);
	fwc_fifo_clear(&fwc.dbuf0_tx);
	fwc_fifo_clear(&fwc.dbuf1_tx);

	/* The PHY has done a bus reset of its own by now: the node has an ID,
	 * and Sony's driver waits for the bit that says so. */
	FWC_REG(FWC_NODEID) = NODEID_BUS | NODEID_VALID;
	FWC_REG(FWC_POWER)  = 0x10000001u;
	fwc.phy_id          = 0;
	fwc.root            = 1;
	fwc.id_valid        = 1;
	fwc.phy[0]          = 0x03; /* node 0, root, powered     */
	fwc.phy[1]          = 0x3f; /* gap count                 */
	fwc.phy[2]          = 0xe2; /* extended map, two ports   */
	fwc.phy[3]          = 0x40; /* S400                      */
	fwc.phy_vendor[0]   = 0x01; /* 1394a                     */
	fwc.phy_vendor[2]   = 0x08; /* vendor 0x080046, Sony     */
	fwc.phy_vendor[4]   = 0x46;
	fwc.cycle_base      = 0;
	fwc.next_second     = FWC_NEVER;

	/* What the controller itself had pending is gone; what the others sent
	 * still lands. */
	for (i = 0; i < FWC_EVENTS; i++)
	{
		const u32 slot = i < fwc.events ? fwc.order[i] : 0;
		if (i < fwc.events && (fwc.event[slot].type == FWC_EV_PACKET
				|| fwc.event[slot].type == FWC_EV_PEER_STATE))
			fwc.order[kept++] = slot;
	}
	fwc.events    = kept;
	fwc.turn_last = 0;
	fwc.turn_next = 1;
	for (i = 0; i < kept; i++)
		fwc.event[fwc.order[i]].turn = 0;
	for (i = 0; i < FWC_EVENTS; i++)
	{
		u32 j;
		for (j = 0; j < fwc.events && fwc.order[j] != i; j++)
			;
		if (j == fwc.events)
			fwc.order[kept++] = i;
	}

	/* The others see this node's link go, and the bus reset with it. */
	if (fwc_cabled())
	{
		fwc_announce();
		fwc_start_bus_reset();
	}
}

void fw_cable_iop_reset(void)
{
	/* At once: how far the IOP may run is not known until the next
	 * retro_run has asked. */
	fw_bus_clock_restart();
	PSX_INT(IopEvt_FW, 16);
}

void fw_cable_dma(void)
{
	fwc_pht_step();
}

u32 fw_cable_id_salt(u32 number, u32 owner)
{
	/* The first place this console had when its ID was asked for: an ID
	 * does not change under a game that has read it. One on no cable yet,
	 * as before another console joins over a network, goes by its owner. */
	if (number)
		return number * 2654435761u;
	if (!fwc.id_place)
		fwc.id_place = fwc_cabled() ? (u32)fwc.self + 1 : owner ? owner | 0x100u : 0;
	return fwc.id_place * 2654435761u;
}

/* ---- register access ----------------------------------------------- */

u32 fw_cable_peek32(u32 offset)
{
	return offset < FWC_REG_BYTES ? FWC_REG(offset) : 0;
}

u32 fw_cable_read32(u32 offset)
{
	if (offset >= FWC_REG_BYTES)
		return 0;
	switch (offset)
	{
		case FWC_CYCLETIME:
			return fwc_cycle_time();
		case FWC_CTRL0:
			return FWC_REG(FWC_CTRL0) | (fwc.id_valid && fwc.root ? CTRL0_ROOT : 0);
		case FWC_CTRL2:
			return FWC_REG(FWC_CTRL2) | CTRL2_SOK;
		/* A driver that polls sees what has landed by now. */
		case FWC_UBUF_RX:
			fwc_run();
			return fwc_fifo_pop(&fwc.ubuf_rx);
		case FWC_UBUF_RXLEVEL:
			fwc_run();
			return fwc.ubuf_rx.count;
		case FWC_INTR0:
		case FWC_INTR1:
		case FWC_INTR2:
			fwc_run();
			break;
		/* Bytes received in 28:16, to send in 12:0. */
		case FWC_DBUF0_LEVEL:
			return ((fwc.dbuf0_rx.count * 4) << 16) | (fwc.dbuf0_tx.count * 4);
		case FWC_DBUF1_LEVEL:
			return ((fwc.dbuf1_rx.count * 4) << 16) | (fwc.dbuf1_tx.count * 4);
		case FWC_DBUF0_RX:
			return fwc_fifo_pop(&fwc.dbuf0_rx);
		case FWC_DBUF1_RX:
			return fwc_fifo_pop(&fwc.dbuf1_rx);
		default:
			break;
	}
	return FWC_REG(offset);
}

void fw_cable_write32(u32 offset, u32 value)
{
	u32 was;
	if (offset >= FWC_REG_BYTES)
		return;
	was = FWC_REG(offset);
	switch (offset)
	{
		case FWC_NODEID:
			/* The bus ID is the driver's; the physical ID and the bit that
			 * says it holds are the PHY's. Sony's driver writes them as
			 * zeros. */
			FWC_REG(offset) = (value & NODEID_BUS) | (was & ~NODEID_BUS);
			break;
		case FWC_CYCLETIME:
			fwc_set_cycle_time(value);
			fwc_schedule();
			break;
		case FWC_CTRL0:
			if (value & CTRL0_TXRST)
				fwc_fifo_clear(&fwc.ubuf_tx);
			if (value & CTRL0_RXRST)
				fwc_fifo_clear(&fwc.ubuf_rx);
			FWC_REG(offset) = value & ~(CTRL0_TXRST | CTRL0_RXRST | CTRL0_BUSIDRST | CTRL0_ROOT);
			if ((value & ~was) & CTRL0_CYCTMREN)
			{
				fwc_next_second();
				fwc_schedule();
			}
			break;
		case FWC_CTRL2:
			FWC_REG(offset) = value & 7;
			break;
		case FWC_PHYACC:
			fwc_phy_access(value);
			break;
		case FWC_INTR0:
		case FWC_INTR1:
		case FWC_INTR2:
			FWC_REG(offset) = was & ~value;
			break;
		case FWC_INTR0MASK:
		case FWC_INTR1MASK:
		case FWC_INTR2MASK:
			FWC_REG(offset) = value;
			if (value & ~was & FWC_REG(offset - 4))
				iopIntcIrq(24);
			break;
		case FWC_UBUF_TXNEXT:
			fwc_fifo_push(&fwc.ubuf_tx, value);
			break;
		case FWC_UBUF_TXLAST:
			fwc_fifo_push(&fwc.ubuf_tx, value);
			fwc_ubuf_transmit();
			break;
		case FWC_UBUF_TXCLEAR:
			fwc_fifo_clear(&fwc.ubuf_tx);
			break;
		case FWC_UBUF_RXCLEAR:
			fwc_fifo_clear(&fwc.ubuf_rx);
			break;
		case FWC_PHT0_CTRL:
			if (value & PHT_RST)
				fwc.pht.active = fwc.pht.waiting = 0;
			FWC_REG(offset) = value & ~(PHT_RST | PHT_PSTK | PHT_PRBR | PHT_STATUS);
			if (!(value & PHT_RST) && (value & (PHT_EWREQ | PHT_ERREQ)))
				fwc_pht_start(value);
			break;
		case FWC_PHT1_CTRL:
			was = fwc_pht1_receives();
			FWC_REG(offset) = value & ~PHT_RST;
			if (value & PHT_RST)
			{
				fwc_fifo_clear(&fwc.dbuf1_rx);
				fwc_fifo_clear(&fwc.dbuf1_tx);
			}
			/* The others tell the ack of their writes from it. */
			if (fwc_pht1_receives() != was)
				fwc_announce();
			break;
		case FWC_DBUF0_TX:
			fwc_fifo_push(&fwc.dbuf0_tx, value);
			fwc_pht_step();
			break;
		case FWC_DBUF0_LEVEL:
			if (value & DBUF_RESET_RX)
				fwc_fifo_clear(&fwc.dbuf0_rx);
			if (value & DBUF_RESET_TX)
				fwc_fifo_clear(&fwc.dbuf0_tx);
			break;
		case FWC_DBUF1_LEVEL:
			if (value & DBUF_RESET_RX)
				fwc_fifo_clear(&fwc.dbuf1_rx);
			if (value & DBUF_RESET_TX)
				fwc_fifo_clear(&fwc.dbuf1_tx);
			break;
		case FWC_DBUF1_TX:
			fwc_dbuf1_transmit(value);
			break;
		case FWC_POWER:
			break;
		default:
			FWC_REG(offset) = value;
			break;
	}
}

/* ---- savestate ----------------------------------------------------- */

/* The controller as it stands. Its ticks are the bus's, which is saved
 * with it (fw_bus.c). */
size_t fw_cable_state_size(void)
{
	return sizeof(fwc);
}

void fw_cable_state_write(u8* dst)
{
	memcpy(dst, &fwc, sizeof(fwc));
}

/* A word of a state, whose buffer is aligned to nothing. */
static u32 fwc_saved(const u8* src, size_t offset)
{
	u32 v;
	memcpy(&v, src + offset, 4);
	return v;
}
#define FWC_SAVED(member) fwc_saved(src, offsetof(fwc_state, member))

int fw_cable_state_check(const u8* src)
{
	static const size_t fifos[6] = {
		offsetof(fwc_state, ubuf_rx), offsetof(fwc_state, ubuf_tx), offsetof(fwc_state, dbuf0_rx),
		offsetof(fwc_state, dbuf1_rx), offsetof(fwc_state, dbuf0_tx),
		offsetof(fwc_state, dbuf1_tx)
	};
	const u32 events = FWC_SAVED(events);
	const u32 nodes  = FWC_SAVED(nodes);
	const s32 self   = (s32)FWC_SAVED(self);
	u8 seen[FWC_EVENTS];
	u32 i;

	for (i = 0; i < 6; i++)
		if (fwc_saved(src, fifos[i] + offsetof(fwc_fifo, head)) >= FWC_FIFO_QUADS
			|| fwc_saved(src, fifos[i] + offsetof(fwc_fifo, count)) > FWC_FIFO_QUADS)
			return 0;
	if (events > FWC_EVENTS || nodes > FWC_NODES || self < -1 || (self >= 0 && (u32)self >= nodes)
		|| FWC_SAVED(pht.sent_bytes) > 0xffff || FWC_SAVED(phy_id) > FWC_NODES)
		return 0;
	memset(seen, 0, sizeof(seen));
	for (i = 0; i < FWC_EVENTS; i++)
	{
		const u32 slot = fwc_saved(src, offsetof(fwc_state, order) + i * 4);
		const size_t at = offsetof(fwc_state, event) + (size_t)slot * sizeof(fwc_event);
		if (slot >= FWC_EVENTS || seen[slot])
			return 0;
		seen[slot] = 1;
		if (i < events && (fwc_saved(src, at + offsetof(fwc_event, quads)) > FWC_PACKET_QUADS
				|| (fwc_saved(src, at + offsetof(fwc_event, type)) == FWC_EV_PEER_STATE
					&& fwc_saved(src, at + offsetof(fwc_event, arg)) > FWC_NODES)))
			return 0;
	}
	return 1;
}

void fw_cable_state_read(const u8* src)
{
	memcpy(&fwc, src, sizeof(fwc));
}
