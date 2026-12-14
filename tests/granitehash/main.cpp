/* Granite's hash in C (Granite/util/hash.h, and Util::Hasher over it) and
 * the pipeline keys in C (Granite/vulkan/pipeline_hash.c) against the C++
 * they replaced (hash_reference.hpp, cut from git).
 *
 * The hasher: runs of u32, s32, u64 and pointer values, and data() over
 * words, bytes, 16-bit values, signed ints and VkFormat-like enums, every
 * length to 300 bytes, from both, as many values as can be told apart --
 * including what the pipeline cache checks on disk (bytes) and the SPIR-V
 * hash (words). The pipeline keys: compute and graphics pipelines over
 * random programs, layouts, render passes, state words (every blend
 * factor, dynamic blend constants or not), blend constants (NaN and -0
 * among them, as bits), specialisation constant masks and values, and
 * subgroup control. Every hash must be the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "hash_reference.hpp"
#include "hash.hpp"
#include "pipeline_hash.h"

static uint64_t s_rng = 0x243F6A8885A308D3ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

enum TestEnum { TEST_ENUM_A = 0, TEST_ENUM_B = 0x7fffffff, TEST_ENUM_NEG = -5 };

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 100000;
	unsigned i, fails = 0, checks = 0;
	static uint8_t buf[300];

	for (i = 0; i < n; i++)
	{
		OldUtil::Hasher a;
		Util::Hasher b;
		granite_hash c = GRANITE_HASH_INIT;
		const unsigned ops = 1 + rnd_n(12);
		for (unsigned k = 0; k < sizeof(buf); k++)
			buf[k] = (uint8_t)rnd64();
		for (unsigned o = 0; o < ops; o++)
		{
			const size_t len = rnd_n(sizeof(buf) + 1);
			const uint64_t v = rnd64();
			switch (rnd_n(9))
			{
			case 0: a.u32((uint32_t)v); b.u32((uint32_t)v); c = granite_hash_u32(c, (uint32_t)v); break;
			case 1: a.s32((int32_t)v); b.s32((int32_t)v); c = granite_hash_u32(c, (uint32_t)(int32_t)v); break;
			case 2: a.u64(v); b.u64(v); c = granite_hash_u64(c, v); break;
			case 3: a.pointer((void *)(uintptr_t)v); b.pointer((void *)(uintptr_t)v); c = granite_hash_u64(c, (uintptr_t)v); break;
			case 4:
			{
				const size_t words = len & ~(size_t)3;
				uint32_t w[75];
				memcpy(w, buf, words);
				a.data(w, words); b.data(w, words); c = granite_hash_words(c, w, words);
				break;
			}
			case 5: a.data(buf, len); b.data(buf, len); c = granite_hash_bytes(c, buf, len); break;
			case 6:
			{
				uint16_t hw[150];
				memcpy(hw, buf, len & ~(size_t)1);
				a.data(hw, len & ~(size_t)1); b.data(hw, len & ~(size_t)1);
				for (size_t k = 0; k < len / 2; k++)
					c = granite_hash_value(c, hw[k]);
				break;
			}
			case 7:
			{
				int32_t sw[75];
				const size_t words = len & ~(size_t)3;
				memcpy(sw, buf, words);
				sw[0] = -1 - (int32_t)rnd_n(100);
				if (words == 0)
					break;
				a.data(sw, words); b.data(sw, words);
				for (size_t k = 0; k < words / 4; k++)
					c = granite_hash_value(c, (uint64_t)(int64_t)sw[k]);
				break;
			}
			default:
			{
				TestEnum e[3] = { TEST_ENUM_A, TEST_ENUM_B, TEST_ENUM_NEG };
				a.data(e, sizeof(e)); b.data(e, sizeof(e));
				for (size_t k = 0; k < 3; k++)
					c = granite_hash_value(c, (uint64_t)(int64_t)e[k]);
				break;
			}
			}
		}
		checks++;
		if ((a.get() != b.get() || a.get() != c) && fails++ < 10)
			printf("FAIL hasher %u: %llx %llx %llx\n", i, (unsigned long long)a.get(), (unsigned long long)b.get(),
			       (unsigned long long)c);
	}

	for (i = 0; i < n; i++)
	{
		OldHash::Hashed program, pass;
		OldHash::LayoutStub layout;
		OldHash::DeferredPipelineCompile compile;
		program.hash = rnd64();
		pass.hash = rnd64();
		layout.hash = rnd64();
		layout.layout.combined_spec_constant_mask = rnd_n(4) ? (uint32_t)rnd64() & 0xff : 0;
		memset(&compile, 0, sizeof(compile));
		compile.program = &program;
		compile.layout = &layout;
		compile.compatible_render_pass = &pass;
		compile.static_state.words[0] = (uint32_t)rnd64();
		compile.static_state.words[1] = (uint32_t)rnd64() & 0x3f;
		compile.static_state.words[2] = (uint32_t)rnd64();
		if (rnd_n(2))
		{
			/* the blend factors on and around the constant ones */
			compile.static_state.state.src_color_blend = 9 + rnd_n(5);
			compile.static_state.state.dst_alpha_blend = 9 + rnd_n(5);
		}
		for (unsigned k = 0; k < 4; k++)
		{
			static const float special[] = { 0.0f, -0.0f, 1.0f, 0.5f };
			compile.potential_static_state.blend_constants[k] = rnd_n(8) ? special[rnd_n(4)] : NAN;
		}
		for (unsigned k = 0; k < 8; k++)
			compile.potential_static_state.spec_constants[k] = (uint32_t)rnd64();
		compile.potential_static_state.spec_constant_mask = (uint8_t)rnd64();
		compile.subgroup_size_tag = (uint32_t)rnd64() & 0xffff;

		const auto &st = compile.static_state.state;
		const uint32_t spec = layout.layout.combined_spec_constant_mask & compile.potential_static_state.spec_constant_mask;

		OldHash::update_hash_compute_pipeline(compile);
		const uint64_t compute_old = compile.hash;
		const uint64_t compute_new = granite_compute_pipeline_hash(
				program.hash, layout.hash, spec, compile.potential_static_state.spec_constants,
				st.subgroup_control_size, st.subgroup_minimum_size_log2, st.subgroup_maximum_size_log2,
				st.subgroup_full_group, compile.subgroup_size_tag);
		OldHash::update_hash_graphics_pipeline(compile);
		const uint64_t graphics_old = compile.hash;
		const uint64_t graphics_new = granite_graphics_pipeline_hash(
				pass.hash, program.hash, layout.hash, compile.static_state.words, sizeof(compile.static_state.words),
				st.blend_enable, st.dynamic_blend_constants, st.src_color_blend, st.src_alpha_blend,
				st.dst_color_blend, st.dst_alpha_blend, compile.potential_static_state.blend_constants, spec,
				compile.potential_static_state.spec_constants);
		checks += 2;
		if ((compute_old != compute_new || graphics_old != graphics_new) && fails++ < 10)
			printf("FAIL pipeline %u: compute %llx/%llx graphics %llx/%llx\n", i, (unsigned long long)compute_old,
			       (unsigned long long)compute_new, (unsigned long long)graphics_old, (unsigned long long)graphics_new);
	}

	printf("%s: granite hash, %u hasher runs and %u pipeline pairs, %u checks, %u differ\n", fails ? "FAIL" : "PASS", n,
	       n, checks, fails);
	return fails != 0;
}
