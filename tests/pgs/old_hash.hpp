/* Granite's util/hash.hpp (Util::Hash, Util::Hasher), gone from Granite:
 * kept for the reference code the differential tests cut from git. */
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
