/* paraLLEl-GS: one SPIR-V module of the shader bank to DXIL, offline.
 *
 * The D3D12 renderer runs DXIL made from the same SPIR-V the Vulkan one
 * runs: no HLSL anywhere. This converts one module, with a set of its
 * specialization constants, through Mesa's SPIR-V to DXIL compiler (the
 * one Mesa's Vulkan-on-D3D12 driver uses); dxilbank.sh then has the DXIL
 * checked and signed by Microsoft's validator and packs the bank.
 *
 * Two things are done to the module first or along the way:
 *
 *  - Unsized arrays of images (the bindless textures, declared once as
 *    texture2D[] and again as texture2DArray[] on the same binding) are
 *    given the size of the bindless pool, and the arrayed one moves to
 *    descriptor set PGS_DXIL_ARRAY_ALIAS_SET: DXIL takes no two resources
 *    on one register, and the root signature points both ranges at the
 *    same descriptors.
 *
 *  - No buffer is declared read only: a storage buffer is then a UAV
 *    (register u) in every shader, whether it writes it or not, so a
 *    binding is one kind of descriptor and a buffer one resource state
 *    from dispatch to dispatch, as it is in Vulkan. Those of
 *    pgs_dxil_read_only.h are SRVs (t): they are indirect arguments too.
 *
 *  - The constant buffers of PGS_DXIL_CONSTANT_SRVS, which the shading
 *    reads at an index of each pixel's own, are read as raw buffer SRVs.
 *
 *  - A vertex shader's y is negated: D3D12's clip space has y up,
 *    Vulkan's down.
 *
 *  - quad_position is the scanout's quad with its position its only
 *    output, for the pixel shaders that read nothing else: D3D12 wants
 *    what a pixel shader reads in the registers the vertex shader has it
 *    in, where Vulkan goes by location.
 *
 *  - With -w N the shader is compiled for waves of N lanes, as the Vulkan
 *    renderer asks for with subgroup size control: the DXIL carries
 *    WaveSize(N) (Shader Model 6.6) unless -W, where it carries nothing
 *    and is only run on hardware whose waves are always N lanes.
 *
 *   pgs_dxil_conv [-w N] [-W] [-p byte] [-m 6.x] in.spv c|v|f out.dxil [id=value...]
 *
 * Registers: descriptor set N is space N, binding B register B, push
 * constants cb0 space 30, the compiler's runtime data (dispatch group
 * counts) cb0 space 31. The exit status is 3 when the shader reads the
 * runtime data, so the packer can note it.
 *
 * Built by dxilbank.sh against a Mesa build tree (C11, like Mesa's own
 * headers): an offline tool, never part of the core. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nir.h"
#include "spirv/nir_spirv.h"
#include "spirv_to_dxil.h"
#include "dxil_spirv_nir.h"
#include "nir_to_dxil.h"
#include "glsl_types.h"
#include "util/blob.h"
#include "pgs_dxil_read_only.h"

#define PGS_DXIL_BINDLESS_SIZE 16384u
#define PGS_DXIL_ARRAY_ALIAS_SET 8u

/* pgs_dxil_patchable.patch's, in Mesa's nir_to_dxil.c */
extern unsigned pgs_patch_set, pgs_patch_first, pgs_patch_words;

static void pgs_dxil_log(void *priv, const char *msg)
{
	(void)priv;
	fputs(msg, stderr);
}

/* SPIR-V opcodes used below */
enum
{
	OP_TYPE_INT = 21,
	OP_TYPE_IMAGE = 25,
	OP_TYPE_ARRAY = 28,
	OP_TYPE_RUNTIME_ARRAY = 29,
	OP_TYPE_POINTER = 32,
	OP_CONSTANT = 43,
	OP_ACCESS_CHAIN = 65,
	OP_IN_BOUNDS_ACCESS_CHAIN = 66,
	STORAGE_UNIFORM = 2,
	STORAGE_STORAGE_BUFFER = 12,
	OP_VARIABLE = 59,
	OP_DECORATE = 71,
	OP_MEMBER_DECORATE = 72,
	DECORATION_NON_WRITABLE = 24,
	DECORATION_BINDING = 33,
	DECORATION_DESCRIPTOR_SET = 34
};

/* The module with its unsized image arrays sized (see the head of the
 * file); *count words. The input when there are none. */
static uint32_t *pgs_dxil_size_arrays(uint32_t *w, size_t *count)
{
	size_t n = *count, i, o = 0;
	uint32_t bound = w[3], uint_type = 0, size_id;
	uint8_t *image = calloc(bound, 1), *arrayed = calloc(bound, 1), *rt = calloc(bound, 1);
	uint32_t *pointee = calloc(bound, sizeof(uint32_t)), *elem = calloc(bound, sizeof(uint32_t));
	uint32_t *out = NULL;
	int any = 0, placed = 0;

	for (i = 5; i < n && (w[i] >> 16); i += w[i] >> 16)
	{
		const uint32_t op = w[i] & 0xffffu;
		if (op == OP_TYPE_IMAGE)
		{
			image[w[i + 1]] = 1;
			arrayed[w[i + 1]] = (uint8_t)w[i + 5];
		}
		else if (op == OP_TYPE_INT && w[i + 2] == 32 && w[i + 3] == 0)
			uint_type = w[i + 1];
		else if (op == OP_TYPE_RUNTIME_ARRAY && image[w[i + 2]])
		{
			rt[w[i + 1]] = 1;
			elem[w[i + 1]] = w[i + 2];
			any = 1;
		}
		else if (op == OP_TYPE_POINTER)
			pointee[w[i + 1]] = w[i + 3];
	}
	if (!any || !uint_type)
	{
		free(image), free(arrayed), free(rt), free(pointee), free(elem);
		return w;
	}

	size_id = bound;
	out = malloc((n + 8) * sizeof(uint32_t));
	memcpy(out, w, 5 * sizeof(uint32_t));
	out[3] = bound + 1;
	o = 5;
	for (i = 5; i < n && (w[i] >> 16); i += w[i] >> 16)
	{
		const uint32_t op = w[i] & 0xffffu, len = w[i] >> 16;
		if (op == OP_TYPE_RUNTIME_ARRAY && rt[w[i + 1]])
		{
			if (!placed)
			{
				out[o++] = (4u << 16) | OP_CONSTANT;
				out[o++] = uint_type;
				out[o++] = size_id;
				out[o++] = PGS_DXIL_BINDLESS_SIZE;
				placed = 1;
			}
			out[o++] = (4u << 16) | OP_TYPE_ARRAY;
			out[o++] = w[i + 1];
			out[o++] = w[i + 2];
			out[o++] = size_id;
			continue;
		}
		memcpy(out + o, w + i, len * sizeof(uint32_t));
		if (op == OP_DECORATE && w[i + 2] == DECORATION_DESCRIPTOR_SET)
		{
			/* the variable's type, found again (variables come after
			 * decorations in a module, so search) */
			size_t j;
			for (j = 5; j < n && (w[j] >> 16); j += w[j] >> 16)
				if ((w[j] & 0xffffu) == OP_VARIABLE && w[j + 2] == w[i + 1])
				{
					const uint32_t t = pointee[w[j + 1]];
					if (t < bound && rt[t] && arrayed[elem[t]])
						out[o + 3] = PGS_DXIL_ARRAY_ALIAS_SET;
					break;
				}
		}
		o += len;
	}
	*count = o;
	free(image), free(arrayed), free(rt), free(pointee), free(elem);
	return out;
}

/* The module with no buffer, or member of one, declared read only, but for
 * the one at @set, @binding with @keep (see the head of the file); in
 * place. No module here has a read-only storage image, which the
 * decoration would be kept on. */
static void pgs_dxil_writable(uint32_t *w, size_t *count, int keep, unsigned set, unsigned binding)
{
	const size_t n = *count;
	const uint32_t bound = w[3];
	uint32_t *pointee = calloc(bound, sizeof(uint32_t)), *type = calloc(bound, sizeof(uint32_t));
	uint8_t *in_set = calloc(bound, 1), *at_binding = calloc(bound, 1), *kept = calloc(bound, 1);
	size_t i, len, o = 5;
	for (i = 5; i < n && (w[i] >> 16); i += w[i] >> 16)
	{
		const uint32_t op = w[i] & 0xffffu;
		if (op == OP_TYPE_POINTER)
			pointee[w[i + 1]] = w[i + 3];
		else if (op == OP_VARIABLE)
			type[w[i + 2]] = w[i + 1];
		else if (op == OP_DECORATE && w[i + 2] == DECORATION_DESCRIPTOR_SET)
			in_set[w[i + 1]] = w[i + 3] == set;
		else if (op == OP_DECORATE && w[i + 2] == DECORATION_BINDING)
			at_binding[w[i + 1]] = w[i + 3] == binding;
	}
	/* (the variable, and the block it is of) */
	for (i = 0; keep && i < bound; i++)
		if (type[i] && in_set[i] && at_binding[i])
			kept[i] = kept[pointee[type[i]]] = 1;
	for (i = 5; i < n && (w[i] >> 16); i += len)
	{
		const uint32_t op = w[i] & 0xffffu;
		len = w[i] >> 16;
		if (((op == OP_DECORATE && w[i + 2] == DECORATION_NON_WRITABLE) ||
			(op == OP_MEMBER_DECORATE && w[i + 3] == DECORATION_NON_WRITABLE)) && !kept[w[i + 1]])
			continue;
		memmove(w + o, w + i, len * sizeof(uint32_t));
		o += len;
	}
	*count = o;
	free(pointee), free(type), free(in_set), free(at_binding), free(kept);
}

/* The module with the constant buffers of @bindings in set 0 as read-only
 * storage buffers: their variables, and what is made from them by access
 * chains, get pointer types of that class, each beside the one it stands
 * for. A new module, or the one given when it has none of them. */
static uint32_t *pgs_dxil_constants_as_srvs(uint32_t *w, size_t *count, uint32_t bindings)
{
	const size_t n = *count;
	const uint32_t bound = w[3];
	uint32_t *twin = calloc(bound, sizeof(uint32_t)), *binding = calloc(bound, sizeof(uint32_t));
	uint8_t *in_set = calloc(bound, 1), *moved = calloc(bound, 1);
	uint32_t *out = malloc((n * 2 + 64) * sizeof(uint32_t));
	uint32_t next = bound;
	size_t i, len, o = 5;
	int any = 0;
	for (i = 5; i < n && (w[i] >> 16); i += w[i] >> 16)
	{
		const uint32_t op = w[i] & 0xffffu;
		if (op == OP_DECORATE && w[i + 2] == DECORATION_DESCRIPTOR_SET)
			in_set[w[i + 1]] = w[i + 3] == 0;
		else if (op == OP_DECORATE && w[i + 2] == DECORATION_BINDING)
			binding[w[i + 1]] = w[i + 3] + 1;
	}
	for (i = 5; i < n && (w[i] >> 16); i += w[i] >> 16)
	{
		const uint32_t id = w[i + 2];
		if ((w[i] & 0xffffu) == OP_VARIABLE && w[i + 3] == STORAGE_UNIFORM && in_set[id] && binding[id] &&
			binding[id] <= 32 && (bindings >> (binding[id] - 1) & 1u))
			moved[id] = 1, any = 1;
	}
	memcpy(out, w, 5 * sizeof(uint32_t));
	for (i = 5; i < n && (w[i] >> 16); i += len)
	{
		const uint32_t op = w[i] & 0xffffu;
		len = w[i] >> 16;
		memcpy(out + o, w + i, len * sizeof(uint32_t));
		if (op == OP_VARIABLE && moved[w[i + 2]])
		{
			out[o + 1] = twin[w[i + 1]];
			out[o + 3] = STORAGE_STORAGE_BUFFER;
		}
		else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && moved[w[i + 3]])
		{
			moved[w[i + 2]] = 1;
			out[o + 1] = twin[w[i + 1]];
		}
		o += len;
		if (op == OP_TYPE_POINTER && w[i + 2] == STORAGE_UNIFORM)
		{
			memcpy(out + o, w + i, len * sizeof(uint32_t));
			out[o + 1] = twin[w[i + 1]] = next++;
			out[o + 2] = STORAGE_STORAGE_BUFFER;
			o += len;
		}
		else if (op == OP_DECORATE && w[i + 2] == DECORATION_BINDING && moved[w[i + 1]])
		{
			out[o++] = (3u << 16) | OP_DECORATE;
			out[o++] = w[i + 1];
			out[o++] = DECORATION_NON_WRITABLE;
		}
	}
	out[3] = next;
	free(twin), free(binding), free(in_set), free(moved);
	if (!any)
	{
		free(out);
		return w;
	}
	*count = o;
	return out;
}

int main(int argc, char **argv)
{
	const char *in = NULL, *out_path = NULL;
	char stage_ch = 0;
	unsigned wave = 0, no_attribute = 0, sm_minor = 2, i, num_spec = 0;
	struct dxil_spirv_specialization specs[16];
	struct dxil_spirv_runtime_conf conf;
	struct dxil_spirv_metadata meta;
	struct nir_to_dxil_options opts;
	nir_shader_compiler_options nir_options;
	struct nir_spirv_specialization *spec = NULL;
	struct dxil_logger logger;
	struct blob dxil;
	const struct spirv_to_nir_options *spirv_opts;
	mesa_shader_stage stage;
	uint32_t *words;
	size_t count;
	nir_shader *nir;
	FILE *f;
	long bytes;

	for (i = 1; i < (unsigned)argc; i++)
	{
		if (!strcmp(argv[i], "-w") && i + 1 < (unsigned)argc)
			wave = (unsigned)atoi(argv[++i]);
		else if (!strcmp(argv[i], "-W"))
			no_attribute = 1;
		else if (!strcmp(argv[i], "-p") && i + 1 < (unsigned)argc)
		{
			/* the dynamic ubershader's five variant words, from this byte of
			 * the push constants, as constants to be patched */
			pgs_patch_first = (unsigned)atoi(argv[++i]);
			pgs_patch_set = 30;
			pgs_patch_words = 5;
		}
		else if (!strcmp(argv[i], "-m") && i + 1 < (unsigned)argc)
			sm_minor = (unsigned)atoi(strchr(argv[++i], '.') ? strchr(argv[i], '.') + 1 : argv[i]);
		else if (!in)
			in = argv[i];
		else if (!stage_ch)
			stage_ch = argv[i][0];
		else if (!out_path)
			out_path = argv[i];
		else if (num_spec < 16)
		{
			unsigned id, value;
			if (sscanf(argv[i], "%u=%u", &id, &value) != 2)
				return 2;
			memset(&specs[num_spec], 0, sizeof(specs[num_spec]));
			specs[num_spec].id = id;
			specs[num_spec].value.u32 = value;
			specs[num_spec].defined_on_module = true;
			num_spec++;
		}
	}
	if (!in || !out_path)
	{
		fprintf(stderr, "pgs_dxil_conv [-w N] [-W] [-p byte] [-m 6.x] in.spv c|v|f out.dxil [id=value...]\n");
		return 2;
	}
	if (!(f = fopen(in, "rb")))
		return 1;
	fseek(f, 0, SEEK_END);
	bytes = ftell(f);
	fseek(f, 0, SEEK_SET);
	words = malloc((size_t)bytes);
	if (fread(words, 1, (size_t)bytes, f) != (size_t)bytes)
		return 1;
	fclose(f);
	count = (size_t)bytes / 4;
	words = pgs_dxil_size_arrays(words, &count);
	{
		const char *name = strrchr(in, '/');
		unsigned set = 0, binding = 0;
		const int keep = pgs_dxil_read_only(name ? name + 1 : in, &set, &binding);
		pgs_dxil_writable(words, &count, keep, set, binding);
		words = pgs_dxil_constants_as_srvs(words, &count,
			strncmp(name ? name + 1 : in, "ubershader_dynamic", 18) ? 0u : PGS_DXIL_CONSTANT_SRVS);
	}

	stage = stage_ch == 'v' ? MESA_SHADER_VERTEX : stage_ch == 'f' ? MESA_SHADER_FRAGMENT : MESA_SHADER_COMPUTE;
	memset(&conf, 0, sizeof(conf));
	conf.runtime_data_cbv.register_space = 31;
	conf.push_constant_cbv.register_space = 30;
	/* the base workgroup is always 0: Granite never dispatches with one
	 * (vkCmdDispatchBase), and the shader then reads no runtime data */
	conf.workgroup_id_mode = DXIL_SPIRV_SYSVAL_TYPE_ZERO;
	conf.first_vertex_and_base_instance_mode = DXIL_SPIRV_SYSVAL_TYPE_ZERO;
	/* D3D12's clip space has y up where Vulkan's has it down */
	if (stage == MESA_SHADER_VERTEX)
	{
		conf.yz_flip.mode = DXIL_SPIRV_Y_FLIP_UNCONDITIONAL;
		conf.yz_flip.y_mask = 1;
	}
	conf.declared_read_only_images_as_srvs = true;
	/* (the pass this runs marks buffers no shader writes read only again) */
	conf.inferred_read_only_images_as_srvs = false;
	conf.shader_model_max = (enum dxil_shader_model)(SHADER_MODEL_6_0 + sm_minor);

	glsl_type_singleton_init_or_ref();
	memset(&opts, 0, sizeof(opts));
	opts.environment = DXIL_ENVIRONMENT_VULKAN;
	opts.shader_model_max = conf.shader_model_max;
	opts.validator_version_max = DXIL_VALIDATOR_1_8;
	spirv_opts = dxil_spirv_nir_get_spirv_options();
	dxil_get_nir_compiler_options(&nir_options, conf.shader_model_max, 16 | 32 | 64, 16 | 32 | 64);
	nir_options.lower_base_vertex = false;

	if (num_spec)
	{
		spec = vtn_alloc_specialization(num_spec);
		for (i = 0; i < num_spec; i++)
			vtn_add_specialization_entry(spec, i, specs[i].id, sizeof(specs[i].value), &specs[i].value, false);
	}
	nir = spirv_to_nir(words, count, spec, stage, "main", spirv_opts, &nir_options);
	vtn_free_specialization(spec);
	if (!nir)
		return 1;
	if (wave)
	{
		/* as Vulkan's required subgroup size: the DXIL is tagged WaveSize
		 * when min == max == api (nir_to_dxil) */
		nir->info.api_subgroup_size = wave;
		nir->info.min_subgroup_size = no_attribute ? 0 : wave;
		nir->info.max_subgroup_size = no_attribute ? 0 : wave;
	}
	if (strstr(in, "quad_position"))
	{
		nir_foreach_shader_out_variable_safe(var, nir)
			if (var->data.location != VARYING_SLOT_POS)
				var->data.mode = nir_var_shader_temp;
		nir_fixup_deref_modes(nir);
	}
	nir_validate_shader(nir, "pgs_dxil_conv");
	dxil_spirv_nir_prep(nir);
	memset(&meta, 0, sizeof(meta));
	dxil_spirv_nir_passes(nir, &conf, &meta);

	logger.priv = NULL;
	logger.log = pgs_dxil_log;
	if (!nir_to_dxil(nir, &opts, &logger, &dxil))
		return 1;
	if (!(f = fopen(out_path, "wb")) || fwrite(dxil.data, 1, dxil.size, f) != dxil.size)
		return 1;
	fclose(f);
	blob_finish(&dxil);
	ralloc_free(nir);
	glsl_type_singleton_decref();
	return meta.requires_runtime_data ? 3 : 0;
}
