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

#include "vulkan_headers.hpp"
#include "context.h"
#include "granite_limits.h"
#include "vulkan_common.hpp"

static_assert(GRANITE_QUEUE_COUNT == Vulkan::QUEUE_INDEX_COUNT &&
              GRANITE_QUEUE_GRAPHICS == Vulkan::QUEUE_INDEX_GRAPHICS &&
              GRANITE_QUEUE_TRANSFER == Vulkan::QUEUE_INDEX_TRANSFER, "queue_plan.h's queues are Granite's");
static_assert(Vulkan::VULKAN_MAX_UBO_SIZE == 64 * 1024, "instance_setup.c asks for 64 KiB uniform buffers");

namespace Vulkan
{
/* (device_features.h, context.h) */
typedef granite_device_features DeviceFeatures;
typedef granite_queue_info QueueInfo;

/* The instance and the device (context.c), made through the frontend's
 * wrappers for vkCreateInstance and vkCreateDevice. */
class Context
{
public:
	Context()
	{
		granite_context_init(&ctx);
	}

	~Context()
	{
		granite_context_free(&ctx);
	}

	Context(const Context &) = delete;
	void operator=(const Context &) = delete;

	/* The frontend's vkGetInstanceProcAddr, reloaded for each instance. */
	static bool init_loader(PFN_vkGetInstanceProcAddr addr)
	{
		return granite_vulkan_loader_init(addr) != 0;
	}

	static PFN_vkGetInstanceProcAddr get_instance_proc_addr()
	{
		return granite_vulkan_instance_proc_addr();
	}

	/* Before the instance; @app may be freed after. At least Vulkan 1.1;
	 * a Vulkan 1.1 to 1.4 instance is made as the loader has it. */
	void set_application_info(const VkApplicationInfo *app)
	{
		VK_ASSERT(!app || app->apiVersion >= VK_API_VERSION_1_1);
		granite_context_set_application_info(&ctx, app);
	}

	bool init_instance(granite_create_instance_fn create, void *opaque)
	{
		return granite_context_init_instance(&ctx, create, opaque) != 0;
	}

	bool init_device(VkPhysicalDevice gpu, VkSurfaceKHR surface, granite_create_device_fn create, void *opaque)
	{
		return granite_context_init_device(&ctx, gpu, surface, create, opaque) != 0;
	}

	VkInstance get_instance() const { return ctx.instance; }
	VkPhysicalDevice get_gpu() const { return ctx.gpu; }
	VkDevice get_device() const { return ctx.device; }
	const QueueInfo &get_queue_info() const { return ctx.queue_info; }
	const VkPhysicalDeviceProperties &get_gpu_props() const { return ctx.gpu_props; }
	const VkPhysicalDeviceMemoryProperties &get_mem_props() const { return ctx.mem_props; }
	const DeviceFeatures &get_enabled_device_features() const { return ctx.ext; }
	const VulkanDeviceTable &get_device_table() const { return ctx.device_table; }
	const VkApplicationInfo &get_application_info() const { return ctx.app; }

	/* The frontend's to destroy from here. */
	void release_instance() { ctx.owned_instance = 0; }
	void release_device() { ctx.owned_device = 0; }

	void set_num_thread_indices(unsigned indices) { ctx.num_thread_indices = indices; }
	unsigned get_num_thread_indices() const { return ctx.num_thread_indices; }

private:
	granite_context ctx;
};
}
