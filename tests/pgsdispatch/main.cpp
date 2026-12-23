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
#include "pgs_bind.h"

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
/* Copies gathered that no command has yet, and whether one was left so
 * when what waits for it was recorded */
static unsigned s_gathered, s_left_behind;
void granite_cmdbuf_barrier(granite_cmdbuf *, VkPipelineStageFlags2 a, VkAccessFlags2 b, VkPipelineStageFlags2 cc,
                            VkAccessFlags2 d)
{
	put(5); put(a); put(b); put(cc); put(d);
	s_left_behind += s_gathered;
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
void granite_cmdbuf_set_buffer(granite_cmdbuf *c, unsigned set, unsigned binding, VkBuffer b, uint64_t cookie,
                               VkDeviceSize o, VkDeviceSize r)
{
	put(10); put(uint64_t(uintptr_t(c))); put(set); put(binding); put(uint64_t(uintptr_t(b))); put(cookie); put(o); put(r);
}
/* constant data: blocks handed out in turn, each its own fake buffer */
static granite_buffer_handle s_ubo_handles[64];
static std::vector<uint8_t> s_ubo_blocks[64];
static unsigned s_ubo_count;
void granite_cmdbuf_allocate_constant_range(granite_cmdbuf *c, unsigned set, unsigned binding, VkDeviceSize size,
                                            granite_constant_range *range)
{
	put(11); put(uint64_t(uintptr_t(c))); put(set); put(binding); put(size);
	s_constants.assign(size_t(size) + 16, 0xcd);
	s_constant_size = size_t(size);
	const unsigned k = s_ubo_count++ % 64;
	s_ubo_blocks[k].assign(size_t(size) + 16, 0xcd);
	range->host = s_constants.data();
	range->buffer = &s_ubo_handles[k];
	range->offset = 256u * k;
	range->padded_size = (size + 255) & ~VkDeviceSize(255);
	granite_cmdbuf_set_buffer(c, set, binding, s_ubo_handles[k].state.buffer, s_ubo_handles[k].cookie, range->offset,
	                          range->padded_size);
}
void granite_cmdbuf_set_buffer_view(granite_cmdbuf *c, unsigned set, unsigned binding, VkBufferView view,
                                    uint64_t cookie)
{
	put(22); put(uint64_t(uintptr_t(c))); put(set); put(binding); put(uint64_t(uintptr_t(view))); put(cookie);
}
void granite_cmdbuf_set_sampler(granite_cmdbuf *c, unsigned set, unsigned binding, unsigned stock)
{
	put(23); put(uint64_t(uintptr_t(c))); put(set); put(binding); put(stock);
}
void granite_cmdbuf_set_bindless(granite_cmdbuf *c, unsigned set, VkDescriptorSet ds)
{
	put(24); put(uint64_t(uintptr_t(c))); put(set); put(uint64_t(uintptr_t(ds)));
}
/* the bindless pools: answers from the seeded sequence */
static uint64_t s_pool_seed;
static uint32_t pool_rnd()
{
	s_pool_seed = s_pool_seed * 6364136223846793005ull + 1442695040888963407ull;
	return uint32_t(s_pool_seed >> 33);
}
int granite_bindless_pool_allocate(granite_bindless_pool *p, uint32_t count)
{
	put(25); put(uint64_t(uintptr_t(p))); put(count);
	if (pool_rnd() % 4 == 0)
		return 0;
	p->descriptor_base = pool_rnd() % 1000;
	p->set_valid = 1;
	return 1;
}
void granite_bindless_pool_push_texture(granite_bindless_pool *p, VkImageView view, VkImageLayout layout)
{
	put(26); put(uint64_t(uintptr_t(p))); put(uint64_t(uintptr_t(view))); put(layout);
}
void granite_bindless_pool_update(granite_bindless_pool *p) { put(27); put(uint64_t(uintptr_t(p))); }
void granite_cmd_fill_buffer(const struct VulkanDeviceTable *, VkCommandBuffer, VkBuffer dst, VkDeviceSize o,
                             VkDeviceSize size, uint32_t value)
{
	put(13); put(uint64_t(uintptr_t(dst))); put(o); put(size); put(value);
}
void granite_cmdbuf_image_barrier(granite_cmdbuf *, VkImage image, uint32_t levels, uint32_t layers,
	VkImageLayout old_layout, VkImageLayout new_layout, VkPipelineStageFlags2 a, VkAccessFlags2 b,
	VkPipelineStageFlags2 cc, VkAccessFlags2 d)
{
	put(14); put(uint64_t(uintptr_t(image))); put(levels); put(layers); put(old_layout); put(new_layout);
	put(a); put(b); put(cc); put(d);
}
const granite_cached_render_pass *granite_caches_request_render_pass(granite_object_caches *caches,
	uint32_t num_color, const uint32_t *formats, const uint32_t *samples, uint32_t clear_mask, uint32_t load_mask,
	uint32_t store_mask, int compatible)
{
	put(15); put(uint64_t(uintptr_t(caches))); put(num_color);
	for (uint32_t i = 0; i < num_color; i++) { put(formats[i]); put(samples[i]); }
	put(clear_mask); put(load_mask); put(store_mask); put(uint64_t(compatible));
	return reinterpret_cast<const granite_cached_render_pass *>(uintptr_t(0x9000 + clear_mask * 16 + store_mask));
}
void granite_cmdbuf_begin_render_pass(granite_cmdbuf *, VkFramebuffer fb, const granite_cached_render_pass *compat,
	const granite_cached_render_pass *actual, uint32_t w, uint32_t h, uint32_t n, uint32_t clear,
	const VkClearColorValue *color)
{
	put(16); put(uint64_t(uintptr_t(fb))); put(uint64_t(uintptr_t(compat))); put(uint64_t(uintptr_t(actual)));
	put(w); put(h); put(n); put(clear);
	for (uint32_t i = 0; i < n; i++) for (int k = 0; k < 4; k++) put(color[i].uint32[k]);
}
void granite_cmdbuf_end_render_pass(granite_cmdbuf *) { put(17); }
void granite_cmdbuf_set_scissor(granite_cmdbuf *, const VkRect2D *r)
{
	put(18); put(uint32_t(r->offset.x)); put(uint32_t(r->offset.y)); put(r->extent.width); put(r->extent.height);
}
void granite_cmdbuf_set_image(granite_cmdbuf *c, unsigned set, unsigned binding, VkImageView view, VkImageLayout layout,
	uint64_t cookie)
{
	put(19); put(uint64_t(uintptr_t(c))); put(set); put(binding); put(uint64_t(uintptr_t(view))); put(layout); put(cookie);
}
void granite_cmdbuf_draw(granite_cmdbuf *c, uint32_t a, uint32_t b, uint32_t cc, uint32_t d)
{
	put(20); put(a); put(b); put(cc); put(d); snapshot(c);
}
void granite_cmdbuf_set_opaque_sprite_state(granite_cmdbuf *c)
{
	put(21);
	memset(&c->pipeline_state.static_state.state, 0, sizeof(c->pipeline_state.static_state.state));
	c->pipeline_state.static_state.state.write_mask = ~0u;
}
/* (a gathered copy is told where it is gathered) */
void granite_copy_batch_init(granite_copy_batch *b, VkBuffer dst, VkBuffer src) { b->dst = dst; b->src = src; b->count = 0; }
void granite_cmd_copy_batch_push(const struct VulkanDeviceTable *, VkCommandBuffer, granite_copy_batch *b,
                                 VkDeviceSize doff, VkDeviceSize soff, VkDeviceSize size)
{
	put(9); put(uint64_t(uintptr_t(b->dst))); put(doff); put(uint64_t(uintptr_t(b->src))); put(soff); put(size);
	s_gathered++;
}
void granite_cmd_copy_batch_flush(const struct VulkanDeviceTable *, VkCommandBuffer, granite_copy_batch *) { s_gathered = 0; }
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

/* device scratch: a linear allocator over two fake buffers, moving to
 * the other now and then (a new scratch buffer) */
static granite_buffer_handle *s_scratch_handles;
static VkDeviceSize s_scratch_offset;
static unsigned s_scratch_which;
static VkDeviceSize fake_scratch(VkDeviceSize size, const granite_buffer_handle **buffer)
{
	s_scratch_offset = (s_scratch_offset + 255) & ~VkDeviceSize(255);
	if (pool_rnd() % 5 == 0)
	{
		s_scratch_which ^= 1;
		s_scratch_offset = 0;
	}
	put(30); put(size); put(s_scratch_which); put(s_scratch_offset);
	*buffer = &s_scratch_handles[s_scratch_which];
	const VkDeviceSize o = s_scratch_offset;
	s_scratch_offset += size;
	return o;
}
static void fake_clear(const granite_buffer_handle *b, VkDeviceSize o) { put(31); put(uint64_t(uintptr_t(b))); put(o); }
static granite_bindless_pool s_pools[3];
static unsigned s_pool_current;
static int s_pool_none;
static granite_bindless_pool *fake_pool(int fresh)
{
	put(32); put(uint64_t(fresh));
	if (fresh || s_pool_none)
		s_pool_current = (s_pool_current + 1) % 3;
	s_pool_none = pool_rnd() % 8 == 0;
	return s_pool_none ? nullptr : &s_pools[s_pool_current];
}
static VkDeviceSize ctx_scratch(void *, VkDeviceSize size, const granite_buffer_handle **buffer) { return fake_scratch(size, buffer); }
static void ctx_clear(void *, const granite_buffer_handle *b, VkDeviceSize o) { fake_clear(b, o); }
static granite_bindless_pool *ctx_pool(void *, int fresh) { return fake_pool(fresh); }

/* the new side's payloads: a descriptor first, then the renderer's own */
struct NewPayload { pgs_copy_descriptor copy; void *rest[3]; };

#define CHECK(c, ...) do { if (!(c)) { printf("pgsdispatch: " __VA_ARGS__); printf("\n"); return 1; } } while (0)
static unsigned hold_split, hold_fails;
#define HOLD_CHECK(c, ...) do { if (!(c)) { if (hold_fails++ < 10) { printf("pgsdispatch: " __VA_ARGS__); printf("\n"); } } } while (0)

int main()
{
	static PrimitiveAttribute prims[80];
	static VertexPosition pos[240];
	static VertexAttribute attr[240];
	static StateVector states[16];
	static granite_program programs[12];
	static granite_image_handle images[8];
	for (unsigned i = 0; i < 8; i++)
	{
		memset(static_cast<void *>(&images[i]), 0, sizeof(images[i]));
		images[i].state.image = (VkImage)(uintptr_t)(0x2000 + i);
		images[i].cookie = 500 + 32 * i;
		images[i].views.view = (VkImageView)(uintptr_t)(0x3000 + i);
		images[i].framebuffer = (VkFramebuffer)(uintptr_t)(0x4000 + i);
		images[i].compatible_render_pass = reinterpret_cast<const granite_cached_render_pass *>(uintptr_t(0x5000 + i));
	}
	static uint32_t masks_old[256], masks_new[256];
	static pgs_texture_analysis analysis[64];
	static granite_object_caches *const fake_caches = reinterpret_cast<granite_object_caches *>(uintptr_t(0x6000));
	static granite_buffer_handle handles[8];
	for (unsigned i = 0; i < 8; i++)
	{
		memset(static_cast<void *>(&handles[i]), 0, sizeof(handles[i]));
		handles[i].state.buffer = (VkBuffer)(uintptr_t)(0x1000 + i);
		handles[i].state.info.size = 0x10000u * (i + 1);
		handles[i].cookie = 77 + i;
	}
	unsigned per_pass[19] = {};
	static std::vector<pgs_palette_upload> new_uploads;
	static std::vector<pgs_qword_fill> new_fills;
	static granite_cmdbuf cbs[4];
	for (unsigned i = 0; i < 64; i++)
	{
		memset(static_cast<void *>(&s_ubo_handles[i]), 0, sizeof(s_ubo_handles[i]));
		s_ubo_handles[i].state.buffer = (VkBuffer)(uintptr_t)(0x8000 + i);
		s_ubo_handles[i].cookie = 900 + i;
	}
	s_scratch_handles = &handles[2];
	for (unsigned i = 0; i < 3; i++)
		s_pools[i].set = (VkDescriptorSet)(uintptr_t)(0xA000 + i);
	static TexInfo tex_info_store[64];
	static pgs_texture_info rp_textures[64];
	uint64_t dynamic_seen = 0;
	static const uint32_t zpsms[] = { 0, 1, 2, 3, 10, 5, 7 }; /* (ZBUF PSM fields: Z32, Z24, Z16, Z16S and others) */
	unsigned cases = 0;

	for (unsigned run = 0; run < 48000; run++)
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

		const unsigned which = rnd_n(19);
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
		const uint64_t pool_seed = (uint64_t(rnd()) << 32) | rnd();

		/* binding: textures (some arrays), heuristic or not, indexing or not */
		o.has_indexing = rnd_n(2);
		o.has_16bit = rnd_n(2);
		o.blank_texture = &images[7];
		o.phase_lut = &images[2];
		o.fixed_rcp_lut_view = { (VkBufferView)(uintptr_t)0xB001, 41 };
		o.float_rcp_lut_view = { (VkBufferView)(uintptr_t)0xB002, 43 };
		o.pos_scratch = { &handles[5], rnd() & ~255u };
		o.attr_scratch = { &handles[6], rnd() & ~255u };
		o.prim_scratch = { &handles[7], rnd() & ~255u };
		o.fake_scratch = fake_scratch;
		o.fake_clear = fake_clear;
		o.fake_pool = fake_pool;
		bool with_heuristic = rnd_n(2);
		const uint32_t bindless_base_in = rnd_n(1000);
		if (which >= 11)
		{
			rp.num_textures = o.has_indexing ? rnd_n(64) : rnd_n(PGS_FIXED_TEXTURES + 1);
			rp.textures = rp_textures;
			for (unsigned i = 0; i < rp.num_textures; i++)
			{
				memset(&rp_textures[i], 0, sizeof(rp_textures[i]));
				for (unsigned b = 0; b < sizeof(TexInfo); b++)
					reinterpret_cast<uint8_t *>(&rp_textures[i].info)[b] = uint8_t(rnd());
				rp_textures[i].info.arrayed = rnd_n(6) == 0;
				rp_textures[i].texture_image = &images[rnd_n(8)];
			}
			(void)tex_info_store;
			if (rnd_n(3) == 0)
				for (unsigned i = 0; i < rp.num_instances; i++)
					rp.instances[i].sampling_rate_y_log2 = 0;
			if (which == 15 || which == 14)
				num_primitives = 1 + rnd_n(rp.num_primitives);
		}
		/* palette uploads: random registers, replacing ones merged as the
		 * renderer queues them (update_palette_cache) */
		const uint32_t clut_instances = rnd_n(2) ? 1024u : 4u + rnd_n(8);
		o.base_clut_instance = rnd_n(clut_instances);
		o.clut_write_program = &programs[0];
		o.qword_clear_program = &programs[1];
		o.palette_uploads.clear();
		new_uploads.clear();
		unsigned replaced_old = 0, replaced_new = 0;
		if (which == 16)
		{
			const unsigned n = 1 + rnd_n(std::min<uint32_t>(clut_instances - 1, 40));
			uint32_t incoming = o.base_clut_instance;
			for (unsigned i = 0; i < n; i++)
			{
				Old::Renderer::PaletteUploadDescriptor d;
				memset(static_cast<void *>(&d), 0, sizeof(d));
				d.tex0.bits = (uint64_t(rnd()) << 32) | rnd();
				if (rnd_n(2) && !o.palette_uploads.empty())
					d.tex0.bits = (d.tex0.bits & ~((63ull << 20) | (15ull << 51) | (31ull << 56))) |
					              (o.palette_uploads.back().tex0.bits & ((63ull << 20) | (15ull << 51) | (31ull << 56)));
				d.texclut.bits = (uint64_t(rnd()) << 32) | rnd();
				d.csm2_x_bias = rnd_n(64);
				for (int k = 0; k < 4; k++)
					d.csm2_x_offsets[k] = rnd_n(64);
				d.csm1_reference_base = rnd_n(1024);
				d.csm1_mask = rnd();
				d.incoming_clut_instance = rnd_n(3) ? incoming : rnd_n(clut_instances);
				const bool read_between = rnd_n(2);
				pgs_palette_upload u;
				memcpy(&u, &d, sizeof(u));
				if (!read_between && !o.palette_uploads.empty() && d.fully_replaces_clut_upload(o.palette_uploads.back()))
				{
					const uint32_t keep = o.palette_uploads.back().incoming_clut_instance;
					o.palette_uploads.back() = d;
					o.palette_uploads.back().incoming_clut_instance = keep;
					replaced_old++;
				}
				else
					o.palette_uploads.push_back(d);
				if (!read_between && !new_uploads.empty() && pgs_palette_upload_replaces(&u, &new_uploads.back()))
				{
					const uint32_t keep = new_uploads.back().incoming_clut_instance;
					new_uploads.back() = u;
					new_uploads.back().incoming_clut_instance = keep;
					replaced_new++;
				}
				else
					new_uploads.push_back(u);
				incoming = (incoming + 1) % clut_instances;
			}
		}

		/* qword fills: runs and gaps over three buffers */
		o.qword_fills.clear();
		new_fills.clear();
		if (which == 17)
		{
			const unsigned n = rnd_n(80);
			VkDeviceSize at = (rnd() & 0xffff) * 16;
			const granite_buffer_handle *b = &handles[rnd_n(3)];
			for (unsigned i = 0; i < n; i++)
			{
				if (rnd_n(4) == 0)
					b = &handles[rnd_n(3)];
				at = rnd_n(3) ? at + 16 : (rnd() & 0xffff) * 16;
				o.qword_fills.push_back({ b, at });
				new_fills.push_back({ b, at });
			}
		}
		const uint32_t clear_count = rnd_n(4) ? rnd_n(5000) : rnd_n(1u << 24);
		const uint32_t clear_max_x = rnd_n(2) ? 65535u : 1u + rnd_n(400);
		const VkDeviceSize clear_offset = rnd() & ~255u;

		/* (the renderer has the heuristic's command buffer where an instance
		 * super-samples) */
		for (unsigned i = 0; i < rp.num_instances; i++)
			if (rp.instances[i].sampling_rate_y_log2)
				with_heuristic = true;

		/* copy blocks: random masks (empty, full and partial words) */
		const size_t num_words = rnd_n(256), first_word = rnd_n(num_words + 1);
		for (unsigned i = 0; i < 256; i++)
		{
			const unsigned k = rnd_n(4);
			masks_old[i] = k == 0 ? 0 : k == 1 ? UINT32_MAX : rnd() & rnd();
		}
		memcpy(masks_new, masks_old, sizeof(masks_old));
		const int invalidate_ss = int(rnd_n(2));
		const uint32_t block_size = rnd_n(2) ? 256u : 8192u;

		/* analyses and their bindings */
		o.clut = &handles[6];
		o.sampler_feedback = &programs[6];
		o.upload_programs[0] = &programs[7];
		o.upload_programs[1] = &programs[8];
		o.sample_quad[0] = &programs[9];
		o.sample_quad[1] = &programs[10];
		o.weave_quad = &programs[11];
		o.texture_analysis.resize(rnd_n(64));
		for (size_t i = 0; i < o.texture_analysis.size(); i++)
		{
			for (unsigned b = 0; b < sizeof(analysis[i]); b++)
				reinterpret_cast<uint8_t *>(&analysis[i])[b] = uint8_t(rnd());
			o.texture_analysis[i] = analysis[i];
		}
		const Old::Renderer::BlockAllocation states_alloc = { &handles[4], rnd() & ~255u, 1u + rnd_n(65536) };
		const Old::Renderer::BlockAllocation tex_alloc = { &handles[5], rnd() & ~255u, 1u + rnd_n(65536) };

		/* an upload: random registers, levels and sources */
		granite_image_handle &up_img = images[0];
		up_img.state.info.width = 1 + rnd_n(1024);
		up_img.state.info.height = 1 + rnd_n(1024);
		up_img.state.info.levels = 1 + rnd_n(7);
		up_img.state.info.layers = 1 + rnd_n(4);
		up_img.views.mip_view_count = rnd_n(2) ? up_img.state.info.levels : 0;
		for (unsigned l = 0; l < 7; l++)
			up_img.views.mip_views[l] = (VkImageView)(uintptr_t)(0x7000 + l);
		Old::Renderer::TextureUpload up;
		memset(static_cast<void *>(&up), 0, sizeof(up));
		up.image = &up_img;
		up.desc.tex0.bits = (uint64_t(rnd()) << 32) | rnd();
		up.desc.miptbp1_3.bits = (uint64_t(rnd()) << 32) | rnd();
		up.desc.miptbp4_6.bits = (uint64_t(rnd()) << 32) | rnd();
		up.desc.texa.bits = (uint64_t(rnd()) << 32) | rnd();
		up.desc.clamp.bits = (uint64_t(rnd()) << 32) | rnd();
		up.desc.palette_bank = rnd_n(64);
		up.desc.latest_palette_bank = rnd_n(64);
		up.desc.samples = rnd_n(2) ? 1 : 1u << rnd_n(4);
		up.desc.hash = (uint64_t(rnd()) << 32) | rnd();
		up.desc.rect.x = rnd_n(2048);
		up.desc.rect.y = rnd_n(2048);
		up.base0 = rnd_n(16384);
		if (rnd_n(2))
			up.scratch = { &handles[4], rnd() & ~255u, 8192 };
		if (rnd_n(2))
			up.indirection = { &handles[5], rnd() & ~255u, 1u + rnd_n(4096), &handles[7], rnd() & ~63u };

		/* scanout: a circuit image, maybe promoted, and the fields */
		granite_image_handle &target = images[1];
		target.state.info.width = 1 + rnd_n(2048);
		target.state.info.height = 1 + rnd_n(2048);
		target.state.info.levels = 1;
		target.state.info.layers = 1;
		target.state.info.format = VkFormat(rnd_n(3) ? 37 : 44);
		target.state.info.samples = VkSampleCountFlagBits(1);
		const uint64_t dispfb = (uint64_t(rnd()) << 32) | rnd();
		Reg64<DISPFBBits> dispfb_reg(dispfb);
		pgs_sampling_rect rect;
		rect.valid_width = rnd_n(1024);
		rect.valid_height = rnd_n(1024);
		rect.image_width = rnd_n(2) ? rect.valid_width : rnd_n(1024);
		rect.image_height = rnd_n(2) ? rect.valid_height : rnd_n(1024);
		rect.phase_offset = rnd_n(4);
		rect.phase_stride = rnd_n(4);
		Old::Renderer::SamplingRect old_rect = { { rect.valid_width, rect.valid_height },
		                                         { rect.image_width, rect.image_height },
		                                         rect.phase_offset, rect.phase_stride };
		const uint32_t super_samples = 1u << rnd_n(4);
		const uint32_t scale_x = rnd_n(3), scale_y = rnd_n(3);
		const int filtered = int(rnd_n(2));
		const granite_image_handle *promoted = rnd_n(2) ? &images[2] : nullptr;
		const granite_image_handle *fields[4] = { &images[3], &images[4], &images[5], &images[6] };
		Old::Renderer::VSyncInfo vsync = { rnd_n(4), rnd_n(4), VkImageLayout(rnd_n(8)), VkPipelineStageFlags2(rnd()),
		                                   VkAccessFlags2(rnd()) };
		const uint32_t depth_psm = rnd_n(2) ? PSMZ24 : PSMZ16;
		std::vector<uint64_t> logs[2];
		uint32_t masks[2][PGS_MAX_RENDER_PASS_INSTANCES];
		memset(masks, 0, sizeof(masks));

		for (int side = 0; side < 2; side++)
		{
			static granite_cmdbuf cs;
			granite_cmdbuf &c = cs;
			memset(&c, 0, sizeof(c));
			s_log.clear();
			s_constants.clear();
			s_constant_size = 0;
			s_variant_seed = variant_seed;
			s_pool_seed = pool_seed;
			s_ubo_count = 0;
			s_scratch_offset = 0;
			s_scratch_which = 0;
			s_pool_current = 0;
			s_pool_none = 0;
			for (unsigned i = 0; i < 3; i++)
			{
				s_pools[i].set_valid = int(i == 0 && (pool_seed & 1));
				s_pools[i].descriptor_base = uint32_t(pool_seed >> 40) % 100;
			}
			memset(cbs, 0, sizeof(cbs));
			granite_cmdbuf *const heuristic_cb = with_heuristic ? &cbs[2] : nullptr;
			uint64_t dynamic = 0;
			if (side == 0)
			{
				Old::Cmd cmd = { &c };
				cmd.caches = fake_caches;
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
				case 6:
					o.copy_blocks(cmd, handles[0], handles[1], masks_old, first_word, num_words, invalidate_ss != 0,
					              block_size);
					break;
				case 7: o.dispatch_texture_analysis(cmd, rp, states_alloc, tex_alloc); break;
				case 8: dynamic = o.upload_texture(cmd, up); break;
				case 9:
					o.sample_crtc_circuit(cmd, target, dispfb_reg.desc, old_rect, super_samples, scale_x, scale_y,
					                      filtered != 0, promoted);
					break;
				case 10: o.fastmad_deinterlace(cmd, target, fields, vsync); break;
				case 16:
					o.flush_palette_upload(cmd, clut_instances);
					put(o.palette_uploads.size()); put(replaced_old);
					break;
				case 17: o.flush_qword_fills(cmd); break;
				case 18: o.flush_qword_clears(cmd, handles[4], clear_offset, clear_count, clear_max_x); break;
				default:
				{
					Old::Cmd ts = { &cbs[1] }, he = { &cbs[2] }, bi = { &cbs[3] };
					o.direct_cmd = &cmd;
					o.triangle_setup_cmd = &ts;
					o.heuristic_cmd = with_heuristic ? &he : nullptr;
					o.binning_cmd = &bi;
					o.bindless_allocator = nullptr;
					o.bindless_base = bindless_base_in;
					o.device_scratch = { nullptr, 0, 0 };
					o.work_list_single_sample_out = o.work_list_super_sample_out = o.indirect_heuristic_out = { nullptr, 0, 0 };
					o.bound_texture_has_array_out = false;
					granite_constant_range r = {};
					switch (which)
					{
					case 11:
						r = o.bind_textures(cmd, rp);
						if (r.host)
							memcpy(s_ubo_blocks[0].data(), r.host, 0);
						put(o.bound_texture_has_array_out); put(o.bindless_base);
						break;
					case 12:
						r = o.bind_frame_resources(rp);
						break;
					case 13:
						o.allocate_scratch_buffers(cmd, rp);
						put(uint64_t(uintptr_t(o.indirect_heuristic_out.buffer))); put(o.indirect_heuristic_out.offset);
						put(o.indirect_heuristic_out.size);
						break;
					case 14:
						o.bind_frame_resources_instanced(rp, instance, num_primitives);
						break;
					case 15:
						o.allocate_scratch_buffers_instanced(cmd, rp, instance, num_primitives);
						put(uint64_t(uintptr_t(o.work_list_single_sample_out.buffer)));
						put(o.work_list_single_sample_out.offset); put(o.work_list_single_sample_out.size);
						put(uint64_t(uintptr_t(o.work_list_super_sample_out.buffer)));
						put(o.work_list_super_sample_out.offset); put(o.work_list_super_sample_out.size);
						break;
					}
					put(uint64_t(uintptr_t(r.buffer))); put(r.offset); put(r.padded_size);
					break;
				}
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
				ctx.clut = o.clut;
				ctx.caches = fake_caches;
				ctx.cmd = &c;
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
				case 6:
					pgs_dispatch_copy_blocks(&ctx, &handles[0], &handles[1], masks_new, first_word, num_words,
					                         invalidate_ss, block_size);
					s_left_behind += s_gathered;
					break;
				case 7:
				{
					const pgs_buffer_range sr = { states_alloc.buffer, states_alloc.offset, states_alloc.padded_size };
					const pgs_buffer_range tr = { tex_alloc.buffer, tex_alloc.offset, tex_alloc.padded_size };
					pgs_dispatch_texture_analysis(&ctx, &rp, o.sampler_feedback, analysis,
					                              uint32_t(o.texture_analysis.size()), &sr, &tr, NULL, NULL);
					break;
				}
				case 8:
				{
					pgs_texture_upload_source src;
					src.image = up.image;
					src.tex0 = up.desc.tex0.bits;
					src.texa = up.desc.texa.bits;
					src.clamp = up.desc.clamp.bits;
					src.miptbp1_3 = up.desc.miptbp1_3.bits;
					src.miptbp4_6 = up.desc.miptbp4_6.bits;
					src.rect_x = up.desc.rect.x;
					src.rect_y = up.desc.rect.y;
					src.base0 = up.base0;
					src.palette_bank = up.desc.palette_bank;
					src.latest_palette_bank = up.desc.latest_palette_bank;
					src.samples = up.desc.samples;
					src.hash = up.desc.hash;
					src.scratch = { up.scratch.buffer, up.scratch.offset, up.scratch.size };
					src.indirection = { up.indirection.buffer, up.indirection.offset, up.indirection.size };
					src.indirect = up.indirection.indirect;
					src.indirect_offset = up.indirection.indirect_offset;
					dynamic = uint64_t(pgs_dispatch_upload_texture(&ctx, o.upload_programs[up.desc.samples > 1], &src));
					break;
				}
				case 9:
					pgs_dispatch_sample_crtc_circuit(&ctx, o.sample_quad[0], o.sample_quad[1], &target, dispfb, &rect,
					                                 super_samples, scale_x, scale_y, filtered, promoted);
					break;
				case 10:
					pgs_dispatch_weave(&ctx, o.weave_quad, &target, fields, vsync.phase, vsync.deinterlace,
					                   vsync.dst_layout, vsync.dst_stage, vsync.dst_access);
					break;
				case 16:
					pgs_dispatch_palette_upload(&ctx, &programs[0], new_uploads.data(), uint32_t(new_uploads.size()),
					                            o.base_clut_instance, clut_instances);
					put(new_uploads.size()); put(replaced_new);
					break;
				case 17: pgs_dispatch_qword_fills(&ctx, new_fills.data(), new_fills.size()); break;
				case 18:
					pgs_dispatch_qword_clears(&ctx, &programs[1], &handles[4], clear_offset, clear_count, clear_max_x);
					break;
				default:
				{
					pgs_bind_ctx bc;
					bc.dispatch = &ctx;
					bc.triangle_setup = &cbs[1];
					bc.heuristic = heuristic_cb;
					bc.binning = &cbs[3];
					bc.has_16bit = o.has_16bit;
					bc.has_indexing = o.has_indexing;
					bc.scratch_alloc = ctx_scratch;
					bc.indirect_alloc = ctx_scratch;
					bc.qword_clear = ctx_clear;
					bc.bindless_pool = ctx_pool;
					bc.user = nullptr;
					bc.fixed_rcp_lut = &o.fixed_rcp_lut_view;
					bc.float_rcp_lut = &o.float_rcp_lut_view;
					bc.phase_lut = o.phase_lut;
					bc.blank_texture = o.blank_texture;
					bc.pos = { o.pos_scratch.gpu_buffer, o.pos_scratch.offset, 0 };
					bc.attr = { o.attr_scratch.gpu_buffer, o.attr_scratch.offset, 0 };
					bc.prim = { o.prim_scratch.gpu_buffer, o.prim_scratch.offset, 0 };
					granite_constant_range r = {};
					switch (which)
					{
					case 11:
					{
						uint8_t has_array = 0;
						uint32_t base = bindless_base_in;
						pgs_bind_textures(&bc, &rp, &r, &has_array, &base);
						put(has_array); put(base);
						break;
					}
					case 12:
						pgs_bind_frame_resources(&bc, &rp, &r);
						break;
					case 13:
					{
						pgs_buffer_range h = {};
						pgs_bind_scratch(&bc, &rp, &h);
						put(uint64_t(uintptr_t(h.buffer))); put(h.offset); put(h.size);
						break;
					}
					case 14:
						pgs_bind_frame_resources_instanced(&bc, &rp, instance, num_primitives, bindless_base_in);
						break;
					case 15:
					{
						pgs_buffer_range a = {}, b = {};
						pgs_bind_scratch_instanced(&bc, &rp, instance, num_primitives, &a, &b);
						put(uint64_t(uintptr_t(a.buffer))); put(a.offset); put(a.size);
						put(uint64_t(uintptr_t(b.buffer))); put(b.offset); put(b.size);
						if (side == 1)
						{
							/* the renderer holds each work list with its own
							 * buffer: where the super-sampled one moved the
							 * scratch to another arena, the single-sampled
							 * offset is still the first arena's */
							granite_buffer_handle *held = nullptr;
							const pgs_buffer_range *both_ranges[2] = { &a, &b };
							for (unsigned k = 0; k < 2; k++)
								if (both_ranges[k]->buffer)
									const_cast<granite_buffer_handle *>(both_ranges[k]->buffer)->refs = 1;
							for (unsigned k = 0; k < 2; k++)
							{
								granite_buffer_handle *h = const_cast<granite_buffer_handle *>(both_ranges[k]->buffer);
								if (!h)
									continue;
								pgs_buffer_range_hold(&held, both_ranges[k]);
								HOLD_CHECK(held == h && h->refs == 2, "work list %u not held with its own buffer", k);
								pgs_buffer_range_hold(&held, both_ranges[k]);
								HOLD_CHECK(held == h && h->refs == 2, "work list %u held twice", k);
							}
							if (held)
							{
								granite_buffer_handle *h = held;
								const pgs_buffer_range none = {};
								pgs_buffer_range_hold(&held, &none);
								HOLD_CHECK(!held && h->refs == 1, "a work list's buffer not let go");
							}
							if (b.buffer && a.buffer != b.buffer)
								hold_split++;
							for (unsigned k = 0; k < 2; k++)
								if (both_ranges[k]->buffer)
									const_cast<granite_buffer_handle *>(both_ranges[k]->buffer)->refs = 0;
						}
						break;
					}
					}
					put(uint64_t(uintptr_t(r.buffer))); put(r.offset); put(r.padded_size);
					break;
				}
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
		CHECK(!memcmp(masks_old, masks_new, sizeof(masks_old)), "run %u: block masks left differ", run);
		cases++;
		per_pass[which]++;
	}
	CHECK(!s_left_behind, "%u gathered copies not recorded before what waits for them", s_left_behind);
	CHECK(dynamic_seen != 0, "no dynamic shading or copy taken");
	CHECK(!hold_fails, "%u work list holds wrong", hold_fails);
	CHECK(hold_split != 0, "no work lists split across two arenas");
	printf("pgsdispatch: %u passes recorded as before (%u triangle setup, %u single-sample heuristic, %u binning, "
	       "%u read-only depth, %u shading, %u VRAM transfers, %u block copies, %u texture analyses, %u uploads, "
	       "%u CRTC circuits, %u weaves; bound: %u textures, %u frame resources, %u scratch, %u instance constants, "
	       "%u instance scratch; %u palette flushes, %u qword fills, %u qword clears)\n", cases, per_pass[0], per_pass[1], per_pass[2], per_pass[3], per_pass[4],
	       per_pass[5], per_pass[6], per_pass[7], per_pass[8], per_pass[9], per_pass[10], per_pass[11], per_pass[12],
	       per_pass[13], per_pass[14], per_pass[15], per_pass[16], per_pass[17], per_pass[18]);
	return 0;
}
