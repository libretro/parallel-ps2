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

#pragma once

#include <stddef.h>
#include "slot_pool.h"

namespace Util
{
/* Fixed-size slots any thread may take and give back, without a lock:
 * the C pool (slot_pool.c) as a member. */
class SlotPool
{
public:
	SlotPool()
	{
		granite_slot_pool_init(&pool, 8, 8);
	}
	SlotPool(const SlotPool &) = delete;
	void operator=(const SlotPool &) = delete;

	~SlotPool()
	{
		granite_slot_pool_clear(&pool);
	}

	/* Before any take: the slot size and its alignment (a power of
	 * two; at least 8). Blocks are 64-byte aligned. */
	void init(size_t size, size_t align)
	{
		granite_slot_pool_init(&pool, size, align);
	}

	void *take()
	{
		return granite_slot_pool_take(&pool);
	}

	void give(void *p)
	{
		granite_slot_pool_give(&pool, p);
	}

	/* Before the takes it is for: blocks for at least n slots. */
	bool reserve(size_t n)
	{
		return granite_slot_pool_reserve(&pool, n) != 0;
	}

	/* No take or give may run alongside this. */
	void clear()
	{
		granite_slot_pool_clear(&pool);
	}

private:
	granite_slot_pool pool;
};
}
