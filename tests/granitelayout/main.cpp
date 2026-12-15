// Resource layouts in C (Granite/vulkan/resource_layout.c) against the
// device code they replaced (layout_reference.hpp, from git): the merged
// layout byte for byte (the old bitfield byte and the C's byte the same),
// the messages, and the cache keys, on random shader layouts.
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stddef.h>
#include "resource_layout.h"
#include "layout_reference.hpp"

unsigned Old::log_count;
static unsigned new_log_count;
extern "C" void pgs_log(int level, const char *fmt, ...)
{
	(void)fmt;
	if (level == 3)
		new_log_count++;
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return uint32_t(rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

#define SAME(a, b) static_assert(sizeof(a) == sizeof(b), #a " and " #b " differ in size")
SAME(Old::DescriptorSetLayout, granite_set_layout);
SAME(Old::ResourceLayout, granite_resource_layout);
SAME(Old::CombinedResourceLayout, granite_combined_layout);
#define AT(a, b, f) static_assert(offsetof(a, f) == offsetof(b, f), #f " moved")
AT(Old::DescriptorSetLayout, granite_set_layout, meta);
AT(Old::DescriptorSetLayout, granite_set_layout, immutable_sampler_mask);
AT(Old::ResourceLayout, granite_resource_layout, output_mask);
AT(Old::ResourceLayout, granite_resource_layout, bindless_set_mask);
AT(Old::CombinedResourceLayout, granite_combined_layout, sets);
AT(Old::CombinedResourceLayout, granite_combined_layout, stages_for_bindings);
AT(Old::CombinedResourceLayout, granite_combined_layout, push_constant_range);
AT(Old::CombinedResourceLayout, granite_combined_layout, spec_constant_mask);
AT(Old::CombinedResourceLayout, granite_combined_layout, push_constant_layout_hash);

/* a shader's set, random but shaped like reflection's */
static bool random_set(Old::DescriptorSetLayout &s, bool bindless)
{
	uint32_t *masks[] = { &s.sampled_image_mask, &s.storage_image_mask, &s.uniform_buffer_mask,
	                      &s.storage_buffer_mask, &s.rtas_mask, &s.sampled_texel_buffer_mask,
	                      &s.storage_texel_buffer_mask, &s.input_attachment_mask, &s.sampler_mask,
	                      &s.separate_image_mask };
	bool overrun = false;
	if (bindless)
	{
		*masks[rnd_n(10)] |= 1u;
		s.meta[0].array_size = Old::DescriptorSetLayout::UNSIZED_ARRAY;
		if (rnd_n(4) == 0) /* (a stray binding next to it: a message) */
		{
			uint32_t b = 1 + rnd_n(31);
			*masks[rnd_n(10)] |= 1u << b;
			s.meta[b].array_size = 1;
		}
		return false;
	}
	unsigned n = rnd_n(rnd_n(3) ? 6 : 33);
	for (unsigned k = 0; k < n; k++)
	{
		uint32_t b = rnd_n(rnd_n(2) ? 8 : 32);
		*masks[rnd_n(10)] |= 1u << b;
		/* sizes from reflection: mostly 1, sometimes arrays, sometimes 0
		 * (a mask bit without metadata), sometimes another shader's size */
		unsigned size = rnd_n(5) ? 1 : rnd_n(6);
		s.meta[b].array_size = size;
		if (b + size > 32)
			overrun = true;
		s.meta[b].requires_descriptor_size = rnd_n(5) == 0;
	}
	/* bits off the merge's mind, carried through */
	s.fp_mask = rnd_n(4) ? 0 : rnd();
	s.immutable_sampler_mask = rnd_n(4) ? 0 : (s.sampler_mask & rnd());
	if (rnd_n(16) == 0) /* stray metadata on an unbound binding */
		s.meta[rnd_n(32)].array_size = rnd_n(4);
	return overrun;
}

int main()
{
	unsigned runs = 300000, differ = 0, messages = 0, compared_messages = 0, keys = 0;
	for (unsigned run = 0; run < runs; run++)
	{
		Old::ResourceLayout old_layouts[6];
		granite_resource_layout new_layouts[6];
		Old::Program program = {};
		const granite_resource_layout *stages[6] = {};
		bool overrun = false;
		const bool graphics = rnd_n(2) != 0;
		unsigned used[6] = {}, nused = 0;
		if (graphics)
		{
			used[nused++] = 0;
			if (rnd_n(8))
				used[nused++] = 4;
			if (rnd_n(16) == 0) /* (stages the device never fills; the merge takes any) */
				used[nused++] = 1 + rnd_n(3);
		}
		else
			used[nused++] = 5;

		/* a set bindless for the whole program, sometimes */
		int bindless_set = rnd_n(6) == 0 ? int(rnd_n(4)) : -1;
		/* shaders often agree on a set: copy one into the next */
		for (unsigned u = 0; u < nused; u++)
		{
			unsigned st = used[u];
			Old::ResourceLayout &l = old_layouts[st];
			l = Old::ResourceLayout();
			for (unsigned set = 0; set < 4; set++)
			{
				if (u && rnd_n(3) == 0)
					l.sets[set] = old_layouts[used[u - 1]].sets[set];
				else if (rnd_n(3))
					overrun |= random_set(l.sets[set], int(set) == bindless_set);
			}
			if (bindless_set >= 0)
				l.bindless_set_mask = 1u << bindless_set;
			l.input_mask = rnd_n(2) ? rnd() & 0xff : 0;
			l.output_mask = st == 4 ? rnd() & 0xff : (rnd_n(8) == 0 ? rnd() : 0);
			l.push_constant_size = rnd_n(2) ? 4 * rnd_n(33) : 0;
			l.spec_constant_mask = rnd_n(2) ? rnd() : 0;
			memcpy(&new_layouts[st], &l, sizeof(l));
			program.layouts[st] = &l;
			stages[st] = &new_layouts[st];
		}

		Old::CombinedResourceLayout old_c;
		granite_combined_layout new_c;
		memset(&new_c, 0x5a, sizeof(new_c)); /* (the merge starts from nothing) */
		Old::log_count = 0;
		new_log_count = 0;
		Old::merge_combined_resource_layout(old_c, program);
		granite_combined_layout_merge(&new_c, stages);
		messages += new_log_count;

		bool bad = memcmp(&old_c, &new_c, sizeof(new_c)) != 0;
		if (!overrun)
		{
			compared_messages++;
			if (Old::log_count != new_log_count)
				bad = true;
		}
		if (Old::pipeline_layout_hash(old_c) != granite_combined_layout_hash(&new_c))
			bad = true;
		for (unsigned set = 0; set < 4; set++)
			if (Old::set_allocator_hash(old_c.sets[set], old_c.stages_for_bindings[set]) !=
			    granite_set_allocator_hash(&new_c.sets[set], new_c.stages_for_bindings[set]))
				bad = true;
		uint64_t a = (uint64_t(rnd()) << 32) ^ rnd(), b = (uint64_t(rnd()) << 32) ^ rnd();
		if (Old::compute_program_hash(a) != granite_program_hash(a, b, 0) ||
		    Old::graphics_program_hash(a, b) != granite_program_hash(a, b, 1))
			bad = true;
		keys += 7;
		if (bad && differ++ < 5)
			fprintf(stderr, "run %u differs (old %u messages, new %u)\n", run, Old::log_count, new_log_count);
	}

	/* the bitfield byte and the C's byte */
	for (unsigned v = 0; v < 256; v++)
	{
		Old::ArraySizeAccessMeta m;
		m.array_size = v & 0x7f;
		m.requires_descriptor_size = v >> 7;
		uint8_t byte;
		memcpy(&byte, &m, 1);
		if (byte != v || GRANITE_META_ARRAY_SIZE(byte) != m.array_size ||
		    !!(byte & GRANITE_META_REQUIRES_SIZE) != !!m.requires_descriptor_size)
			differ++;
	}

	printf("%s: granite resource layouts, %u programs merged (%u messages, %u runs' compared), %u keys, %u differ\n",
	       differ ? "FAIL" : "PASS", runs, messages, compared_messages, keys, differ);
	return differ ? 1 : 0;
}
