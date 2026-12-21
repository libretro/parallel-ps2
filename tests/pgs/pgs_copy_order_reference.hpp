/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::flush_transfer's copy descriptors and dispatch order as
 * they were before pgs_transfer_descriptor and pgs_copy_dispatches
 * (gs/gs_renderer.cpp, cut from git), on stand-ins for the pending
 * copies, their buffers and the command buffer.
 * tests/pgs/pgs_copy_order_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include <algorithm>
#include <functional>
#include <vector>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"
#include "pgs_util.h"

namespace RefCopyOrder
{
using namespace ParallelGS;
static constexpr uint32_t MaxPendingCopiesWithoutFlush = 1023;
typedef uint64_t VkDeviceSize;
namespace Vulkan
{
struct BufferCreateInfo { VkDeviceSize size; };
struct Buffer
{
	uint64_t address;
	BufferCreateInfo info;
	uint64_t get_device_address() const { return address; }
	const BufferCreateInfo &get_create_info() const { return info; }
};
}
struct BufferHandle
{
	Vulkan::Buffer *p;
	Vulkan::Buffer *operator->() const { return p; }
	Vulkan::Buffer *get() const { return p; }
};
struct CopyDescriptor
{
	Reg64<BITBLTBUFBits> bitbltbuf;
	Reg64<TRXPOSBits> trxpos;
	Reg64<TRXREGBits> trxreg;
	Reg64<TRXDIRBits> trxdir;
	size_t host_data_size;
	size_t host_data_size_offset;
	bool needs_shadow_vram;
};
struct CopyDescriptorPayload
{
	CopyDescriptor copy;
	struct { BufferHandle buffer; VkDeviceSize offset; } alloc;
	VkDeviceSize host_base;
};
static inline uint32_t copy_pipeline_key(const CopyDescriptor &desc)
{
	return pgs_copy_pipeline_key(desc.bitbltbuf.bits, desc.trxpos.bits, desc.trxreg.bits, desc.trxdir.bits);
}
struct Cmd
{
	std::vector<TransferDescriptor> ubo;
	template <typename T> T *allocate_typed_constant_data(uint32_t, uint32_t, size_t n)
	{
		ubo.assign(n, TransferDescriptor());
		return ubo.data();
	}
};
struct Result
{
	std::vector<TransferDescriptor> ubo;
	std::vector<uint32_t> order;
	std::vector<std::pair<uint32_t, uint32_t>> dispatches;
};
struct GSRenderer
{
	bool use_bda;
	struct { BufferHandle gpu; } buffers;
	std::vector<CopyDescriptorPayload> pending_copies;
	const Vulkan::Buffer *copy_source_buffer(const CopyDescriptorPayload &copy) const
	{
		return copy.copy.trxdir.desc.XDIR == HOST_TO_LOCAL ? copy.alloc.buffer.get() : buffers.gpu.get();
	}
	Result run()
	{
		Cmd cmd;
	TransferDescriptor *ubo = cmd.allocate_typed_constant_data<TransferDescriptor>(0, 3, pending_copies.size());
		uint32_t copy_index = 0;
		for (CopyDescriptorPayload &copy : pending_copies)
		{
			CopyDescriptor &desc = copy.copy;
			ubo->width = desc.trxreg.desc.RRW;
			ubo->height = desc.trxreg.desc.RRH;
			ubo->dest_x = desc.trxpos.desc.DSAX;
			ubo->dest_y = desc.trxpos.desc.DSAY;
			ubo->source_x = desc.trxpos.desc.SSAX;
			ubo->source_y = desc.trxpos.desc.SSAY;
			ubo->source_addr = desc.bitbltbuf.desc.SBP;
			ubo->dest_addr = desc.bitbltbuf.desc.DBP;
			ubo->source_stride = desc.bitbltbuf.desc.SBW;
			ubo->dest_stride = desc.bitbltbuf.desc.DBW;
			ubo->host_offset_qwords = desc.host_data_size_offset / sizeof(uint64_t);
			ubo->dispatch_order = copy_index++;

			// Use BDA to get bindless buffers.
			// We handle robustness anyway, so this is fine.
			// Without BDA, an offset into the buffer emit_copy_vram binds.
			if (desc.trxdir.desc.XDIR == HOST_TO_LOCAL)
			{
				ubo->source_bda = (use_bda ? copy.alloc.buffer->get_device_address() : 0) +
				                  copy.alloc.offset - copy.host_base;
				ubo->source_size = desc.host_data_size;
			}
			else
			{
				VkDeviceSize offset = copy.copy.needs_shadow_vram ? buffers.gpu->get_create_info().size / 2 : 0;
				ubo->source_bda = (use_bda ? buffers.gpu->get_device_address() : 0) + offset;
				ubo->source_size = UINT32_MAX;
			}

			ubo->source_psm = desc.bitbltbuf.desc.SPSM;
			ubo++;
		}

		// Sort and batch copy work that uses same shader.
		uint32_t dispatch_order[MaxPendingCopiesWithoutFlush];
		struct
		{
			uint32_t offset;
			uint32_t range;
		} dispatches[MaxPendingCopiesWithoutFlush];
		uint32_t num_dispatches = 1;

		for (size_t i = 0, n = pending_copies.size(); i < n; i++)
			dispatch_order[i] = i;

		/* Without buffer device address, a dispatch reads one bound source
		 * buffer, so copies are batched by it too. */
		std::sort(dispatch_order, dispatch_order + pending_copies.size(), [&](uint32_t a, uint32_t b) {
			uint32_t key_a = copy_pipeline_key(pending_copies[a].copy);
			uint32_t key_b = copy_pipeline_key(pending_copies[b].copy);
			if (key_a != key_b || use_bda)
				return key_a < key_b;
			return std::less<const Vulkan::Buffer *>()(copy_source_buffer(pending_copies[a]),
			                                           copy_source_buffer(pending_copies[b]));
		});

		uint32_t current_key = copy_pipeline_key(pending_copies[dispatch_order[0]].copy);
		const Vulkan::Buffer *current_source = use_bda ? nullptr : copy_source_buffer(pending_copies[dispatch_order[0]]);
		dispatches[0] = { 0, 1 };

		for (size_t i = 1, n = pending_copies.size(); i < n; i++)
		{
			uint32_t next_key = copy_pipeline_key(pending_copies[dispatch_order[i]].copy);
			const Vulkan::Buffer *next_source = use_bda ? nullptr : copy_source_buffer(pending_copies[dispatch_order[i]]);
			if (next_key == current_key && next_source == current_source)
			{
				dispatches[num_dispatches - 1].range++;
			}
			else
			{
				dispatches[num_dispatches].offset = i;
				dispatches[num_dispatches].range = 1;
				num_dispatches++;
				current_key = next_key;
				current_source = next_source;
			}
		}


		Result r;
		r.ubo = cmd.ubo;
		r.order.assign(dispatch_order, dispatch_order + pending_copies.size());
		for (uint32_t i = 0; i < num_dispatches; i++)
			r.dispatches.push_back({ dispatches[i].offset, dispatches[i].range });
		return r;
	}
};
}
