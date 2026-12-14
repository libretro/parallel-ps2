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
#include <stdint.h>
#include <string>
#include "hash.h"

/* Granite's hash: hash.h, here as the class the C++ calls. */

namespace Util
{
using Hash = granite_hash;

class Hasher
{
public:
	explicit Hasher(Hash h_)
		: h(h_)
	{
	}

	Hasher() = default;

	/* (each element a value at its own width: hash.h) */
	template <typename T>
	inline void data(const T *data_, size_t size)
	{
		size /= sizeof(*data_);
		for (size_t i = 0; i < size; i++)
			h = granite_hash_value(h, uint64_t(data_[i]));
	}

	inline void data(const uint32_t *data_, size_t size)
	{
		h = granite_hash_words(h, data_, size);
	}

	inline void data(const uint8_t *data_, size_t size)
	{
		h = granite_hash_bytes(h, data_, size);
	}

	inline void u32(uint32_t value)
	{
		h = granite_hash_u32(h, value);
	}

	inline void s32(int32_t value)
	{
		u32(uint32_t(value));
	}

	inline void u64(uint64_t value)
	{
		h = granite_hash_u64(h, value);
	}

	template <typename T>
	inline void pointer(T *ptr)
	{
		u64(reinterpret_cast<uintptr_t>(ptr));
	}

	inline Hash get() const
	{
		return h;
	}

private:
	Hash h = GRANITE_HASH_INIT;
};
}
