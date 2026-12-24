/* paraLLEl-GS's DXIL bank run on Vulkan: the shaders the D3D12 renderer
 * will run, checked against the pictures with no D3D12 device.
 *
 *   SPIR-V --Mesa spirv_to_dxil, offline--> DXIL bank --dxil-spirv--> SPIR-V
 *
 * Loaded into tests/vknegotiate (VN_GIPA_HOOK), this stands between the
 * core and the driver: every pipeline the core makes whose module and
 * specialization the bank has is made instead from the bank's DXIL,
 * turned back into SPIR-V by dxil-spirv (what vkd3d-proton reads D3D12
 * shaders with), its specialization constants already folded in. A
 * picture that differs from the one drawn without this is the bank's
 * fault (tests/pgsdxilrt/build.sh compares them). A pipeline the bank
 * has not got (an ubershader variant the D3D12 renderer draws with the
 * dynamic one) is made as it was, and counted.
 *
 * The bank's registers back to the Vulkan layout's bindings: space S
 * register B is set S binding B, raw buffers storage buffers, the
 * texture array alias of space 8 set 1 (DESCRIPTOR_SET_IMAGES) again,
 * cb0 of space 30 the push constants.
 *
 * The bank's vertex shader has D3D12's y, up: every viewport is set upside
 * down (a negative height), and a graphics pipeline the bank has not got
 * is a failure.
 *
 * VN_DXIL_SPIRV_LIB: dxil-spirv's C library (libdxil-spirv-c-shared.so).
 * A conversion dxil-spirv fails aborts: the test must not go on with the
 * original. Pipelines are made from several threads; a test tool, this
 * keeps its tables behind one mutex (POSIX). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#include <vulkan/vulkan.h>
#include <encodings/rzstd.h>
#include <retro_atomic.h>
#include "pgs_dxil_bank.h"
#include "dxil_spirv_c.h"

#define RT_MAX_MODULES 4096
#define RT_PUSH_SPACE 30u
#define RT_ARRAY_ALIAS_SPACE 8u
#define RT_IMAGES_SET 1u

static PFN_vkGetInstanceProcAddr rt_real_gipa;
static PFN_vkGetDeviceProcAddr rt_real_gdpa;
static PFN_vkCreateShaderModule rt_real_create_module;
static PFN_vkDestroyShaderModule rt_real_destroy_module;
static PFN_vkCreateComputePipelines rt_real_create_compute;
static PFN_vkCreateGraphicsPipelines rt_real_create_graphics;
static PFN_vkCmdSetViewport rt_real_set_viewport;

/* A place a module made, never taken twice: its handle, published after
 * the bank module it is, and cleared when it goes */
static retro_atomic_ptr_t rt_handles[RT_MAX_MODULES];
static unsigned rt_bank_module[RT_MAX_MODULES];
static retro_atomic_int_t rt_num_handles;
static uint8_t *rt_bank;
static retro_atomic_int_t rt_converted, rt_missed, rt_pipelines;

/* dxil-spirv, from its C library */
static struct
{
	dxil_spv_result (*parse)(const void *, size_t, dxil_spv_parsed_blob *);
	void (*free_blob)(dxil_spv_parsed_blob);
	dxil_spv_result (*create)(dxil_spv_parsed_blob, dxil_spv_converter *);
	void (*free_converter)(dxil_spv_converter);
	void (*srv)(dxil_spv_converter, dxil_spv_srv_remapper_cb, void *);
	void (*sampler)(dxil_spv_converter, dxil_spv_sampler_remapper_cb, void *);
	void (*uav)(dxil_spv_converter, dxil_spv_uav_remapper_cb, void *);
	void (*cbv)(dxil_spv_converter, dxil_spv_cbv_remapper_cb, void *);
	void (*root_words)(dxil_spv_converter, unsigned);
	dxil_spv_result (*run)(dxil_spv_converter);
	dxil_spv_result (*get)(dxil_spv_converter, dxil_spv_compiled_spirv *);
	void (*begin)(void);
	void (*end)(void);
} rt_dx;

static void rt_die(const char *what)
{
	fprintf(stderr, "pgsdxilrt: FAIL: %s\n", what);
	fflush(stderr);
	abort();
}

static void rt_map(const dxil_spv_d3d_binding *d3d, dxil_spv_vulkan_binding *vk)
{
	memset(vk, 0, sizeof(*vk));
	vk->set = d3d->register_space == RT_ARRAY_ALIAS_SPACE ? RT_IMAGES_SET : d3d->register_space;
	vk->binding = d3d->register_index;
	vk->descriptor_type = (d3d->kind == DXIL_SPV_RESOURCE_KIND_RAW_BUFFER ||
	                       d3d->kind == DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER) ?
	                          DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO :
	                          DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
}

static dxil_spv_bool rt_srv(void *u, const dxil_spv_d3d_binding *d3d, dxil_spv_srv_vulkan_binding *vk)
{
	(void)u;
	memset(vk, 0, sizeof(*vk));
	rt_map(d3d, &vk->buffer_binding);
	return DXIL_SPV_TRUE;
}

static dxil_spv_bool rt_sampler(void *u, const dxil_spv_d3d_binding *d3d, dxil_spv_vulkan_binding *vk)
{
	(void)u;
	rt_map(d3d, vk);
	vk->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
	return DXIL_SPV_TRUE;
}

static dxil_spv_bool rt_uav(void *u, const dxil_spv_uav_d3d_binding *d3d, dxil_spv_uav_vulkan_binding *vk)
{
	(void)u;
	memset(vk, 0, sizeof(*vk));
	rt_map(&d3d->d3d_binding, &vk->buffer_binding);
	return DXIL_SPV_TRUE;
}

static dxil_spv_bool rt_cbv(void *u, const dxil_spv_d3d_binding *d3d, dxil_spv_cbv_vulkan_binding *vk)
{
	(void)u;
	memset(vk, 0, sizeof(*vk));
	if (d3d->register_space == RT_PUSH_SPACE)
	{
		vk->push_constant = DXIL_SPV_TRUE;
		vk->vulkan.push_constant.offset_in_words = 0;
	}
	else
	{
		rt_map(d3d, &vk->vulkan.uniform_binding);
		vk->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
	}
	return DXIL_SPV_TRUE;
}

/* The bank's DXIL back to SPIR-V, malloc'd; the caller frees it */
static uint32_t *rt_convert(const pgs_dxil_entry *e, size_t *bytes)
{
	dxil_spv_parsed_blob blob;
	dxil_spv_converter conv;
	dxil_spv_compiled_spirv out;
	uint32_t *words;
	rt_dx.begin();
	if (rt_dx.parse(rt_bank + e->offset, e->size, &blob) != DXIL_SPV_SUCCESS)
		rt_die(pgs_dxil_bank_module_name(e->module));
	if (rt_dx.create(blob, &conv) != DXIL_SPV_SUCCESS)
		rt_die("dxil-spirv: no converter");
	rt_dx.srv(conv, rt_srv, NULL);
	rt_dx.sampler(conv, rt_sampler, NULL);
	rt_dx.uav(conv, rt_uav, NULL);
	rt_dx.cbv(conv, rt_cbv, NULL);
	rt_dx.root_words(conv, 64);
	if (rt_dx.run(conv) != DXIL_SPV_SUCCESS || rt_dx.get(conv, &out) != DXIL_SPV_SUCCESS)
	{
		fprintf(stderr, "pgsdxilrt: dxil-spirv refused %s\n", pgs_dxil_bank_module_name(e->module));
		rt_die("conversion");
	}
	words = (uint32_t *)malloc(out.size);
	memcpy(words, out.data, out.size);
	*bytes = out.size;
	rt_dx.free_converter(conv);
	rt_dx.free_blob(blob);
	rt_dx.end();
	return words;
}

static int rt_compare(const void *a, const void *b)
{
	const pgs_dxil_entry *x = (const pgs_dxil_entry *)a, *y = (const pgs_dxil_entry *)b;
	unsigned c;
	if (x->module != y->module)
		return x->module < y->module ? -1 : 1;
	if (x->wave != y->wave)
		return x->wave < y->wave ? -1 : 1;
	if (x->spec_mask != y->spec_mask)
		return x->spec_mask < y->spec_mask ? -1 : 1;
	for (c = 0; c < 8; c++)
		if (x->spec[c] != y->spec[c])
			return x->spec[c] < y->spec[c] ? -1 : 1;
	return 0;
}

static int rt_handle_count(void)
{
	const int n = retro_atomic_load_acquire_int(&rt_num_handles);
	return n < RT_MAX_MODULES ? n : RT_MAX_MODULES;
}

static unsigned rt_module_of(VkShaderModule m)
{
	const int n = rt_handle_count();
	int i;
	for (i = 0; i < n; i++)
		if (retro_atomic_load_acquire_ptr(&rt_handles[i]) == (void *)m)
			return rt_bank_module[i];
	return PGS_DXIL_MODULE_COUNT;
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_create_module(VkDevice device, const VkShaderModuleCreateInfo *info,
	const VkAllocationCallbacks *alloc, VkShaderModule *out)
{
	VkResult res = rt_real_create_module(device, info, alloc, out);
	uint64_t h = 0xcbf29ce484222325ull;
	const uint8_t *p = (const uint8_t *)info->pCode;
	size_t i;
	unsigned module;
	int at;
	if (res != VK_SUCCESS)
		return res;
	for (i = 0; i < info->codeSize; i++)
		h = (h ^ p[i]) * 0x100000001b3ull;
	module = pgs_dxil_bank_module_by_hash(h);
	at = retro_atomic_fetch_add_int(&rt_num_handles, 1);
	if (at >= RT_MAX_MODULES)
		rt_die("more shader modules than RT_MAX_MODULES");
	rt_bank_module[at] = module;
	retro_atomic_store_release_ptr(&rt_handles[at], (void *)*out);
	return res;
}

static VKAPI_ATTR void VKAPI_CALL rt_destroy_module(VkDevice device, VkShaderModule m,
	const VkAllocationCallbacks *alloc)
{
	const int n = rt_handle_count();
	int i;
	for (i = 0; m && i < n; i++)
		if (retro_atomic_load_acquire_ptr(&rt_handles[i]) == (void *)m)
		{
			retro_atomic_store_release_ptr(&rt_handles[i], NULL);
			break;
		}
	rt_real_destroy_module(device, m, alloc);
}

/* The bank's stand-in for @stage, made as a module in *@made; 0 when the
 * bank has not got its module and specialization */
static int rt_replace(VkDevice device, const VkPipelineShaderStageCreateInfo *stage,
	VkPipelineShaderStageCreateInfo *out, VkShaderModule *made)
{
	pgs_dxil_entry key;
	const pgs_dxil_entry *e;
	const VkBaseInStructure *chain;
	VkShaderModuleCreateInfo mci;
	unsigned i, wave = 0;
	size_t bytes;
	uint32_t *words;

	memset(&key, 0, sizeof(key));
	key.module = (uint8_t)rt_module_of(stage->module);
	if (key.module >= PGS_DXIL_MODULE_COUNT)
		return 0;
	for (chain = (const VkBaseInStructure *)stage->pNext; chain; chain = chain->pNext)
		if (chain->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO)
			wave = ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)chain)->requiredSubgroupSize;
	/* The device's waves are always one size (VN_DXIL_RT_WAVE, lavapipe's
	 * 8 by default): its fixed-size builds, whether the pipeline asks for
	 * that size or leaves it to the driver, as the D3D12 renderer picks
	 * them by the device */
	if (!wave)
		wave = getenv("VN_DXIL_RT_WAVE") ? (unsigned)atoi(getenv("VN_DXIL_RT_WAVE")) : 8u;
	key.wave = (uint8_t)(wave == 8 ? PGS_DXIL_WAVE_FIXED_8 : wave == 16 ? PGS_DXIL_WAVE_FIXED_16 :
	                     wave == 32 ? PGS_DXIL_WAVE_FIXED_32 : wave == 64 ? PGS_DXIL_WAVE_FIXED_64 :
	                     PGS_DXIL_WAVE_ANY);
	if (stage->pSpecializationInfo)
	{
		const VkSpecializationInfo *si = stage->pSpecializationInfo;
		for (i = 0; i < si->mapEntryCount; i++)
		{
			const VkSpecializationMapEntry *me = &si->pMapEntries[i];
			uint32_t v = 0;
			if (me->constantID > 7)
				return 0;
			memcpy(&v, (const uint8_t *)si->pData + me->offset, me->size < 4 ? me->size : 4);
			key.spec_mask |= (uint8_t)(1u << me->constantID);
			key.spec[me->constantID] = v;
		}
	}
	e = (const pgs_dxil_entry *)bsearch(&key, pgs_dxil_bank_entries(), PGS_DXIL_BANK_ENTRIES, sizeof(key), rt_compare);
	/* a module that does not care for its waves is banked as such */
	if (!e && key.wave != PGS_DXIL_WAVE_ANY)
	{
		key.wave = PGS_DXIL_WAVE_ANY;
		e = (const pgs_dxil_entry *)bsearch(&key, pgs_dxil_bank_entries(), PGS_DXIL_BANK_ENTRIES, sizeof(key),
		                                    rt_compare);
	}
	if (!e)
	{
		/* VN_DXIL_RT_VERBOSE: each one the bank has not got */
		if (getenv("VN_DXIL_RT_VERBOSE"))
		{
			fprintf(stderr, "pgsdxilrt: not in the bank: %s wave %u mask %02x", pgs_dxil_bank_module_name(key.module),
			        wave, key.spec_mask);
			for (i = 0; i < 8; i++)
				fprintf(stderr, " %u", (unsigned)key.spec[i]);
			fputc('\n', stderr);
		}
		return 0;
	}
	words = rt_convert(e, &bytes);
	memset(&mci, 0, sizeof(mci));
	mci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	mci.codeSize = bytes;
	mci.pCode = words;
	if (rt_real_create_module(device, &mci, NULL, made) != VK_SUCCESS)
		rt_die("module from the DXIL");
	free(words);
	*out = *stage;
	out->module = *made;
	out->pName = "main";
	out->pSpecializationInfo = NULL;
	return 1;
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_create_compute(VkDevice device, VkPipelineCache cache, uint32_t count,
	const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *out)
{
	uint32_t i;
	VkResult res = VK_SUCCESS;
	for (i = 0; i < count && res == VK_SUCCESS; i++)
	{
		VkComputePipelineCreateInfo info = infos[i];
		VkShaderModule made = VK_NULL_HANDLE;
		int banked = rt_replace(device, &infos[i].stage, &info.stage, &made);
		res = rt_real_create_compute(device, cache, 1, &info, alloc, &out[i]);
		if (made)
			rt_real_destroy_module(device, made, NULL);
		retro_atomic_inc_int(&rt_pipelines);
		retro_atomic_inc_int(banked ? &rt_converted : &rt_missed);
	}
	return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL rt_create_graphics(VkDevice device, VkPipelineCache cache, uint32_t count,
	const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *out)
{
	uint32_t i, s;
	VkResult res = VK_SUCCESS;
	for (i = 0; i < count && res == VK_SUCCESS; i++)
	{
		VkGraphicsPipelineCreateInfo info = infos[i];
		VkPipelineShaderStageCreateInfo stages[4];
		VkShaderModule made[4];
		int banked = 1;
		memset(made, 0, sizeof(made));
		for (s = 0; s < info.stageCount && s < 4; s++)
			if (!rt_replace(device, &infos[i].pStages[s], &stages[s], &made[s]))
				banked = 0;
		/* both stages from the bank, or neither: their interfaces are the
		 * DXIL's or the SPIR-V's */
		if (!banked)
			rt_die("a graphics pipeline that is not in the bank");
		info.pStages = stages;
		res = rt_real_create_graphics(device, cache, 1, &info, alloc, &out[i]);
		for (s = 0; s < 4; s++)
			if (made[s])
				rt_real_destroy_module(device, made[s], NULL);
		retro_atomic_inc_int(&rt_pipelines);
		retro_atomic_inc_int(banked ? &rt_converted : &rt_missed);
	}
	return res;
}

static VKAPI_ATTR void VKAPI_CALL rt_set_viewport(VkCommandBuffer cmd, uint32_t first, uint32_t count,
	const VkViewport *viewports)
{
	uint32_t i;
	for (i = 0; i < count; i++)
	{
		VkViewport v = viewports[i];
		v.y += v.height;
		v.height = -v.height;
		rt_real_set_viewport(cmd, first + i, 1, &v);
	}
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rt_gdpa(VkDevice device, const char *name)
{
	PFN_vkVoidFunction real = rt_real_gdpa(device, name);
	if (!real)
		return NULL;
	if (!strcmp(name, "vkCreateShaderModule"))
	{
		rt_real_create_module = (PFN_vkCreateShaderModule)real;
		return (PFN_vkVoidFunction)rt_create_module;
	}
	if (!strcmp(name, "vkDestroyShaderModule"))
	{
		rt_real_destroy_module = (PFN_vkDestroyShaderModule)real;
		return (PFN_vkVoidFunction)rt_destroy_module;
	}
	if (!strcmp(name, "vkCreateComputePipelines"))
	{
		rt_real_create_compute = (PFN_vkCreateComputePipelines)real;
		return (PFN_vkVoidFunction)rt_create_compute;
	}
	if (!strcmp(name, "vkCmdSetViewport"))
	{
		rt_real_set_viewport = (PFN_vkCmdSetViewport)real;
		return (PFN_vkVoidFunction)rt_set_viewport;
	}
	if (!strcmp(name, "vkCreateGraphicsPipelines"))
	{
		rt_real_create_graphics = (PFN_vkCreateGraphicsPipelines)real;
		return (PFN_vkVoidFunction)rt_create_graphics;
	}
	return real;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rt_gipa(VkInstance instance, const char *name)
{
	PFN_vkVoidFunction real = rt_real_gipa(instance, name);
	if (real && !strcmp(name, "vkGetDeviceProcAddr"))
	{
		rt_real_gdpa = (PFN_vkGetDeviceProcAddr)real;
		return (PFN_vkVoidFunction)rt_gdpa;
	}
	/* device functions asked of the instance: the loader's trampolines,
	 * stood between the same way */
	if (real && !strcmp(name, "vkCreateShaderModule"))
	{
		rt_real_create_module = (PFN_vkCreateShaderModule)real;
		return (PFN_vkVoidFunction)rt_create_module;
	}
	if (real && !strcmp(name, "vkDestroyShaderModule"))
	{
		rt_real_destroy_module = (PFN_vkDestroyShaderModule)real;
		return (PFN_vkVoidFunction)rt_destroy_module;
	}
	if (real && !strcmp(name, "vkCreateComputePipelines"))
	{
		rt_real_create_compute = (PFN_vkCreateComputePipelines)real;
		return (PFN_vkVoidFunction)rt_create_compute;
	}
	if (real && !strcmp(name, "vkCmdSetViewport"))
	{
		rt_real_set_viewport = (PFN_vkCmdSetViewport)real;
		return (PFN_vkVoidFunction)rt_set_viewport;
	}
	if (real && !strcmp(name, "vkCreateGraphicsPipelines"))
	{
		rt_real_create_graphics = (PFN_vkCreateGraphicsPipelines)real;
		return (PFN_vkVoidFunction)rt_create_graphics;
	}
	return real;
}

static void rt_report(void)
{
	fprintf(stderr, "pgsdxilrt: %u pipelines, %u made from the DXIL bank, %u not in it\n",
	        (unsigned)retro_atomic_load_acquire_int(&rt_pipelines), (unsigned)retro_atomic_load_acquire_int(&rt_converted),
	        (unsigned)retro_atomic_load_acquire_int(&rt_missed));
}

#define RT_SYM(field, name) \
	if (!(*(void **)&rt_dx.field = dlsym(lib, name))) \
		rt_die("dxil-spirv lacks " name)

PFN_vkGetInstanceProcAddr vn_hook_wrap(PFN_vkGetInstanceProcAddr real)
{
	size_t frame_size, wrote = 0;
	const uint8_t *frame = pgs_dxil_bank_frame(&frame_size);
	void *lib = dlopen(getenv("VN_DXIL_SPIRV_LIB") ? getenv("VN_DXIL_SPIRV_LIB") : "libdxil-spirv-c-shared.so",
	                   RTLD_NOW);
	if (!lib)
		rt_die("no dxil-spirv library (VN_DXIL_SPIRV_LIB)");
	RT_SYM(parse, "dxil_spv_parse_dxil_blob");
	RT_SYM(free_blob, "dxil_spv_parsed_blob_free");
	RT_SYM(create, "dxil_spv_create_converter");
	RT_SYM(free_converter, "dxil_spv_converter_free");
	RT_SYM(srv, "dxil_spv_converter_set_srv_remapper");
	RT_SYM(sampler, "dxil_spv_converter_set_sampler_remapper");
	RT_SYM(uav, "dxil_spv_converter_set_uav_remapper");
	RT_SYM(cbv, "dxil_spv_converter_set_cbv_remapper");
	RT_SYM(root_words, "dxil_spv_converter_set_root_constant_word_count");
	RT_SYM(run, "dxil_spv_converter_run");
	RT_SYM(get, "dxil_spv_converter_get_compiled_spirv");
	RT_SYM(begin, "dxil_spv_begin_thread_allocator_context");
	RT_SYM(end, "dxil_spv_end_thread_allocator_context");
	rt_bank = (uint8_t *)malloc(PGS_DXIL_BANK_RAW_SIZE);
	if (!rt_bank || rzstd_decode(rt_bank, PGS_DXIL_BANK_RAW_SIZE, frame, frame_size, &wrote) != RZSTD_PROCESS_END)
		rt_die("the bank does not decode");
	rt_real_gipa = real;
	atexit(rt_report);
	return rt_gipa;
}
