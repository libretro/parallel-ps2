/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DEKO_HEAP_H
#define GS_DEKO_HEAP_H

/* The deko3d renderer's memory: images and readback buffers out of a few
 * big memory blocks, all made as the device is, and rings the CPU writes
 * ahead of the GPU.
 *
 * Nothing here takes memory while a game runs. A heap that has no room
 * says so; the device then waits for the GPU to be done with what was let
 * go of and tries again (gs_dk_image_create), and the texture pool, given
 * no texture, empties itself and asks once more (gs_tex_pool_fetch).
 *
 * A block's storage is the core's own allocation: deko3d ends the process
 * when it cannot allocate one itself. */

#include <boolean.h>
#include <libretro_deko3d.h>

#include "common/Pcsx2Defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A memory block and the storage it lies in */
typedef struct gs_dk_block
{
	DkMemBlock mem;
	void* storage;
	u32 size;
} gs_dk_block;

/* size is rounded up to DK_MEMBLOCK_ALIGNMENT; false with no memory */
bool gs_dk_block_create(gs_dk_block* b, DkDevice device, u32 size, u32 flags);
void gs_dk_block_destroy(gs_dk_block* b);

#define GS_DK_HEAP_BLOCKS 64

/* Where something lies: size 0 is nothing */
typedef struct gs_dk_alloc
{
	u32 block;
	u32 offset;
	u32 size;
} gs_dk_alloc;

/* A free span of a block, in a list by offset; two never touch */
typedef struct gs_dk_span
{
	u32 offset;
	u32 size;
	u32 next;
} gs_dk_span;

typedef struct gs_dk_heap
{
	gs_dk_block blocks[GS_DK_HEAP_BLOCKS];
	u32 first[GS_DK_HEAP_BLOCKS];    /* the free spans' list, GS_DK_NO_SPAN at its end */
	u32 max_free[GS_DK_HEAP_BLOCKS]; /* no free span is larger */
	u32 block_count;
	gs_dk_span* spans;
	u32 span_count;
	u32 span_free;
	u64 bytes_reserved;
	u64 bytes_used;
} gs_dk_heap;

#define GS_DK_NO_SPAN 0xFFFFFFFFu

/* Takes bytes in blocks of block_size, or as many of them as there is
 * memory for; false if not one. No more than max_allocs may be out at
 * once: between them lie no more free spans than that and one a block. */
bool gs_dk_heap_create(gs_dk_heap* h, DkDevice device, u64 bytes, u32 block_size, u32 flags, u32 max_allocs);
void gs_dk_heap_destroy(gs_dk_heap* h);
/* The lowest span that fits; false with none. align is a power of two. */
bool gs_dk_heap_alloc(gs_dk_heap* h, u32 size, u32 align, gs_dk_alloc* a);
/* Gives a back (and clears it): no submission may still use it */
void gs_dk_heap_free(gs_dk_heap* h, gs_dk_alloc* a);

/* A ring the CPU writes and the GPU reads. Positions only grow; a
 * position's place is it modulo the size. Each submission leaves the
 * position the ring had, which the GPU has read up to once that
 * submission completes. */
#define GS_DK_STREAM_MARKS 16

typedef struct gs_dk_stream
{
	u8* cpu;
	DkGpuAddr gpu;
	u32 size;
	u64 head;     /* written up to */
	u64 tail;     /* read up to, by the GPU */
	u64 reserved; /* where the last reservation starts */
	u64 held;     /* a draw being recorded reads from here on, or 0 */
	struct
	{
		u64 serial, head;
	} marks[GS_DK_STREAM_MARKS];
	u32 mark_first;
	u32 mark_count;
} gs_dk_stream;

void gs_dk_stream_init(gs_dk_stream* s, void* cpu, DkGpuAddr gpu, u32 size);
/* Room for size bytes, whole, at a multiple of align (which divides the
 * ring's size); NULL when the GPU still reads what is there */
u8* gs_dk_stream_reserve(gs_dk_stream* s, u32 size, u32 align);
/* Takes size bytes of the reservation; its offset in the ring */
u32 gs_dk_stream_commit(gs_dk_stream* s, u32 size);
/* What is written from now on is read by the draw being recorded, which
 * may be submitted in parts: kept until the submission after release */
void gs_dk_stream_hold(gs_dk_stream* s);
void gs_dk_stream_release(gs_dk_stream* s);
/* Submission serial takes what is written; submissions up to completed
 * are done with theirs */
void gs_dk_stream_submit(gs_dk_stream* s, u64 serial);
void gs_dk_stream_retire(gs_dk_stream* s, u64 completed);

#ifdef __cplusplus
}
#endif

#endif
