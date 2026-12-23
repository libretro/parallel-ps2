/* The recorded commands in C (Granite/vulkan/command_record.c) against
 * the command buffer's code they replaced (cmd_record_reference.hpp, cut
 * from git): buffer and image copies, memory and image barriers, a
 * render pass begun over framebuffers of every size with any clears, and
 * debug labels with and without a colour. What each Vulkan call is handed
 * is read out field by field through every pointer and must be the same,
 * as must the viewport and scissor a render pass leaves. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "command_record.h"
#include "cmd_record_reference.hpp"

static uint64_t s_rng = 0x6A09E667F3BCC908ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

static int s_side;
static std::vector<uint64_t> s_log[2];
static void w(uint64_t v) { s_log[s_side].push_back(v); }
static void wf(float f) { uint32_t u; memcpy(&u, &f, 4); w(u); }
static void wbytes(const void *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		w(((const uint8_t *)p)[i]);
}
/* a structure with no pointers in it past its header, by its bytes after
 * sType and pNext */
#define W_BODY(p, T) do { w((p)->sType); w((p)->pNext != NULL); \
	wbytes((const uint8_t *)(p) + offsetof(T, pNext) + sizeof(void *), sizeof(T) - offsetof(T, pNext) - sizeof(void *)); } while (0)

static VKAPI_ATTR void VKAPI_CALL f_barrier(VkCommandBuffer cmd, const VkDependencyInfo *d)
{
	w(0xBA); w((uintptr_t)cmd); w(d->sType); w(d->pNext != NULL); w(d->dependencyFlags);
	w(d->memoryBarrierCount);
	for (uint32_t i = 0; i < d->memoryBarrierCount; i++)
		W_BODY(&d->pMemoryBarriers[i], VkMemoryBarrier2);
	w(d->bufferMemoryBarrierCount);
	for (uint32_t i = 0; i < d->bufferMemoryBarrierCount; i++)
		W_BODY(&d->pBufferMemoryBarriers[i], VkBufferMemoryBarrier2);
	w(d->imageMemoryBarrierCount);
	for (uint32_t i = 0; i < d->imageMemoryBarrierCount; i++)
		W_BODY(&d->pImageMemoryBarriers[i], VkImageMemoryBarrier2);
}
static VKAPI_ATTR void VKAPI_CALL f_copy_buffer(VkCommandBuffer cmd, VkBuffer src, VkBuffer dst, uint32_t n,
                                                const VkBufferCopy *r)
{
	w(0xCB); w((uintptr_t)cmd); w((uintptr_t)src); w((uintptr_t)dst); w(n);
	wbytes(r, n * sizeof(*r));
}
static VKAPI_ATTR void VKAPI_CALL f_copy_image(VkCommandBuffer cmd, VkImage src, VkImageLayout sl, VkImage dst,
                                               VkImageLayout dl, uint32_t n, const VkImageCopy *r)
{
	w(0xC1); w((uintptr_t)cmd); w((uintptr_t)src); w(sl); w((uintptr_t)dst); w(dl); w(n);
	wbytes(r, n * sizeof(*r));
}
static VKAPI_ATTR void VKAPI_CALL f_begin_pass(VkCommandBuffer cmd, const VkRenderPassBeginInfo *b, VkSubpassContents c)
{
	w(0xB9); w((uintptr_t)cmd); w(b->sType); w(b->pNext != NULL); w((uintptr_t)b->renderPass);
	w((uintptr_t)b->framebuffer); wbytes(&b->renderArea, sizeof(b->renderArea)); w(b->clearValueCount);
	w(b->pClearValues != NULL);
	w(c);
}
static uint32_t s_cleared;
static VKAPI_ATTR void VKAPI_CALL f_begin_pass_cleared(VkCommandBuffer cmd, const VkRenderPassBeginInfo *b,
                                                       VkSubpassContents c)
{
	f_begin_pass(cmd, b, c);
	/* the clear values read: the cleared attachments' (the others are
	 * left unset on both sides) */
	for (uint32_t i = 0; i < b->clearValueCount; i++)
		if (s_cleared & (1u << i))
			wbytes(&b->pClearValues[i].color, sizeof(VkClearColorValue));
}
static void label(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT *l, uint64_t tag)
{
	w(tag); w((uintptr_t)cmd); w(l->sType); w(l->pNext != NULL);
	w((uintptr_t)l->pLabelName);
	for (int i = 0; i < 4; i++)
		wf(l->color[i]);
}
static VKAPI_ATTR void VKAPI_CALL f_insert(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT *l) { label(cmd, l, 0x1A); }
static VKAPI_ATTR void VKAPI_CALL f_begin(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT *l) { label(cmd, l, 0x1B); }

/* Gathered copies: the regions pushed, in order, in as few commands as
 * hold them, each of the two buffers, and none left after a flush */
static std::vector<VkBufferCopy> s_regions;
static unsigned s_commands, s_batch_wrong;
static VKAPI_ATTR void VKAPI_CALL f_copy_batch(VkCommandBuffer, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy *r)
{
	s_commands++;
	s_batch_wrong += !n || n > GRANITE_COPY_BATCH_REGIONS || src != (VkBuffer)(uintptr_t)0x300 ||
	                 dst != (VkBuffer)(uintptr_t)0x400;
	s_regions.insert(s_regions.end(), r, r + n);
}
static unsigned check_batches(void)
{
	static VulkanDeviceTable table;
	unsigned n, i, wrong = 0;
	memset(&table, 0, sizeof(table));
	table.vkCmdCopyBuffer = f_copy_batch;
	for (n = 0; n <= 3 * GRANITE_COPY_BATCH_REGIONS; n++)
	{
		std::vector<VkBufferCopy> want;
		granite_copy_batch batch;
		s_regions.clear();
		s_commands = 0;
		granite_copy_batch_init(&batch, (VkBuffer)(uintptr_t)0x400, (VkBuffer)(uintptr_t)0x300);
		for (i = 0; i < n; i++)
		{
			VkBufferCopy r;
			r.srcOffset = rnd64();
			r.dstOffset = rnd64();
			r.size = rnd64();
			want.push_back(r);
			granite_cmd_copy_batch_push(&table, NULL, &batch, r.dstOffset, r.srcOffset, r.size);
		}
		granite_cmd_copy_batch_flush(&table, NULL, &batch);
		granite_cmd_copy_batch_flush(&table, NULL, &batch);
		wrong += s_regions.size() != want.size() || (n && memcmp(s_regions.data(), want.data(), n * sizeof(want[0]))) ||
		         s_commands != (n + GRANITE_COPY_BATCH_REGIONS - 1) / GRANITE_COPY_BATCH_REGIONS;
	}
	return wrong + s_batch_wrong;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200000;
	unsigned i, fails = 0, calls = 0;
	static VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkCmdPipelineBarrier2 = f_barrier;
	table.vkCmdCopyBuffer = f_copy_buffer;
	table.vkCmdCopyImage = f_copy_image;
	table.vkCmdBeginRenderPass = f_begin_pass_cleared;
	const VkCommandBuffer cmd = (VkCommandBuffer)(uintptr_t)0x700;

	for (i = 0; i < n; i++)
	{
		Old::Device dev;
		dev.pass.rp = (VkRenderPass)(uintptr_t)(0x100 + rnd_n(4));
		dev.markers = true;
		Old::OldCB oc(&dev, table, cmd);
		oc.vkCmdInsertDebugUtilsLabelEXT = f_insert;
		oc.vkCmdBeginDebugUtilsLabelEXT = f_begin;
		VkViewport viewport;
		VkRect2D scissor;
		memset(&viewport, 0x5a, sizeof(viewport));
		memset(&scissor, 0x5a, sizeof(scissor));
		s_log[0].clear();
		s_log[1].clear();
		const unsigned op = rnd_n(7);
		const VkPipelineStageFlags2 ss = rnd64(), ds = rnd64();
		const VkAccessFlags2 sa = rnd64(), da = rnd64();
		switch (op)
		{
		case 0:
		{
			Old::Buffer a, b;
			a.buffer = (VkBuffer)(uintptr_t)(0x200 + rnd_n(4));
			b.buffer = (VkBuffer)(uintptr_t)(0x200 + rnd_n(4));
			const VkDeviceSize ao = rnd64(), bo = rnd64(), size = rnd64();
			s_side = 0; oc.copy_buffer(a, ao, b, bo, size);
			s_side = 1; granite_cmd_copy_buffer(&table, cmd, a.buffer, ao, b.buffer, bo, size);
			break;
		}
		case 1:
		{
			Old::Image a, b;
			a.image = (VkImage)(uintptr_t)(0x300 + rnd_n(4));
			b.image = (VkImage)(uintptr_t)(0x300 + rnd_n(4));
			VkOffset3D ao = { (int32_t)rnd64(), (int32_t)rnd64(), (int32_t)rnd64() };
			VkOffset3D bo = { (int32_t)rnd64(), (int32_t)rnd64(), (int32_t)rnd64() };
			VkExtent3D e = { (uint32_t)rnd64(), (uint32_t)rnd64(), (uint32_t)rnd64() };
			VkImageSubresourceLayers as = { (VkImageAspectFlags)rnd64(), (uint32_t)rnd64(), (uint32_t)rnd64(), (uint32_t)rnd64() };
			VkImageSubresourceLayers bs = { (VkImageAspectFlags)rnd64(), (uint32_t)rnd64(), (uint32_t)rnd64(), (uint32_t)rnd64() };
			s_side = 0; oc.copy_image(a, b, ao, bo, e, as, bs);
			s_side = 1; granite_cmd_copy_image(&table, cmd, a.image, b.image, &ao, &bo, &e, &as, &bs);
			break;
		}
		case 2:
			s_side = 0; oc.barrier(ss, sa, ds, da);
			s_side = 1; granite_cmd_memory_barrier(&table, cmd, ss, sa, ds, da);
			break;
		case 3:
		{
			Old::Image img;
			img.image = (VkImage)(uintptr_t)(0x300 + rnd_n(4));
			img.info.levels = 1 + rnd_n(12);
			img.info.layers = 1 + rnd_n(6);
			const VkImageLayout ol = (VkImageLayout)rnd_n(9), nl = (VkImageLayout)rnd_n(9);
			s_side = 0; oc.image_barrier(img, ol, nl, ss, sa, ds, da);
			s_side = 1; granite_cmd_image_barrier(&table, cmd, img.image, img.info.levels, img.info.layers, ol, nl,
			                                      ss, sa, ds, da);
			break;
		}
		case 4:
		{
			VkImageMemoryBarrier2 bs[4];
			const uint32_t count = rnd_n(5);
			for (uint32_t k = 0; k < count; k++)
			{
				for (size_t j = 0; j < sizeof(bs[k]); j++)
					((uint8_t *)&bs[k])[j] = (uint8_t)rnd64();
				bs[k].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
				bs[k].pNext = NULL;
			}
			s_side = 0; oc.image_barriers(count, bs);
			s_side = 1; granite_cmd_image_barriers(&table, cmd, count, bs);
			break;
		}
		case 5:
		{
			Old::RenderPass compat;
			Old::Attachment att;
			att.fb = (VkFramebuffer)(uintptr_t)(0x400 + rnd_n(4));
			att.w = rnd_n(3) ? 1 + rnd_n(4096) : (uint32_t)rnd64();
			att.h = rnd_n(3) ? 1 + rnd_n(4096) : (uint32_t)rnd64();
			att.compatible = &compat;
			Old::RenderPassInfo info;
			memset(&info, 0, sizeof(info));
			info.color_attachments[0] = &att;
			info.num_color_attachments = rnd_n(4) ? 1 : 1 + rnd_n(8);
			for (unsigned k = 1; k < info.num_color_attachments; k++)
				info.color_attachments[k] = &att;
			info.clear_attachments = (uint32_t)rnd64() & (rnd_n(2) ? 1 : 0xff);
			for (unsigned k = 0; k < 8; k++)
				for (unsigned j = 0; j < 4; j++)
					info.clear_color[k].uint32[j] = (uint32_t)rnd64();
			s_cleared = info.clear_attachments;
			s_side = 0; oc.begin_render_pass(info, VK_SUBPASS_CONTENTS_INLINE);
			s_side = 1; granite_cmd_begin_render_pass(&table, cmd, dev.pass.rp, att.fb, att.w, att.h,
			                                          info.num_color_attachments, info.clear_attachments,
			                                          info.clear_color, &viewport, &scissor);
			if ((memcmp(&viewport, &oc.viewport, sizeof(viewport)) || memcmp(&scissor, &oc.scissor, sizeof(scissor))) &&
			    fails++ < 10)
				printf("FAIL %u: viewport or scissor differ\n", i);
			break;
		}
		default:
		{
			static const char *names[] = { "draw", "upload", NULL };
			const char *name = names[rnd_n(3)];
			float color[4];
			for (int k = 0; k < 4; k++)
				color[k] = (float)rnd_n(1000) / 999.0f;
			const float *c = rnd_n(2) ? color : NULL;
			if (rnd_n(2))
			{
				s_side = 0; oc.insert_label(name, c);
				s_side = 1; granite_cmd_label(f_insert, cmd, name, c);
			}
			else
			{
				s_side = 0; oc.begin_region(name, c);
				s_side = 1; granite_cmd_label(f_begin, cmd, name, c);
			}
			break;
		}
		}
		calls += s_log[0].size() != 0;
		if (s_log[0] != s_log[1] && fails++ < 10)
			printf("FAIL %u (op %u): calls differ (%zu/%zu words)\n", i, op, s_log[0].size(), s_log[1].size());
	}

	{
		const unsigned wrong = check_batches();
		if (wrong)
			printf("FAIL: %u batches of copies not what was pushed\n", wrong);
		fails += wrong;
	}
	printf("%s: granite recorded commands, %u commands, %u recorded, %u differ\n", fails ? "FAIL" : "PASS", n, calls,
	       fails);
	return fails != 0;
}
