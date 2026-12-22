/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS on a D3D12 frontend: see PGSFrontendD3D12.h. MSVC C89. */

#if defined(_WIN32) && defined(HAVE_D3D12) && defined(HAVE_PARALLEL_GS)

#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <windows.h>
#include <d3d12.h>

#include <libretro.h>
#include <libretro_d3d12.h>

#include "PGSFrontendD3D12.h"
#include "../../parallel-gs/d3d12/pgs_vk_d3d12.h"
#include "../../parallel-gs/Granite/util/logging.h"

extern retro_environment_t environ_cb;

static struct retro_hw_render_interface_d3d12 *pgs_d3d12_iface;

int pgs_d3d12_open(void)
{
	pgs_d3d12_iface = NULL;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void **)&pgs_d3d12_iface) || !pgs_d3d12_iface)
	{
		pgs_log(3, "D3D12: failed to get the frontend's rendering interface.\n");
		return 0;
	}
	if (pgs_d3d12_iface->interface_type != RETRO_HW_RENDER_INTERFACE_D3D12 ||
		(pgs_d3d12_iface->interface_version != RETRO_HW_RENDER_INTERFACE_D3D12_VERSION &&
		pgs_d3d12_iface->interface_version != RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2))
	{
		pgs_log(3, "D3D12: the frontend's rendering interface is of version %u, not 1 or 2.\n",
		        pgs_d3d12_iface->interface_version);
		pgs_d3d12_iface = NULL;
		return 0;
	}
	if (!pgs12_open((struct ID3D12Device *)pgs_d3d12_iface->device,
			(struct ID3D12CommandQueue *)pgs_d3d12_iface->queue))
	{
		pgs_d3d12_iface = NULL;
		return 0;
	}
	/* (what VK_IMAGE_LAYOUT_PRESENT_SRC_KHR leaves the frame in) */
	pgs12_set_present_state((unsigned)pgs_d3d12_iface->required_state);
	return 1;
}

void pgs_d3d12_close(void)
{
	if (!pgs_d3d12_iface)
		return;
	pgs12_close();
	pgs_d3d12_iface = NULL;
}

int pgs_d3d12_is_open(void)
{
	return pgs_d3d12_iface != NULL;
}

static int pgs_d3d12_fenced(void)
{
	return pgs_d3d12_iface->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
}

uint32_t pgs_d3d12_sync_index(uint32_t *mask)
{
	*mask = 1;
	if (!pgs_d3d12_fenced())
		return 0;
	*mask = pgs_d3d12_iface->get_sync_index_mask(pgs_d3d12_iface->handle);
	return pgs_d3d12_iface->get_sync_index(pgs_d3d12_iface->handle);
}

void pgs_d3d12_wait_sync_index(void)
{
	if (pgs_d3d12_fenced())
		pgs_d3d12_iface->wait_sync_index(pgs_d3d12_iface->handle);
}

uint64_t pgs_d3d12_resource(uint64_t image, unsigned *format, unsigned *state)
{
	*state = (unsigned)pgs_d3d12_iface->required_state;
	return (uint64_t)(uintptr_t)pgs12_image_resource((VkImage)(uintptr_t)image, format);
}

void pgs_d3d12_set_image(uint64_t image)
{
	unsigned format;
	ID3D12Resource *resource = (ID3D12Resource *)pgs12_image_resource((VkImage)(uintptr_t)image, &format);
	if (pgs_d3d12_fenced())
	{
		uint64_t value;
		ID3D12Fence *fence = (ID3D12Fence *)pgs12_signal(&value);
		pgs_d3d12_iface->set_texture_fenced(pgs_d3d12_iface->handle, resource, (DXGI_FORMAT)format, fence, value);
	}
	else
		/* (the frontend copies it before the video callback returns, on the
		 * queue that draws it) */
		pgs_d3d12_iface->set_texture(pgs_d3d12_iface->handle, resource, (DXGI_FORMAT)format);
}

#else
typedef int pgs_frontend_d3d12_not_here;
#endif
