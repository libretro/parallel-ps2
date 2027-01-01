/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS on a frontend whose video driver is Metal
 * (PGSFrontendMetal.c): the frontend's device under the renderer
 * (parallel-gs/metal/pgs_vk_metal.h) and the frames handed over to it,
 * through libretro_metal.h. Apart from GSRendererPGS.c as the D3D12 one
 * is (PGSFrontendD3D12.h). MSVC C89. */

#ifndef PGS_FRONTEND_METAL_H_
#define PGS_FRONTEND_METAL_H_

#include <stdint.h>

#if defined(ENABLE_METAL)

/* The frontend's Metal interface taken and its device opened; 0 when there
 * is none or it cannot do what is needed (logged). */
int pgs_metal_open(void);
void pgs_metal_close(void);
int pgs_metal_is_open(void);

/* The sync index the next frame goes to, and in *@mask the ones there can
 * be */
uint32_t pgs_metal_sync_index(uint32_t *mask);
/* Until the frontend has committed what reads the image it was last handed
 * for it */
void pgs_metal_wait_sync_index(void);
/* @image (a VkImage), everything that draws it submitted, for the video
 * callback that follows; 0: what it has is taken back */
void pgs_metal_set_image(uint64_t image);

#else

#define pgs_metal_open() 0
#define pgs_metal_close() ((void)0)
#define pgs_metal_is_open() 0
#define pgs_metal_sync_index(mask) (*(mask) = 1u, 0u)
#define pgs_metal_wait_sync_index() ((void)0)
#define pgs_metal_set_image(image) ((void)(image))

#endif

#endif
