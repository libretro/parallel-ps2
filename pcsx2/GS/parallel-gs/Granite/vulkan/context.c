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

/* The Vulkan instance and device (context.h). */

#include <stdlib.h>
#include <string.h>

#include "context.h"
#include "instance_setup.h"

/* (3 error, 1 info) */
void pgs_log(int level, const char *fmt, ...);

/* Set by granite_vulkan_loader_init, which the renderer calls as it makes
 * its instance (GSRendererPGS), before any other thread reaches Vulkan. */
static PFN_vkGetInstanceProcAddr granite_instance_proc_addr;

void granite_queue_info_init(granite_queue_info *info)
{
	unsigned q;
	for (q = 0; q < GRANITE_QUEUE_COUNT; q++)
	{
		info->queues[q] = VK_NULL_HANDLE;
		info->family_indices[q] = VK_QUEUE_FAMILY_IGNORED;
	}
}

int granite_vulkan_loader_init(PFN_vkGetInstanceProcAddr addr)
{
	/* the frontend's, always: libretro's context negotiation hands it
	 * over with the instance it asks for */
	if (!addr)
		return 0;
	granite_instance_proc_addr = addr;
	gs_vk_init(addr);
	return 1;
}

PFN_vkGetInstanceProcAddr granite_vulkan_instance_proc_addr(void)
{
	return granite_instance_proc_addr;
}

static void granite_context_default_app(granite_context *ctx)
{
	free(ctx->app_name);
	free(ctx->engine_name);
	ctx->app_name = ctx->engine_name = NULL;
	memset(&ctx->app, 0, sizeof(ctx->app));
	ctx->app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	ctx->app.pApplicationName = "Granite";
	ctx->app.pEngineName = "Granite";
	ctx->app.apiVersion = VK_API_VERSION_1_1;
}

void granite_context_init(granite_context *ctx)
{
	memset(ctx, 0, sizeof(*ctx));
	granite_device_features_init(&ctx->ext);
	granite_queue_info_init(&ctx->queue_info);
	granite_context_default_app(ctx);
	ctx->num_thread_indices = 1;
}

static char *granite_copy_name(const char *name)
{
	char *copy;
	size_t len;
	if (!name)
		return NULL;
	len = strlen(name) + 1;
	copy = (char *)malloc(len);
	if (copy)
		memcpy(copy, name, len);
	return copy;
}

void granite_context_set_application_info(granite_context *ctx, const VkApplicationInfo *app)
{
	granite_context_default_app(ctx);
	if (!app)
		return;
	ctx->app = *app;
	ctx->app_name = granite_copy_name(app->pApplicationName);
	ctx->engine_name = granite_copy_name(app->pEngineName);
	ctx->app.pApplicationName = ctx->app_name;
	ctx->app.pEngineName = ctx->engine_name;
}

static void granite_context_destroy_device(granite_context *ctx)
{
	if (ctx->device != VK_NULL_HANDLE)
		ctx->device_table.vkDeviceWaitIdle(ctx->device);
	if (ctx->owned_device && ctx->device != VK_NULL_HANDLE)
	{
		ctx->device_table.vkDestroyDevice(ctx->device, NULL);
		ctx->device = VK_NULL_HANDLE;
		ctx->owned_device = 0;
	}
}

static void granite_context_destroy_instance(granite_context *ctx)
{
	if (ctx->owned_instance && ctx->instance != VK_NULL_HANDLE)
	{
		vkDestroyInstance(ctx->instance, NULL);
		ctx->instance = VK_NULL_HANDLE;
		ctx->owned_instance = 0;
	}
}

void granite_context_free(granite_context *ctx)
{
	granite_context_destroy_device(ctx);
	granite_context_destroy_instance(ctx);
	free(ctx->app_name);
	free(ctx->engine_name);
	ctx->app_name = ctx->engine_name = NULL;
}

static int granite_context_create_instance(granite_context *ctx, granite_create_instance_fn create, void *opaque)
{
	VkInstanceCreateInfo info;
	VkApplicationInfo app = ctx->app;
	const uint32_t loader_version = gs_vk_instance_version();
	const char *names[GRANITE_MAX_INSTANCE_EXTENSIONS];
	VkExtensionProperties *queried = NULL;
	VkLayerProperties *layers = NULL;
	uint32_t ext_count = 0, layer_count = 0, i;

	app.apiVersion = granite_instance_api_version(app.apiVersion, loader_version);
	if (loader_version < app.apiVersion)
	{
		pgs_log(3, "Vulkan loader does not support required Vulkan version.\n");
		return 0;
	}

	vkEnumerateInstanceExtensionProperties(NULL, &ext_count, NULL);
	if (ext_count)
	{
		queried = (VkExtensionProperties *)malloc(ext_count * sizeof(*queried));
		if (!queried)
			return 0;
		vkEnumerateInstanceExtensionProperties(NULL, &ext_count, queried);
	}

	vkEnumerateInstanceLayerProperties(&layer_count, NULL);
	pgs_log(1, "Layer count: %u\n", (unsigned)layer_count);
	if (layer_count)
	{
		layers = (VkLayerProperties *)malloc(layer_count * sizeof(*layers));
		if (layers)
		{
			vkEnumerateInstanceLayerProperties(&layer_count, layers);
			for (i = 0; i < layer_count; i++)
				pgs_log(1, "Found layer: %s.\n", layers[i].layerName);
			free(layers);
		}
	}

	/* (instance_setup.c) */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &app;
	info.enabledExtensionCount = granite_instance_extensions(queried, ext_count, names, &info.flags);
	info.ppEnabledExtensionNames = info.enabledExtensionCount ? names : NULL;
	for (i = 0; i < info.enabledExtensionCount; i++)
		pgs_log(1, "Enabling instance extension: %s.\n", info.ppEnabledExtensionNames[i]);

	/* (an instance kept from before, not the context's to destroy, is
	 * reused: libretro's context negotiation v1) */
	if (ctx->instance == VK_NULL_HANDLE)
	{
		if (create)
			ctx->instance = create(opaque, &info);
		else if (vkCreateInstance(&info, NULL, &ctx->instance) != VK_SUCCESS)
			ctx->instance = VK_NULL_HANDLE;
		if (ctx->instance == VK_NULL_HANDLE)
		{
			free(queried);
			return 0;
		}
		ctx->ext.instance_api_core_version = app.apiVersion;
	}
	free(queried);

	gs_vk_load_instance_functions(ctx->instance);
	return 1;
}

int granite_context_init_instance(granite_context *ctx, granite_create_instance_fn create, void *opaque)
{
	granite_context_destroy_device(ctx);
	granite_context_destroy_instance(ctx);
	ctx->owned_instance = 1;
	if (!granite_context_create_instance(ctx, create, opaque))
	{
		granite_context_destroy_instance(ctx);
		pgs_log(3, "Failed to create Vulkan instance.\n");
		return 0;
	}
	return 1;
}

/* Whether @gpu can present to @surface (anything can without one): from
 * its properties and which of its graphics families present
 * (instance_setup.c). */
static int granite_gpu_presents(VkPhysicalDevice gpu, VkSurfaceKHR surface)
{
	VkPhysicalDeviceProperties props;
	VkQueueFamilyProperties *families;
	VkBool32 *present;
	uint32_t count = 0, i;
	int ok;

	if (surface == VK_NULL_HANDLE)
		return 1;
	vkGetPhysicalDeviceProperties(gpu, &props);
	vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, NULL);
	families = (VkQueueFamilyProperties *)malloc((count ? count : 1) * sizeof(*families));
	present = (VkBool32 *)malloc((count ? count : 1) * sizeof(*present));
	if (!families || !present)
	{
		free(families);
		free(present);
		return 0;
	}
	vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families);
	for (i = 0; i < count; i++)
	{
		present[i] = VK_FALSE;
		if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
		    vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, surface, &present[i]) != VK_SUCCESS)
			present[i] = VK_FALSE;
	}
	ok = granite_gpu_suitable(&props, families, count, present) != 0;
	free(families);
	free(present);
	return ok;
}

/* The suitable GPU with the best score, the earliest of equals. */
static VkPhysicalDevice granite_pick_gpu(VkInstance instance, VkSurfaceKHR surface)
{
	VkPhysicalDevice *gpus, pick = VK_NULL_HANDLE;
	unsigned *scores;
	int *suitable;
	uint32_t count = 0, i;
	int best;

	if (vkEnumeratePhysicalDevices(instance, &count, NULL) != VK_SUCCESS || count == 0)
		return VK_NULL_HANDLE;
	gpus = (VkPhysicalDevice *)malloc(count * sizeof(*gpus));
	scores = (unsigned *)malloc(count * sizeof(*scores));
	suitable = (int *)malloc(count * sizeof(*suitable));
	if (gpus && scores && suitable && vkEnumeratePhysicalDevices(instance, &count, gpus) == VK_SUCCESS)
	{
		for (i = 0; i < count; i++)
		{
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(gpus[i], &props);
			pgs_log(1, "Found Vulkan GPU: %s\n", props.deviceName);
			pgs_log(1, "    API: %u.%u.%u\n", VK_VERSION_MAJOR(props.apiVersion),
				VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion));
			pgs_log(1, "    Driver: %u.%u.%u\n", VK_VERSION_MAJOR(props.driverVersion),
				VK_VERSION_MINOR(props.driverVersion), VK_VERSION_PATCH(props.driverVersion));
			scores[i] = granite_gpu_score(&props);
			suitable[i] = granite_gpu_presents(gpus[i], surface);
		}
		best = granite_gpu_pick(scores, suitable, count);
		if (best >= 0)
			pick = gpus[best];
	}
	free(gpus);
	free(scores);
	free(suitable);
	return pick;
}

/* The device's queues, from the families' properties and which present
 * (queue_plan.c); the create infos into @infos, pointing into
 * @priorities. */
static int granite_plan_queues(granite_context *ctx, VkSurfaceKHR surface, granite_queue_plan *plan,
	VkDeviceQueueCreateInfo **infos, float **priorities)
{
	VkQueueFamilyProperties2 *props;
	VkBool32 *present = NULL;
	uint32_t *offsets;
	uint32_t count = 0, i;
	int ok;

	vkGetPhysicalDeviceQueueFamilyProperties2(ctx->gpu, &count, NULL);
	props = (VkQueueFamilyProperties2 *)calloc(count ? count : 1, sizeof(*props));
	offsets = (uint32_t *)malloc((count ? count : 1) * sizeof(*offsets));
	*priorities = (float *)malloc((count ? count : 1) * GRANITE_QUEUE_COUNT * sizeof(float));
	*infos = (VkDeviceQueueCreateInfo *)malloc((count ? count : 1) * sizeof(VkDeviceQueueCreateInfo));
	if (surface != VK_NULL_HANDLE)
		present = (VkBool32 *)malloc((count ? count : 1) * sizeof(*present));
	ok = props && offsets && *priorities && *infos && (surface == VK_NULL_HANDLE || present);
	if (ok)
	{
		for (i = 0; i < count; i++)
			props[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
		vkGetPhysicalDeviceQueueFamilyProperties2(ctx->gpu, &count, props);
		for (i = 0; present && i < count; i++)
			if (vkGetPhysicalDeviceSurfaceSupportKHR(ctx->gpu, i, surface, &present[i]) != VK_SUCCESS)
				present[i] = VK_FALSE;
		ok = granite_queue_plan_make(plan, props, count, present, offsets, *priorities, *infos);
	}
	free(props);
	free(offsets);
	free(present);
	return ok;
}

static int granite_context_create_device(granite_context *ctx, VkPhysicalDevice gpu, VkSurfaceKHR surface,
	granite_create_device_fn create, void *opaque)
{
	VkExtensionProperties *queried = NULL;
	VkDeviceQueueCreateInfo *queue_infos = NULL;
	float *priorities = NULL;
	granite_queue_plan plan;
	granite_device_extensions enabled;
	granite_device_properties_query props;
	VkDeviceCreateInfo device_info;
	uint32_t ext_count = 0, q, i;
	int ok = 0;

	if (gpu == VK_NULL_HANDLE)
	{
		gpu = granite_pick_gpu(ctx->instance, surface);
		if (gpu == VK_NULL_HANDLE)
		{
			pgs_log(3, "Found not GPU which supports surface.\n");
			return 0;
		}
	}
	else if (!granite_gpu_presents(gpu, surface))
	{
		pgs_log(3, "Selected physical device does not support surface.\n");
		return 0;
	}
	ctx->gpu = gpu;

	vkGetPhysicalDeviceProperties(gpu, &ctx->gpu_props);
	/* core device functionality where both the instance and the device
	 * have it */
	ctx->ext.device_api_core_version = ctx->ext.instance_api_core_version < ctx->gpu_props.apiVersion ?
		ctx->ext.instance_api_core_version : ctx->gpu_props.apiVersion;
	pgs_log(1, "Using Vulkan GPU: %s\n", ctx->gpu_props.deviceName);
	if (ctx->ext.device_api_core_version < VK_API_VERSION_1_1)
	{
		pgs_log(3, "Found no Vulkan GPU which supports Vulkan 1.1.\n");
		return 0;
	}
	vkGetPhysicalDeviceMemoryProperties(gpu, &ctx->mem_props);

	granite_queue_info_init(&ctx->queue_info);
	if (!granite_plan_queues(ctx, surface, &plan, &queue_infos, &priorities))
	{
		pgs_log(3, "Could not find suitable graphics queue.\n");
		goto out;
	}
	for (q = 0; q < GRANITE_QUEUE_COUNT; q++)
		ctx->queue_info.family_indices[q] = plan.family[q];

	vkEnumerateDeviceExtensionProperties(gpu, NULL, &ext_count, NULL);
	if (ext_count)
	{
		queried = (VkExtensionProperties *)malloc(ext_count * sizeof(*queried));
		if (!queried)
			goto out;
		vkEnumerateDeviceExtensionProperties(gpu, NULL, &ext_count, queried);
	}

	/* the extensions, features and properties (device_features.c) */
	if (!granite_device_features_chain(&ctx->ext, &ctx->pdf2, queried, ext_count, &enabled))
		goto out;
	vkGetPhysicalDeviceFeatures2(gpu, &ctx->pdf2);
	granite_device_features_settle(&ctx->ext, &ctx->pdf2, &enabled);
	granite_device_properties_chain(&ctx->ext, &props, &enabled);
	vkGetPhysicalDeviceProperties2(gpu, &props.props);
	granite_device_properties_settle(&ctx->ext, &props);

	memset(&device_info, 0, sizeof(device_info));
	device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_info.pNext = &ctx->pdf2;
	device_info.pQueueCreateInfos = queue_infos;
	device_info.queueCreateInfoCount = plan.num_infos;
	device_info.enabledExtensionCount = enabled.count;
	device_info.ppEnabledExtensionNames = enabled.count ? enabled.names : NULL;
	for (i = 0; i < enabled.count; i++)
		pgs_log(1, "Enabling device extension: %s.\n", enabled.names[i]);

	if (create)
		ctx->device = create(gpu, opaque, &device_info);
	else if (vkCreateDevice(gpu, &device_info, NULL, &ctx->device) != VK_SUCCESS)
		ctx->device = VK_NULL_HANDLE;
	if (ctx->device == VK_NULL_HANDLE)
		goto out;

	gs_vk_load_device_table(&ctx->device_table, ctx->device);

	/* a core entry point past the device's version is the extension's */
	if (ctx->ext.device_api_core_version < VK_API_VERSION_1_2)
	{
		ctx->device_table.vkCreateRenderPass2 = ctx->device_table.vkCreateRenderPass2KHR;
		ctx->device_table.vkGetBufferDeviceAddress = ctx->device_table.vkGetBufferDeviceAddressKHR;
		ctx->device_table.vkGetSemaphoreCounterValue = ctx->device_table.vkGetSemaphoreCounterValueKHR;
		ctx->device_table.vkWaitSemaphores = ctx->device_table.vkWaitSemaphoresKHR;
	}
	if (ctx->ext.device_api_core_version < VK_API_VERSION_1_3)
	{
		ctx->device_table.vkQueueSubmit2 = ctx->device_table.vkQueueSubmit2KHR;
		ctx->device_table.vkCmdPipelineBarrier2 = ctx->device_table.vkCmdPipelineBarrier2KHR;
	}
	if (ctx->ext.device_api_core_version < VK_API_VERSION_1_4)
		ctx->device_table.vkCmdPushDescriptorSetWithTemplate = ctx->device_table.vkCmdPushDescriptorSetWithTemplateKHR;

	for (q = 0; q < GRANITE_QUEUE_COUNT; q++)
		if (ctx->queue_info.family_indices[q] != VK_QUEUE_FAMILY_IGNORED)
			ctx->device_table.vkGetDeviceQueue(ctx->device, ctx->queue_info.family_indices[q], plan.index[q],
				&ctx->queue_info.queues[q]);
	ok = 1;

out:
	free(queried);
	free(queue_infos);
	free(priorities);
	return ok;
}

int granite_context_init_device(granite_context *ctx, VkPhysicalDevice gpu, VkSurfaceKHR surface,
	granite_create_device_fn create, void *opaque)
{
	ctx->owned_device = 1;
	if (!granite_context_create_device(ctx, gpu, surface, create, opaque))
	{
		granite_context_destroy_device(ctx);
		pgs_log(3, "Failed to create Vulkan device.\n");
		return 0;
	}
	return 1;
}
