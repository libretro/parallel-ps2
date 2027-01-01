#ifndef LRPS2_RR5_LOADING_TRANSITION_H
#define LRPS2_RR5_LOADING_TRANSITION_H

#include <stdint.h>
#include <string.h>

/* The lettering draw does not imply the loader can advance without a
 * display wait. Bypassing that wait can strand the menu transition.
 * Call the return address to skip only the draw, keeping the delay slot
 * and link register. Leave the game's loop and FPS pacing intact. */
static void rr5_loading_transition(const unsigned char *ram, uint32_t draw,
		uint32_t draw_jal, uint32_t loop, int enable,
		void (*write_word)(uint32_t, uint32_t))
{
	const uint32_t skip = 0x0c000000u | ((draw + 8) >> 2);
	const uint32_t wanted = enable ? skip : draw_jal;
	uint32_t entry[3], tail[3];
	memcpy(entry, ram + draw - 4, sizeof(entry));
	memcpy(tail, ram + loop - 8, sizeof(tail));
	if (entry[0] != 0x0080802d || entry[2] != 0x0200202d ||
		tail[0] != 0x0050001b || tail[1] != 0x00001012)
		return;

	/* Older states redirected both sites to a batching stub. Restore
	 * the back edge but leave the stub intact in case the PC is in it. */
	if (entry[1] == 0x0c03f980 && tail[2] == 0x0803f984)
		write_word(loop, 0x1000ffd3);
	else if (tail[2] != 0x1000ffd3 || (entry[1] != draw_jal && entry[1] != skip))
		return;
	if (entry[1] != wanted)
		write_word(draw, wanted);
}

#endif
