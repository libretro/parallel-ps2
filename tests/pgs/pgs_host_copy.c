/* paraLLEl-GS: a host transfer flushed in parts.
 *
 * A part is drawn by vram_copy.comp over the whole transfer, skipping the
 * pixels an earlier part wrote, from scratch that copy_vram fills only
 * from pgs_host_copy_first() on. Pinned here:
 *
 *  - the shader's skips, read out of vram_copy.comp, are the ones
 *    modelled below: a pixel is skipped exactly when an earlier part had
 *    all its bytes (for fused PSMT4, those of its pair too);
 *  - over every pixel class, width and pair of flush points, every pixel
 *    a part writes was written by none before, every pixel received is
 *    written by some part, and no byte a part reads lies before the
 *    first byte its scratch holds, which is 16-byte aligned and, but for
 *    a 24-bit pixel cut in two and the fused pair's reach, the flush
 *    point itself.
 *
 * Build and run, from tests/pgs:
 *   cc -O2 -std=c89 -pedantic -Wall pgs_host_copy.c -o pgs_host_copy
 *   ./pgs_host_copy ../../pcsx2/GS/parallel-gs/gs/shaders/vram_copy.comp
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../pcsx2/GS/parallel-gs/gs/pgs_host_copy.h"

enum { C24, C16, C8, C4FUSED, C4, C4H, C32, NCLASS };
static const char *names[NCLASS] = { "24", "16", "8", "4 fused", "4", "4HL/HH", "32" };
static const unsigned bits[NCLASS] = { 24, 16, 8, 4, 4, 4, 32 };

/* vram_copy.comp's skips, in its branch order. */
static const char *const guards[NCLASS] = {
	"if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr < transfer.host_offset_qwords * 8 / 3)",
	"if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr < transfer.host_offset_qwords * 4)",
	"if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr < transfer.host_offset_qwords * 8)",
	"if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr < transfer.host_offset_qwords * 16 && "
	"uint(coord.y ^ 2) * transfer.width + uint(coord.x ^ 4) < transfer.host_offset_qwords * 16)",
	"if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr < transfer.host_offset_qwords * 16)",
	"if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr < transfer.host_offset_qwords * 16)",
	"if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr < transfer.host_offset_qwords * 2)",
};

static int failures;

static void check_shader(const char *path)
{
	static char text[1 << 20];
	size_t len, i, j;
	unsigned n = 0;
	char *p;
	FILE *f = fopen(path, "rb");
	if (!f)
	{
		printf("FAIL: cannot open %s\n", path);
		failures++;
		return;
	}
	len = fread(text, 1, sizeof(text) - 1, f);
	fclose(f);
	/* Whitespace runs to one space, so a guard may wrap. */
	for (i = j = 0; i < len; i++)
	{
		char c = text[i] == '\n' || text[i] == '\t' || text[i] == '\r' ? ' ' : text[i];
		if (c == ' ' && j && text[j - 1] == ' ')
			continue;
		text[j++] = c;
	}
	text[j] = '\0';
	for (p = text; (p = strstr(p, "if (TRANSFER_DIR == HOST_TO_LOCAL && source_addr")) != NULL; p++)
	{
		const char *close;
		size_t glen;
		if (!(close = strstr(p, ") return;")) || !strstr(p, "host_offset_qwords") ||
		    strstr(p, "host_offset_qwords") > close)
			continue;
		glen = (size_t)(close - p) + 1;
		if (n < NCLASS && (strlen(guards[n]) != glen || memcmp(p, guards[n], glen) != 0))
		{
			printf("FAIL: vram_copy.comp skip %u is not the one modelled:\n  %.*s\n", n, (int)glen, p);
			failures++;
		}
		n++;
	}
	if (n != NCLASS)
	{
		printf("FAIL: vram_copy.comp has %u host offset skips, modelled %u\n", n, (unsigned)NCLASS);
		failures++;
	}
}

static size_t pair_of(unsigned x, unsigned y, unsigned w)
{
	return (size_t)(y ^ 2) * w + (x ^ 4);
}

/* Whether a part flushed after q qwords skips pixel (x, y): the shader's
 * guard, as above. */
static int skipped(int c, unsigned x, unsigned y, unsigned w, size_t q)
{
	size_t a = (size_t)y * w + x;
	switch (c)
	{
	case C24:     return a < q * 8 / 3;
	case C16:     return a < q * 4;
	case C8:      return a < q * 8;
	case C4FUSED: return a < q * 16 && pair_of(x, y, w) < q * 16;
	case C32:     return a < q * 2;
	default:      return a < q * 16;
	}
}

/* Its other bound: past the bytes received. */
static int received(int c, size_t a, size_t size)
{
	return a * bits[c] + bits[c] <= size * 8 ||
	       /* the shader's own test: a pixel started is a pixel received */
	       (c == C24 ? a < size / 3 : c == C16 ? a < size / 2 : c == C8 ? a < size :
	        c == C32 ? a < size / 4 : a < 2 * size);
}

/* Whether a thread runs at (x, y): fused PSMT4 runs one per pair, on the
 * rows whose bit 1 is clear. */
static int thread_at(int c, unsigned y)
{
	return c != C4FUSED || !(y & 2);
}

static unsigned written[640 * 16];

int main(int argc, char **argv)
{
	static const unsigned widths[] = { 8, 16, 24, 64, 128, 640 };
	unsigned checked = 0;
	int c;
	size_t wi;

	if (argc > 1)
		check_shader(argv[1]);

	for (c = 0; c < NCLASS; c++)
		for (wi = 0; wi < sizeof(widths) / sizeof(widths[0]); wi++)
		{
			unsigned w = widths[wi], h = 16, x, y;
			size_t total = (size_t)w * h * bits[c] / 8, cut;
			if (c == C24 && (w & 7))
				continue;
			for (cut = 8; cut < total; cut += 8 * (1 + total / 2048))
			{
				/* Two parts: [0, cut) then [cut, total). */
				size_t parts[2][2];
				int k;
				parts[0][0] = 0;
				parts[0][1] = cut;
				parts[1][0] = cut;
				parts[1][1] = total;
				memset(written, 0, sizeof(written));
				for (k = 0; k < 2; k++)
				{
					size_t flushed = parts[k][0], size = parts[k][1];
					size_t first = pgs_host_copy_first(size, flushed, c == C24, c == C4FUSED, w);
					checked++;
					if (first & 15)
						printf("FAIL: %s, width %u, %u of %u: first %u unaligned\n", names[c], w,
						       (unsigned)flushed, (unsigned)size, (unsigned)first), failures++;
					if (c != C4FUSED && c != C24 && first != (flushed & ~(size_t)15))
						printf("FAIL: %s, width %u, %u of %u: first %u, not the flush point\n",
						       names[c], w, (unsigned)flushed, (unsigned)size, (unsigned)first), failures++;
					for (y = 0; y < h; y++)
						for (x = 0; x < w; x++)
						{
							size_t a = (size_t)y * w + x, lo;
							if (!thread_at(c, y) || skipped(c, x, y, w, flushed / 8) || !received(c, a, size))
								continue;
							lo = a * bits[c] / 8;
							written[a]++;
							if (c == C4FUSED)
							{
								size_t pa = pair_of(x, y, w);
								written[pa]++;
								if (pa * bits[c] / 8 < lo)
									lo = pa * bits[c] / 8;
								/* A pair whose bytes are not all in yet
								 * is written again by the next part. */
								if (k == 0 && pa * 4 + 4 > size * 8)
									written[pa]--, written[a]--;
							}
							if (k == 1 && written[a] > 1)
								printf("FAIL: %s, width %u, cut %u: pixel %u written twice\n", names[c], w,
								       (unsigned)cut, (unsigned)a), failures++;
							if (lo < first)
								printf("FAIL: %s, width %u, %u of %u: reads byte %u before first %u\n",
								       names[c], w, (unsigned)flushed, (unsigned)size, (unsigned)lo,
								       (unsigned)first), failures++;
						}
					if (failures > 20)
						return 1;
				}
				for (y = 0; y < (size_t)h; y++)
					for (x = 0; x < w; x++)
						if (!written[(size_t)y * w + x])
							printf("FAIL: %s, width %u, cut %u: pixel %u,%u never written\n", names[c], w,
							       (unsigned)cut, x, y), failures++;
				if (failures > 20)
					return 1;
			}
		}
	if (failures)
		return 1;
	printf("host copy parts: %u parts ok\n", checked);
	return 0;
}
