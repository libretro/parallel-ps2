/* The command buffer's state in C (Granite/vulkan/cmdbuf.h,
 * pipeline_compile.c) against the C++ it replaced (reference.hpp, from
 * git):
 * - the static state's words, field by field: they are hashed and recorded
 *   on disk, so a layout change would miss every pipeline listed;
 * - the compute and graphics pipeline keys of random states;
 * - random runs of the setters (blend, spec constants and mask, subgroup
 *   size, dynamic blend constants, opaque sprite state): the state and
 *   the dirty bits after each call. */
#include <stdio.h>
#include <string.h>
#include "cmdbuf.h"
#include "reference.hpp"

extern "C" void pgs_log(int, const char *, ...) {}
/* (what cmdbuf.c links against that the setters never reach) */
extern "C" {
PFN_vkCmdBeginDebugUtilsLabelEXT pcsx2_vkCmdBeginDebugUtilsLabelEXT;
PFN_vkCmdEndDebugUtilsLabelEXT pcsx2_vkCmdEndDebugUtilsLabelEXT;
PFN_vkCmdInsertDebugUtilsLabelEXT pcsx2_vkCmdInsertDebugUtilsLabelEXT;
VkDescriptorSet granite_descriptor_allocator_request(granite_descriptor_allocator *, uint32_t, uint32_t)
{
	return VK_NULL_HANDLE;
}
}

static uint64_t s_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd() { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return uint32_t(s_rng >> 11); }
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

#define CHECK(c, ...) do { if (!(c)) { printf("granitecmdbuf: " __VA_ARGS__); printf("\n"); return 1; } } while (0)

/* both sides' state alike */
static void same_state(Old::DeferredPipelineCompile &o, granite_pipeline_compile &c)
{
	memcpy(o.static_state.words, c.static_state.words, sizeof(o.static_state.words));
	memcpy(&o.potential_static_state, &c.potential_static_state, sizeof(o.potential_static_state));
	o.program = c.program;
	o.layout = c.layout;
	o.compatible_render_pass = c.compatible_render_pass;
	o.subgroup_size_tag = c.subgroup_size_tag;
}

static int compare(const Old::Cmd &o, const granite_cmdbuf &c, unsigned step)
{
	CHECK(!memcmp(o.pipeline_state.static_state.words, c.pipeline_state.static_state.words, 12),
	      "step %u: the static state differs", step);
	CHECK(!memcmp(&o.pipeline_state.potential_static_state, &c.pipeline_state.potential_static_state,
	              sizeof(c.pipeline_state.potential_static_state)), "step %u: the potential state differs", step);
	CHECK(o.draw_state.dirty == c.draw_state.dirty, "step %u: dirty %x against %x", step, c.draw_state.dirty,
	      o.draw_state.dirty);
	CHECK(!memcmp(o.draw_state.blend_constants, c.draw_state.blend_constants, 16), "step %u: blend constants", step);
	return 0;
}

int main()
{
	/* 1: the words, field by field */
	static_assert(sizeof(Old::PipelineState) == sizeof(granite_static_state), "sizes");
	for (unsigned n = 0; n < 100000; n++)
	{
		Old::PipelineState o;
		granite_static_state c;
		memset(&o, 0, sizeof(o));
		memset(&c, 0, sizeof(c));
#define FIELD(f, bits) { const uint32_t v = rnd() & ((bits) == 32 ? ~0u : ((1u << (bits)) - 1)); o.state.f = v; c.state.f = v; }
		FIELD(blend_enable, 1) FIELD(src_color_blend, 5) FIELD(dst_color_blend, 5) FIELD(color_blend_op, 3)
		FIELD(src_alpha_blend, 5) FIELD(dst_alpha_blend, 5) FIELD(alpha_blend_op, 3) FIELD(dynamic_blend_constants, 1)
		FIELD(subgroup_control_size, 1) FIELD(subgroup_full_group, 1) FIELD(subgroup_minimum_size_log2, 3)
		FIELD(subgroup_maximum_size_log2, 3) FIELD(write_mask, 32)
		CHECK(!memcmp(o.words, c.words, sizeof(c.words)), "state %u: the words differ", n);
	}

	/* 2: the keys */
	static granite_program programs[4];
	static granite_layout layouts[4];
	static granite_cached_render_pass passes[4];
	for (unsigned i = 0; i < 4; i++)
	{
		programs[i].hash = (uint64_t(rnd()) << 32) | rnd();
		layouts[i].hash = (uint64_t(rnd()) << 32) | rnd();
		layouts[i].layout.combined_spec_constant_mask = rnd() & 0xff;
		passes[i].hash = (uint64_t(rnd()) << 32) | rnd();
	}
	for (unsigned n = 0; n < 100000; n++)
	{
		granite_pipeline_compile c;
		Old::DeferredPipelineCompile o;
		memset(&c, 0, sizeof(c));
		memset(&o, 0, sizeof(o));
		for (unsigned w = 0; w < 3; w++)
			c.static_state.words[w] = rnd();
		for (unsigned i = 0; i < 4; i++)
			c.potential_static_state.blend_constants[i] = float(rnd_n(5)) * 0.25f;
		for (unsigned i = 0; i < GRANITE_NUM_USER_SPEC_CONSTANTS; i++)
			c.potential_static_state.spec_constants[i] = rnd_n(4) ? rnd_n(3) : rnd();
		c.potential_static_state.spec_constant_mask = uint8_t(rnd());
		c.program = &programs[rnd_n(4)];
		c.layout = &layouts[rnd_n(4)];
		c.compatible_render_pass = &passes[rnd_n(4)];
		c.subgroup_size_tag = rnd();
		same_state(o, c);
		granite_pipeline_compile_hash_compute(&c);
		Old::update_hash_compute_pipeline(o);
		CHECK(c.hash == o.hash, "compute key %u differs", n);
		granite_pipeline_compile_hash_graphics(&c);
		Old::update_hash_graphics_pipeline(o);
		CHECK(c.hash == o.hash, "graphics key %u differs", n);
	}

	/* 3: the setters */
	unsigned steps = 0;
	for (unsigned run = 0; run < 2000; run++)
	{
		Old::Cmd o;
		granite_cmdbuf c;
		memset(&c, 0, sizeof(c));
		for (unsigned k = 0; k < 64; k++, steps++)
		{
			if (rnd_n(4) == 0)
			{
				o.draw_state.dirty = 0;
				c.draw_state.dirty = 0;
			}
			switch (rnd_n(9))
			{
			case 0: { const bool v = rnd_n(2); o.set_blend_enable(v); granite_cmdbuf_set_blend_enable(&c, v); break; }
			case 1:
			{
				const VkBlendFactor f[4] = { VkBlendFactor(rnd_n(19)), VkBlendFactor(rnd_n(19)), VkBlendFactor(rnd_n(19)),
				                             VkBlendFactor(rnd_n(19)) };
				o.set_blend_factors(f[0], f[1], f[2], f[3]);
				granite_cmdbuf_set_blend_factors(&c, f[0], f[1], f[2], f[3]);
				break;
			}
			case 2:
			{
				const VkBlendOp a = VkBlendOp(rnd_n(5)), b = VkBlendOp(rnd_n(5));
				o.set_blend_op(a, b);
				granite_cmdbuf_set_blend_op(&c, a, b);
				break;
			}
			case 3: { const uint32_t m = rnd() & 0xff; o.set_specialization_constant_mask(m); granite_cmdbuf_set_spec_constant_mask(&c, m); break; }
			case 4:
			{
				const unsigned i = rnd_n(GRANITE_NUM_USER_SPEC_CONSTANTS);
				if (rnd_n(2))
				{
					const uint32_t v = rnd_n(3);
					o.set_specialization_constant(i, v);
					granite_cmdbuf_set_spec_constant(&c, i, v);
				}
				else
				{
					const float f = float(rnd_n(3)) * (rnd_n(2) ? -0.0f : 1.0f);
					uint32_t bits;
					memcpy(&bits, &f, 4);
					o.set_specialization_constant(i, f);
					granite_cmdbuf_set_spec_constant(&c, i, bits);
				}
				break;
			}
			case 5: { const bool v = rnd_n(2); o.enable_subgroup_size_control(v); granite_cmdbuf_enable_subgroup_size_control(&c, v); break; }
			case 6:
			{
				const bool full = rnd_n(2);
				const uint8_t lo = uint8_t(rnd_n(8)), hi = uint8_t(rnd_n(8));
				o.set_subgroup_size_log2(full, lo, hi);
				granite_cmdbuf_set_subgroup_size_log2(&c, full, lo, hi);
				break;
			}
			case 7:
			{
				float k4[4];
				for (unsigned i = 0; i < 4; i++)
					k4[i] = float(rnd_n(3)) * 0.5f;
				o.set_dynamic_blend_constants(k4);
				granite_cmdbuf_set_dynamic_blend_constants(&c, k4);
				break;
			}
			case 8: o.set_opaque_sprite_state(); granite_cmdbuf_set_opaque_sprite_state(&c); break;
			}
			if (compare(o, c, steps))
				return 1;
		}
	}
	printf("granitecmdbuf: 100000 static states, 200000 pipeline keys, %u setter calls as before\n", steps);
	return 0;
}
