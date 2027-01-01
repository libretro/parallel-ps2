/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS on a Metal frontend: see PGSFrontendMetal.h. MSVC C89. */

#if defined(ENABLE_METAL) && defined(HAVE_PARALLEL_GS)

#include <libretro.h>
#include <libretro_metal.h>

#include "PGSFrontendMetal.h"
#include "../../parallel-gs/metal/pgs_vk_metal.h"
#include "../../parallel-gs/Granite/util/logging.h"

extern retro_environment_t environ_cb;

static struct retro_hw_render_interface_metal *pgs_metal_iface;

int pgs_metal_open(void)
{
	struct retro_hw_render_interface_metal *iface = NULL;
	pgs_metal_iface = NULL;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void **)&iface) || !iface)
	{
		pgs_log(3, "Metal: failed to get the frontend's rendering interface.\n");
		return 0;
	}
	if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_METAL ||
		iface->interface_version != RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
	{
		pgs_log(3, "Metal: the frontend's rendering interface is of version %u, not %u.\n", iface->interface_version,
		        (unsigned)RETRO_HW_RENDER_INTERFACE_METAL_VERSION);
		return 0;
	}
	if (!pgsm_open(iface->device, iface->command_queue))
		return 0;
	pgs_metal_iface = iface;
	return 1;
}

void pgs_metal_close(void)
{
	if (!pgs_metal_iface)
		return;
	pgsm_close();
	pgs_metal_iface = NULL;
}

int pgs_metal_is_open(void)
{
	return pgs_metal_iface != NULL;
}

uint32_t pgs_metal_sync_index(uint32_t *mask)
{
	*mask = pgs_metal_iface->get_sync_index_mask(pgs_metal_iface->handle);
	return pgs_metal_iface->get_sync_index(pgs_metal_iface->handle);
}

void pgs_metal_wait_sync_index(void)
{
	pgs_metal_iface->wait_sync_index(pgs_metal_iface->handle);
}

void pgs_metal_set_image(uint64_t image)
{
	if (pgs_metal_iface)
		pgs_metal_iface->set_texture(pgs_metal_iface->handle,
			image ? pgsm_image_texture((VkImage)(uintptr_t)image) : NULL);
}

#else
typedef int pgs_frontend_metal_not_here;
#endif
