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


#include "buffer.hpp"
#include "buffer_pool.hpp"
#include "vulkan_headers.h"
#include "shader.hpp"
#include "vulkan_common.hpp"
#include "cmdbuf.h"

namespace Vulkan
{
/* What a pipeline is built from (pipeline_compile.h). */
typedef granite_pipeline_compile DeferredPipelineCompile;

class CommandBuffer;
struct CommandBufferDeleter
{
	void operator()(CommandBuffer *cmd);
};

class Device;

/* A command buffer: its recording state and every command it records
 * are C (cmdbuf.c); this holds the handle, the device and the
 * blocks constant data and scratch memory come from. */
class CommandBuffer : public Util::IntrusivePtrEnabled<CommandBuffer, CommandBufferDeleter, HandleCounter>
{
public:
	friend struct CommandBufferDeleter;
	enum class Type
	{
		Generic = QUEUE_INDEX_GRAPHICS,
		AsyncTransfer = QUEUE_INDEX_TRANSFER,
		Count
	};

	~CommandBuffer();
	VkCommandBuffer get_command_buffer() const
	{
		return state.cmd;
	}

	Device &get_device()
	{
		return *device;
	}

	/* the recording state, for the C that records into it (cmdbuf.h) */
	granite_cmdbuf *get_state()
	{
		return &state;
	}

	void set_thread_index(unsigned index_)
	{
		state.draw_state.thread_index = index_;
	}

	/* (the staging block's buffer, a reference of the caller's own) */
	BufferBlockAllocation request_scratch_buffer_memory(VkDeviceSize size);

	Type get_command_buffer_type() const
	{
		return Type(state.type);
	}

	/* Recording ended (cmdbuf.c: its blocks given back). */
	void end();

	enum class CompileMode
	{
		Sync = GRANITE_COMPILE_SYNC,
		FailOnCompileRequired = GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED,
		/* Built ahead, off the recording thread: returned to the caller
		 * and held by nothing, for Device::hand_over_pipeline. */
		AsyncThread = GRANITE_COMPILE_ASYNC_THREAD
	};
	static Pipeline build_graphics_pipeline(Device *device, const DeferredPipelineCompile &compile, CompileMode mode);
	static Pipeline build_compute_pipeline(Device *device, const DeferredPipelineCompile &compile, CompileMode mode);

private:
	friend class Util::ThreadSafeObjectPool<CommandBuffer>;
	CommandBuffer(Device *device, VkCommandBuffer cmd, VkPipelineCache cache, Type type);

	Device *device;
	granite_cmdbuf state; /* (cmdbuf.h) */

};

using CommandBufferHandle = Util::IntrusivePtr<CommandBuffer>;
}
