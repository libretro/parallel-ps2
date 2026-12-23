/* SPDX-License-Identifier: LGPL-3.0+ */

/* The upload ring's rooms (pgs_upload_ring.c): a host buffer a host-to-
 * local transfer's packets go straight into and its copies read, one room
 * per transfer (closed ones side by side that the same submission is to
 * release are joined), oldest first, each kept until the submission that last
 * reads it is done. Offsets only: the buffer is the renderer's. */

#ifndef PGS_UPLOAD_RING_H_
#define PGS_UPLOAD_RING_H_

#include <stdint.h>

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

#define PGS_UPLOAD_RING_ROOMS 64
/* A room's bytes are a multiple of this */
#define PGS_UPLOAD_RING_ALIGN 256u
/* What pgs_upload_ring_begin gives for no room */
#define PGS_UPLOAD_RING_NONE (~(uint64_t)0)

typedef struct pgs_upload_ring_room
{
	uint64_t start, end;
	/* the value whose submission is the last to read it; UINT64_MAX
	 * until a submission carries one */
	uint64_t release_value;
	/* its transfer still takes packets */
	int open;
} pgs_upload_ring_room;

typedef struct pgs_upload_ring
{
	pgs_upload_ring_room rooms[PGS_UPLOAD_RING_ROOMS];
	uint64_t size;
	unsigned first, count;
	/* transfers that had a room, and that had none */
	uint64_t gathered, without_room;
} pgs_upload_ring;

/* An empty ring of @size bytes (0: none, every transfer without room) */
void pgs_upload_ring_init(pgs_upload_ring *ring, uint64_t size);
/* A room of @bytes for a transfer, once the rooms the submissions up to
 * @done are done with are back: its offset, or PGS_UPLOAD_RING_NONE (no
 * bytes, a room still open, or none free). One open at a time. */
uint64_t pgs_upload_ring_begin(pgs_upload_ring *ring, uint64_t bytes, uint64_t done);
/* The open room's transfer over: its last part is copied by the next
 * submission with a value */
void pgs_upload_ring_end(pgs_upload_ring *ring);
/* A submission carrying @value: it reads every room closed since the last
 * one, and the open one so far */
void pgs_upload_ring_release(pgs_upload_ring *ring, uint64_t value);

#ifdef __cplusplus
}
}
#endif

#endif
