// The flush before a draw or a dispatch in C (Granite/vulkan/draw_state.c)
// against the command buffer code it replaced (reference.hpp, from git),
// through a fake driver that logs every call: random streams of state
// changes (viewport, scissors past the edges and the 2^31 limit, push
// constants, blend constants, static state, programs and layouts, new
// contexts) and flushes for draws and dispatches, with pipeline lookups
// that find, change or fail. The calls, their arguments, the pipeline
// returned and what is left dirty must all match.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "draw_state.h"
#include "reference.hpp"

struct Call
{
	int kind;
	uint64_t a, b, c, d;
	bool operator==(const Call &o) const { return kind == o.kind && a == o.a && b == o.b && c == o.c && d == o.d; }
};
static std::vector<Call> *s_log;
static void log_call(int k, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0)
{
	s_log->push_back({ k, a, b, c, d });
}
static uint64_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static VKAPI_ATTR void VKAPI_CALL fake_bind(VkCommandBuffer c, VkPipelineBindPoint bp, VkPipeline p)
{ log_call(1, uint64_t(uintptr_t(c)), bp, uint64_t(uintptr_t(p))); }
static VKAPI_ATTR void VKAPI_CALL fake_push(VkCommandBuffer c, VkPipelineLayout l, VkShaderStageFlags st, uint32_t off,
                                            uint32_t size, const void *data)
{
	uint64_t h = 1469598103934665603ull;
	for (uint32_t i = 0; i < size; i++)
		h = (h ^ static_cast<const uint8_t *>(data)[i]) * 1099511628211ull;
	log_call(2, uint64_t(uintptr_t(l)) ^ uint64_t(uintptr_t(c)), st, uint64_t(off) << 32 | size, h);
}
static VKAPI_ATTR void VKAPI_CALL fake_viewport(VkCommandBuffer, uint32_t first, uint32_t n, const VkViewport *v)
{ log_call(3, uint64_t(first) << 32 | n, f2u(v->x) << 32 | f2u(v->y), f2u(v->width) << 32 | f2u(v->height),
           f2u(v->minDepth) << 32 | f2u(v->maxDepth)); }
static VKAPI_ATTR void VKAPI_CALL fake_scissor(VkCommandBuffer, uint32_t first, uint32_t n, const VkRect2D *r)
{ log_call(4, uint64_t(first) << 32 | n, uint64_t(uint32_t(r->offset.x)) << 32 | uint32_t(r->offset.y),
           uint64_t(r->extent.width) << 32 | r->extent.height); }
static VKAPI_ATTR void VKAPI_CALL fake_blend(VkCommandBuffer, const float c[4])
{ log_call(5, f2u(c[0]) << 32 | f2u(c[1]), f2u(c[2]) << 32 | f2u(c[3])); }

/* the descriptor flush, logged (descriptor_binder.c is tests/granitebinder's) */
extern "C" void granite_binder_flush(granite_descriptor_binder *, const granite_binder_layout *layout,
	const struct VulkanDeviceTable *, VkDevice, VkCommandBuffer cmd, VkPipelineBindPoint bp,
	unsigned thread_index, unsigned frame_index)
{
	log_call(6, uint64_t(uintptr_t(layout)), uint64_t(uintptr_t(cmd)), bp, uint64_t(thread_index) << 32 | frame_index);
}

static uint64_t rng = 0x5851f42d4c957f2dull;
static uint32_t rnd()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return uint32_t(rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* what the next lookup gives, the same for both */
static struct { bool ok; granite_pipeline p; unsigned calls; } s_outcome;
static granite_pipeline *s_new_pipeline;
static int new_resolve(void *, int)
{
	s_outcome.calls++;
	log_call(7);
	*s_new_pipeline = s_outcome.ok ? s_outcome.p : granite_pipeline{};
	return s_outcome.ok;
}

int main()
{
	VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkCmdBindPipeline = fake_bind;
	table.vkCmdPushConstants = fake_push;
	table.vkCmdSetViewport = fake_viewport;
	table.vkCmdSetScissor = fake_scissor;
	table.vkCmdSetBlendConstants = fake_blend;
	const VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t(0xc0de));
	const granite_binder_layout layouts[3] = {};

	unsigned runs = 3000, flushes = 0, calls = 0, differ = 0;
	for (unsigned run = 0; run < runs; run++)
	{
		std::vector<Call> old_log, new_log;
		Old::OldCommandBuffer o(table, cmd);
		granite_descriptor_binder binder;
		memset(&binder, 0, sizeof(binder));
		granite_draw_state n;
		memset(&n, 0, sizeof(n));
		n.table = &table;
		n.cmd = cmd;
		n.device = reinterpret_cast<VkDevice>(uintptr_t(0xde));
		n.binder = &binder;
		n.thread_index = rnd_n(3);
		n.resolve = new_resolve;
		n.dirty = ~0u;
		s_new_pipeline = &n.pipeline;
		const granite_binder_layout *old_binder_layout = nullptr;
		o.resolve = [&](bool) {
			s_outcome.calls++;
			log_call(7);
			o.current_pipeline = s_outcome.ok ? s_outcome.p : granite_pipeline{};
			return s_outcome.ok;
		};

		VkPipelineBindPoint old_bp = VK_PIPELINE_BIND_POINT_GRAPHICS;
		unsigned frame_index = 0;
		o.flush_descriptor_sets = [&]() {
			granite_binder_flush(nullptr, old_binder_layout, &table, n.device, cmd, old_bp, n.thread_index, frame_index);
		};

		const unsigned ops = 20 + rnd_n(300);
		for (unsigned k = 0; k < ops; k++)
		{
			switch (rnd_n(11))
			{
			case 0: /* viewport */
			{
				VkViewport v = { float(rnd_n(64)), float(rnd_n(64)), float(1 + rnd_n(4096)), float(1 + rnd_n(4096)), 0.0f, 1.0f };
				o.viewport = v; o.set_dirty(Old::COMMAND_BUFFER_DIRTY_VIEWPORT_BIT);
				n.viewport = v; n.dirty |= GRANITE_DIRTY_VIEWPORT_BIT;
				break;
			}
			case 1: /* scissor, past the edges too (the C clips what it hands
			         * the driver, as the old code did) */
			{
				VkRect2D r;
				r.offset.x = rnd_n(4) ? int32_t(rnd_n(512)) : -int32_t(rnd_n(512));
				r.offset.y = rnd_n(4) ? int32_t(rnd_n(512)) : (rnd_n(2) ? -int32_t(rnd_n(512)) : 0x7fffff00);
				r.extent.width = rnd_n(4) ? 1 + rnd_n(4096) : 0xffffffffu - rnd_n(1024);
				r.extent.height = rnd_n(4) ? 1 + rnd_n(4096) : 0x80000000u + rnd_n(1024);
				o.scissor = r; o.set_dirty(Old::COMMAND_BUFFER_DIRTY_SCISSOR_BIT);
				n.scissor = r; n.dirty |= GRANITE_DIRTY_SCISSOR_BIT;
				break;
			}
			case 2: /* push constants */
			{
				const uint32_t off = rnd_n(GRANITE_PUSH_CONSTANT_SIZE - 4) & ~3u;
				const uint32_t v = rnd();
				memcpy(o.binder.push_constant_data + off, &v, 4); o.set_dirty(Old::COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT);
				memcpy(binder.push_constant_data + off, &v, 4); n.dirty |= GRANITE_DIRTY_PUSH_CONSTANTS_BIT;
				break;
			}
			case 3: /* blend constants (set only when they change) */
			{
				for (int c = 0; c < 4; c++)
				{
					const float f = rnd_n(3) ? o.dynamic_state.blend_constants[c] : float(rnd_n(256)) / 255.0f;
					if (o.dynamic_state.blend_constants[c] != f)
					{
						o.dynamic_state.blend_constants[c] = f; o.set_dirty(Old::COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT);
					}
					if (n.blend_constants[c] != f)
					{
						n.blend_constants[c] = f; n.dirty |= GRANITE_DIRTY_BLEND_CONSTANTS_BIT;
					}
				}
				break;
			}
			case 4: /* static state */
				o.set_dirty(Old::COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
				n.dirty |= GRANITE_DIRTY_STATIC_STATE_BIT;
				break;
			case 5: /* a program and its layout (set_program, set_program_layout) */
			{
				const unsigned l = rnd_n(3);
				VkPushConstantRange range = { 0, 0, 0 };
				if (rnd_n(3))
				{
					range.stageFlags = rnd_n(2) ? VK_SHADER_STAGE_COMPUTE_BIT : (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
					range.size = 4 * (1 + rnd_n(GRANITE_PUSH_CONSTANT_SIZE / 4));
				}
				const VkPipelineLayout pl = reinterpret_cast<VkPipelineLayout>(uintptr_t(0x100 + l));
				o.has_program = true; o.current_pipeline = {}; o.set_dirty(Old::COMMAND_BUFFER_DIRTY_PIPELINE_BIT);
				o.current_pipeline_layout = pl; o.push_range = range; old_binder_layout = &layouts[l];
				if (rnd_n(2)) o.set_dirty(Old::COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT), n.dirty |= GRANITE_DIRTY_PUSH_CONSTANTS_BIT;
				n.pipeline = granite_pipeline{}; n.dirty |= GRANITE_DIRTY_PIPELINE_BIT;
				n.layout = pl; n.push_range = range; n.binder_layout = &layouts[l];
				break;
			}
			case 6: /* a new context (begin_compute, begin_graphics) */
				o.dirty = ~0u; o.current_pipeline = {}; o.current_pipeline_layout = VK_NULL_HANDLE; o.has_program = false;
				n.dirty = ~0u; n.pipeline = granite_pipeline{}; n.layout = VK_NULL_HANDLE;
				break;
			case 7:
				frame_index = rnd_n(2);
				break;
			default: /* a flush, for a draw or a dispatch */
			{
				const bool graphics = rnd_n(3) != 0;
				const bool sync = rnd_n(2);
				s_outcome.ok = rnd_n(8) != 0;
				static const VkPipeline pipes[3] = { reinterpret_cast<VkPipeline>(uintptr_t(0x500)),
				                                     reinterpret_cast<VkPipeline>(uintptr_t(0x501)),
				                                     VK_NULL_HANDLE };
				s_outcome.p.pipeline = pipes[rnd_n(rnd_n(16) ? 2 : 3)];
				s_outcome.p.dynamic_mask = rnd() & (GRANITE_DIRTY_DYNAMIC_BITS | 0xc0u);
				if (!s_outcome.p.pipeline)
					s_outcome.ok = false;
				old_bp = graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE;

				s_log = &old_log;
				const VkPipeline a = graphics ? o.flush_render_state(sync) : o.flush_compute_state(sync);
				s_log = &new_log;
				VkPipeline b = VK_NULL_HANDLE;
				/* (CommandBuffer's flush checks for a program first) */
				if (o.has_program)
					b = granite_draw_flush(&n, old_bp, sync, frame_index);
				flushes++;
				if (a != b)
					differ++;
				break;
			}
			}
			/* the same left dirty, the same pipeline */
			if (o.dirty != n.dirty || o.current_pipeline.pipeline != n.pipeline.pipeline ||
			    o.current_pipeline.dynamic_mask != n.pipeline.dynamic_mask)
			{
				if (differ++ < 5)
					fprintf(stderr, "run %u op %u: dirty %x/%x\n", run, k, o.dirty, n.dirty);
				break;
			}
		}
		calls += unsigned(old_log.size());
		if (old_log != new_log && differ++ < 5)
			fprintf(stderr, "run %u: %zu calls against %zu\n", run, old_log.size(), new_log.size());
	}

	/* scissors at the limits */
	const VkRect2D cases[] = { { { -5, -7 }, { 3, 4 } }, { { 0, 0 }, { 0xffffffffu, 0xffffffffu } },
	                           { { 0x7ffffff0, 3 }, { 100, 0x7ffffffdu } }, { { -0x7fffffff, 0 }, { 0x80000000u, 1 } } };
	for (const auto &c : cases)
	{
		VkRect2D a = c, b = c;
		Old::rect2d_clip(a);
		granite_rect2d_clip(&b);
		if (memcmp(&a, &b, sizeof(a)))
			differ++;
	}

	printf("%s: granite draw state, %u streams, %u flushes, %u driver calls, %u differ\n",
	       differ ? "FAIL" : "PASS", runs, flushes, calls, differ);
	return differ ? 1 : 0;
}
