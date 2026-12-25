/* The IOP's half of the i.LINK test image: a driver for the controller,
 * worked as Sony's works it (interrupts, self-IDs from DBUF0, quadlet
 * requests through the UBUF, block writes out of PHT0 and into PHT1), and
 * a round of traffic with every other console on the cable after each bus
 * reset. Runs from ROM; what it finds out is left in IOP RAM at RESULTS,
 * from where the EE's half copies it to main RAM.
 *
 * A round: read the first quadlet of every other node's configuration ROM
 * until it answers, write it GUEST_BLOCKS blocks of 512 bytes, then a
 * quadlet that says so, and take the same from it, checking every word.
 *
 * With GUEST_DMA the blocks go as the ps2sdk's iLinkman moves them: out of
 * RAM by DMA channel 13, and into the other's RAM by its channel 15,
 * which tells the IOP nothing; they are checked there after the quadlet.
 * Then the other's own blocks are read back out of its RAM by PHT0. */

typedef unsigned int  u32;
typedef unsigned char u8;

#define RESULTS       ((volatile u32*)0xa0010000)
enum
{
	R_MAGIC, R_ROUNDS, R_ERRORS, R_NODES, R_NODE, R_BLOCKS, R_RESETS, R_SECONDS,
	R_ID0, R_ID1, R_ACKMISS, R_WHERE, R_COUNT
};
#define GUEST_MAGIC   0x4b4e4c49u
#define GUEST_BLOCKS  200u
#define BLOCK_WORDS   128u
#define MAX_NODES     4u

#define FW(off)       (*(volatile u32*)(0xbf808400 + (off)))
#define I_STAT        (*(volatile u32*)0xbf801070)
#define I_MASK        (*(volatile u32*)0xbf801074)
#define I_CTRL        (*(volatile u32*)0xbf801078)
#define FW_IRQ        (1u << 24)
#define CD(off)       (*(volatile u8*)(0xbf402000 + (off)))

static volatile u32* const res = RESULTS;

#ifdef GUEST_DMA
#define DMAC(reg)     (*(volatile u32*)(0xbf800000 + (reg)))
/* The blocks from each node, and the ones this one lends out to read. */
#define INBOX(from)   ((volatile u32*)(0xa0040000 + (from) * 0x20000))
#define LENT          0x000c0000u
#define LENT_BLOCKS   8u
#endif

/* In RAM, zeroed by start.S. */
extern struct
{
	volatile u32 generation, nodes, node, selfids;
	volatile u32 sent, acked, missed, response, response_value, response_code;
	volatile u32 pht_done, pht_failed;
	volatile u32 got[MAX_NODES];      /* blocks from each node this generation  */
	volatile u32 finished[MAX_NODES]; /* and whether it has said that was all   */
	volatile u32 read_ok, read_bad;
	u32 block[BLOCK_WORDS];
} g;

static void fail(u32 where)
{
	res[R_ERRORS]++;
	if (!res[R_WHERE])
		res[R_WHERE] = where;
}

static u32 pattern(u32 from, u32 to, u32 block, u32 word)
{
	u32 v = (from << 28) ^ (to << 24) ^ (block << 12) ^ word ^ 0x5a5a0000u;
	v ^= v << 13;
	v ^= v >> 17;
	return v ^ (v << 5);
}

static u32 phy_read(u32 reg)
{
	FW(0x14) = 0x80000000u | (reg << 24);
	while (FW(0x14) & 0xc0000000u)
		;
	return FW(0x14) & 0xff;
}

static void phy_write(u32 reg, u32 v)
{
	FW(0x14) = 0x40000000u | (reg << 24) | (v << 16);
	while (FW(0x14) & 0xc0000000u)
		;
}

static void arm_phts(void)
{
	FW(0x80)  = 1u << 21;
	FW(0x100) = 1u << 21;
	FW(0x84)  = 0x320;
#ifdef GUEST_DMA
	DMAC(0x158c) = 0;
	DMAC(0x15cc) = 0x80000200u;            /* 15: responds by itself */
	DMAC(0x15d4) = DMAC(0x15dc) = 0x800;
	DMAC(0x15d8) = DMAC(0x15e0) = 0x200000;
	FW(0xb8)  = FW(0x138) = 0x001d0000u;   /* little endian, on      */
#endif
	FW(0x100) = 0x00401000u;
}

/* A packet of the UBUF: each quadlet but the last to 0x40. */
static void ubuf_send(const u32* q, u32 n)
{
	u32 i;
	for (i = 0; i + 1 < n; i++)
		FW(0x40) = q[i];
	FW(0x44) = q[n - 1];
}

static void respond(u32 header, u32 source, u32 value)
{
	const u32 tcode = (header >> 4) & 0xf;
	u32 q[4];
	q[0] = (header & 0xfc00u) | (1u << 8) | ((tcode == 4 ? 6u : 2u) << 4);
	q[1] = source & 0xffff0000u;
	q[2] = 0;
	q[3] = value;
	ubuf_send(q, tcode == 4 ? 4 : 3);
}

static void ubuf_packet(void)
{
	u32 q[4], n = 0;
	const u32 header = FW(0x50);
	const u32 tcode  = (header >> 4) & 0xf;
	u32 from;

	while (n < 3 && !(tcode == 2 && n == 2))
		if (tcode == 4 && n == 2)
			break;
		else
			q[n++] = FW(0x50);
	(void)FW(0x50); /* the speed, or a block's first word */
	from = (q[0] >> 16) & 0x3f;
	switch (tcode)
	{
		case 0: /* write quadlet: the source has sent all its blocks */
			if (from >= MAX_NODES || q[2] != GUEST_BLOCKS)
				fail(0x100);
			else
				g.finished[from] = 1;
			respond(header, q[0], 0);
			break;
		case 4: /* read quadlet */
			respond(header, q[0], q[1] == 0xf0000400u ? 0x31333934u : 0);
			break;
		case 2:
		case 6:
			g.response_code  = (q[0] >> 12) & 0xf;
			g.response_value = q[2];
			g.response++;
			break;
#ifdef GUEST_DMA
		case 7: /* a block read: q has the length and the first word is next */
		{
			const u32 block = g.response_code;
			u32 i, bad = 0;
			(void)q;
			for (i = 1; i < BLOCK_WORDS; i++)
				if (FW(0x50) != pattern(from, 15, block, i))
					bad = 1;
			(void)FW(0x50);
			if (bad)
				g.read_bad++;
			else
				g.read_ok++;
			break;
		}
#endif
		default:
			fail(0x101);
			break;
	}
}

static void dbuf1_packets(void)
{
	while ((FW(0x140) >> 16) & 0x1fff)
	{
		const u32 header = FW(0x148);
		const u32 source = FW(0x148);
		const u32 offset = FW(0x148);
		const u32 words  = FW(0x148) >> 18;
		const u32 from   = (source >> 16) & 0x3f;
		const u32 block  = offset >> 9;
		u32 i, bad = 0;
		if (((header >> 4) & 0xf) != 1 || words != BLOCK_WORDS || from >= MAX_NODES)
			fail(0x200);
		for (i = 0; i < words; i++)
			if (FW(0x148) != pattern(from, g.node, block, i))
				bad = 1;
		(void)FW(0x148);
		if (bad)
			fail(0x201);
		if (from < MAX_NODES)
		{
			if (block != g.got[from])
				fail(0x202);
			g.got[from] = block + 1;
		}
		res[R_BLOCKS]++;
	}
}

static void dbuf0_self_ids(void)
{
	u32 nodes = 0, v = 0;
	while ((FW(0xc0) >> 16) & 0x1fff)
	{
		v = FW(0xc8);
		if (v == 0xe1)
			nodes = 0;
		else if ((v >> 30) == 2)
			nodes++;
	}
	if (v != 1 || !(FW(0x00) & 1))
		fail(0x300);
	g.node  = (FW(0x00) >> 16) & 0x3f;
	g.nodes = nodes;
	if (((FW(0x08) >> 19) & 1) != (g.node == nodes - 1))
		fail(0x301);
	res[R_NODES] = nodes;
	res[R_NODE]  = g.node;
	g.selfids++;
}

void guest_interrupt(void)
{
	I_STAT = ~FW_IRQ;
	for (;;)
	{
		const u32 i0 = FW(0x20) & FW(0x24);
		const u32 i1 = FW(0x28) & FW(0x2c);
		if (!i0 && !i1)
			break;
		FW(0x20) = i0;
		FW(0x28) = i1;
		if (i0 & 0x20000000u) /* PhyRst */
		{
			u32 i;
			arm_phts();
			g.generation++;
			for (i = 0; i < MAX_NODES; i++)
				g.got[i] = g.finished[i] = 0;
			res[R_RESETS]++;
		}
		if (i0 & 0x00000001u) /* DRFR */
		{
			if ((FW(0xc0) >> 16) & 0x1fff)
				dbuf0_self_ids();
			dbuf1_packets();
		}
		if (i0 & 0x00400000u) /* URx */
			while (FW(0x54))
				ubuf_packet();
		if (i0 & 0x00000200u) /* PBCntR */
			g.pht_done++;
		if (i0 & 0x00000c00u) /* RetEx, STO */
			g.pht_failed++;
		if (i0 & 0x00002000u)
		{
			g.missed++;
			res[R_ACKMISS]++;
		}
		if (i0 & 0x00004000u)
			g.acked++;
		if (i0 & 0x00100000u)
			res[R_SECONDS]++;
		if (i1 & 0x00000002u) /* UTD */
			g.sent++;
	}
}

static void wait_loops(u32 n)
{
	volatile u32 i;
	for (i = 0; i < n; i++)
		;
}

/* Interrupts off and on around the UBUF, which the handler sends with too. */
static void irq_off(void)
{
	__asm__ volatile("mtc0 %0, $12" : : "r"(0x00400000u));
}
static void irq_on(void)
{
	__asm__ volatile("mtc0 %0, $12" : : "r"(0x00400401u));
}

/* A request, sent and answered; zero when it was missed, the bus was reset
 * or nothing came. */
static int request(u32 generation, const u32* q, u32 n)
{
	const u32 before = g.response;
	const u32 missed = g.missed;
	u32 spins;
	irq_off();
	ubuf_send(q, n);
	irq_on();
	for (spins = 0; spins < 200000; spins++)
	{
		if (g.response != before)
			return 1;
		if (g.missed != missed || g.generation != generation)
			return 0;
	}
	return 0;
}

static int write_block(u32 generation, u32 to, u32 block)
{
	const u32 done = g.pht_done, failed = g.pht_failed;
	u32 i, spins;
	for (i = 0; i < BLOCK_WORDS; i++)
		g.block[i] = pattern(g.node, to, block, i);
	irq_off();
	FW(0x88) = ((0xffc0u | to) << 16) | 0x0000u;
	FW(0x90) = (0x3fu << 19) | (2u << 16) | 512u;
#ifdef GUEST_DMA
	FW(0x8c) = ((u32)INBOX(g.node) & 0x1fffff) + (block << 9);
	FW(0xa4) = 1;
	FW(0x80) = 0x00110000u; /* EWREQ, EPCNT */
	DMAC(0x1580) = (u32)g.block & 0x1fffffff;
	DMAC(0x1584) = 512;
	DMAC(0x158c) = 0x01000200u;
#else
	FW(0x8c) = block << 9;
	FW(0xa4) = 512u;
	FW(0x80) = 0x00018000u; /* EWREQ, EBCNT */
	for (i = 0; i < BLOCK_WORDS; i++)
		FW(0xc4) = g.block[i];
#endif
	irq_on();
	for (spins = 0; spins < 200000; spins++)
	{
		if (g.pht_done != done)
			return 1;
		if (g.pht_failed != failed || g.generation != generation)
			return 0;
	}
	return 0;
}

#ifdef GUEST_DMA
/* The other's lent block out of its RAM. */
static int read_block(u32 generation, u32 to, u32 block)
{
	const u32 done = g.pht_done, failed = g.pht_failed, ok = g.read_ok, bad = g.read_bad;
	u32 spins;
	irq_off();
	g.response_code = block;
	FW(0x88) = (0xffc0u | to) << 16;
	FW(0x8c) = LENT + (block << 9);
	FW(0x90) = (0x3fu << 19) | (2u << 16) | 512u;
	FW(0xa4) = 1;
	FW(0x80) = 0x00120000u; /* ERREQ, EPCNT */
	irq_on();
	for (spins = 0; spins < 200000; spins++)
	{
		if (g.pht_done != done && g.read_ok != ok)
			return 1;
		if (g.pht_failed != failed || g.read_bad != bad || g.generation != generation)
			return 0;
	}
	return 0;
}

static void lend_blocks(void)
{
	volatile u32* lent = (volatile u32*)(0xa0000000u | LENT);
	u32 i;
	for (i = 0; i < LENT_BLOCKS * BLOCK_WORDS; i++)
		lent[i] = pattern(g.node, 15, i / BLOCK_WORDS, i % BLOCK_WORDS);
}

static void check_inbox(u32 from)
{
	u32 i;
	for (i = 0; i < GUEST_BLOCKS * BLOCK_WORDS; i++)
	{
		if (INBOX(from)[i] != pattern(from, g.node, i / BLOCK_WORDS, i % BLOCK_WORDS))
		{
			fail(0x500);
			return;
		}
		INBOX(from)[i] = 0;
	}
	res[R_BLOCKS] += GUEST_BLOCKS;
}
#endif

/* Zero when a bus reset ended it. */
static int round_of_traffic(u32 generation)
{
	const u32 nodes = g.nodes, self = g.node;
	u32 to, block, q[4];
#ifdef GUEST_DMA
	lend_blocks();
#endif

	for (to = 0; to < nodes; to++)
	{
		if (to == self)
			continue;
		for (;;)
		{
			q[0] = (2u << 16) | (1u << 10) | (1u << 8) | (4u << 4);
			q[1] = ((0xffc0u | to) << 16) | 0xffffu;
			q[2] = 0xf0000400u;
			if (request(generation, q, 3) && g.response_value == 0x31333934u)
				break;
			if (g.generation != generation)
				return 0;
			wait_loops(2000);
		}
	}
	/* A node that is not there. */
	block = g.missed;
	q[0]  = (2u << 16) | (1u << 10) | (1u << 8) | (4u << 4);
	q[1]  = ((0xffc0u | nodes) << 16) | 0xffffu;
	q[2]  = 0xf0000400u;
	if (request(generation, q, 3))
		fail(0x400);
	if (g.generation != generation)
		return 0;
	if (g.missed != block + 1)
		fail(0x401);

	for (block = 0; block < GUEST_BLOCKS; block++)
		for (to = 0; to < nodes; to++)
			if (to != self && !write_block(generation, to, block))
			{
				if (g.generation != generation)
					return 0;
				fail(0x402);
				return 0;
			}
#ifdef GUEST_DMA
	for (block = 0; block < LENT_BLOCKS; block++)
		for (to = 0; to < nodes; to++)
			if (to != self && !read_block(generation, to, block))
			{
				if (g.generation == generation)
					fail(0x501);
				return 0;
			}
#endif
	for (to = 0; to < nodes; to++)
	{
		if (to == self)
			continue;
		q[0] = (2u << 16) | (2u << 10) | (1u << 8);
		q[1] = ((0xffc0u | to) << 16) | 0xffffu;
		q[2] = 0x1000u;
		q[3] = GUEST_BLOCKS;
		if (!request(generation, q, 4) || g.response_code)
		{
			if (g.generation == generation)
				fail(0x403);
			return 0;
		}
	}
	for (to = 0; to < nodes; to++)
	{
		if (to == self)
			continue;
		while (!g.finished[to])
			if (g.generation != generation)
				return 0;
#ifdef GUEST_DMA
		check_inbox(to);
#else
		if (g.got[to] != GUEST_BLOCKS)
			fail(0x404);
#endif
	}
	return 1;
}

/* sceCdRI: the console's i.LINK ID. */
static void read_id(void)
{
	u8 id[9];
	u32 i;
	CD(0x16) = 0x12;
	while (CD(0x17) & 0x80)
		;
	for (i = 0; i < 9; i++)
		id[i] = CD(0x18);
	res[R_ID0] = id[1] | (id[2] << 8) | (id[3] << 16) | ((u32)id[4] << 24);
	res[R_ID1] = id[5] | (id[6] << 8) | (id[7] << 16) | ((u32)id[8] << 24);
}

void guest_main(void)
{
	u32 played = 0;
	u32 i;

	for (i = 0; i < R_COUNT; i++)
		res[i] = 0;
	res[R_MAGIC] = GUEST_MAGIC;
	/* Some frames for the cable to be seen, as a BIOS takes far more. */
	wait_loops(200000);
	read_id();

	FW(0x24) = FW(0x2c) = FW(0x34) = 0;
	FW(0x20) = FW(0x28) = FW(0x30) = 0xffffffffu;
	FW(0x10) = 2;
	while (!(FW(0x10) & 8))
		;
	while (!(FW(0x00) & 1))
		;
	FW(0x08) = 0x83200000u | (0xfu << 12); /* resets, RcvSelfID, CycTmrEn */
	FW(0x48) = FW(0x4c) = 0;
	FW(0xc0) = FW(0x140) = 0x80008000u;
	arm_phts();
	phy_write(5, phy_read(5) | 3);
	FW(0x20) = 0xffffffffu;
	FW(0x24) = 0x20000000u | 0x00400000u | 0x00100000u | 0x00006000u | 0x00000e01u;
	FW(0x2c) = 2;
	I_MASK = FW_IRQ;
	I_CTRL = 1;
	irq_on();
	FW(0x08) |= 0x0c000000u;               /* TxEn, RxEn */
	irq_off();
	phy_write(4, phy_read(4) | 0x80);      /* the link is up: a bus reset */
	irq_on();

	for (;;)
	{
		const u32 generation = g.generation;
		if (generation == played || g.selfids < 1 || g.nodes < 2 || !(FW(0x00) & 1))
			continue;
		wait_loops(3000); /* the self-IDs */
		if (generation != g.generation)
			continue;
		if (round_of_traffic(generation))
		{
			res[R_ROUNDS]++;
			played = generation;
		}
	}
}
