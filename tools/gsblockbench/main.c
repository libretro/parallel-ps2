/* Times gs_block.h's palette expansions on the tier this is built for
 * (build.sh builds it once per tier and prints them side by side), over
 * a 4 MiB VRAM's worth of blocks into a texture-sized buffer, best of
 * several runs. A measuring tool, not a test: correctness is
 * tests/gsblock's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "GS/gs_block.h"

#define BLOCKS 16384 /* 4 MiB / 256 */
#define PITCH 128    /* 32 pixels of 32 bits */
#define ROUNDS 7

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}

typedef void (*expand_fn)(const u8* src, u8* dst, int dstpitch, const u32* pal);
static void e4(const u8* s, u8* d, int p, const u32* pal) { gs_block_read_and_expand_block4_32(s, d, p, pal); }
static void e4hl(const u8* s, u8* d, int p, const u32* pal) { gs_block_read_and_expand_block4hl_32(s, d, p, pal); }
static void e4hh(const u8* s, u8* d, int p, const u32* pal) { gs_block_read_and_expand_block4hh_32(s, d, p, pal); }
static void e8(const u8* s, u8* d, int p, const u32* pal) { gs_block_read_and_expand_block8_32(s, d, p, pal); }
#if defined(GS_BLOCK_HAVE_AVX512) && !defined(GS_BLOCK_AVX512)
/* what the core's AVX2 tier calls on an AVX-512 CPU */
GS_BLOCK_AVX512_FN static void e4z(const u8* s, u8* d, int p, const u32* pal) { gs_block_read_and_expand_block4_32_avx512(s, d, p, pal); }
#define BENCH_E4Z 1
#endif

int main(void)
{
	static const struct { const char* name; expand_fn fn; } fns[] = {
		{ "expand4_32", e4 },
#ifdef BENCH_E4Z
		{ "expand4_32 AVX-512 fn", e4z },
#endif
		{ "expand4hl_32", e4hl }, { "expand4hh_32", e4hh }, { "expand8_32 (unchanged)", e8 } };
	u8* vram = (u8*)aligned_alloc(64, BLOCKS * 256);
	u8* tex = (u8*)aligned_alloc(64, 64 * 16 * PITCH); /* 64 blocks' worth, reused */
	u32* pal = (u32*)aligned_alloc(64, 256 * 4);
	unsigned x = 12345;
	size_t i;
	int f, r;
	u32 sum = 0;
	for (i = 0; i < BLOCKS * 256; i++) { x = x * 1103515245u + 12345u; vram[i] = (u8)(x >> 16); }
	for (i = 0; i < 256; i++) pal[i] = (u32)(i * 0x01010101u) ^ 0x80402010u;
	for (f = 0; f < (int)(sizeof(fns) / sizeof(fns[0])); f++)
	{
#ifdef BENCH_E4Z
		if (fns[f].fn == e4z && !__builtin_cpu_supports("avx512bw"))
			continue;
#endif
		double best = 1e30;
		for (r = 0; r < ROUNDS; r++)
		{
			double t0 = now(), t;
			int b;
			for (b = 0; b < BLOCKS; b++)
				fns[f].fn(vram + (size_t)b * 256, tex + (size_t)(b & 63) * 16 * PITCH, PITCH, pal);
			t = now() - t0;
			if (t < best) best = t;
			sum += tex[(r * 97) & 4095];
		}
		printf("  %-24s %6.2f ns/block\n", fns[f].name, best / BLOCKS);
	}
	return (int)(sum == 0xdeadbeefu);
}
