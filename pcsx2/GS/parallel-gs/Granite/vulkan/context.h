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

#ifndef GRANITE_CONTEXT_H
#define GRANITE_CONTEXT_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

#include "device_features.h"
#include "queue_plan.h"

/* The Vulkan instance and device the renderer runs on (context.c): made
 * through the frontend's callbacks (libretro's context negotiation hands
 * over vkGetInstanceProcAddr and wraps vkCreateInstance/vkCreateDevice),
 * the GPU picked, its queues planned (queue_plan.c), its extensions and
 * features chosen (device_features.c). */

/* The device's queues, graphics and transfer (VK_QUEUE_FAMILY_IGNORED
 * where there is none). */
typedef struct granite_queue_info
{
	VkQueue queues[GRANITE_QUEUE_COUNT];
	uint32_t family_indices[GRANITE_QUEUE_COUNT];
} granite_queue_info;

/* The frontend's wrappers (retro_vulkan_create_instance_wrapper_t and
 * retro_vulkan_create_device_wrapper_t have these shapes). */
typedef VkInstance (*granite_create_instance_fn)(void *opaque, const VkInstanceCreateInfo *info);
typedef VkDevice (*granite_create_device_fn)(VkPhysicalDevice gpu, void *opaque, const VkDeviceCreateInfo *info);

typedef struct granite_context
{
	VkInstance instance;
	VkPhysicalDevice gpu;
	VkDevice device;
	struct VulkanDeviceTable device_table;
	VkPhysicalDeviceProperties gpu_props;
	VkPhysicalDeviceMemoryProperties mem_props;
	granite_queue_info queue_info;
	granite_device_features ext;
	VkPhysicalDeviceFeatures2 pdf2;
	/* the application info asked for, its names copied */
	VkApplicationInfo app;
	char *app_name;
	char *engine_name;
	unsigned num_thread_indices;
	int owned_instance;
	int owned_device;
} granite_context;

#ifdef __cplusplus
extern "C" {
#endif

void granite_queue_info_init(granite_queue_info *info);

/* The frontend's vkGetInstanceProcAddr, loaded before anything else;
 * every instance may come with its own. 0 without one. */
int granite_vulkan_loader_init(PFN_vkGetInstanceProcAddr addr);
PFN_vkGetInstanceProcAddr granite_vulkan_instance_proc_addr(void);

void granite_context_init(granite_context *ctx);
/* The device and instance destroyed where the context owns them. */
void granite_context_free(granite_context *ctx);

/* Before the instance: @app (copied; NULL for Granite's own, Vulkan 1.1)
 * at least Vulkan 1.1. */
void granite_context_set_application_info(granite_context *ctx, const VkApplicationInfo *app);

/* The instance, through @create (the frontend's) or vkCreateInstance
 * without one; Vulkan 1.1 to 1.4 as the loader has it. */
int granite_context_init_instance(granite_context *ctx, granite_create_instance_fn create, void *opaque);

/* The device on @gpu (VK_NULL_HANDLE: the best one that can present to
 * @surface, if there is a surface), through @create or vkCreateDevice. */
int granite_context_init_device(granite_context *ctx, VkPhysicalDevice gpu, VkSurfaceKHR surface,
	granite_create_device_fn create, void *opaque);

#ifdef __cplusplus
}
#endif

#endif
