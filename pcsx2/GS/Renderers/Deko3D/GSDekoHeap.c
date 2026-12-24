/* SPDX-License-Identifier: LGPL-3.0+ */

#include <stdlib.h>
#include <string.h>

#include <memalign.h>

#include "GSDekoHeap.h"

bool gs_dk_block_create(gs_dk_block* b, DkDevice device, u32 size, u32 flags)
{
	DkMemBlockMaker maker;
	memset(b, 0, sizeof(*b));
	size       = (size + DK_MEMBLOCK_ALIGNMENT - 1) & ~(u32)(DK_MEMBLOCK_ALIGNMENT - 1);
	b->storage = memalign_alloc(DK_MEMBLOCK_ALIGNMENT, size);
	if (!b->storage)
		return false;
	dkMemBlockMakerDefaults(&maker, device, size);
	maker.flags   = flags;
	maker.storage = b->storage;
	b->mem        = dkMemBlockCreate(&maker);
	if (!b->mem)
	{
		memalign_free(b->storage);
		b->storage = NULL;
		return false;
	}
	b->size = size;
	return true;
}

void gs_dk_block_destroy(gs_dk_block* b)
{
	if (b->mem)
		dkMemBlockDestroy(b->mem);
	if (b->storage)
		memalign_free(b->storage);
	memset(b, 0, sizeof(*b));
}

/* --- the heap ------------------------------------------------------------- */

static u32 heap_span_take(gs_dk_heap* h, u32 offset, u32 size, u32 next)
{
	const u32 i = h->span_free;
	if (i == GS_DK_NO_SPAN)
		return i;
	h->span_free       = h->spans[i].next;
	h->spans[i].offset = offset;
	h->spans[i].size   = size;
	h->spans[i].next   = next;
	return i;
}

static void heap_span_give(gs_dk_heap* h, u32 i)
{
	h->spans[i].next = h->span_free;
	h->span_free     = i;
}

bool gs_dk_heap_create(gs_dk_heap* h, DkDevice device, u64 bytes, u32 block_size, u32 flags, u32 max_allocs)
{
	u32 i;
	memset(h, 0, sizeof(*h));
	h->span_count = max_allocs + GS_DK_HEAP_BLOCKS;
	h->spans      = (gs_dk_span*)malloc((size_t)h->span_count * sizeof(gs_dk_span));
	if (!h->spans)
		return false;
	h->span_free = GS_DK_NO_SPAN;
	for (i = h->span_count; i-- > 0;)
		heap_span_give(h, i);

	while (h->bytes_reserved < bytes && h->block_count < GS_DK_HEAP_BLOCKS)
	{
		gs_dk_block* b = &h->blocks[h->block_count];
		if (!gs_dk_block_create(b, device, block_size, flags))
			break;
		h->first[h->block_count]    = heap_span_take(h, 0, b->size, GS_DK_NO_SPAN);
		h->max_free[h->block_count] = b->size;
		h->bytes_reserved += b->size;
		h->block_count++;
	}
	if (h->block_count)
		return true;
	gs_dk_heap_destroy(h);
	return false;
}

void gs_dk_heap_destroy(gs_dk_heap* h)
{
	u32 i;
	for (i = 0; i < h->block_count; i++)
		gs_dk_block_destroy(&h->blocks[i]);
	free(h->spans);
	memset(h, 0, sizeof(*h));
}

bool gs_dk_heap_alloc(gs_dk_heap* h, u32 size, u32 align, gs_dk_alloc* a)
{
	u32 b;
	for (b = 0; b < h->block_count; b++)
	{
		u32 largest = 0;
		u32 prev    = GS_DK_NO_SPAN;
		u32 i;
		if (h->max_free[b] < size)
			continue;
		for (i = h->first[b]; i != GS_DK_NO_SPAN; prev = i, i = h->spans[i].next)
		{
			gs_dk_span* s      = &h->spans[i];
			const u32 at       = (s->offset + align - 1) & ~(align - 1);
			const u32 before   = at - s->offset;
			const u32 end      = s->offset + s->size;
			if (s->size > largest)
				largest = s->size;
			if (before > s->size || s->size - before < size)
				continue;

			if (at + size < end)
			{
				if (before)
				{
					const u32 after = heap_span_take(h, at + size, end - at - size, s->next);
					if (after == GS_DK_NO_SPAN)
						return false; /* (more out than the heap was made for) */
					s->size = before;
					s->next = after;
				}
				else
				{
					s->offset = at + size;
					s->size   = end - at - size;
				}
			}
			else if (before)
				s->size = before;
			else
			{
				if (prev == GS_DK_NO_SPAN)
					h->first[b] = s->next;
				else
					h->spans[prev].next = s->next;
				heap_span_give(h, i);
			}
			a->block  = b;
			a->offset = at;
			a->size   = size;
			h->bytes_used += size;
			return true;
		}
		/* nothing fitted: now it is exact */
		h->max_free[b] = largest;
	}
	return false;
}

void gs_dk_heap_free(gs_dk_heap* h, gs_dk_alloc* a)
{
	u32 prev = GS_DK_NO_SPAN;
	u32 i, merged;
	if (!a->size)
		return;
	for (i = h->first[a->block]; i != GS_DK_NO_SPAN && h->spans[i].offset < a->offset; i = h->spans[i].next)
		prev = i;

	h->bytes_used -= a->size;
	if (prev != GS_DK_NO_SPAN && h->spans[prev].offset + h->spans[prev].size == a->offset)
	{
		/* onto the span before, and the one after onto both */
		merged = prev;
		h->spans[prev].size += a->size;
		if (i != GS_DK_NO_SPAN && h->spans[i].offset == a->offset + a->size)
		{
			h->spans[prev].size += h->spans[i].size;
			h->spans[prev].next = h->spans[i].next;
			heap_span_give(h, i);
		}
	}
	else if (i != GS_DK_NO_SPAN && h->spans[i].offset == a->offset + a->size)
	{
		merged = i;
		h->spans[i].offset = a->offset;
		h->spans[i].size += a->size;
	}
	else
	{
		/* (there is one: what is out leaves that many gaps at most) */
		merged = heap_span_take(h, a->offset, a->size, i);
		if (merged != GS_DK_NO_SPAN)
		{
			if (prev == GS_DK_NO_SPAN)
				h->first[a->block] = merged;
			else
				h->spans[prev].next = merged;
		}
	}
	if (merged != GS_DK_NO_SPAN && h->spans[merged].size > h->max_free[a->block])
		h->max_free[a->block] = h->spans[merged].size;
	memset(a, 0, sizeof(*a));
}

/* --- the rings ------------------------------------------------------------ */

void gs_dk_stream_init(gs_dk_stream* s, void* cpu, DkGpuAddr gpu, u32 size)
{
	memset(s, 0, sizeof(*s));
	s->cpu  = (u8*)cpu;
	s->gpu  = gpu;
	s->size = size;
	/* (never 0, which is no hold) */
	s->head = s->tail = s->reserved = size;
}

u8* gs_dk_stream_reserve(gs_dk_stream* s, u32 size, u32 align)
{
	u64 at          = (s->head + align - 1) / align * align;
	const u32 place = (u32)(at % s->size);
	if (size > s->size)
		return NULL;
	if (place + size > s->size)
	{
		at += s->size - place;
		/* (all of it read: what is skipped is not in the way) */
		if (s->head == s->tail)
			s->head = s->tail = at;
	}
	if (at + size - s->tail > s->size)
		return NULL;
	s->reserved = at;
	return s->cpu + (u32)(at % s->size);
}

u32 gs_dk_stream_commit(gs_dk_stream* s, u32 size)
{
	s->head = s->reserved + size;
	return (u32)(s->reserved % s->size);
}

void gs_dk_stream_hold(gs_dk_stream* s)
{
	if (!s->held)
		s->held = s->head;
}

void gs_dk_stream_release(gs_dk_stream* s)
{
	s->held = 0;
}

void gs_dk_stream_submit(gs_dk_stream* s, u64 serial)
{
	const u64 head = s->held ? s->held : s->head;
	u32 last;
	/* (out of marks: the newest stands for both, and goes last) */
	if (s->mark_count < GS_DK_STREAM_MARKS)
		s->mark_count++;
	last                  = (s->mark_first + s->mark_count - 1) % GS_DK_STREAM_MARKS;
	s->marks[last].serial = serial;
	s->marks[last].head   = head;
}

void gs_dk_stream_retire(gs_dk_stream* s, u64 completed)
{
	while (s->mark_count && s->marks[s->mark_first].serial <= completed)
	{
		if (s->marks[s->mark_first].head > s->tail)
			s->tail = s->marks[s->mark_first].head;
		s->mark_first = (s->mark_first + 1) % GS_DK_STREAM_MARKS;
		s->mark_count--;
	}
}
