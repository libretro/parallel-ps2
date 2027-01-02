/* The PS1 GPU's DMA channel as the PGIF carries it (pcsx2/ps2/pgif.c,
 * linked whole): a PS1 program's block transfer to the GPU, which the
 * PS1 driver on the EE drains through the data FIFO, and one back.
 *
 *   - a transfer of block_size words block_amount times hands over
 *     every one of them, in order, and ends with the channel idle;
 *   - an amount of 0 is 0x10000 blocks, and in sync mode 0 the low half
 *     of BCR is the word count on its own;
 *   - a transfer from the GPU stores what the driver writes to the FIFO.
 *
 * For a while a transfer moved block_amount words whatever the block
 * size: an image sent in 16-word blocks arrived a sixteenth long, and
 * the PS1 driver waited for the rest of it for good -- the PS1 logo
 * half drawn, and no game after it.
 * C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common.h"
#include "R5900.h"
#include "IopMem.h"
#include "ps2/pgif.h"
#include "ps2/pgifio.h"

PCSX2_ALIGN(__pagealignsize) u8 eeHw[PS2MEM_HARDWARE];
PCSX2_ALIGN(__pagealignsize) u8 iopHw[PS2MEM_IOP_HARDWARE];
PCSX2_ALIGN(16) cpuRegisters cpuRegs;

#define RAM_WORDS 0x80000u /* 2 MB */
static u32 ram[RAM_WORDS];
static const uptr no_lut[0x2000];
const uptr* psxMemRLUT = no_lut; /* every read goes the slow way, to ram */
u32 iopMemRead32_slow(u32 mem) { return ram[(mem & 0x1fffff) >> 2]; }
void iopMemWrite32(u32 mem, u32 value) { ram[(mem & 0x1fffff) >> 2] = value; }

static int dma_irqs;
void psxDmaInterrupt(int n) { if (n == 2) dma_irqs++; }
void hwIntcIrq(int n) { (void)n; }
void iopIntcIrq(uint n) { (void)n; }

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL: %s\n", what); fails++; } } while (0)

/* The driver's side: ready for data, then quadwords out of the FIFO
 * for as long as it reports any */
static u32 drain(u32* out, u32 max)
{
	u32 n = 0;
	for (;;)
	{
		u32 q[4];
		u32 i, have;
		PGIFw(PGIF_CTRL, PGIFr(PGIF_CTRL) | 0x8);
		have = (PGIFr(PGIF_CTRL) >> 8) & 0x1f;
		if (!have)
			break;
		if (have >= 4)
		{
			PGIFrQword(PGPU_DAT_FIFO, q);
			for (i = 0; i < 4 && n < max; i++)
				out[n++] = q[i];
		}
		else
		{
			for (i = 0; i < have && n < max; i++)
				out[n++] = PGIFr(PGPU_DAT_FIFO);
		}
		if (n >= max)
			break;
	}
	return n;
}

static void to_gpu(u32 bcr, u32 tsm, u32 want, const char* what)
{
	static u32 out[0x12000];
	u32 i, n, ok = 1;
	char msg[160];

	pgifInit();
	for (i = 0; i < RAM_WORDS; i++)
		ram[i] = 0xC0DE0000u + i;
	psxDma2GpuW(PGPU_DMA_MADR, 0x00010000);
	psxDma2GpuW(PGPU_DMA_BCR, bcr);
	psxDma2GpuW(PGPU_DMA_CHCR, 0x01000001u | (tsm << 9)); /* to the GPU, start */
	n = drain(out, 0x12000);
	for (i = 0; i < n && i < want; i++)
		ok &= out[i] == 0xC0DE0000u + 0x4000u + i;
	sprintf(msg, "%s: %u words handed over, %u sent", what, (unsigned)n, (unsigned)want);
	CHECK(n == want && ok, msg);
	sprintf(msg, "%s: the channel is idle after it", what);
	CHECK(!(psxDma2GpuR(PGPU_DMA_CHCR) & 0x01000000u), msg);
}

int main(void)
{
	u32 i, ok = 1;

	printf("pgif\n");
	to_gpu(16u | (20u << 16), 1, 320, "a line of 640 pixels, 20 blocks of 16 words");
	to_gpu(1u | (7u << 16), 1, 7, "7 blocks of one word");
	to_gpu(16u | (1u << 16), 1, 16, "one block of 16 words");
	to_gpu(1u, 1, 0x10000, "an amount of 0: 0x10000 blocks of one word");
	to_gpu(0x123u, 0, 0x123, "sync mode 0: the count alone");

	/* A savestate in the middle of a transfer to the GPU: the words
	 * waiting and the channel's progress come back with it, so the rest
	 * arrives as it would have - into a machine that has since been
	 * reset and has sent something else. (The registers are in the EE's
	 * and the IOP's hardware memory, which a state has: kept here too.) */
	{
		static u8 room[PGIF_STATE_SIZE + 64], again[PGIF_STATE_SIZE + 64];
		static u8 ee_hw[sizeof(eeHw)], iop_hw[sizeof(iopHw)];
		static u32 first[400], rest_a[400], rest_b[400];
		u32 n0, na, nb, same = 1;

		pgifInit();
		for (i = 0; i < RAM_WORDS; i++)
			ram[i] = 0xC0DE0000u + i;
		psxDma2GpuW(PGPU_DMA_MADR, 0x00010000);
		psxDma2GpuW(PGPU_DMA_BCR, 16u | (20u << 16));
		psxDma2GpuW(PGPU_DMA_CHCR, 0x01000001u | (1u << 9));
		n0 = drain(first, 100);
		memset(room, 0x5a, sizeof(room));
		pgifStateSave(room + 32);
		memcpy(ee_hw, eeHw, sizeof(eeHw));
		memcpy(iop_hw, iopHw, sizeof(iopHw));
		for (i = 0; i < 32; i++)
			CHECK(room[i] == 0x5a && room[32 + PGIF_STATE_SIZE + i] == 0x5a, "a save wrote outside its room");
		na = drain(rest_a, 400);

		pgifInit();
		psxDma2GpuW(PGPU_DMA_MADR, 0x00030000);
		psxDma2GpuW(PGPU_DMA_BCR, 16u | (3u << 16));
		psxDma2GpuW(PGPU_DMA_CHCR, 0x01000001u | (1u << 9));
		drain(rest_b, 10);

		memcpy(eeHw, ee_hw, sizeof(eeHw));
		memcpy(iopHw, iop_hw, sizeof(iopHw));
		pgifStateLoad(room + 32);
		memset(again, 0x5a, sizeof(again));
		pgifStateSave(again + 32);
		CHECK(!memcmp(room, again, sizeof(room)), "a save of a loaded state is not the state");
		nb = drain(rest_b, 400);
		for (i = 0; i < na && i < nb; i++)
			same &= rest_a[i] == rest_b[i];
		CHECK(n0 >= 100 && n0 + na == 320 && nb == na && same, "the rest of a transfer differs after a save and a load");
		CHECK(!(psxDma2GpuR(PGPU_DMA_CHCR) & 0x01000000u), "after a load: the channel is idle when the transfer ends");
	}

	/* back from the GPU: the driver writes quadwords, the channel stores them */
	pgifInit();
	memset(ram, 0, sizeof(ram));
	psxDma2GpuW(PGPU_DMA_MADR, 0x00020000);
	psxDma2GpuW(PGPU_DMA_BCR, 16u | (4u << 16));
	psxDma2GpuW(PGPU_DMA_CHCR, 0x01000000u | (1u << 9)); /* from the GPU, start */
	for (i = 0; i < 64; i += 4)
	{
		u32 q[4];
		q[0] = 0xFEED0000u + i; q[1] = q[0] + 1; q[2] = q[0] + 2; q[3] = q[0] + 3;
		CHECK(psxDma2GpuR(PGPU_DMA_CHCR) & 0x01000000u, "from the GPU: busy until the last word");
		PGIFwQword(PGPU_DAT_FIFO, q);
	}
	for (i = 0; i < 64; i++)
		ok &= ram[0x8000 + i] == 0xFEED0000u + i;
	CHECK(ok && ram[0x8000 + 64] == 0, "from the GPU: 4 blocks of 16 words stored, and no more");
	CHECK(!(psxDma2GpuR(PGPU_DMA_CHCR) & 0x01000000u), "from the GPU: the channel is idle after it");

	if (fails)
	{
		printf("pgif: %d FAILED\n", fails);
		return 1;
	}
	printf("pgif: ok\n");
	return 0;
}
