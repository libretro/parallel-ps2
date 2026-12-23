/* SPDX-License-Identifier: LGPL-3.0+ */

/* The Vulkan calls paraLLEl-GS makes, answered by a D3D12 device: the
 * renderer (gs/) and the Vulkan layer under it (Granite/vulkan) run
 * unchanged on a frontend whose video driver is D3D12. Not a Vulkan
 * driver: the functions they call, with the arguments they give them, and
 * anything else refused. After parallel-RDP's own (parallel-n64,
 * parallel-rdp/d3d12). MSVC C89.
 *
 * Shaders are the DXIL bank's (gs/shaders/pgs_dxil_bank.h): a pipeline's
 * module and specialization constants name an entry of it. No HLSL and no
 * shader compiler. A pipeline the bank has not got is answered with
 * VK_PIPELINE_COMPILE_REQUIRED, and the renderer draws with its dynamic
 * ubershader.
 *
 * How Vulkan's objects are D3D12's:
 *  - VkDeviceMemory is a heap, of one of five memory types: the device's
 *    for buffers, the host's for buffers (a custom heap the CPU reads and
 *    writes, mapped for as long as it lives), the device's for textures
 *    and the device's for render targets (resource heap tier 1 keeps the
 *    three apart), and, with GPU upload heaps (resizable BAR), the
 *    device's for buffers that the CPU writes: what shaders read of a
 *    frame's constants is not across the bus then, as on Vulkan.
 *  - A VkBuffer and a VkImage are resources placed in their memory.
 *  - A descriptor set is a run of descriptors in one shader-visible heap,
 *    written when the set is updated; binding it sets a root table and
 *    copies nothing.
 *  - A pipeline layout is a root signature: the push constants (b0 of
 *    space 30), then each set's table and sampler table. Binding B of set
 *    S is register B of space S. A storage buffer has two descriptors, a
 *    UAV and an SRV (pgs_dxil_read_only.h).
 *  - A command buffer is a command list with its own allocator. A buffer
 *    is in the common state where a list begins, and its states within
 *    the list are tracked in it; lists go to one ExecuteCommandLists call
 *    for as long as the states one leaves its buffers in are the ones the
 *    next takes them up in.
 *  - A timeline semaphore is an ID3D12Fence.
 *  - An image's layout is a resource state.
 *  - vkCmdFillBuffer, and a copy within one buffer, neither of which
 *    D3D12 has, are dispatches (gs/shaders/buffer_ops.comp).
 *  - The pipeline cache's data is a serialized ID3D12PipelineLibrary. The
 *    data given to vkCreatePipelineCache is lent until
 *    vkDestroyPipelineCache, which Vulkan does not ask. */

#ifndef PGS_VK_D3D12_H_
#define PGS_VK_D3D12_H_

#if defined(_WIN32) && defined(HAVE_D3D12) && defined(HAVE_PARALLEL_GS)

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vk_platform.h>
#include <vulkan/vulkan_core.h>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12Resource;
struct ID3D12Fence;

/* The frontend's device and queue taken up; 0 where the device cannot do
 * what is needed (logged). One at a time. */
int pgs12_open(struct ID3D12Device *device, struct ID3D12CommandQueue *queue);
/* After everything made through it is gone. */
void pgs12_close(void);

/* Every function by its Vulkan name, NULL for one that is not here: what
 * granite_vulkan_loader_init takes. vkCreateInstance, the physical device
 * and vkCreateDevice are the device opened. */
PFN_vkVoidFunction VKAPI_CALL pgs12_get_instance_proc_addr(VkInstance instance, const char *name);

/* An image as D3D12 names it: its resource, and its DXGI_FORMAT. */
struct ID3D12Resource *pgs12_image_resource(VkImage image, unsigned *format);

/* The D3D12_RESOURCE_STATES an image is in in VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
 * the state the frontend asks for the frame in. */
void pgs12_set_present_state(unsigned state);

/* The device's fence made to signal once everything submitted so far has
 * run, and the value it has then. NULL: the device is lost. */
struct ID3D12Fence *pgs12_signal(uint64_t *value);

/* For the tests: calls given what is not done here, and pipelines made,
 * loaded from the pipeline cache and not in the bank. */
void pgs12_counts(unsigned counts[4]);

#endif
#endif
