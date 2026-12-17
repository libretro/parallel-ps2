/* The ObjectPool and memalign helpers Granite had in util/object_pool.hpp
 * and util/aligned_alloc.hpp, kept here for the reference code the
 * differential tests (graniteflatmap, graniteinsertmap,
 * granitedescriptors, pgs) cut from git. Granite itself no longer has
 * them. */
#pragma once

#include <stddef.h>
#include <string.h>
#include <memory>
#include <vector>
#include <algorithm>
#include <new>
#include <memalign.h>

namespace Util
{
static inline void *memalign_alloc(size_t boundary, size_t size)
{
	return ::memalign_alloc(boundary, size);
}

static inline void *memalign_calloc(size_t boundary, size_t size)
{
	void *ret = ::memalign_alloc(boundary, size);
	if (ret)
		memset(ret, 0, size);
	return ret;
}

static inline void memalign_free(void *ptr)
{
	::memalign_free(ptr);
}

struct AlignedDeleter { void operator()(void *ptr) { memalign_free(ptr); }};

template<typename T>
class ObjectPool
{
public:
	template<typename... P>
	T *allocate(P &&... p)
	{
		if (vacants.empty() && !add_block())
			return nullptr;

		T *ptr = vacants.back();
		vacants.pop_back();
		new(ptr) T(std::forward<P>(p)...);
		return ptr;
	}

	/* The first block, made now rather than at the first allocate():
	 * an owner made at load time takes its first objects during play
	 * without allocating. */
	void reserve(size_t n = 0)
	{
		if (memory.empty())
		{
			memory.reserve(16);
			add_block();
		}
		/* (blocks of 64, 128, ...: the first k hold 64 * (2^k - 1)) */
		while (((size_t(64) << memory.size()) - 64) < n && memory.size() < memory.capacity())
			if (!add_block())
				break;
	}

	void free(T *ptr)
	{
		ptr->~T();
		vacants.push_back(ptr);
	}

	void clear()
	{
		vacants.clear();
		memory.clear();
	}

protected:
	/* A block twice the last; the free list takes all of it in one
	 * allocation, not one per doubling. */
	bool add_block()
	{
		unsigned num_objects = 64u << memory.size();
		T *ptr = static_cast<T *>(::Util::memalign_alloc(std::max<size_t>(64, alignof(T)),
		                                         num_objects * sizeof(T)));
		if (!ptr)
			return false;

		vacants.reserve(vacants.size() + num_objects);
		for (unsigned i = 0; i < num_objects; i++)
			vacants.push_back(&ptr[i]);

		memory.emplace_back(ptr);
		return true;
	}

	std::vector<T *> vacants;

	struct MallocDeleter
	{
		void operator()(T *ptr)
		{
			::Util::memalign_free(ptr);
		}
	};

	std::vector<std::unique_ptr<T, MallocDeleter>> memory;
};

/* ObjectPool for objects made and freed on any thread, without a lock:
 * the slots are a SlotPool's. */
}
