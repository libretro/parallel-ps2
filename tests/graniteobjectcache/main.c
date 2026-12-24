/* Granite's device caches in C (Granite/vulkan/object_cache.c): shaders,
 * programs, pipeline layouts, descriptor set allocators and render passes
 * over a fake driver that counts what it makes and destroys.
 *
 * - The same request gives the same object, a different one another; the
 *   keys are the ones the pipeline list on disk records (a shader's hash
 *   of its words, granite_program_hash, the render pass's hash of its
 *   formats, count and, unless compatible, its clear/load/store masks, as
 *   Device::request_render_pass hashed them).
 * - A program's layout is the one its shaders' combined layout gives, and
 *   shared by programs whose shaders bind the same.
 * - Threads racing for the same objects get one each; what the losers
 *   made is destroyed.
 * - Every set allocator gets the new frame; deinit destroys all.
 * - Driver objects made equal those destroyed at the end. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "object_cache.h"
#include "VKLoader.h"
#include "hash.h"

static int s_failed;
#define CHECK(c, ...) do { if (!(c)) { printf("graniteobjectcache: " __VA_ARGS__); printf("\n"); s_failed = 1; return 1; } } while (0)

/* --- the fake driver: unique handles, counts of what lives --------------- */

enum { K_SHADER, K_PASS, K_SET_LAYOUT, K_POOL, K_PIPE_LAYOUT, K_TEMPLATE, K_PIPELINE, K_COUNT };
/* (0 until counted; a handle is one past what the add found) */
static retro_atomic_int_t s_handles;
static retro_atomic_int_t s_live[8];
static retro_atomic_int_t s_made[8];

static long live(unsigned kind)
{
	return retro_atomic_load_acquire_int(&s_live[kind]);
}
static long made(unsigned kind)
{
	return retro_atomic_load_acquire_int(&s_made[kind]);
}
static uint64_t handle(int kind)
{
	const int n = retro_atomic_fetch_add_int(&s_handles, 1);
	retro_atomic_inc_int(&s_live[kind]);
	retro_atomic_inc_int(&s_made[kind]);
	return (uint64_t)0x1001 + (uint64_t)n;
}
static void gone(int kind)
{
	retro_atomic_dec_int(&s_live[kind]);
}

static VkResult VKAPI_CALL f_create_shader(VkDevice d, const VkShaderModuleCreateInfo *i, const VkAllocationCallbacks *a,
	VkShaderModule *m) { (void)d; (void)i; (void)a; *m = (VkShaderModule)(uintptr_t)handle(K_SHADER); return VK_SUCCESS; }
static void VKAPI_CALL f_destroy_shader(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (m) gone(K_SHADER); }
static VkResult VKAPI_CALL f_create_pass(VkDevice d, const VkRenderPassCreateInfo2 *i, const VkAllocationCallbacks *a,
	VkRenderPass *p) { (void)d; (void)i; (void)a; *p = (VkRenderPass)(uintptr_t)handle(K_PASS); return VK_SUCCESS; }
static void VKAPI_CALL f_destroy_pass(VkDevice d, VkRenderPass p, const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (p) gone(K_PASS); }
static VkResult VKAPI_CALL f_create_set_layout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *i,
	const VkAllocationCallbacks *a, VkDescriptorSetLayout *l)
{ (void)d; (void)i; (void)a; *l = (VkDescriptorSetLayout)(uintptr_t)handle(K_SET_LAYOUT); return VK_SUCCESS; }
static void VKAPI_CALL f_destroy_set_layout(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (l) gone(K_SET_LAYOUT); }
static VkResult VKAPI_CALL f_create_pool(VkDevice d, const VkDescriptorPoolCreateInfo *i, const VkAllocationCallbacks *a,
	VkDescriptorPool *p) { (void)d; (void)i; (void)a; *p = (VkDescriptorPool)(uintptr_t)handle(K_POOL); return VK_SUCCESS; }
static void VKAPI_CALL f_destroy_pool(VkDevice d, VkDescriptorPool p, const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (p) gone(K_POOL); }
static VkResult VKAPI_CALL f_reset_pool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f)
{ (void)d; (void)p; (void)f; return VK_SUCCESS; }
static VkResult VKAPI_CALL f_allocate_sets(VkDevice d, const VkDescriptorSetAllocateInfo *i, VkDescriptorSet *sets)
{
	uint32_t k;
	(void)d;
	for (k = 0; k < i->descriptorSetCount; k++)
		sets[k] = (VkDescriptorSet)(uintptr_t)(0x70000000u + k); /* (freed with their pool) */
	return VK_SUCCESS;
}
static VkResult VKAPI_CALL f_create_pipe_layout(VkDevice d, const VkPipelineLayoutCreateInfo *i,
	const VkAllocationCallbacks *a, VkPipelineLayout *l)
{ (void)d; (void)i; (void)a; *l = (VkPipelineLayout)(uintptr_t)handle(K_PIPE_LAYOUT); return VK_SUCCESS; }
static void VKAPI_CALL f_destroy_pipe_layout(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (l) gone(K_PIPE_LAYOUT); }
static VkResult VKAPI_CALL f_create_template(VkDevice d, const VkDescriptorUpdateTemplateCreateInfo *i,
	const VkAllocationCallbacks *a, VkDescriptorUpdateTemplate *t)
{ (void)d; (void)i; (void)a; *t = (VkDescriptorUpdateTemplate)(uintptr_t)handle(K_TEMPLATE); return VK_SUCCESS; }
static void VKAPI_CALL f_destroy_template(VkDevice d, VkDescriptorUpdateTemplate t, const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (t) gone(K_TEMPLATE); }
static void VKAPI_CALL f_destroy_pipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (p) gone(K_PIPELINE); }

/* the other side's logging (logging.h) */
void pgs_log(int level, const char *fmt, ...) { (void)level; (void)fmt; }

static uint64_t s_rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 11); }
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* Device::request_render_pass's key, from git */
static uint64_t old_pass_hash(uint32_t num, const uint32_t *formats, uint32_t c, uint32_t l, uint32_t s, int compatible)
{
	uint64_t h = GRANITE_HASH_INIT;
	uint32_t i;
	for (i = 0; i < num; i++)
		h = granite_hash_u32(h, formats[i]);
	h = granite_hash_u32(h, num);
	if (!compatible)
	{
		h = granite_hash_u32(h, c);
		h = granite_hash_u32(h, l);
		h = granite_hash_u32(h, s);
	}
	return h;
}

#define NUM_CODES 24
static uint32_t s_code[NUM_CODES][16];
static granite_resource_layout s_layout[NUM_CODES];

static void make_layout(granite_resource_layout *l, unsigned i)
{
	memset(l, 0, sizeof(*l));
	/* a few kinds, so programs share layouts */
	l->sets[0].storage_buffer_mask = 1u + (i % 3);
	l->sets[1].sampled_image_mask = (i % 4) ? 1u : 0;
	l->push_constant_size = (i % 2) ? 16 : 0;
}

static granite_object_caches s_caches;

struct racer { granite_shader *shaders[NUM_CODES]; const granite_cached_render_pass *passes[8]; granite_program *programs[NUM_CODES]; };

static void race(void *user)
{
	struct racer *r = (struct racer *)user;
	static const uint32_t formats[8] = { 37, 44, 97, 109, 37, 44, 97, 109 };
	static const uint32_t samples[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
	unsigned i;
	for (i = 0; i < NUM_CODES; i++)
		r->shaders[i] = granite_caches_request_shader(&s_caches, s_code[i], sizeof(s_code[i]), &s_layout[i]);
	for (i = 0; i < 8; i++)
		r->passes[i] = granite_caches_request_render_pass(&s_caches, 1 + (i % 4), formats + (i / 4), samples, 0, 0, 1,
		                                                   1);
	for (i = 0; i < NUM_CODES; i++)
		r->programs[i] = granite_caches_request_program(&s_caches, r->shaders[i], NULL, NULL);
}

static struct VulkanDeviceTable s_table;

static int run(void)
{
	const VkDevice device = (VkDevice)(uintptr_t)0x42;
	unsigned i, j, round;
	unsigned shaders = 0, passes = 0, programs = 0;
	long lost = 0;

	s_table.vkCreateShaderModule = f_create_shader;
	s_table.vkDestroyShaderModule = f_destroy_shader;
	s_table.vkCreateRenderPass2 = f_create_pass;
	s_table.vkDestroyRenderPass = f_destroy_pass;
	s_table.vkCreateDescriptorSetLayout = f_create_set_layout;
	s_table.vkDestroyDescriptorSetLayout = f_destroy_set_layout;
	s_table.vkCreateDescriptorPool = f_create_pool;
	s_table.vkDestroyDescriptorPool = f_destroy_pool;
	s_table.vkResetDescriptorPool = f_reset_pool;
	s_table.vkAllocateDescriptorSets = f_allocate_sets;
	s_table.vkCreatePipelineLayout = f_create_pipe_layout;
	s_table.vkDestroyPipelineLayout = f_destroy_pipe_layout;
	s_table.vkCreateDescriptorUpdateTemplate = f_create_template;
	s_table.vkDestroyDescriptorUpdateTemplate = f_destroy_template;
	s_table.vkDestroyPipeline = f_destroy_pipeline;

	for (i = 0; i < NUM_CODES; i++)
	{
		for (j = 0; j < 16; j++)
			s_code[i][j] = rnd();
		make_layout(&s_layout[i], i);
	}

	for (round = 0; round < 50; round++)
	{
		granite_shader *made[NUM_CODES];
		granite_program *prog[NUM_CODES];
		granite_object_caches_init(&s_caches);
		granite_object_caches_set_device(&s_caches, device, &s_table, 1 + rnd_n(4), 1, (int)rnd_n(2), (int)rnd_n(2));
		s_caches.num_frames = 1 + rnd_n(3);

		/* shaders: one per code, found again */
		for (i = 0; i < NUM_CODES; i++, shaders++)
		{
			made[i] = granite_caches_request_shader(&s_caches, s_code[i], sizeof(s_code[i]), &s_layout[i]);
			CHECK(made[i] && made[i]->hash == granite_hash_words(GRANITE_HASH_INIT, s_code[i], sizeof(s_code[i])),
			      "shader %u: its key", i);
			CHECK(!memcmp(&made[i]->layout, &s_layout[i], sizeof(s_layout[i])), "shader %u: its layout", i);
		}
		for (i = 0; i < NUM_CODES; i++)
			CHECK(granite_caches_request_shader(&s_caches, s_code[i], sizeof(s_code[i]), NULL) == made[i],
			      "shader %u: not found again", i);
		CHECK(live(K_SHADER) == NUM_CODES, "%ld modules for %u shaders", live(K_SHADER), NUM_CODES);

		/* programs: compute and graphics, keyed as before, layouts shared */
		for (i = 0; i < NUM_CODES; i++, programs++)
		{
			prog[i] = granite_caches_request_program(&s_caches, made[i], NULL, NULL);
			CHECK(prog[i] && prog[i]->hash == granite_program_hash(made[i]->hash, 0, 0) &&
			      prog[i]->shaders[GRANITE_SHADER_STAGE_COMPUTE] == made[i] && prog[i]->layout,
			      "program %u", i);
			CHECK(granite_caches_request_program(&s_caches, made[i], NULL, NULL) == prog[i], "program %u: again", i);
			for (j = 0; j < GRANITE_NUM_DESCRIPTOR_SETS; j++)
				CHECK(prog[i]->layout->set_allocators[j], "program %u: set %u's allocator", i, j);
			{
				const granite_resource_layout *stages[GRANITE_NUM_SHADER_STAGES_ALL] = { 0 };
				granite_combined_layout combined;
				stages[GRANITE_SHADER_STAGE_COMPUTE] = &made[i]->layout;
				granite_combined_layout_merge(&combined, stages);
				CHECK(!memcmp(&prog[i]->layout->layout, &combined, sizeof(combined)) &&
				      prog[i]->layout->hash == granite_combined_layout_hash(&combined),
				      "program %u: its layout is not its shader's", i);
			}
		}
		for (i = 0; i < NUM_CODES; i++)
			for (j = 0; j < NUM_CODES; j++)
			{
				const int same = !memcmp(&s_layout[i], &s_layout[j], sizeof(s_layout[i]));
				CHECK(same == (prog[i]->layout == prog[j]->layout), "programs %u, %u: layouts shared %d", i, j, same);
			}
		{
			granite_program *g = granite_caches_request_program(&s_caches, NULL, made[0], made[1]);
			CHECK(g && g->hash == granite_program_hash(made[0]->hash, made[1]->hash, 1) &&
			      g->shaders[GRANITE_SHADER_STAGE_VERTEX] == made[0] &&
			      g->shaders[GRANITE_SHADER_STAGE_FRAGMENT] == made[1] && g->layout, "graphics program");
			CHECK(!granite_caches_request_program(&s_caches, NULL, made[0], NULL), "half a graphics program");
		}

		/* render passes: keyed as Device::request_render_pass keyed them */
		for (i = 0; i < 40; i++, passes++)
		{
			uint32_t formats[GRANITE_RECORD_ATTACHMENTS], samples[GRANITE_RECORD_ATTACHMENTS];
			const uint32_t num = 1 + rnd_n(4);
			const uint32_t c = rnd_n(4), l = rnd_n(4) & ~c, s = rnd_n(16);
			const int compatible = (int)rnd_n(2);
			const granite_cached_render_pass *p, *q;
			for (j = 0; j < num; j++)
			{
				formats[j] = 37 + rnd_n(3);
				samples[j] = 1u << rnd_n(3);
			}
			p = granite_caches_request_render_pass(&s_caches, num, formats, samples, c, l, s, compatible);
			CHECK(p && p->hash == old_pass_hash(num, formats, c, l, s, compatible), "pass %u: its key", i);
			q = granite_caches_request_render_pass(&s_caches, num, formats, samples, c, l, s, compatible);
			CHECK(p == q, "pass %u: not found again", i);
			CHECK(p->signature.num_color == num && (!compatible || p->hash == old_pass_hash(num, formats, 0, 0, 0, 1)),
			      "pass %u: its signature", i);
		}

		/* a new frame for every allocator */
		CHECK(granite_caches_begin_frame(&s_caches, rnd_n(s_caches.num_frames)), "begin frame");

		granite_object_caches_deinit(&s_caches);
		for (j = 0; j < K_COUNT; j++)
			CHECK(live(j) == 0, "round %u: %ld of kind %u left", round, live(j), j);
	}

	/* threads racing for the same objects */
	for (round = 0; round < 20; round++)
	{
		struct racer racers[4];
		sthread_t *threads[4];
		long made_shaders;
		granite_object_caches_init(&s_caches);
		granite_object_caches_set_device(&s_caches, device, &s_table, 4, 1, 0, 0);
		made_shaders = made(K_SHADER);
		for (i = 0; i < 4; i++)
			threads[i] = sthread_create(race, &racers[i]);
		for (i = 0; i < 4; i++)
			sthread_join(threads[i]);
		for (i = 1; i < 4; i++)
		{
			CHECK(!memcmp(racers[i].shaders, racers[0].shaders, sizeof(racers[0].shaders)), "race %u: shaders differ", round);
			CHECK(!memcmp(racers[i].passes, racers[0].passes, sizeof(racers[0].passes)), "race %u: passes differ", round);
			CHECK(!memcmp(racers[i].programs, racers[0].programs, sizeof(racers[0].programs)), "race %u: programs differ",
			      round);
		}
		CHECK(live(K_SHADER) == NUM_CODES, "race %u: %ld modules kept for %u shaders (%ld made)", round,
		      live(K_SHADER), NUM_CODES, made(K_SHADER) - made_shaders);
		CHECK(live(K_PASS) == 8, "race %u: %ld passes kept for 8 keys", round, live(K_PASS));
		lost += made(K_SHADER) - made_shaders - NUM_CODES;
		granite_object_caches_deinit(&s_caches);
		for (j = 0; j < K_COUNT; j++)
			CHECK(live(j) == 0, "race %u: %ld of kind %u left", round, live(j), j);
	}

	printf("graniteobjectcache: %u shaders, %u programs, %u render passes as keyed before; 20 races (%ld shaders made "
	       "twice and destroyed), nothing left\n", shaders, programs, passes, lost);
	return 0;
}

int main(void)
{
	run();
	return s_failed;
}
