/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS on a frontend whose video driver is D3D12
 * (PGSFrontendD3D12.c): the frontend's device under the renderer
 * (parallel-gs/d3d12/pgs_vk_d3d12.h) and the frames handed over to it,
 * through libretro_d3d12.h. Apart from GSRendererPGS.c, which has the
 * Vulkan side of both, for Windows' headers. MSVC C89. */

#ifndef PGS_FRONTEND_D3D12_H_
#define PGS_FRONTEND_D3D12_H_

#include <stdint.h>

#if defined(_WIN32) && defined(HAVE_D3D12)

/* The frontend's D3D12 interface taken and its device opened; 0 when there
 * is none or it cannot do what is needed (logged). */
int pgs_d3d12_open(void);
void pgs_d3d12_close(void);
int pgs_d3d12_is_open(void);

/* The sync index the next frame goes to, and in *@mask the ones there can
 * be (one of one on version 1 of the interface). */
uint32_t pgs_d3d12_sync_index(uint32_t *mask);
/* Until the frontend is done with the image it was last handed for it */
void pgs_d3d12_wait_sync_index(void);
/* @image (a VkImage), everything that draws it submitted, for the video
 * callback that follows */
void pgs_d3d12_set_image(uint64_t image);
/* @image as the frontend takes it: the ID3D12Resource, its DXGI format,
 * and the state VK_IMAGE_LAYOUT_PRESENT_SRC_KHR leaves it in */
uint64_t pgs_d3d12_resource(uint64_t image, unsigned *format, unsigned *state);

#else

#define pgs_d3d12_open() 0
#define pgs_d3d12_close() ((void)0)
#define pgs_d3d12_is_open() 0
#define pgs_d3d12_sync_index(mask) (*(mask) = 1u, 0u)
#define pgs_d3d12_wait_sync_index() ((void)0)
#define pgs_d3d12_set_image(image) ((void)(image))
#define pgs_d3d12_resource(image, format, state) (*(format) = *(state) = 0u, (void)(image), (uint64_t)0)

#endif

#endif
