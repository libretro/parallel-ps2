// Cut from git (GSRenderer's upload ring before pgs_upload_ring.c):
// its rooms, the room a transfer takes, closing it and the release a
// submission with a value gives, around stand-ins for the buffer.
#pragma once
#include <stdint.h>
typedef uint64_t VkDeviceSize;

struct RefUploadRing
{
	struct BufferHandle {};
	/* (64 there: more here, as its rooms are not joined) */
	enum { UPLOAD_RING_ROOMS = 1024 };
	struct UploadRingRoom
	{
		VkDeviceSize start, end;
		uint64_t release_value;
		bool open;
	};
	struct
	{
		BufferHandle buffer;
		uint8_t *host = nullptr;
		VkDeviceSize size = 0;
		UploadRingRoom rooms[UPLOAD_RING_ROOMS];
		unsigned first = 0, count = 0;
		uint64_t gathered = 0, without_room = 0;
	} upload_ring;

uint8_t *upload_ring_begin(size_t bytes, uint64_t query_timeline)
{
	const uint64_t done = query_timeline;
	const VkDeviceSize want = (VkDeviceSize(bytes) + 255) & ~VkDeviceSize(255);
	VkDeviceSize head, tail, start;
	UploadRingRoom *room;

	/* (the rooms the GPU is done with back first) */
	while (upload_ring.count && !upload_ring.rooms[upload_ring.first].open &&
	       upload_ring.rooms[upload_ring.first].release_value <= done)
	{
		upload_ring.first = (upload_ring.first + 1) % UPLOAD_RING_ROOMS;
		upload_ring.count--;
	}
	if (!upload_ring.host || !bytes || upload_ring.count == UPLOAD_RING_ROOMS ||
	    (upload_ring.count && upload_ring.rooms[(upload_ring.first + upload_ring.count - 1) % UPLOAD_RING_ROOMS].open))
	{
		upload_ring.without_room++;
		return nullptr;
	}

	if (!upload_ring.count)
		start = want <= upload_ring.size ? 0 : VkDeviceSize(-1);
	else
	{
		tail = upload_ring.rooms[upload_ring.first].start;
		head = upload_ring.rooms[(upload_ring.first + upload_ring.count - 1) % UPLOAD_RING_ROOMS].end;
		start = VkDeviceSize(-1);
		if (head > tail)
		{
			/* after the newest, else from the start up to the oldest */
			if (upload_ring.size - head >= want)
				start = head;
			else if (tail >= want)
				start = 0;
		}
		else if (tail - head >= want)
			start = head;
	}
	if (start == VkDeviceSize(-1))
	{
		upload_ring.without_room++;
		return nullptr;
	}

	room = &upload_ring.rooms[(upload_ring.first + upload_ring.count) % UPLOAD_RING_ROOMS];
	room->start = start;
	room->end = start + want;
	room->release_value = UINT64_MAX;
	room->open = true;
	upload_ring.count++;
	upload_ring.gathered++;
	return upload_ring.host + start;
}

void upload_ring_end()
{
	UploadRingRoom *room;
	if (!upload_ring.count)
		return;
	room = &upload_ring.rooms[(upload_ring.first + upload_ring.count - 1) % UPLOAD_RING_ROOMS];
	if (!room->open)
		return;
	/* (its last part is copied by the next submission with a value) */
	room->open = false;
	room->release_value = UINT64_MAX;
}


	void release(uint64_t value)
	{
		size_t i;
			for (i = 0; i < upload_ring.count; i++)
			{
				UploadRingRoom &room = upload_ring.rooms[(upload_ring.first + i) % UPLOAD_RING_ROOMS];
				if (room.open || room.release_value == UINT64_MAX)
					room.release_value = value;
			}
	}
};
