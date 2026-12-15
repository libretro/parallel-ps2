/* Copyright (c) 2026 The RetroArch team
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef GRANITE_SLOT_POOL_H
#define GRANITE_SLOT_POOL_H

#include <stddef.h>
#include <stdint.h>

#include <retro_atomic.h>

/* Fixed-size slots any thread may take and give back, without a lock
 * (slot_pool.c).
 *
 * Slots live in blocks: block b holds 64 << b of them, so slot index i
 * is found with a little arithmetic, and a block once made stays until
 * granite_slot_pool_clear. The free slots are a stack threaded through a
 * per-slot next index; its head is one 64-bit word, the top slot's
 * index + 1 in the low half and a tag the pops bump in the high half, so
 * a CAS against a head that was popped and pushed back in between (the
 * ABA case) fails. A stale next read by a pop that then loses its CAS is
 * never used, and the slot it was read from cannot have gone away, blocks
 * being kept.
 *
 * An empty stack makes the thread that finds it so add a block: the one
 * whose CAS installs it pushes its slots as one chain, a loser frees its
 * own and takes from the winner's. Growth allocates; steady state takes
 * and gives back slots it already has. */

#define GRANITE_SLOT_POOL_MAX_BLOCKS 24

typedef struct granite_slot_pool
{
	retro_atomic_64_t top;
	retro_atomic_ptr_t blocks[GRANITE_SLOT_POOL_MAX_BLOCKS];
	size_t stride;
	size_t align;
} granite_slot_pool;

#ifdef __cplusplus
extern "C" {
#endif

/* Before any take: the slot size and its alignment (a power of two; at
 * least 8). Blocks are 64-byte aligned. */
void granite_slot_pool_init(granite_slot_pool *pool, size_t size, size_t align);

/* NULL only when a block could not be had. */
void *granite_slot_pool_take(granite_slot_pool *pool);
void granite_slot_pool_give(granite_slot_pool *pool, void *slot);

/* Before the takes it is for: blocks for at least n slots. */
int granite_slot_pool_reserve(granite_slot_pool *pool, size_t n);

/* Every block freed. No take or give may run alongside this. */
void granite_slot_pool_clear(granite_slot_pool *pool);

#ifdef __cplusplus
}
#endif

#endif
