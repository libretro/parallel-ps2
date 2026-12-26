/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_METAL_STREAM_H
#define GS_METAL_STREAM_H

/* A ring the CPU writes and the GPU reads, over one shared buffer.
 * Positions only grow; a position's place is it modulo the size. Each
 * submission leaves the position the ring had, which the GPU has read up
 * to once that submission completes. Nothing here needs Metal. */

#include "common/Pcsx2Defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GS_MTL_STREAM_MARKS 16

typedef struct gs_mtl_stream
{
	void* buffer; /* the MTLBuffer */
	u8* cpu;
	u32 size;
	u64 head;     /* written up to */
	u64 tail;     /* read up to, by the GPU */
	u64 reserved; /* where the last reservation starts */
	struct
	{
		u64 serial, head;
	} marks[GS_MTL_STREAM_MARKS];
	u32 mark_first;
	u32 mark_count;
} gs_mtl_stream;

void gs_mtl_stream_init(gs_mtl_stream* s, void* buffer, void* cpu, u32 size);
/* Room for size bytes, whole, at a multiple of align (which divides the
 * ring's size); NULL when the GPU still reads what is there */
u8* gs_mtl_stream_reserve(gs_mtl_stream* s, u32 size, u32 align);
/* Takes size bytes of the reservation; its offset in the ring */
u32 gs_mtl_stream_commit(gs_mtl_stream* s, u32 size);
/* Submission serial takes what is written; submissions up to completed
 * are done with theirs */
void gs_mtl_stream_submit(gs_mtl_stream* s, u64 serial);
void gs_mtl_stream_retire(gs_mtl_stream* s, u64 completed);

#ifdef __cplusplus
}
#endif

#endif
