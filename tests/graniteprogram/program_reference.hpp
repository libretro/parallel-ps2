/* Generated from git (shader.cpp before a program's pipelines moved to
 * program_pipelines.c): the program's pipeline table and staged set as
 * they were, over the maps they used then, in a stand-in program over a
 * stand-in device. Regenerate rather than edit. */
#pragma once
#include <stdint.h>
#include <utility>
#include "vulkan_headers.h"
#include "../pgs/old_hash.hpp"
#include "insert_only_hash_map.hpp"
#include "../ref_pgs_cxx/intrusive_hash_map.hpp"

namespace Old
{
using Util::Hash;
struct Pipeline
{
	VkPipeline pipeline;
	uint32_t dynamic_mask;
};
/* (intrusive_hash_map.hpp's wrapper as it was) */
template <typename T>
struct IntrusivePODWrapper : public Util::IntrusiveHashMapEnabled<IntrusivePODWrapper<T>>
{
	template <typename U>
	explicit IntrusivePODWrapper(U&& value_) : value(std::forward<U>(value_)) {}
	IntrusivePODWrapper() = default;
	T &get() { return value; }
	const T &get() const { return value; }
	T value = {};
};
namespace Util
{
using ::Util::FlatMap;
template <typename T> using IntrusivePODWrapper = Old::IntrusivePODWrapper<T>;
}
template <typename T> using VulkanCache = ::Util::InsertOnlyHashMap<T>;
struct Device
{
	VkDevice dev;
	const VulkanDeviceTable *table;
	VkDevice get_device() const { return dev; }
	const VulkanDeviceTable &get_device_table() const { return *table; }
};
class OldProgram
{
public:
	explicit OldProgram(Device *d) : device(d) { staged.reserve(0); }
	~OldProgram();
	Pipeline get_pipeline(Hash hash) const;
	Pipeline add_pipeline(Hash hash, const Pipeline &pipeline);
	Pipeline take_staged_pipeline(Hash hash);
	void stage_pipeline(Hash hash, const Pipeline &pipeline);
	void reserve_pipelines(size_t n);
	bool has_pipeline(Hash hash) const;
private:
	Device *device;
	VulkanCache<Util::IntrusivePODWrapper<Pipeline>> pipelines;
	struct StagedPipeline
	{
		uint64_t key;
		Pipeline pipeline;
	};
	::Util::FlatMap<StagedPipeline> staged;
	void destroy_pipeline(const Pipeline &pipeline);
};

Pipeline OldProgram::get_pipeline(Hash hash) const
{
	auto *ret = pipelines.find(hash);
	return ret ? ret->get() : Pipeline{};
}

Pipeline OldProgram::add_pipeline(Hash hash, const Pipeline &pipeline)
{
	return pipelines.emplace_yield(hash, pipeline)->get();
}

Pipeline OldProgram::take_staged_pipeline(Hash hash)
{
	StagedPipeline *ret = staged.find(hash);
	Pipeline pipeline = {};
	if (ret)
	{
		pipeline = ret->pipeline;
		staged.erase(hash);
	}
	return pipeline;
}

void OldProgram::stage_pipeline(Hash hash, const Pipeline &pipeline)
{
#ifdef ENABLE_PCSX2_PROFILER
	pcsx2_profile_pipeline_handover();
#endif
	if (pipelines.find(hash) || staged.find(hash))
		destroy_pipeline(pipeline);
	else
		staged.insert(hash)->pipeline = pipeline;
}

void OldProgram::reserve_pipelines(size_t n)
{
	pipelines.reserve(n);
	staged.reserve(n);
}

bool OldProgram::has_pipeline(Hash hash) const
{
	return pipelines.find(hash) || staged.find(hash);
}

void OldProgram::destroy_pipeline(const Pipeline &pipeline)
{
	device->get_device_table().vkDestroyPipeline(device->get_device(), pipeline.pipeline, nullptr);
}

OldProgram::~OldProgram()
{
	/* (one taken left the set: what is here was never used) */
	staged.for_each([this](StagedPipeline &pipe) {
		destroy_pipeline(pipe.pipeline);
	});
	pipelines.for_each([this](Util::IntrusivePODWrapper<Pipeline> &pipe) {
		destroy_pipeline(pipe.get());
	});
}
}
