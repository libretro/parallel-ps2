/* The deko3d renderer's memory (GS/Renderers/Deko3D/GSDekoHeap.c): the
 * heap images lie in against a map of who has each page, and the rings
 * against a GPU that reads each submission's bytes until its fence. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/Renderers/Deko3D/GSDekoHeap.h"

static unsigned s_checks, s_failed;
#define CHECK(c, ...) \
	do { s_checks++; if (!(c)) { if (s_failed++ < 20) { printf("  FAIL: " __VA_ARGS__); printf("\n"); } } } while (0)

static unsigned s_seed = 1;
static unsigned rnd(unsigned n)
{
	s_seed = s_seed * 1103515245u + 12345u;
	return (s_seed >> 8) % n;
}

/* --- deko3d's half: blocks that can run out -------------------------------- */

struct tag_DkMemBlock { void* storage; uint32_t size; };
static int s_blocks_left, s_blocks_out;

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const* maker)
{
	struct tag_DkMemBlock* b;
	CHECK(maker->storage && !((size_t)maker->storage & (DK_MEMBLOCK_ALIGNMENT - 1)), "a block's storage is not aligned");
	CHECK(!(maker->size & (DK_MEMBLOCK_ALIGNMENT - 1)) && maker->size, "a block of %u bytes", (unsigned)maker->size);
	if (!s_blocks_left)
		return NULL;
	s_blocks_left--;
	s_blocks_out++;
	b          = (struct tag_DkMemBlock*)malloc(sizeof(*b));
	b->storage = maker->storage;
	b->size    = maker->size;
	return b;
}
void dkMemBlockDestroy(DkMemBlock b) { s_blocks_out--; free(b); }

/* --- the heap -------------------------------------------------------------- */

#define PAGE 512u
#define BLOCK (1u << 20)
#define BLOCKS 3
#define ALLOCS 400

static unsigned short s_owner[BLOCKS][BLOCK / PAGE];

static void heap_check(const gs_dk_heap* h, unsigned out)
{
	u32 b, spans = 0, i, free_list = 0;
	u64 used = 0;
	for (b = 0; b < h->block_count; b++)
	{
		u32 at = 0, last_end = 0;
		int first = 1;
		for (i = h->first[b]; i != GS_DK_NO_SPAN; i = h->spans[i].next)
		{
			const gs_dk_span* s = &h->spans[i];
			u32 p;
			spans++;
			CHECK(s->size && s->offset + s->size <= BLOCK, "a span past its block");
			CHECK(first || s->offset > last_end, "two free spans touch, or are out of order");
			CHECK(s->size <= h->max_free[b], "a free span larger than the largest");
			for (p = at; p < s->offset / PAGE; p++)
			{
				used += PAGE;
				CHECK(s_owner[b][p], "page %u of block %u is lost", p, b);
			}
			for (p = s->offset / PAGE; p < (s->offset + s->size) / PAGE; p++)
				CHECK(!s_owner[b][p], "page %u of block %u is free and in use", p, b);
			at       = (s->offset + s->size) / PAGE;
			last_end = s->offset + s->size;
			first    = 0;
		}
		for (; at < BLOCK / PAGE; at++)
		{
			used += PAGE;
			CHECK(s_owner[b][at], "page %u of block %u is lost", at, b);
		}
	}
	for (i = h->span_free; i != GS_DK_NO_SPAN; i = h->spans[i].next)
		free_list++;
	CHECK(spans + free_list == h->span_count, "%u spans of %u", spans + free_list, h->span_count);
	CHECK(spans <= out + h->block_count, "%u free spans between %u allocations", spans, out);
	CHECK(used == h->bytes_used, "%u bytes in use, %u counted", (unsigned)used, (unsigned)h->bytes_used);
}

static void heap_run(unsigned steps)
{
	static gs_dk_alloc a[ALLOCS];
	gs_dk_heap h;
	unsigned i, n = 0, full = 0, step;
	memset(a, 0, sizeof(a));
	memset(s_owner, 0, sizeof(s_owner));
	s_blocks_left = BLOCKS;
	CHECK(gs_dk_heap_create(&h, NULL, (u64)BLOCK * 8, BLOCK, 0, ALLOCS), "no heap");
	CHECK(h.block_count == BLOCKS, "%u blocks where there is memory for %u", h.block_count, BLOCKS);
	for (step = 0; step < steps; step++)
	{
		/* (fills for a while, then empties for a while) */
		const int take = rnd(10) < (((step / 1500) & 1) ? 3u : 7u);
		i = rnd(ALLOCS);
		if (take && !a[i].size)
		{
			const u32 align = PAGE << rnd(6);
			const u32 size  = (rnd(20) ? 1 + rnd(24) : 200 + rnd(1800)) * PAGE;
			u32 p, b;
			if (gs_dk_heap_alloc(&h, size, align, &a[i]))
			{
				n++;
				CHECK(a[i].size == size && !(a[i].offset & (align - 1)) && a[i].offset + size <= BLOCK, "not what was asked for");
				for (p = 0; p < size / PAGE; p++)
				{
					CHECK(!s_owner[a[i].block][a[i].offset / PAGE + p], "given twice");
					s_owner[a[i].block][a[i].offset / PAGE + p] = (unsigned short)(i + 1);
				}
			}
			else
			{
				/* then there is no such span */
				full++;
				for (b = 0; b < h.block_count; b++)
				{
					u32 run = 0, at;
					for (at = 0; at < BLOCK; at += align)
					{
						for (run = 0; run < size && at + run < BLOCK && !s_owner[b][(at + run) / PAGE]; run += PAGE) { }
						if (run >= size)
							break;
					}
					CHECK(run < size, "%u bytes refused with room at %u of block %u", size, at, b);
				}
			}
		}
		else if (!take && a[i].size)
		{
			u32 p;
			for (p = 0; p < a[i].size / PAGE; p++)
				s_owner[a[i].block][a[i].offset / PAGE + p] = 0;
			gs_dk_heap_free(&h, &a[i]);
			CHECK(!a[i].size, "given back, and still there");
			n--;
		}
		if (!(step % 7))
			heap_check(&h, n);
	}
	CHECK(full > 20, "the heap was full only %u times", full);
	for (i = 0; i < ALLOCS; i++)
		gs_dk_heap_free(&h, &a[i]);
	memset(s_owner, 0, sizeof(s_owner));
	heap_check(&h, 0);
	for (i = 0; i < h.block_count; i++)
		CHECK(h.spans[h.first[i]].size == BLOCK, "an empty block is in pieces");
	gs_dk_heap_destroy(&h);
	CHECK(!s_blocks_out, "%d blocks left behind", s_blocks_out);

	s_blocks_left = 0;
	CHECK(!gs_dk_heap_create(&h, NULL, BLOCK, BLOCK, 0, 4), "a heap of no memory");
}

/* --- the rings ------------------------------------------------------------- */

#define RING 4096u
#define FLIGHT 40

typedef struct { u32 place, size; u64 serial; } piece; /* serial 0: not submitted */

static void stream_run(unsigned steps, int holds)
{
	static u8 memory[RING];
	static piece pieces[4096];
	gs_dk_stream s;
	u64 serial = 1, completed = 0;
	unsigned n = 0, refused = 0, i, step, unsubmitted_from = 0;
	int held = 0;
	unsigned held_from = 0;
	gs_dk_stream_init(&s, memory, 0, RING);
	for (step = 0; step < steps; step++)
	{
		const unsigned what = rnd(100);
		if (what < 70 && n < 4000)
		{
			const u32 align = 16u << rnd(3);
			const u32 want  = 1 + rnd(rnd(30) ? 400 : RING);
			u8* p = gs_dk_stream_reserve(&s, want, align);
			if (p)
			{
				/* (less may be taken than was asked room for) */
				const u32 size = rnd(4) ? want : rnd(want + 1);
				const u32 at   = gs_dk_stream_commit(&s, size);
				CHECK(at == (u32)(p - memory) && !(at % align) && at + want <= RING, "a place that is not in the ring");
				for (i = 0; i < n; i++)
					CHECK(at + size <= pieces[i].place || pieces[i].place + pieces[i].size <= at || !size || !pieces[i].size,
						"written over what submission %u reads", (unsigned)pieces[i].serial);
				pieces[n].place  = at;
				pieces[n].size   = size;
				pieces[n].serial = 0;
				n++;
			}
			else
			{
				refused++;
				CHECK(serial - 1 > completed || n > 0, "refused with nothing in flight");
				if (serial - 1 == completed && !held && !n)
					break;
			}
		}
		else if (what < 80 && holds)
		{
			if (!held)
			{
				gs_dk_stream_hold(&s);
				held_from = n;
			}
			else
				gs_dk_stream_release(&s);
			held = !held;
		}
		else if (what < 90 && serial - completed < FLIGHT)
		{
			/* What is held is read by this submission and a later one too */
			const unsigned end = held ? held_from : n;
			for (i = unsubmitted_from; i < end; i++)
				if (!pieces[i].serial)
					pieces[i].serial = serial;
			gs_dk_stream_submit(&s, serial++);
		}
		else
		{
			unsigned k = 0, before = 0;
			completed += rnd((unsigned)(serial - completed));
			gs_dk_stream_retire(&s, completed);
			for (i = 0; i < n; i++)
			{
				if (pieces[i].serial && pieces[i].serial <= completed)
				{
					if (i < held_from)
						before++;
					continue;
				}
				pieces[k++] = pieces[i];
			}
			n = k;
			held_from -= before;
		}
	}
	CHECK(refused > steps / 100, "the ring was full only %u times", refused);
	/* all of it submitted and done with: all of it is there again */
	gs_dk_stream_release(&s);
	gs_dk_stream_submit(&s, serial);
	gs_dk_stream_retire(&s, serial);
	CHECK(gs_dk_stream_reserve(&s, RING, 16) != NULL, "an idle ring is not whole");
	CHECK(!gs_dk_stream_reserve(&s, RING + 1, 16), "more than the ring");
}

int main(void)
{
	unsigned i;
	for (i = 0; i < 6; i++)
	{
		heap_run(12000);
		stream_run(60000, 0);
		stream_run(60000, 1);
	}
	printf("dkheap: %u checks, %u failed\n", s_checks, s_failed);
	return s_failed != 0;
}
