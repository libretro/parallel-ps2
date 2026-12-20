/* The render passes' compute work in C (gs/pgs_dispatch.c) against the
 * GSRenderer methods it replaced (reference.hpp, from git), over random
 * render passes, primitives, flags and device subgroup capabilities.
 *
 * The recording goes into the same sink for both: this test's own
 * granite_cmdbuf_* command functions and granite_cmd_copy_buffer log
 * every call with its arguments, and at each dispatch the state it would
 * dispatch with (program, spec constant mask and values, static state
 * words, push constants, and a hash of the constant data last allocated).
 * The inline setters (cmdbuf.h) are the real ones; the variant builder's
 * answers come from one seeded sequence, the same for both. The two logs
 * must be the same, call for call. */
#include <stdio.h>
#include <string.h>
#include <vector>
#include <algorithm>
#include "reference.hpp"
#include "pgs_dispatch.h"

using namespace ParallelGS;

extern "C" void pgs_log(int, const char *, ...) {}

static std::vector<uint64_t> s_log;
static void put(uint64_t v) { s_log.push_back(v); }
static void put_str(const char *s) { while (*s) put(uint8_t(*s++)); put(0); }
static std::vector<uint8_t> s_constants;
static size_t s_constant_size;
static uint64_t constants_hash()
{
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < s_constant_size; i++)
		h = (h ^ s_constants[i]) * 1099511628211ull;
	return h;
}
static void snapshot(const granite_cmdbuf *c)
{
	put(constants_hash());
	put(uint64_t(uintptr_t(c->pipeline_state.program)));
	put(c->pipeline_state.potential_static_state.spec_constant_mask);
	for (unsigned i = 0; i < GRANITE_NUM_USER_SPEC_CONSTANTS; i++)
		put(c->pipeline_state.potential_static_state.spec_constants[i]);
	for (unsigned i = 0; i < 3; i++)
		put(c->pipeline_state.static_state.words[i]);
	for (unsigned i = 0; i < 64; i += 8)
	{
		uint64_t w;
		memcpy(&w, c->binder.push_constant_data + i, 8);
		put(w);
	}
}

/* the sink */
extern "C" {
void granite_cmdbuf_push_constants(granite_cmdbuf *c, const void *d, VkDeviceSize o, VkDeviceSize r)
{
	put(1); put(o); put(r);
	memcpy(c->binder.push_constant_data + o, d, size_t(r));
}
void granite_cmdbuf_set_program(granite_cmdbuf *c, granite_program *p)
{
	put(2); put(uint64_t(uintptr_t(p)));
	c->pipeline_state.program = p;
}
void granite_cmdbuf_dispatch(granite_cmdbuf *c, uint32_t x, uint32_t y, uint32_t z)
{
	put(3); put(x); put(y); put(z); snapshot(c);
}
void granite_cmdbuf_dispatch_indirect(granite_cmdbuf *c, VkBuffer b, VkDeviceSize o)
{
	put(4); put(uint64_t(uintptr_t(b))); put(o); snapshot(c);
}
void granite_cmdbuf_barrier(granite_cmdbuf *, VkPipelineStageFlags2 a, VkAccessFlags2 b, VkPipelineStageFlags2 cc,
                            VkAccessFlags2 d)
{
	put(5); put(a); put(b); put(cc); put(d);
}
void granite_cmdbuf_begin_region(granite_cmdbuf *, const char *n, const float *col)
{
	put(6); put_str(n); put(col ? 1 : 0);
}
void granite_cmdbuf_end_region(granite_cmdbuf *) { put(7); }
void granite_cmdbuf_insert_label(granite_cmdbuf *, const char *n, const float *col)
{
	put(8); put_str(n);
	for (int i = 0; i < 4; i++)
	{
		uint32_t b;
		memcpy(&b, &col[i], 4);
		put(b);
	}
}
void granite_cmdbuf_set_buffer(granite_cmdbuf *, unsigned set, unsigned binding, VkBuffer b, uint64_t cookie,
                               VkDeviceSize o, VkDeviceSize r)
{
	put(10); put(set); put(binding); put(uint64_t(uintptr_t(b))); put(cookie); put(o); put(r);
}
void *granite_cmdbuf_allocate_constant_data(granite_cmdbuf *, unsigned set, unsigned binding, VkDeviceSize size)
{
	put(11); put(set); put(binding); put(size);
	s_constants.assign(size_t(size) + 16, 0xcd);
	s_constant_size = size_t(size);
	return s_constants.data();
}
void granite_cmd_copy_buffer(const struct VulkanDeviceTable *, VkCommandBuffer, VkBuffer dst, VkDeviceSize doff,
                             VkBuffer src, VkDeviceSize soff, VkDeviceSize size)
{
	put(9); put(uint64_t(uintptr_t(dst))); put(doff); put(uint64_t(uintptr_t(src))); put(soff); put(size);
}
}

static uint64_t s_rng = 0x5851F42D4C957F2Dull;
static uint32_t rnd() { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return uint32_t(s_rng >> 11); }
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* the variant builder: answers from a sequence seeded per run */
static uint64_t s_variant_seed;
static int fake_variant_missing(granite_cmdbuf *, int record)
{
	s_variant_seed = s_variant_seed * 6364136223846793005ull + 1442695040888963407ull;
	put(12); put(record);
	return int((s_variant_seed >> 40) & 1);
}
static int ctx_variant_missing(void *, granite_cmdbuf *c, int record) { return fake_variant_missing(c, record); }

/* the new side's payloads: a descriptor first, then the renderer's own */
struct NewPayload { pgs_copy_descriptor copy; void *rest[3]; };

#define CHECK(c, ...) do { if (!(c)) { printf("pgsdispatch: " __VA_ARGS__); printf("\n"); return 1; } } while (0)

int main()
{
	static PrimitiveAttribute prims[80];
	static VertexPosition pos[240];
	static VertexAttribute attr[240];
	static StateVector states[16];
	static granite_program programs[6];
	static granite_buffer_handle handles[8];
	for (unsigned i = 0; i < 8; i++)
	{
		memset(static_cast<void *>(&handles[i]), 0, sizeof(handles[i]));
		handles[i].state.buffer = (VkBuffer)(uintptr_t)(0x1000 + i);
		handles[i].state.info.size = 0x10000u * (i + 1);
		handles[i].cookie = 77 + i;
	}
	unsigned per_pass[6] = {};
	uint64_t dynamic_seen = 0;
	static const uint32_t zpsms[] = { 0, 1, 2, 3, 10, 5, 7 }; /* (ZBUF PSM fields: Z32, Z24, Z16, Z16S and others) */
	unsigned cases = 0;

	for (unsigned run = 0; run < 20000; run++)
	{
		pgs_render_pass rp;
		memset(&rp, 0, sizeof(rp));
		rp.num_instances = 1 + rnd_n(PGS_MAX_RENDER_PASS_INSTANCES);
		rp.coarse_tile_size_log2 = 3 + rnd_n(3);
		rp.num_primitives = rnd_n(4) ? 1 + rnd_n(80) : 1 + rnd_n(60000);
		rp.states = states;
		rp.num_states = rnd_n(16);
		rp.allow_blend_demote = uint8_t(rnd_n(2));
		for (unsigned i = 0; i < 16; i++)
			memset(&states[i], int(rnd() & 0xff), sizeof(states[i]));
		for (unsigned i = 0; i < rp.num_instances; i++)
		{
			pgs_render_pass_instance &inst = rp.instances[i];
			const uint64_t frame = (uint64_t(rnd()) << 32) | rnd();
			const uint64_t zbuf = (uint64_t(rnd()) & ~(15ull << 24)) | (uint64_t(zpsms[rnd_n(7)]) << 24);
			inst.fb.frame = frame;
			inst.fb.zbuf = zbuf | (uint64_t(rnd()) << 32);
			inst.base_x = rnd_n(2048);
			inst.base_y = rnd_n(2048);
			inst.coarse_tiles_width = 1 + rnd_n(64);
			inst.coarse_tiles_height = 1 + rnd_n(64);
			inst.opaque_fbmask = rnd();
			inst.sampling_rate_x_log2 = rnd_n(3);
			inst.sampling_rate_y_log2 = rnd_n(3);
			inst.z_sensitive = uint8_t(rnd_n(2));
		}
		/* primitives the blur check reads: of these instances, some per sample */
		for (unsigned i = 0; i < 80; i++)
		{
			prims[i].state = (rnd_n(rp.num_instances) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) |
			                 (rnd_n(8) == 0 ? (1u << STATE_BIT_PERSPECTIVE) : 0);
			prims[i].tex = (rnd_n(2) ? TEX_PER_SAMPLE_BIT : 0) | (rnd_n(3) << TEX_TEXTURE_INDEX_OFFSET);
		}
		for (unsigned i = 0; i < 240; i++)
		{
			pos[i].pos.x = int32_t(rnd_n(5)) - 2;
			pos[i].pos.y = int32_t(rnd_n(5)) - 2;
			attr[i].uv.x = float(rnd_n(5)) - 2.0f;
			attr[i].uv.y = float(rnd_n(5)) - 2.0f;
		}

		granite_subgroup_caps caps;
		memset(&caps, 0, sizeof(caps));
		caps.size_control = rnd_n(2);
		caps.full_subgroups = rnd_n(2);
		caps.subgroup_size = 1u << (2 + rnd_n(5));
		caps.min_size = 1u << (2 + rnd_n(3));
		caps.max_size = caps.min_size << rnd_n(4);
		caps.required_stages = rnd_n(2) ? VK_SHADER_STAGE_COMPUTE_BIT : 0;

		Old::Renderer o;
		o.bound_texture_has_array = rnd_n(2);
		o.field_aware_super_sampling = rnd_n(2);
		o.super_sampled_copies_only = rnd_n(2);
		o.debug_markers = rnd_n(2);
		o.prim = prims;
		o.pos = pos;
		o.attr = attr;
		o.caps = &caps;
		o.subgroup_size = caps.subgroup_size;
		o.max_wg_x = 64u << rnd_n(5);
		o.max_invocations = 256u << rnd_n(3);
		o.vram_size = 4 * 1024 * 1024;
		o.gpu = (VkBuffer)(uintptr_t)0xBEEF;
		o.gpu_size = VkDeviceSize(o.vram_size) * (2 + rnd_n(20));
		o.triangle_setup_program = &programs[0];
		o.single_sample_program = &programs[1];
		o.binning_program = &programs[2];
		o.indirect = (VkBuffer)(uintptr_t)0xF00D;
		o.indirect_offset = rnd() & ~63u;

		granite_buffer_handle vram;
		memset(static_cast<void *>(&vram), 0, sizeof(vram));
		vram.state.buffer = o.gpu;
		vram.state.info.size = o.gpu_size;

		const unsigned which = rnd_n(6);
		const uint32_t instance = rnd_n(rp.num_instances);
		uint32_t base_primitive = rnd_n(rp.num_primitives);
		uint32_t num_primitives = 1 + rnd_n(rp.num_primitives);

		/* shading: primitives of every kind, over these 80; depth on the
		 * colour's pages half the time */
		o.variant_running = rnd_n(2);
		o.use_bda = rnd_n(2);
		o.ubershader_program = &programs[3];
		o.ubershader_dynamic = &programs[4];
		o.vram_copy_program = &programs[5];
		o.gpu_handle = &vram;
		o.vram_copy_atomics = &handles[0];
		o.vram_copy_payloads = &handles[1];
		o.work_list_single_sample = { &handles[2], VkDeviceSize(rnd() & ~255u) };
		o.work_list_super_sample = { &handles[3], VkDeviceSize(rnd() & ~255u) };
		o.dynamic_dispatches = 0;
		o.dynamic_copies = 0;
		o.fake_variant_missing = fake_variant_missing;
		if (which == 4)
		{
			base_primitive = rnd_n(80);
			num_primitives = 1 + rnd_n(80 - base_primitive);
			rp.has_aa1 = uint8_t(rnd_n(2));
			rp.has_scanmsk = uint8_t(rnd_n(2));
			rp.feedback_mode = pgs_render_pass_feedback(rnd_n(3));
			rp.feedback_texture_psm = rnd_n(64);
			rp.feedback_texture_cpsm = rnd_n(64);
			for (unsigned i = 0; i < rp.num_instances; i++)
			{
				pgs_render_pass_instance &inst = rp.instances[i];
				inst.channel_shuffle = uint8_t(rnd_n(2));
				if (rnd_n(2))
					inst.fb.zbuf = (inst.fb.zbuf & ~uint64_t(0x1ff)) | (inst.fb.frame & 0x1ff);
			}
			static const uint32_t bits[] = { 1u << STATE_BIT_SPRITE, 1u << STATE_BIT_Z_TEST, 1u << STATE_BIT_Z_WRITE };
			for (unsigned i = 0; i < 80; i++)
			{
				uint32_t st = (rnd_n(rp.num_instances) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET);
				for (unsigned b = 0; b < 3; b++)
					if (rnd_n(3))
						st |= bits[b];
				st |= rnd() & ~(((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET);
				prims[i].state = st;
				const int16_t x0 = int16_t(rnd_n(64)), y0 = int16_t(rnd_n(64));
				prims[i].bb.x = x0;
				prims[i].bb.y = y0;
				prims[i].bb.z = int16_t(x0 + int(rnd_n(40)) - 4);
				prims[i].bb.w = int16_t(y0 + int(rnd_n(40)) - 4);
			}
		}

		/* copies: a run of one pipeline key out of random transfers */
		static NewPayload new_copies[24];
		uint32_t order[24];
		uint32_t num_order = 0;
		const int prepare_only = int(rnd_n(2));
		o.pending_copies.clear();
		if (which == 5)
		{
			const unsigned n = 1 + rnd_n(24);
			const uint32_t xdir = rnd_n(4);
			for (unsigned i = 0; i < n; i++)
			{
				Old::Renderer::CopyDescriptorPayload op;
				memset(static_cast<void *>(&op), 0, sizeof(op));
				const bool big = rnd_n(8) == 0;
				op.copy.bitbltbuf.bits = (uint64_t(rnd()) << 32) | rnd();
				if (rnd_n(2))
					op.copy.bitbltbuf.desc.SPSM = op.copy.bitbltbuf.desc.DPSM;
				op.copy.trxpos.bits = (uint64_t(rnd()) << 32) | rnd();
				op.copy.trxreg.desc.RRW = big ? rnd_n(4096) : rnd_n(200);
				op.copy.trxreg.desc.RRH = big ? rnd_n(4096) : rnd_n(200);
				op.copy.trxdir.desc.XDIR = rnd_n(4) ? xdir : rnd_n(4);
				op.copy.host_data_size = rnd_n(5000);
				op.copy.host_data_size_required = rnd_n(5000);
				op.copy.host_data_size_offset = rnd_n(3) ? 0 : rnd_n(5000);
				op.alloc_buffer = &handles[4 + rnd_n(4)];
				o.pending_copies.push_back(op);

				NewPayload &np = new_copies[i];
				memset(static_cast<void *>(&np), 0, sizeof(np));
				np.copy.bitbltbuf.bits = op.copy.bitbltbuf.bits;
				np.copy.trxpos.bits = op.copy.trxpos.bits;
				np.copy.trxreg.bits = op.copy.trxreg.bits;
				np.copy.trxdir.bits = op.copy.trxdir.bits;
				np.copy.host_data_size = op.copy.host_data_size;
				np.copy.host_data_size_required = op.copy.host_data_size_required;
				np.copy.host_data_size_offset = op.copy.host_data_size_offset;
			}
			const uint32_t key = Old::Renderer::copy_pipeline_key(o.pending_copies[0].copy);
			for (unsigned i = 0; i < n; i++)
				if (Old::Renderer::copy_pipeline_key(o.pending_copies[i].copy) == key && rnd_n(4))
					order[num_order++] = i;
			if (!num_order)
				order[num_order++] = 0;
			for (unsigned i = num_order; i > 1; i--)
				std::swap(order[i - 1], order[rnd_n(i)]);
			if (Old::Renderer::copy_pipeline_key(o.pending_copies[order[0]].copy) != key)
				order[0] = 0;
		}
		const uint64_t variant_seed = (uint64_t(rnd()) << 32) | rnd();
		const uint32_t depth_psm = rnd_n(2) ? PSMZ24 : PSMZ16;
		std::vector<uint64_t> logs[2];
		uint32_t masks[2][PGS_MAX_RENDER_PASS_INSTANCES];
		memset(masks, 0, sizeof(masks));

		for (int side = 0; side < 2; side++)
		{
			granite_cmdbuf c;
			memset(&c, 0, sizeof(c));
			s_log.clear();
			s_constants.clear();
			s_constant_size = 0;
			s_variant_seed = variant_seed;
			uint64_t dynamic = 0;
			if (side == 0)
			{
				Old::Cmd cmd = { &c };
				switch (which)
				{
				case 0: o.dispatch_triangle_setup(cmd, rp, masks[0]); break;
				case 1: o.dispatch_single_sample_heuristic(cmd, rp); break;
				case 2: o.dispatch_binning(cmd, rp, instance, base_primitive, num_primitives); break;
				case 3: o.dispatch_cache_read_only_depth(cmd, rp, depth_psm, instance); break;
				case 4:
					o.dispatch_shading(cmd, rp, instance, base_primitive, num_primitives);
					dynamic = o.dynamic_dispatches;
					break;
				case 5:
					o.emit_copy_vram(cmd, order, num_order, prepare_only != 0);
					dynamic = o.dynamic_copies;
					break;
				}
			}
			else
			{
				pgs_dispatch_ctx ctx;
				ctx.cmd = &c;
				ctx.vram = &vram;
				ctx.vram_size = o.vram_size;
				ctx.prim = prims;
				ctx.pos = pos;
				ctx.attr = attr;
				ctx.subgroup_caps = &caps;
				ctx.subgroup_size = o.subgroup_size;
				ctx.max_workgroup_size_x = o.max_wg_x;
				ctx.max_workgroup_invocations = o.max_invocations;
				ctx.bound_texture_has_array = o.bound_texture_has_array;
				ctx.field_aware_super_sampling = o.field_aware_super_sampling;
				ctx.super_sampled_copies_only = o.super_sampled_copies_only;
				ctx.debug_markers = o.debug_markers;
				ctx.can_super_sample = o.can_potentially_super_sample();
				ctx.ubershader = o.ubershader_program;
				ctx.ubershader_dynamic = o.ubershader_dynamic;
				ctx.work_list_single_sample = o.work_list_single_sample.buffer;
				ctx.work_list_single_sample_offset = o.work_list_single_sample.offset;
				ctx.work_list_super_sample = o.work_list_super_sample.buffer;
				ctx.work_list_super_sample_offset = o.work_list_super_sample.offset;
				ctx.variant_missing = o.variant_running ? ctx_variant_missing : nullptr;
				ctx.user = nullptr;
				switch (which)
				{
				case 0: pgs_dispatch_triangle_setup(&ctx, &rp, &programs[0], masks[1]); break;
				case 1: pgs_dispatch_single_sample_heuristic(&ctx, &rp, &programs[1], o.indirect, o.indirect_offset); break;
				case 2: pgs_dispatch_binning(&ctx, &rp, &programs[2], instance, base_primitive, num_primitives); break;
				case 3: pgs_dispatch_cache_read_only_depth(&ctx, &rp, depth_psm, instance); break;
				case 4: dynamic = pgs_dispatch_shading(&ctx, &rp, instance, base_primitive, num_primitives); break;
				case 5:
					dynamic = uint64_t(pgs_dispatch_copy_vram(
						&ctx, o.vram_copy_program, new_copies, sizeof(NewPayload), order, num_order,
						o.use_bda ? nullptr : o.copy_source_buffer(o.pending_copies[order[0]]), o.vram_copy_atomics,
						o.vram_copy_payloads, prepare_only));
					break;
				}
			}
			snapshot(&c);
			put(dynamic);
			dynamic_seen += dynamic;
			logs[side] = s_log;
		}
		CHECK(logs[0] == logs[1], "run %u (pass %u): the recordings differ (%zu against %zu entries)", run, which,
		      logs[1].size(), logs[0].size());
		CHECK(!memcmp(masks[0], masks[1], sizeof(masks[0])), "run %u: opaque masks differ", run);
		cases++;
		per_pass[which]++;
	}
	CHECK(dynamic_seen != 0, "no dynamic shading or copy taken");
	printf("pgsdispatch: %u passes recorded as before (%u triangle setup, %u single-sample heuristic, %u binning, "
	       "%u read-only depth, %u shading, %u VRAM transfers)\n", cases, per_pass[0], per_pass[1], per_pass[2],
	       per_pass[3], per_pass[4], per_pass[5]);
	return 0;
}
