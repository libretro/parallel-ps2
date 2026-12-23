/* SPDX-License-Identifier: LGPL-3.0+ */

/* The upload ring's rooms (pgs_upload_ring.h). */

#include <string.h>

#include "pgs_upload_ring.h"

#define PGS_UPLOAD_RING_ROOM(ring, i) (&(ring)->rooms[((ring)->first + (i)) % PGS_UPLOAD_RING_ROOMS])

void pgs_upload_ring_init(pgs_upload_ring *ring, uint64_t size)
{
	memset(ring, 0, sizeof(*ring));
	ring->size = size;
}

uint64_t pgs_upload_ring_begin(pgs_upload_ring *ring, uint64_t bytes, uint64_t done)
{
	const uint64_t want = (bytes + (PGS_UPLOAD_RING_ALIGN - 1)) & ~(uint64_t)(PGS_UPLOAD_RING_ALIGN - 1);
	uint64_t start = PGS_UPLOAD_RING_NONE;
	pgs_upload_ring_room *room;

	/* (the rooms the GPU is done with back first) */
	while (ring->count && !ring->rooms[ring->first].open && ring->rooms[ring->first].release_value <= done)
	{
		ring->first = (ring->first + 1) % PGS_UPLOAD_RING_ROOMS;
		ring->count--;
	}
	if (!ring->size || !bytes || ring->count == PGS_UPLOAD_RING_ROOMS ||
	    (ring->count && PGS_UPLOAD_RING_ROOM(ring, ring->count - 1)->open))
	{
		ring->without_room++;
		return PGS_UPLOAD_RING_NONE;
	}

	if (!ring->count)
	{
		if (want <= ring->size)
			start = 0;
	}
	else
	{
		const uint64_t tail = ring->rooms[ring->first].start;
		const uint64_t head = PGS_UPLOAD_RING_ROOM(ring, ring->count - 1)->end;
		if (head > tail)
		{
			/* after the newest, else from the start up to the oldest */
			if (ring->size - head >= want)
				start = head;
			else if (tail >= want)
				start = 0;
		}
		else if (tail - head >= want)
			start = head;
	}
	if (start == PGS_UPLOAD_RING_NONE)
	{
		ring->without_room++;
		return PGS_UPLOAD_RING_NONE;
	}

	room = PGS_UPLOAD_RING_ROOM(ring, ring->count);
	room->start         = start;
	room->end           = start + want;
	room->release_value = ~(uint64_t)0;
	room->open          = 1;
	ring->count++;
	ring->gathered++;
	return start;
}

void pgs_upload_ring_end(pgs_upload_ring *ring)
{
	pgs_upload_ring_room *room;
	if (!ring->count)
		return;
	room = PGS_UPLOAD_RING_ROOM(ring, ring->count - 1);
	if (!room->open)
		return;
	room->open          = 0;
	room->release_value = ~(uint64_t)0;

	/* (after another the same submission is to release: one room, so many
	 * small transfers do not run out of them) */
	if (ring->count > 1)
	{
		pgs_upload_ring_room *before = PGS_UPLOAD_RING_ROOM(ring, ring->count - 2);
		if (before->release_value == ~(uint64_t)0 && before->end == room->start)
		{
			before->end = room->end;
			ring->count--;
		}
	}
}

void pgs_upload_ring_release(pgs_upload_ring *ring, uint64_t value)
{
	unsigned i;
	for (i = 0; i < ring->count; i++)
	{
		pgs_upload_ring_room *room = PGS_UPLOAD_RING_ROOM(ring, i);
		if (room->open || room->release_value == ~(uint64_t)0)
			room->release_value = value;
	}
}
