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

#include "hash.h"
#include "flat_map.h"
#include <stddef.h>
#include <type_traits>
#include <utility>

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

/* A one-thread map from a hash to an entry held in the table itself
 * (flat_map.c): T is a trivially copyable struct whose first member is
 * its uint64_t key. Clearing is O(1); reserve makes the room up front.
 * An entry's address holds until the next insert or erase. */
template <typename T>
class FlatMap
{
public:
	FlatMap()
	{
		static_assert(std::is_trivially_copyable<T>::value, "flat map entries are copied as bytes");
		static_assert(sizeof(T) % 8 == 0, "flat map entries are a multiple of 8 bytes");
		granite_flat_map_init(&map, sizeof(T));
	}

	~FlatMap()
	{
		granite_flat_map_free(&map);
	}

	FlatMap(const FlatMap &) = delete;
	void operator=(const FlatMap &) = delete;

	void reserve(size_t n)
	{
		granite_flat_map_reserve(&map, n);
	}

	T *find(granite_hash hash) const
	{
		return static_cast<T *>(granite_flat_map_find(&map, hash));
	}

	/* The entry for @hash: the one there, or a new one with only its key
	 * set (all else zero). */
	T *insert(granite_hash hash)
	{
		int created;
		return static_cast<T *>(granite_flat_map_insert(&map, hash, &created));
	}

	bool erase(granite_hash hash)
	{
		return granite_flat_map_erase(&map, hash) != 0;
	}

	void clear()
	{
		granite_flat_map_clear(&map);
	}

	size_t size() const
	{
		return granite_flat_map_count(&map);
	}

	template <typename F>
	void for_each(F &&func)
	{
		size_t cursor = 0;
		void *entry;
		while ((entry = granite_flat_map_next(&map, &cursor)) != nullptr)
			func(*static_cast<T *>(entry));
	}

private:
	granite_flat_map map;
};
}
