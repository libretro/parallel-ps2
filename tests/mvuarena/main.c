/* The microVU arena (pcsx2/microVU/microVU_Arena.h): takes are aligned
 * and come from the buffer while it lasts, then spill to the heap; it
 * runs low within the safe zone of its end or once it spilled; a reset
 * gives everything back; the lists keep their entries as they grow. */
#include <stdio.h>
#include <stdlib.h>
#include "microVU/microVU_Arena.h"

static int s_fail;

static void check(int ok, const char* what)
{
	if (!ok)
	{
		fprintf(stderr, "mvuarena: FAIL: %s\n", what);
		s_fail = 1;
	}
}

int main(void)
{
	microArena a;
	microRangeList ranges;
	microProgramList progs;
	struct microProgram* fake[40];
	u8* raw;
	u8* p;
	u8* q;
	u32 i, ok;

	a.size  = mVUarenaSafeZone + 4096;
	if (!(raw = (u8*)malloc(a.size + 8)))
		return 1;
	a.base  = raw + 8; /* off any wider alignment */
	a.used  = 0;
	a.spill = NULL;

	p = (u8*)mvu_arena_take(&a, 3, 1);
	q = (u8*)mvu_arena_take(&a, 8, 64);
	check(p == a.base, "the first take is the buffer's start");
	check(((size_t)q & 63) == 0 && q > p, "a take is aligned past the last");
	check(!mvu_arena_low(&a), "a nearly empty arena is not low");

	p = (u8*)mvu_arena_take(&a, 4096, 16);
	check(p >= a.base && p + 4096 <= a.base + a.size, "a take inside the buffer stays there");
	check(mvu_arena_low(&a), "an arena within the safe zone of its end is low");

	p = (u8*)mvu_arena_take(&a, a.size, 16);
	check(p && (p < a.base || p >= a.base + a.size), "a take past the end spills");
	check(a.spill != NULL, "a spill is kept to free");
	memset(p, 0xAB, a.size); /* the whole of it is usable (ASan) */
	mvu_arena_take(&a, 100, 16);

	mvu_arena_reset(&a);
	check(a.used == 0 && a.spill == NULL, "a reset empties the arena and frees the spills");
	check(!mvu_arena_low(&a), "a reset arena is not low");
	check(mvu_arena_take(&a, 8, 8) == a.base, "a reset arena takes from its start again");

	memset(&ranges, 0, sizeof(ranges));
	for (i = 0; i < 40; i++)
	{
		microRange r;
		r.start = (s32)i;
		r.end   = (s32)i * 2;
		mvu_rangelist_push_front(&ranges, r, &a);
	}
	for (ok = 1, i = 0; i < 40; i++)
		ok &= ranges.data[i].start == (s32)(39 - i) && ranges.data[i].end == (s32)(39 - i) * 2;
	check(ok && ranges.count == 40 && ranges.capacity >= 40, "a range list keeps its entries as it grows");
	mvu_rangelist_erase(&ranges, 0);
	check(ranges.count == 39 && ranges.data[0].start == 38, "an erase moves the tail down");

	memset(&progs, 0, sizeof(progs));
	for (i = 0; i < 40; i++)
	{
		fake[i] = (struct microProgram*)(size_t)((i + 1) * 64);
		mvu_proglist_push_front(&progs, fake[i], &a);
	}
	for (ok = 1, i = 0; i < 40; i++)
		ok &= progs.data[i] == fake[39 - i];
	check(ok && progs.count == 40, "a program list keeps its entries as it grows");
	mvu_proglist_erase(&progs, 39);
	check(progs.count == 39 && progs.data[38] == fake[1], "an erase at the end drops the last");
	mvu_proglist_clear(&progs);
	check(!progs.data && !progs.count && !progs.capacity, "a cleared program list holds no array");
	check(a.used > 0 && !a.spill, "the lists took from the buffer");

	mvu_arena_reset(&a);
	free(raw);
	if (!s_fail)
		printf("mvuarena: ok\n");
	return s_fail;
}
