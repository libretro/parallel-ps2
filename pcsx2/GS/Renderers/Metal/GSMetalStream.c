/* SPDX-License-Identifier: LGPL-3.0+ */

#include <string.h>

#include "GSMetalStream.h"

void gs_mtl_stream_init(gs_mtl_stream* s, void* buffer, void* cpu, u32 size)
{
	memset(s, 0, sizeof(*s));
	s->buffer = buffer;
	s->cpu    = (u8*)cpu;
	s->size   = size;
}

u8* gs_mtl_stream_reserve(gs_mtl_stream* s, u32 size, u32 align)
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

u32 gs_mtl_stream_commit(gs_mtl_stream* s, u32 size)
{
	s->head = s->reserved + size;
	return (u32)(s->reserved % s->size);
}

void gs_mtl_stream_submit(gs_mtl_stream* s, u64 serial)
{
	u32 last;
	/* (out of marks: the newest stands for both, and goes last) */
	if (s->mark_count < GS_MTL_STREAM_MARKS)
		s->mark_count++;
	last                  = (s->mark_first + s->mark_count - 1) % GS_MTL_STREAM_MARKS;
	s->marks[last].serial = serial;
	s->marks[last].head   = s->head;
}

void gs_mtl_stream_retire(gs_mtl_stream* s, u64 completed)
{
	while (s->mark_count && s->marks[s->mark_first].serial <= completed)
	{
		if (s->marks[s->mark_first].head > s->tail)
			s->tail = s->marks[s->mark_first].head;
		s->mark_first = (s->mark_first + 1) % GS_MTL_STREAM_MARKS;
		s->mark_count--;
	}
}
