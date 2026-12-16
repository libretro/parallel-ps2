// Cut from git (GSRenderer's retired scratch before pgs_scratch_pool.c):
// setting a full scratch buffer aside, taking one back and the release a
// submission with a value gives, around a counted stand-in buffer.
#pragma once
#include <stdint.h>
#include <vector>
#include <utility>

namespace ref {
typedef uint64_t VkDeviceSize;
struct Buffer { int refs; };
// IntrusivePtr's semantics: a copy counts, a move does not
struct BufferHandle
{
	Buffer *p = nullptr;
	BufferHandle() = default;
	explicit BufferHandle(Buffer *q) : p(q) {}
	BufferHandle(const BufferHandle &o) : p(o.p) { if (p) p->refs++; }
	BufferHandle(BufferHandle &&o) noexcept : p(o.p) { o.p = nullptr; }
	BufferHandle &operator=(const BufferHandle &o) { if (o.p) o.p->refs++; reset(); p = o.p; return *this; }
	BufferHandle &operator=(BufferHandle &&o) noexcept { if (this != &o) { reset(); p = o.p; o.p = nullptr; } return *this; }
	~BufferHandle() { reset(); }
	void reset() { if (p) p->refs--; p = nullptr; }
	explicit operator bool() const { return p != nullptr; }
};
namespace Vulkan { typedef ref::BufferHandle BufferHandle; enum class BufferDomain { Device, LinkedDeviceHostPreferDevice, CachedHost }; }
struct Scratch { BufferHandle buffer; VkDeviceSize offset, size; };

struct Pool
{
	struct RetiredScratch
	{
		Vulkan::BufferHandle buffer;
		VkDeviceSize size;
		Vulkan::BufferDomain domain;
		uint64_t release_value; /* UINT64_MAX until a submission carries a value */
	};
	enum { RETIRED_SCRATCH_MAX = 4 };
	std::vector<RetiredScratch> retired_scratch;


void retire_scratch(Scratch &scratch, Vulkan::BufferDomain domain)
{
	RetiredScratch retired;
	size_t i;
	if (!scratch.buffer)
		return;
	if (retired_scratch.size() >= RETIRED_SCRATCH_MAX)
	{
		for (i = 1; i < retired_scratch.size(); i++)
			retired_scratch[i - 1] = std::move(retired_scratch[i]);
		retired_scratch.pop_back();
	}
	retired.buffer = std::move(scratch.buffer);
	retired.size = scratch.size;
	retired.domain = domain;
	retired.release_value = UINT64_MAX;
	retired_scratch.push_back(std::move(retired));
	scratch.buffer = {};
}

/* A buffer set aside that the GPU has finished with, large enough and
 * of the domain, or none. */
Vulkan::BufferHandle take_retired_scratch(VkDeviceSize size, Vulkan::BufferDomain domain, uint64_t timeline_now)
{
	const uint64_t done = timeline_now;
	size_t i;
	for (i = 0; i < retired_scratch.size(); i++)
	{
		RetiredScratch &r = retired_scratch[i];
		Vulkan::BufferHandle buffer;
		if (r.release_value > done || r.size < size || r.domain != domain)
			continue;
		buffer = std::move(r.buffer);
		if (i + 1 != retired_scratch.size())
			retired_scratch[i] = std::move(retired_scratch.back());
		retired_scratch.pop_back();
		return buffer;
	}
	return {};
}


	void release(uint64_t value)
	{
		size_t i;
			for (i = 0; i < retired_scratch.size(); i++)
				if (retired_scratch[i].release_value == UINT64_MAX)
					retired_scratch[i].release_value = value;
	}
};
}
