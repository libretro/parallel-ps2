// PGSState.c against the Freeze/Defrost code it replaces (reference.hpp):
// random registers and GIF paths written to the same bytes, random state
// bytes read back into the same registers and paths, whatever the
// registers held before.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reference.hpp"
#include "PGSState.h"

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint8_t next8()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (uint8_t)(rng >> 24);
}
static void fill(void *p, size_t n)
{
	uint8_t *b = (uint8_t *)p;
	for (size_t i = 0; i < n; i++)
		b[i] = next8();
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

static_assert(offsetof(ref::RegisterState, prim) == PGS_STATE_PRIM && offsetof(ref::RegisterState, scanmsk) == PGS_STATE_SCANMSK &&
              offsetof(ref::RegisterState, uv) == PGS_STATE_UV && sizeof(ref::GIFPath) == 24, "stand-in layout");

int main(int argc, char **argv)
{
	int iters = argc > 1 ? atoi(argv[1]) : 100000;
	const size_t total = PGS_STATE_REGS_BYTES + 4 * PGS_STATE_GIF_BYTES;
	for (int it = 0; it < iters; it++)
	{
		ref::RegisterState regs;
		ref::GIFPath paths[4];
		fill(&regs, sizeof(regs));
		fill(paths, sizeof(paths));
		if (it & 1)
			for (int i = 0; i < 4; i++)
				paths[i].loop = next8() & 3 ? next8() : (uint32_t)next8() << 24 | next8();
		ref::Iface iface = { &regs, paths };

		uint8_t a[512], b[512];
		memset(a, 0x5a, sizeof(a));
		memset(b, 0x5a, sizeof(b));
		ref::write(a, iface);
		pgs_state_write_regs(b, &regs);
		for (int i = 0; i < 4; i++)
			pgs_state_write_gif(b + PGS_STATE_REGS_BYTES + i * PGS_STATE_GIF_BYTES, &paths[i]);
		CHECK(!memcmp(a, b, sizeof(a)), "write %d", it);

		/* read: the same random bytes into the same random registers */
		fill(a, total);
		ref::RegisterState r1, r2;
		ref::GIFPath p1[4], p2[4];
		fill(&r1, sizeof(r1));
		memcpy(&r2, &r1, sizeof(r1));
		fill(p1, sizeof(p1));
		memcpy(p2, p1, sizeof(p1));
		ref::Iface i1 = { &r1, p1 };
		ref::read(a, i1);
		pgs_state_read_regs(a, &r2);
		for (int i = 0; i < 4; i++)
			pgs_state_read_gif(a + PGS_STATE_REGS_BYTES + i * PGS_STATE_GIF_BYTES, &p2[i]);
		CHECK(!memcmp(&r1, &r2, sizeof(r1)) && !memcmp(p1, p2, sizeof(p1)), "read %d", it);
	}
	printf("pgsstate: %s (%d)\n", fails ? "FAIL" : "ok", fails);
	return fails != 0;
}
