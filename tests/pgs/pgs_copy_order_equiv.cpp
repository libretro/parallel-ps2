/* pgs_transfer_descriptor and pgs_copy_dispatches (pgs_util.c), driven as
 * GSRenderer::flush_transfer now drives them, against the code they
 * replace (pgs_copy_order_reference.hpp, from git), on random flushes of
 * up to 1023 copies: host uploads from a few buffers and local copies,
 * shadowed or not, with and without buffer device address, few or many
 * pipeline keys. The descriptors must match field for field; the
 * dispatches must take the same copies (std::sort orders copies sharing
 * a key as it likes past 16 of them; the merge sort keeps their order,
 * and must, and where std::sort's insertion sort runs - 16 or fewer - the
 * order must be the same). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <set>
#include "pgs_copy_order_reference.hpp"

using namespace RefCopyOrder;

static uint64_t s_rng = 0x428a2f98d728ae22ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 20000;
	unsigned fails = 0, dispatches = 0;
	Vulkan::Buffer gpu = { 0x100000000ull, { 8u << 20 } };
	Vulkan::Buffer host[3] = { { 0x200000000ull, { 1u << 20 } }, { 0x300000000ull, { 1u << 20 } },
	                           { 0x400000000ull, { 1u << 20 } } };
	for (unsigned it = 0; it < n; it++)
	{
		GSRenderer o;
		o.use_bda = rnd_n(2);
		o.buffers.gpu.p = &gpu;
		const uint32_t count = 1 + (rnd_n(3) ? rnd_n(16) : rnd_n(1023));
		const bool few_formats = rnd_n(2);
		for (uint32_t i = 0; i < count; i++)
		{
			CopyDescriptorPayload c;
			memset(static_cast<void *>(&c), 0, sizeof(c));
			c.copy.bitbltbuf.bits = rnd64();
			c.copy.trxpos.bits = rnd64();
			c.copy.trxreg.bits = rnd64();
			c.copy.trxdir.bits = rnd_n(3) ? 0 : 1; /* host uploads mostly, local copies */
			if (few_formats)
			{
				c.copy.bitbltbuf.desc.SPSM = rnd_n(2) ? PSMCT32 : PSMT8;
				c.copy.bitbltbuf.desc.DPSM = rnd_n(2) ? PSMCT32 : PSMT8;
			}
			c.copy.host_data_size = rnd64() & 0xffffff;
			c.copy.host_data_size_offset = (rnd64() & 0xffff) * 8;
			c.copy.needs_shadow_vram = rnd_n(2);
			c.alloc.buffer.p = &host[rnd_n(3)];
			c.alloc.offset = rnd64() & 0xfffff;
			c.host_base = rnd64() & 0xfff;
			o.pending_copies.push_back(c);
		}
		const Result ref = o.run();

		/* as flush_transfer does now */
		std::vector<TransferDescriptor> ubo(count);
		uint32_t keys[1023], order[1023], scratch[1023];
		uint64_t sources[1023];
		pgs_copy_range ranges[1023];
		for (uint32_t i = 0; i < count; i++)
		{
			const CopyDescriptorPayload &copy = o.pending_copies[i];
			const CopyDescriptor &desc = copy.copy;
			uint64_t source_bda;
			uint32_t source_size;
			if (desc.trxdir.desc.XDIR == HOST_TO_LOCAL)
			{
				source_bda = (o.use_bda ? copy.alloc.buffer->get_device_address() : 0) + copy.alloc.offset - copy.host_base;
				source_size = uint32_t(desc.host_data_size);
			}
			else
			{
				VkDeviceSize offset = desc.needs_shadow_vram ? o.buffers.gpu->get_create_info().size / 2 : 0;
				source_bda = (o.use_bda ? o.buffers.gpu->get_device_address() : 0) + offset;
				source_size = UINT32_MAX;
			}
			pgs_transfer_descriptor(desc.bitbltbuf.bits, desc.trxpos.bits, desc.trxreg.bits,
			                        uint32_t(desc.host_data_size_offset / sizeof(uint64_t)), i, source_bda, source_size,
			                        &ubo[i]);
			keys[i] = copy_pipeline_key(desc);
			sources[i] = uint64_t(uintptr_t(o.copy_source_buffer(copy)));
		}
		const uint32_t runs = pgs_copy_dispatches(keys, o.use_bda ? nullptr : sources, count, order, scratch, ranges);
		dispatches += runs;

		bool bad = memcmp(ubo.data(), ref.ubo.data(), count * sizeof(TransferDescriptor)) != 0 ||
		           runs != ref.dispatches.size();
		for (uint32_t d = 0; !bad && d < runs; d++)
		{
			if (ranges[d].offset != ref.dispatches[d].first || ranges[d].range != ref.dispatches[d].second)
				bad = true;
			std::set<uint32_t> a(order + ranges[d].offset, order + ranges[d].offset + ranges[d].range);
			std::set<uint32_t> b(ref.order.begin() + ranges[d].offset,
			                     ref.order.begin() + ranges[d].offset + ranges[d].range);
			if (a != b)
				bad = true;
			for (uint32_t k = 1; k < ranges[d].range; k++)
				if (order[ranges[d].offset + k] < order[ranges[d].offset + k - 1])
					bad = true; /* not stable */
		}
		if (!bad && count <= 16 && memcmp(order, ref.order.data(), count * sizeof(uint32_t)))
			bad = true;
		if (bad && fails++ < 5)
			printf("FAIL %u: %u copies, %u dispatches / %zu\n", it, count, runs, ref.dispatches.size());
	}
	printf("%s: pgs_copy_order, %u flushes (%u dispatches), %u differ\n", fails ? "FAIL" : "PASS", n, dispatches, fails);
	return fails ? 1 : 0;
}
