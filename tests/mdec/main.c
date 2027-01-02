/* The PS1 movie decoder in a savestate (pcsx2/Mdec.c, linked whole). A
 * game loads the decoder's quantisation tables once and decodes a whole
 * movie with them, and a frame is a stream taken by one DMA and decoded
 * a strip at a time by others, so a state taken during a movie has to
 * carry both:
 *
 *   - a frame decoded half before a save and half after a reset and a
 *     load is the frame decoded in one go, in 15-bit and in 24-bit;
 *   - without the load it is not (the tables are what was missing);
 *   - the status register reads the same after the load;
 *   - a save of a loaded state is the state, byte for byte, and a save
 *     writes every byte of its room and none outside it;
 *   - a stream longer than the room is kept as far as the room goes;
 *   - a reset machine saves the same bytes every time.
 * C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common.h"
#include "IopHw.h"
#include "IopMem.h"
#include "Mdec.h"

/* ---- what Mdec.c reaches ---- */
PCSX2_ALIGN(__pagealignsize) u8 iopHw[PS2MEM_IOP_HARDWARE];
#define RAM_WORDS 0x80000u
static u32 ram[RAM_WORDS];
static uptr no_pages[0x20000];
const uptr* psxMemRLUT = no_pages;
u32 iopMemRead32_slow(u32 mem) { return ram[((mem & 0x1fffffu) >> 2) % RAM_WORDS]; }
void iopMemWrite32(u32 mem, u32 value) { ram[((mem & 0x1fffffu) >> 2) % RAM_WORDS] = value; }
static unsigned dma_ends;
void psxDmaInterrupt(int n) { (void)n; dma_ends++; }

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("  FAIL: %s\n", what); fails++; } } while (0)

static u32 rng_state;
static u32 rng(void)
{
	rng_state = rng_state * 1664525u + 1013904223u;
	return rng_state >> 8;
}

#define IN_AT   0x1000u   /* where a stream lies in IOP memory */
#define OUT_AT  0x100000u /* where a strip is decoded to */
#define MBS     8u        /* macroblocks in a frame */

/* the tables: 64 luma bytes, 64 chroma bytes */
static void load_tables(u32 seed)
{
	u8 q[128];
	u32 i;
	rng_state = seed;
	for (i = 0; i < 128; i++)
		q[i] = (u8)(2u + rng() % 30u);
	memcpy(&ram[IN_AT >> 2], q, sizeof(q));
	mdecWrite0(0x40000001);
	psxDma0(IN_AT, (1u << 16) | 32u, 0x01000201);
}

/* a frame's stream: six blocks a macroblock, each a quantiser scale and
 * DC, a few run/level codes and the end code; its length in words */
static u32 load_stream(u32 seed, u32 depth)
{
	u16* const rl = (u16*)&ram[IN_AT >> 2];
	u32 n = 0, mb, b, k, words;
	rng_state = seed;
	for (mb = 0; mb < MBS; mb++)
		for (b = 0; b < 6; b++)
		{
			const u32 codes = 1u + rng() % 6u;
			rl[n++] = (u16)(((1u + rng() % 8u) << 10) | (rng() & 0x3ffu));
			for (k = 0; k < codes; k++)
				rl[n++] = (u16)(((rng() % 4u) << 10) | ((rng() % 61u + 994u) & 0x3ffu));
			rl[n++] = 0xfe00;
		}
	if (n & 1u)
		rl[n++] = 0xfe00;
	words = n / 2u;
	mdecWrite0((depth << 27) | 0x30000000u | words);
	psxDma0(IN_AT, (1u << 16) | words, 0x01000201);
	return words;
}

/* a strip of @mbs macroblocks decoded to OUT_AT; its words */
static u32 strip(u32 depth, u32 mbs)
{
	const u32 words = mbs * (depth == 2u ? 192u : 128u);
	memset(&ram[OUT_AT >> 2], 0xee, words * 4u);
	psxDma1(OUT_AT, (1u << 16) | words, 0x01000200);
	return words;
}

static u8 state[MDEC_STATE_SIZE + 64], again[MDEC_STATE_SIZE + 64];
static void save_to(u8* room)
{
	u32 i;
	memset(room, 0x5a, MDEC_STATE_SIZE + 64);
	mdecStateSave(room + 32);
	for (i = 0; i < 32; i++)
		CHECK(room[i] == 0x5a && room[32 + MDEC_STATE_SIZE + i] == 0x5a, "a save wrote outside its room");
}

static void frame_case(u32 depth)
{
	static u32 whole[MBS * 192u], half[MBS * 192u];
	u32 first, second, status;

	/* in one go, as two strips */
	mdecInit();
	load_tables(11);
	load_stream(23, depth);
	first = strip(depth, MBS / 2u);
	memcpy(whole, &ram[OUT_AT >> 2], first * 4u);
	second = strip(depth, MBS / 2u);
	memcpy(whole + first, &ram[OUT_AT >> 2], second * 4u);

	/* half, a save, another movie's tables and stream, a reset, the load,
	 * the other half */
	mdecInit();
	load_tables(11);
	load_stream(23, depth);
	strip(depth, MBS / 2u);
	status = mdecRead1();
	save_to(state);
	load_tables(97);
	load_stream(5, depth == 2u ? 3u : 2u);
	strip(depth == 2u ? 3u : 2u, 2u);
	mdecInit();
	mdecStateLoad(state + 32);
	CHECK(mdecRead1() == status, "the status register differs after the load");
	save_to(again);
	CHECK(!memcmp(state, again, sizeof(state)), "a save of a loaded state is not the state");
	strip(depth, MBS / 2u);
	memcpy(half, &ram[OUT_AT >> 2], second * 4u);
	CHECK(!memcmp(half, whole + first, second * 4u), "the second half differs after a save and a load");

	/* (and without the load, it is not the frame: the tables were it) */
	mdecInit();
	load_stream(23, depth);
	strip(depth, MBS / 2u);
	strip(depth, MBS / 2u);
	CHECK(memcmp(&ram[OUT_AT >> 2], whole + first, second * 4u) != 0, "the tables make no difference to this stream");
}

int main(void)
{
	u32 i;

	frame_case(3u);
	frame_case(2u);

	/* a reset machine: the same bytes, and all of them written */
	mdecInit();
	save_to(state);
	load_tables(3);
	load_stream(9, 3u);
	mdecInit();
	save_to(again);
	CHECK(!memcmp(state + 32, again + 32, MDEC_STATE_WORDS * 4u + MDEC_STATE_QUANT), "two reset machines differ");

	/* a stream longer than the room: kept as far as it goes, and loaded */
	mdecInit();
	for (i = 0; i < MDEC_STATE_STREAM_WORDS + 4096u; i++)
		ram[(IN_AT >> 2) + i] = 0xfe00fe00u ^ (i << 1);
	mdecWrite0(0x38000000u | 0xffffu);
	psxDma0(IN_AT, (1u << 16) | (MDEC_STATE_STREAM_WORDS + 4096u), 0x01000201);
	save_to(state);
	CHECK(!memcmp(state + 32 + MDEC_STATE_WORDS * 4u + MDEC_STATE_QUANT, &ram[IN_AT >> 2], MDEC_STATE_STREAM_WORDS * 4u),
		"a long stream is not kept to the room's end");
	mdecInit();
	mdecStateLoad(state + 32);
	save_to(again);
	CHECK(!memcmp(state, again, sizeof(state)), "a long stream's state is not stable");

	printf("mdec: %s (%u DMAs)\n", fails ? "FAIL" : "ok", dma_ends);
	return fails != 0;
}
