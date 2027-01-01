/* SPDX-License-Identifier: LGPL-3.0+ */

/* The Vulkan calls paraLLEl-GS makes, answered by a Metal device: the
 * renderer (gs/) and the Vulkan layer under it (Granite/vulkan) run
 * unchanged on a frontend whose video driver is Metal. Not a Vulkan
 * driver: the functions they call, with the arguments they give them, and
 * anything else refused. After parallel-RDP's own (parallel-n64,
 * parallel-rdp/metal). MSVC C89: Metal through the Objective-C runtime.
 *
 * Shaders are the renderer's SPIR-V, made Apple's AIR when a pipeline is
 * (pgs_spv_air.h), with its specialization constants in it. No Metal
 * source and no shader compiler; Metal makes the GPU's code of the AIR, as
 * it does of any library that was compiled ahead.
 *
 * It needs the functions of SIMD groups and 32 lanes in one: Apple's GPUs
 * from the A14 and the M1 on. On another the core keeps its other Metal
 * renderer (Renderers/Metal).
 *
 * How Vulkan's objects are Metal's:
 *  - VkDeviceMemory is a buffer, the GPU's own or one the CPU has too (for
 *    as long as it lives), and a VkBuffer a part of it. Memory for images
 *    is nothing: each is a texture of its own.
 *  - A descriptor set is the buffers, textures and samplers themselves. A
 *    draw or dispatch gives the encoder those its shader has, where they
 *    are not there yet. There is no descriptor indexing: a pass has up to
 *    PGS_FIXED_TEXTURES textures, which the renderer knows how to do with.
 *  - A command buffer is an MTLCommandBuffer. Dispatches go side by side
 *    in an encoder until a barrier, as on Vulkan; between encoders Metal
 *    keeps the order of writes and reads itself.
 *  - A timeline semaphore's value, and a fence, is the command buffer that
 *    signals it; Metal says when one is done.
 *  - An image has no layouts.
 *  - The pipeline cache's data is the shaders' AIR. The data given to
 *    vkCreatePipelineCache is lent until vkDestroyPipelineCache, which
 *    Vulkan does not ask. */

#ifndef PGS_VK_METAL_H_
#define PGS_VK_METAL_H_

#if defined(ENABLE_METAL) && defined(HAVE_PARALLEL_GS)

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vk_platform.h>
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The frontend's id<MTLDevice> and id<MTLCommandQueue> taken up; 0 where
 * the GPU cannot do what is needed (logged). One at a time. */
int pgsm_open(void *device, void *queue);
/* After everything made through it is gone. */
void pgsm_close(void);

/* Every function by its Vulkan name, NULL for one that is not here: what
 * granite_vulkan_loader_init takes. vkCreateInstance, the physical device
 * and vkCreateDevice are the device opened. */
PFN_vkVoidFunction VKAPI_CALL pgsm_get_instance_proc_addr(VkInstance instance, const char *name);

/* An image's id<MTLTexture>, the image's own */
void *pgsm_image_texture(VkImage image);

/* For the tests: calls given what is not done here, shaders translated,
 * pipelines made, shaders out of the pipeline cache. */
void pgsm_counts(unsigned counts[4]);

#ifdef __cplusplus
}
#endif

#endif
#endif
