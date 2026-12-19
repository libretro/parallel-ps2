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

#include "hash.h"
#include "insert_map.h"
#include <stdint.h>
#include <new>
#include <utility>

/* The device's caches went to C (Granite/vulkan/object_cache.c, over
 * insert_map.c directly); this C++ wrapper over the C map stays here for
 * the tests that drive the map through it (graniteinsertmap, pgsreserve,
 * graniteprogram). */
namespace Util
{
/* An object the device's caches (InsertOnlyHashMap) find by its hash,
 * which it holds. */
template <typename T>
class IntrusiveHashMapEnabled
{
public:
	IntrusiveHashMapEnabled() = default;
	IntrusiveHashMapEnabled(granite_hash hash)
		: intrusive_hashmap_key(hash)
	{
	}

	void set_hash(granite_hash hash)
	{
		intrusive_hashmap_key = hash;
	}

	granite_hash get_hash() const
	{
		return intrusive_hashmap_key;
	}

	/* where the hash is, for insert_map.c to read it in place */
	const granite_hash *get_hash_address() const
	{
		return &intrusive_hashmap_key;
	}

private:
	granite_hash intrusive_hashmap_key = 0;
};

/* An insert-only map from a hash to an object it owns, for the device's
 * caches (shaders, programs, layouts, render passes, descriptor set
 * allocators, and each program's pipelines): the lock-free map of
 * insert_map.c, held inline, with the objects made and destroyed here.
 * Lookups never wait and nothing a lookup can reach is freed before the
 * map; see insert_map.h. */
template <typename T>
class InsertOnlyHashMap
{
public:
	explicit InsertOnlyHashMap(size_t initial_capacity = 256)
	{
		granite_insert_map_init(&map, initial_capacity);
	}

	/* Room for @n objects, made now, so inserting them allocates
	 * nothing. Before any other thread uses the map, and once. */
	void reserve(size_t n)
	{
		granite_insert_map_reserve(&map, n, sizeof(T), alignof(T));
	}

	InsertOnlyHashMap(const InsertOnlyHashMap &) = delete;
	void operator=(const InsertOnlyHashMap &) = delete;

	~InsertOnlyHashMap()
	{
		clear();
	}

	T *find(granite_hash hash) const
	{
		return static_cast<T *>(granite_insert_map_find(&map, hash));
	}

	/* The object for @hash: one made here from @p, or the one already
	 * there, in which case what was made is destroyed. */
	template <typename... P>
	T *emplace_yield(granite_hash hash, P &&... p)
	{
		void *mem = granite_insert_map_alloc(&map, sizeof(T), alignof(T));
		if (!mem)
			return nullptr;
		T *t = new (mem) T(std::forward<P>(p)...);
		t->set_hash(hash);
		const size_t key_offset = size_t(reinterpret_cast<const unsigned char *>(t->get_hash_address()) -
		                                 reinterpret_cast<const unsigned char *>(t));
		T *ret = static_cast<T *>(granite_insert_map_insert(&map, t, key_offset));
		if (ret != t)
			destroy(t, this);
		return ret;
	}

	/* Every object in the map; safe alongside lookups and inserts, though
	 * an insert racing the walk may or may not be visited. */
	template <typename F>
	void for_each(F &&func)
	{
		granite_insert_map_for_each(&map, [](void *object, void *user) {
			(*static_cast<F *>(user))(*static_cast<T *>(object));
		}, &func);
	}

	template <typename F>
	void for_each(F &&func) const
	{
		const_cast<InsertOnlyHashMap *>(this)->for_each([&](T &t) { func(static_cast<const T &>(t)); });
	}

	/* No lookup or insert may run alongside this. */
	void clear()
	{
		granite_insert_map_clear(&map, destroy, this);
	}

private:
	granite_insert_map map;

	static void destroy(void *object, void *user)
	{
		static_cast<T *>(object)->~T();
		granite_insert_map_free_object(&static_cast<InsertOnlyHashMap *>(user)->map, object);
	}
};
}
