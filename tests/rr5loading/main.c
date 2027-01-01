#include <assert.h>
#include "../../patch_manager/ridge_racer_v/loading_transition.h"

static unsigned char ram[128];
static unsigned writes;

static void put(uint32_t address, uint32_t word)
{
	assert(address == 32 || address == 80);
	memcpy(ram + address, &word, 4);
	++writes;
}

static uint32_t get_word(unsigned address)
{
	uint32_t word;
	memcpy(&word, ram + address, 4);
	return word;
}

int main(void)
{
	const uint32_t draw[] = {0x0080802d, 0x0c0916b2, 0x0200202d};
	const uint32_t loop[] = {0x0050001b, 0x00001012, 0x1000ffd3};
	memcpy(ram + 28, draw, sizeof(draw));
	memcpy(ram + 72, loop, sizeof(loop));

	rr5_loading_transition(ram, 32, draw[1], 80, 1, put);
	assert(writes == 1 && get_word(32) == (0x0c000000 | (40 >> 2)));
	assert(!memcmp(ram + 72, loop, sizeof(loop)));
	rr5_loading_transition(ram, 32, draw[1], 80, 1, put);
	assert(writes == 1);
	rr5_loading_transition(ram, 32, draw[1], 80, 0, put);
	assert(!memcmp(ram + 28, draw, sizeof(draw)));

	/* Only migrate the matching pair of redirects from a prior state. */
	put(80, 0x0803f984);
	writes = 0;
	rr5_loading_transition(ram, 32, draw[1], 80, 1, put);
	assert(!writes);
	put(32, 0x0c03f980);
	rr5_loading_transition(ram, 32, draw[1], 80, 1, put);
	assert(get_word(80) == loop[2] && get_word(32) == 0x0c00000a);
	return 0;
}
