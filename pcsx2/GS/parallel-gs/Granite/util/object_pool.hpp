/* Copyright (c) 2017-2026 Hans-Kristian Arntzen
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

#include <utility>
#include <new>
#include "slot_pool.h"

namespace Util
{
/* Objects of one type in slots of the lock-free slot pool (slot_pool.c):
 * allocate and free may run on any threads at once. */
template<typename T>
class ThreadSafeObjectPool
{
public:
	ThreadSafeObjectPool()
	{
		granite_slot_pool_init(&pool, sizeof(T), alignof(T));
	}
	ThreadSafeObjectPool(const ThreadSafeObjectPool &) = delete;
	void operator=(const ThreadSafeObjectPool &) = delete;

	~ThreadSafeObjectPool()
	{
		granite_slot_pool_clear(&pool);
	}

	template<typename... P>
	T *allocate(P &&... p)
	{
		void *mem = granite_slot_pool_take(&pool);
		if (!mem)
			return nullptr;
		return new(mem) T(std::forward<P>(p)...);
	}

	void free(T *ptr)
	{
		ptr->~T();
		granite_slot_pool_give(&pool, ptr);
	}

	/* Room for n objects, before the allocations it is for. */
	bool reserve(size_t n)
	{
		return granite_slot_pool_reserve(&pool, n) != 0;
	}

	/* No allocate or free may run alongside this. */
	void clear()
	{
		granite_slot_pool_clear(&pool);
	}

private:
	granite_slot_pool pool;
};
}
