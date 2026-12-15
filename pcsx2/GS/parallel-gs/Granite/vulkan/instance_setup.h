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

#ifndef GRANITE_INSTANCE_SETUP_H
#define GRANITE_INSTANCE_SETUP_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* The instance, and the GPU picked from it (instance_setup.c). */

#define GRANITE_MAX_INSTANCE_EXTENSIONS 4

#ifdef __cplusplus
extern "C" {
#endif

/* The API version the instance asks for: what the application asks, at
 * least 1.1 (what paraLLEl-GS needs of 1.2 a 1.1 device has from
 * extensions), raised to what the loader supports, up to 1.4. */
uint32_t granite_instance_api_version(uint32_t app_version, uint32_t loader_version);

/* The instance extensions to enable of the @num_available there are
 * (debug utils; portability enumeration, which lets MoltenVK and other
 * portability drivers be enumerated and sets its flag in @flags), into
 * @names (GRANITE_MAX_INSTANCE_EXTENSIONS long). Returns how many. */
uint32_t granite_instance_extensions(const VkExtensionProperties *available, uint32_t num_available,
	const char **names, VkInstanceCreateFlags *flags);

/* How much a GPU is preferred: discrete 3, integrated 2, CPU 1, and 0 for
 * anything else or a GPU below Vulkan 1.1. */
unsigned granite_gpu_score(const VkPhysicalDeviceProperties *props);

/* Whether a GPU can be used with a surface: 64 KiB uniform buffers,
 * Vulkan 1.1, and a graphics family of its @num_families that can
 * present (@present: each family's answer, asked only of graphics
 * ones). */
int granite_gpu_suitable(const VkPhysicalDeviceProperties *props, const VkQueueFamilyProperties *families,
	uint32_t num_families, const VkBool32 *present);

/* Of @count GPUs, the suitable one with the best score, the earliest of
 * equals; -1 for none. */
int granite_gpu_pick(const unsigned *scores, const int *suitable, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif
