/* The PS1 driver's 24-bit display read out of local memory (PSGPU24's
 * texture reader in GS/GSLocalMemoryMultiISA.c), from C89.
 *
 * A PS1 game's 24-bit picture -- its movies, mostly -- lies three bytes
 * a pixel, R G B, in rows of the 16-bit buffer the PS1 driver keeps the
 * PS1's VRAM in. The reader is given the picture's rectangle and returns
 * 32-bit texels. Here a buffer is filled so every byte says where it is,
 * and rectangles are read at the sizes and places PS1 games show them,
 * into memory that is exactly rows * pitch long (so a write past it is
 * the sanitizer's):
 *
 *   - every texel is its three bytes, in order, with TA0 as alpha, right
 *     across the width (half as many 16-bit pixels again as the width
 *     have to be read for that);
 *   - a picture that starts below the top of the buffer, as the second
 *     of two alternating frames does, reads the same.
 *
 * The reader used to take the rectangle's rows as offsets into the
 * output, writing a frame at row 232 some 300 KB past the memory it was
 * given, and read only as many 16-bit pixels as the width, which left
 * the right third of every row unread. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/GSLocalMemory.h"
#include "GS/GSTables.h"
#include "GS/GSOffset.h"
#include "GS/GSPsm.h"

void* GSAllocateWrappedMemory(size_t size, size_t repeat) { return calloc(size, repeat); }
void GSFreeWrappedMemory(void* ptr, size_t size, size_t repeat) { (void)size; (void)repeat; free(ptr); }

extern gs_lm_psm gs_lm_psm_table[64]; /* GSLocalMemoryMultiISA.c */

static int fails;

#define BP 0u
#define BW 16u /* 1024 pixels: the PS1's VRAM */

/* the byte at offset b of row y of the buffer */
static u8 byte_at(int y, int b)
{
	return (u8)((y * 131 + b * 7 + (b >> 8) * 29) ^ 0x5a);
}

static void one(gs_local_memory* m, int left, int top, int w, int h, int pitch, const char* what)
{
	const gs_offset off = gs_offset_make(&gs_psm[PSGPU24].info, BP, BW, PSGPU24);
	GIFRegTEXA texa;
	u8* dst = (u8*)malloc((size_t)pitch * (size_t)h);
	int r[4], x, y, bad = 0;

	memset(&texa, 0, sizeof(texa));
	texa.TA0 = 0x80;
	memset(dst, 0xEE, (size_t)pitch * (size_t)h);
	r[0] = left; r[1] = top; r[2] = left + w; r[3] = top + h;
	gs_lm_psm_table[PSGPU24].rtx(m, &off, r, dst, pitch, &texa);

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
		{
			const int b  = left * 2 + x * 3;
			const u32 want = (u32)byte_at(top + y, b) | ((u32)byte_at(top + y, b + 1) << 8)
				| ((u32)byte_at(top + y, b + 2) << 16) | 0x80000000u;
			u32 got;
			memcpy(&got, dst + (size_t)y * pitch + (size_t)x * 4, 4);
			if (got != want)
			{
				if (!bad)
					printf("  FAIL: %s: texel %d,%d is %08x, its bytes make %08x\n", what, x, y, (unsigned)got,
						(unsigned)want);
				bad++;
			}
		}
	printf("  %s: %s, %dx%d at %d,%d: %d texels wrong\n", bad ? "FAIL" : "ok", what, w, h, left, top, bad);
	fails += bad != 0;
	free(dst);
}

int main(void)
{
	gs_local_memory m;
	int x, y;

	gs_tables_init();
	gs_psm_init();
	if (!gs_local_memory_init(&m))
	{
		printf("FAIL: init\n");
		return 1;
	}

	/* the buffer's first 512 rows, 16 bits at a time */
	for (y = 0; y < 512; y++)
		for (x = 0; x < 1024; x++)
			gs_lm_pixel[PSMCT16].wp(&m, x, y, (u32)byte_at(y, x * 2) | ((u32)byte_at(y, x * 2 + 1) << 8), BP, BW);

	printf("gslmpixel gpu24\n");
	one(&m, 0, 0, 320, 240, 320 * 4, "a 320-wide movie frame");
	one(&m, 0, 232, 320, 240, 320 * 4, "the second frame, below it");
	one(&m, 0, 0, 640, 480, 640 * 4, "640 by 480");
	one(&m, 0, 8, 256, 8, 256 * 4, "one row of blocks");
	one(&m, 0, 0, 368, 240, (368 + 16) * 4, "368 wide, a pitch with room");
	one(&m, 16, 16, 320, 224, 320 * 4, "a frame away from the left edge");
	one(&m, 0, 0, 16, 8, 16 * 4, "a single block's width");

	gs_local_memory_deinit(&m);
	printf(fails ? "gslmpixel gpu24: FAILED\n" : "gslmpixel gpu24: ok\n");
	return fails != 0;
}
