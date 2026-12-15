/* Granite's render passes in C (Granite/vulkan/render_pass.c) against
 * the RenderPass constructor it replaced (render_pass_reference.hpp, cut
 * from git), through a fake vkCreateRenderPass2 that writes down the
 * whole description it is given: every attachment (format, samples,
 * load and store ops for colour and stencil, layouts, flags), every
 * colour and the depth reference, the subpass, and every pNext and
 * count. One to eight attachments of formats and sample counts at
 * random, under every combination of clear, load and store bits for
 * the first three (and random ones past them), clear and load never
 * both set, as Granite asserts. The two descriptions must be the same,
 * and a pass the driver refuses must come back as VK_NULL_HANDLE from
 * both. So must an image view's framebuffer (granite_framebuffer_create,
 * against image.cpp's, cut from git): the same description, refused the
 * same way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "render_pass_reference.hpp"
#include "render_pass.h"

static uint64_t s_rng = 0x9B05688C2B3E6C1Full;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}

static std::vector<uint64_t> s_desc;
static bool s_refuse;
static uint64_t s_next_handle = 0x1000;

static void put(uint64_t v) { s_desc.push_back(v); }

static VkResult VKAPI_CALL fake_create_render_pass2(VkDevice device, const VkRenderPassCreateInfo2 *info,
                                                    const VkAllocationCallbacks *alloc, VkRenderPass *rp)
{
	uint32_t i, s;
	s_desc.clear();
	put((uint64_t)(uintptr_t)device);
	put((uint64_t)(uintptr_t)alloc);
	put(info->sType);
	put((uint64_t)(uintptr_t)info->pNext);
	put(info->flags);
	put(info->attachmentCount);
	for (i = 0; i < info->attachmentCount; i++)
	{
		const VkAttachmentDescription2 *a = &info->pAttachments[i];
		put(a->sType); put((uint64_t)(uintptr_t)a->pNext); put(a->flags); put(a->format); put(a->samples);
		put(a->loadOp); put(a->storeOp); put(a->stencilLoadOp); put(a->stencilStoreOp);
		put(a->initialLayout); put(a->finalLayout);
	}
	put(info->subpassCount);
	for (s = 0; s < info->subpassCount; s++)
	{
		const VkSubpassDescription2 *sp = &info->pSubpasses[s];
		put(sp->sType); put((uint64_t)(uintptr_t)sp->pNext); put(sp->flags); put(sp->pipelineBindPoint);
		put(sp->viewMask); put(sp->inputAttachmentCount); put(sp->colorAttachmentCount);
		for (i = 0; i < sp->colorAttachmentCount; i++)
		{
			const VkAttachmentReference2 *r = &sp->pColorAttachments[i];
			put(r->sType); put((uint64_t)(uintptr_t)r->pNext); put(r->attachment); put(r->layout); put(r->aspectMask);
		}
		put(sp->pResolveAttachments != NULL);
		put(sp->pDepthStencilAttachment != NULL);
		if (sp->pDepthStencilAttachment)
		{
			const VkAttachmentReference2 *r = sp->pDepthStencilAttachment;
			put(r->sType); put((uint64_t)(uintptr_t)r->pNext); put(r->attachment); put(r->layout); put(r->aspectMask);
		}
		put(sp->preserveAttachmentCount);
	}
	put(info->dependencyCount);
	put(info->correlatedViewMaskCount);
	if (s_refuse)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	*rp = (VkRenderPass)(uintptr_t)s_next_handle++;
	return VK_SUCCESS;
}

static std::vector<VkRenderPass> s_destroyed;
static void VKAPI_CALL fake_destroy_render_pass(VkDevice, VkRenderPass rp, const VkAllocationCallbacks *)
{
	s_destroyed.push_back(rp);
}

extern "C" void pgs_log(int, const char *, ...) {}

static std::vector<uint64_t> s_fb;
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_framebuffer(VkDevice device, const VkFramebufferCreateInfo *info,
                                                              const VkAllocationCallbacks *alloc, VkFramebuffer *fb)
{
	s_fb.clear();
	s_fb.push_back((uintptr_t)device); s_fb.push_back(info->sType); s_fb.push_back(info->pNext != NULL);
	s_fb.push_back(info->flags); s_fb.push_back((uint64_t)(uintptr_t)info->renderPass);
	s_fb.push_back(info->attachmentCount);
	for (uint32_t i = 0; i < info->attachmentCount; i++)
		s_fb.push_back((uint64_t)(uintptr_t)info->pAttachments[i]);
	s_fb.push_back(info->width); s_fb.push_back(info->height); s_fb.push_back(info->layers);
	s_fb.push_back(alloc != NULL);
	if (s_refuse)
	{
		/* (whatever a refusing driver leaves there is not a framebuffer) */
		*fb = (VkFramebuffer)(uintptr_t)0xbad;
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*fb = (VkFramebuffer)(uintptr_t)0xfb0;
	return VK_SUCCESS;
}

int main(void)
{
	static const VkFormat formats[] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_UINT, VK_FORMAT_R16G16_UINT,
	                                    VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R32G32B32A32_SFLOAT };
	VulkanDeviceTable table;
	const VkDevice device = (VkDevice)(uintptr_t)0xd00d;
	unsigned fails = 0, passes = 0, n;
	uint32_t ops;

	memset(&table, 0, sizeof(table));
	table.vkCreateRenderPass2 = fake_create_render_pass2;
	table.vkDestroyRenderPass = fake_destroy_render_pass;

	for (n = 1; n <= 8; n++)
		for (ops = 0; ops < 512; ops++)
		{
			render_pass_reference::RenderPassInfo info;
			uint32_t fmt[8], smp[8], i, clear = 0, load = 0, store = 0;
			std::vector<uint64_t> d_old;
			VkRenderPass r_old, r_new;
			memset(&info, 0, sizeof(info));
			/* (each of the first three: clear, load or neither, stored or not) */
			for (i = 0; i < n; i++)
			{
				const uint32_t k = i < 3 ? (ops >> (3 * i)) & 7 : rnd() & 7;
				const uint32_t op = k % 3;
				if (op == 1)
					clear |= 1u << i;
				else if (op == 2)
					load |= 1u << i;
				if (k & 4)
					store |= 1u << i;
				fmt[i] = formats[rnd() % 5];
				smp[i] = 1u << (rnd() % 5);
				info.formats[i] = (VkFormat)fmt[i];
				info.samples[i] = (VkSampleCountFlagBits)smp[i];
			}
			info.num_color_attachments = n;
			info.clear_attachments = clear;
			info.load_attachments = load;
			info.store_attachments = store;
			s_refuse = (rnd() % 16) == 0;

			r_old = render_pass_reference::make_render_pass(table, device, info);
			d_old = s_desc;
			r_new = granite_render_pass_create(device, &table, n, fmt, smp, clear, load, store);
			passes++;
			if ((d_old != s_desc || (r_old == VK_NULL_HANDLE) != (r_new == VK_NULL_HANDLE)) && fails++ < 10)
				printf("FAIL %u attachments, ops %u: the descriptions differ\n", n, ops);
			s_destroyed.clear();
			granite_render_pass_destroy(device, &table, r_new);
			granite_render_pass_destroy(device, &table, VK_NULL_HANDLE);
			if ((s_destroyed.size() != (r_new != VK_NULL_HANDLE ? 1u : 0u) ||
			     (r_new != VK_NULL_HANDLE && s_destroyed[0] != r_new)) &&
			    fails++ < 10)
				printf("FAIL %u attachments, ops %u: destroyed wrongly\n", n, ops);
		}

	table.vkCreateFramebuffer = fake_create_framebuffer;
	for (n = 0; n < 4096; n++)
	{
		render_pass_reference::FbPass pass = { (VkRenderPass)(uintptr_t)(0x100 + rnd() % 8) };
		render_pass_reference::FbView view = { (VkImageView)(uintptr_t)(0x200 + rnd() % 8) };
		render_pass_reference::FbImageInfo image = { 1 + rnd() % 4096, 1 + rnd() % 4096 };
		s_refuse = (rnd() % 8) == 0;
		VkFramebuffer f_old = render_pass_reference::make_framebuffer(table, device, &pass, view, image);
		std::vector<uint64_t> d_old = s_fb;
		VkFramebuffer f_new = granite_framebuffer_create(device, &table, pass.rp, view.view, image.width, image.height);
		passes++;
		if ((d_old != s_fb || f_old != f_new) && fails++ < 10)
			printf("FAIL framebuffer %u: differs\n", n);
	}

	printf("%s: granite render passes, %u descriptions, %u differ\n", fails ? "FAIL" : "PASS", passes, fails);
	return fails != 0;
}
