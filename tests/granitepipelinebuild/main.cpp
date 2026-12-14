/* The pipeline create infos in C (Granite/vulkan/pipeline_build.c)
 * against the C++ builders they replaced (pipeline_build_reference.hpp,
 * cut from git). Both sides build compute and graphics pipelines from the
 * same random state -- programs with any set of stages, layouts,
 * render passes of 0 to 8 colour attachments, write and render target
 * masks, every blend factor and op, dynamic blend constants or not,
 * specialisation constants, subgroup sizes against random device limits,
 * and each compile mode -- and what vkCreate*Pipelines is handed is read
 * out field by field, through every pointer and pNext, and must be the
 * same; so must the dynamic state mask, whether the build fails, and the
 * device's subgroup size check. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "pipeline_build.h"
#include "pipeline_build_reference.hpp"

static uint64_t s_rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

typedef std::vector<uint64_t> Rec;
static void put(Rec &r, uint64_t v) { r.push_back(v); }
static void put_ptr(Rec &r, const void *p) { r.push_back(p ? 1 : 0); }
static void put_str(Rec &r, const char *s)
{
	put_ptr(r, s);
	if (s)
		for (; *s; s++)
			put(r, (uint8_t)*s);
	put(r, 0x5a5a);
}

static void rec_spec(Rec &r, const VkSpecializationInfo *s)
{
	put_ptr(r, s);
	if (!s)
		return;
	put(r, s->mapEntryCount);
	put(r, s->dataSize);
	put_ptr(r, s->pMapEntries);
	put_ptr(r, s->pData);
	for (uint32_t i = 0; i < s->mapEntryCount; i++)
	{
		put(r, s->pMapEntries[i].constantID);
		put(r, s->pMapEntries[i].offset);
		put(r, s->pMapEntries[i].size);
	}
	for (size_t i = 0; i < s->dataSize; i++)
		put(r, ((const uint8_t *)s->pData)[i]);
}

static void rec_next(Rec &r, const void *next)
{
	while (next)
	{
		const VkBaseInStructure *b = (const VkBaseInStructure *)next;
		put(r, b->sType);
		if (b->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO)
			put(r, ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)next)->requiredSubgroupSize);
		else
			put(r, 0xdeadull);
		next = b->pNext;
	}
	put(r, 0xe0d);
}

static void rec_stage(Rec &r, const VkPipelineShaderStageCreateInfo &s)
{
	put(r, s.sType);
	rec_next(r, s.pNext);
	put(r, s.flags);
	put(r, s.stage);
	put(r, (uint64_t)(uintptr_t)s.module);
	put_str(r, s.pName);
	rec_spec(r, s.pSpecializationInfo);
}

static void rec_compute(Rec &r, const VkComputePipelineCreateInfo *c)
{
	put(r, c->sType);
	rec_next(r, c->pNext);
	put(r, c->flags);
	rec_stage(r, c->stage);
	put(r, (uint64_t)(uintptr_t)c->layout);
	put(r, (uint64_t)(uintptr_t)c->basePipelineHandle);
	put(r, (uint64_t)(int64_t)c->basePipelineIndex);
}

static void rec_float(Rec &r, float f)
{
	uint32_t u;
	memcpy(&u, &f, 4);
	put(r, u);
}

static void rec_graphics(Rec &r, const VkGraphicsPipelineCreateInfo *g)
{
	put(r, g->sType);
	rec_next(r, g->pNext);
	put(r, g->flags);
	put(r, g->stageCount);
	for (uint32_t i = 0; i < g->stageCount; i++)
		rec_stage(r, g->pStages[i]);
	put_ptr(r, g->pVertexInputState);
	if (g->pVertexInputState)
	{
		const auto *v = g->pVertexInputState;
		put(r, v->sType); rec_next(r, v->pNext); put(r, v->flags);
		put(r, v->vertexBindingDescriptionCount); put(r, v->vertexAttributeDescriptionCount);
		put_ptr(r, v->pVertexBindingDescriptions); put_ptr(r, v->pVertexAttributeDescriptions);
	}
	put_ptr(r, g->pInputAssemblyState);
	if (g->pInputAssemblyState)
	{
		const auto *a = g->pInputAssemblyState;
		put(r, a->sType); rec_next(r, a->pNext); put(r, a->flags); put(r, a->topology); put(r, a->primitiveRestartEnable);
	}
	put_ptr(r, g->pTessellationState);
	put_ptr(r, g->pViewportState);
	if (g->pViewportState)
	{
		const auto *v = g->pViewportState;
		put(r, v->sType); rec_next(r, v->pNext); put(r, v->flags); put(r, v->viewportCount); put_ptr(r, v->pViewports);
		put(r, v->scissorCount); put_ptr(r, v->pScissors);
	}
	put_ptr(r, g->pRasterizationState);
	if (g->pRasterizationState)
	{
		const auto *s = g->pRasterizationState;
		put(r, s->sType); rec_next(r, s->pNext); put(r, s->flags); put(r, s->depthClampEnable);
		put(r, s->rasterizerDiscardEnable); put(r, s->polygonMode); put(r, s->cullMode); put(r, s->frontFace);
		put(r, s->depthBiasEnable); rec_float(r, s->depthBiasConstantFactor); rec_float(r, s->depthBiasClamp);
		rec_float(r, s->depthBiasSlopeFactor); rec_float(r, s->lineWidth);
	}
	put_ptr(r, g->pMultisampleState);
	if (g->pMultisampleState)
	{
		const auto *m = g->pMultisampleState;
		put(r, m->sType); rec_next(r, m->pNext); put(r, m->flags); put(r, m->rasterizationSamples);
		put(r, m->sampleShadingEnable); rec_float(r, m->minSampleShading); put_ptr(r, m->pSampleMask);
		put(r, m->alphaToCoverageEnable); put(r, m->alphaToOneEnable);
	}
	put_ptr(r, g->pDepthStencilState);
	if (g->pDepthStencilState)
	{
		const auto *d = g->pDepthStencilState;
		const uint8_t *b = (const uint8_t *)d;
		put(r, d->sType); rec_next(r, d->pNext);
		/* everything after the header: no test enabled, nothing set */
		for (size_t i = offsetof(VkPipelineDepthStencilStateCreateInfo, flags); i < sizeof(*d); i++)
			put(r, b[i]);
	}
	put_ptr(r, g->pColorBlendState);
	if (g->pColorBlendState)
	{
		const auto *c = g->pColorBlendState;
		put(r, c->sType); rec_next(r, c->pNext); put(r, c->flags); put(r, c->logicOpEnable); put(r, c->logicOp);
		put(r, c->attachmentCount);
		put_ptr(r, c->pAttachments);
		for (uint32_t i = 0; i < c->attachmentCount; i++)
		{
			const auto &a = c->pAttachments[i];
			put(r, a.blendEnable); put(r, a.srcColorBlendFactor); put(r, a.dstColorBlendFactor); put(r, a.colorBlendOp);
			put(r, a.srcAlphaBlendFactor); put(r, a.dstAlphaBlendFactor); put(r, a.alphaBlendOp);
			put(r, a.colorWriteMask);
		}
		for (int i = 0; i < 4; i++)
			rec_float(r, c->blendConstants[i]);
	}
	put_ptr(r, g->pDynamicState);
	if (g->pDynamicState)
	{
		const auto *d = g->pDynamicState;
		put(r, d->sType); rec_next(r, d->pNext); put(r, d->flags); put(r, d->dynamicStateCount);
		for (uint32_t i = 0; i < d->dynamicStateCount; i++)
			put(r, d->pDynamicStates[i]);
	}
	put(r, (uint64_t)(uintptr_t)g->layout);
	put(r, (uint64_t)(uintptr_t)g->renderPass);
	put(r, g->subpass);
	put(r, (uint64_t)(uintptr_t)g->basePipelineHandle);
	put(r, (uint64_t)(int64_t)g->basePipelineIndex);
}

/* the new side: what command_buffer.cpp now does around pipeline_build.c */
static void caps_of(const Old::Exts &ext, granite_subgroup_caps *caps)
{
	caps->size_control = ext.vk13_features.subgroupSizeControl;
	caps->full_subgroups = ext.vk13_features.computeFullSubgroups;
	caps->subgroup_size = ext.vk11_props.subgroupSize;
	caps->min_size = ext.vk13_props.minSubgroupSize;
	caps->max_size = ext.vk13_props.maxSubgroupSize;
	caps->required_stages = ext.vk13_props.requiredSubgroupSizeStages;
}

static bool cache_control_refuses(const Old::OldDevice &dev, Old::CompileMode mode)
{
	return mode == Old::CompileMode::FailOnCompileRequired &&
	       (dev.wa.broken_pipeline_cache_control || !dev.ext.vk13_features.pipelineCreationCacheControl);
}

static bool new_compute(const Old::OldDevice &dev, const Old::DeferredPipelineCompile &c, Old::CompileMode mode, Rec &r)
{
	if (cache_control_refuses(dev, mode))
		return false;
	const auto &st = c.static_state.state;
	granite_subgroup_caps caps;
	caps_of(dev.ext, &caps);
	granite_compute_pipeline_desc desc;
	memset(&desc, 0xcd, sizeof(desc)); /* nothing left unset may be read */
	if (!granite_compute_pipeline_desc_init(&desc, c.layout->get_layout(),
	                                        c.program->get_shader(Old::ShaderStage::Compute)->get_module(),
	                                        c.layout->get_resource_layout().combined_spec_constant_mask &
	                                        Old::get_combined_spec_constant_mask(c),
	                                        c.potential_static_state.spec_constants, &caps, st.subgroup_control_size,
	                                        st.subgroup_full_group, st.subgroup_minimum_size_log2,
	                                        st.subgroup_maximum_size_log2,
	                                        mode == Old::CompileMode::FailOnCompileRequired))
		return false;
	rec_compute(r, &desc.info);
	return true;
}

static bool new_graphics(const Old::OldDevice &dev, const Old::DeferredPipelineCompile &c, Old::CompileMode mode,
                         Rec &r, uint32_t *dynamic_mask)
{
	if (cache_control_refuses(dev, mode))
		return false;
	const auto &st = c.static_state.state;
	const auto &rl = c.layout->get_resource_layout();
	granite_graphics_pipeline_state s;
	s.layout = c.layout->get_layout();
	s.render_pass = c.compatible_render_pass->get_render_pass();
	s.num_color_attachments = c.compatible_render_pass->get_num_color_attachments();
	s.sample_count = c.compatible_render_pass->get_sample_count();
	s.render_target_mask = rl.render_target_mask;
	for (unsigned i = 0; i < GRANITE_NUM_SHADER_STAGES; i++)
	{
		auto *shader = c.program->get_shader(static_cast<Old::ShaderStage>(i));
		s.modules[i] = shader ? shader->get_module() : VK_NULL_HANDLE;
		s.stage_spec_masks[i] = rl.spec_constant_mask[i];
	}
	s.spec_mask = Old::get_combined_spec_constant_mask(c);
	s.spec_constants = c.potential_static_state.spec_constants;
	s.write_mask = st.write_mask;
	s.blend_enable = st.blend_enable;
	s.dynamic_blend_constants = st.dynamic_blend_constants;
	s.src_color_blend = st.src_color_blend;
	s.dst_color_blend = st.dst_color_blend;
	s.color_blend_op = st.color_blend_op;
	s.src_alpha_blend = st.src_alpha_blend;
	s.dst_alpha_blend = st.dst_alpha_blend;
	s.alpha_blend_op = st.alpha_blend_op;
	s.blend_constants = c.potential_static_state.blend_constants;
	s.fail_on_compile_required = mode == Old::CompileMode::FailOnCompileRequired;
	granite_graphics_pipeline_desc desc;
	memset(&desc, 0xcd, sizeof(desc));
	granite_graphics_pipeline_desc_init(&desc, &s);
	*dynamic_mask = desc.dynamic_mask;
	rec_graphics(r, &desc.info);
	return true;
}

static VkShaderModule module_of(int i) { return (VkShaderModule)(uintptr_t)(0x1000 + i * 0x10 + rnd_n(4)); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 40000;
	unsigned i, fails = 0, checks = 0, built = 0, refused = 0;

	for (i = 0; i < n; i++)
	{
		Old::OldDevice dev;
		memset(&dev.ext, 0, sizeof(dev.ext));
		static const uint32_t sizes[] = { 4, 8, 16, 32, 64, 128 };
		uint32_t a = sizes[rnd_n(6)], b = sizes[rnd_n(6)];
		dev.ext.vk13_props.minSubgroupSize = a < b ? a : b;
		dev.ext.vk13_props.maxSubgroupSize = a < b ? b : a;
		dev.ext.vk11_props.subgroupSize = sizes[rnd_n(6)];
		dev.ext.vk13_props.requiredSubgroupSizeStages = rnd_n(2) ? VK_SHADER_STAGE_COMPUTE_BIT : rnd_n(2) ? VK_SHADER_STAGE_FRAGMENT_BIT : 0;
		dev.ext.vk13_features.subgroupSizeControl = rnd_n(4) != 0;
		dev.ext.vk13_features.computeFullSubgroups = rnd_n(4) != 0;
		dev.ext.vk13_features.pipelineCreationCacheControl = rnd_n(4) != 0;
		dev.wa.broken_pipeline_cache_control = rnd_n(8) == 0;
		Rec old_rec, new_rec;
		dev.table.compute = [&](const VkComputePipelineCreateInfo *ci, VkPipeline *p) {
			rec_compute(old_rec, ci); *p = (VkPipeline)(uintptr_t)0x77; return VK_SUCCESS; };
		dev.table.graphics = [&](const VkGraphicsPipelineCreateInfo *gi, VkPipeline *p) {
			rec_graphics(old_rec, gi); *p = (VkPipeline)(uintptr_t)0x78; return VK_SUCCESS; };

		/* the subgroup size check, every stage and range */
		{
			granite_subgroup_caps caps;
			caps_of(dev.ext, &caps);
			const bool full = rnd_n(2) != 0;
			unsigned lo = rnd_n(8), hi = rnd_n(8);
			if (rnd_n(4) == 0)
				lo = hi = 0;
			const VkShaderStageFlagBits stage = rnd_n(4) ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
			checks++;
			if (dev.supports_subgroup_size_log2(full, (uint8_t)lo, (uint8_t)hi, stage) !=
			    (granite_subgroup_size_supported(&caps, full, lo, hi, stage) != 0) && fails++ < 10)
				printf("FAIL supports %u: full %d %u..%u stage %x\n", i, full, lo, hi, stage);
		}

		Old::Program prog;
		memset(&prog, 0, sizeof(prog));
		Old::Layout layout;
		layout.layout = (VkPipelineLayout)(uintptr_t)(0x2000 + rnd_n(16));
		layout.res.combined_spec_constant_mask = (uint32_t)rnd64() & 0xff;
		layout.res.render_target_mask = rnd_n(3) ? (uint32_t)rnd64() & 0xff : 0xff;
		for (int s = 0; s < 6; s++)
			layout.res.spec_constant_mask[s] = (uint32_t)rnd64() & (rnd_n(2) ? 0xff : 0xffff);
		Old::Pass pass;
		pass.rp = (VkRenderPass)(uintptr_t)(0x3000 + rnd_n(16));
		pass.colors = rnd_n(9);
		pass.samples = 1u << rnd_n(4);
		Old::DeferredPipelineCompile c;
		memset(&c, 0, sizeof(c));
		c.program = &prog;
		c.layout = &layout;
		c.compatible_render_pass = &pass;
		auto &st = c.static_state.state;
		st.write_mask = (uint32_t)rnd64();
		st.blend_enable = rnd_n(2);
		st.dynamic_blend_constants = rnd_n(2);
		st.src_color_blend = rnd_n(19); st.dst_color_blend = rnd_n(19); st.color_blend_op = rnd_n(5);
		st.src_alpha_blend = rnd_n(19); st.dst_alpha_blend = rnd_n(19); st.alpha_blend_op = rnd_n(5);
		st.subgroup_control_size = rnd_n(2);
		st.subgroup_full_group = rnd_n(2);
		st.subgroup_minimum_size_log2 = rnd_n(8);
		st.subgroup_maximum_size_log2 = rnd_n(8);
		if (rnd_n(4) == 0)
			st.subgroup_minimum_size_log2 = st.subgroup_maximum_size_log2 = 0;
		for (int k = 0; k < 4; k++)
		{
			uint32_t u = (uint32_t)rnd64();
			memcpy(&c.potential_static_state.blend_constants[k], &u, 4);
		}
		for (int k = 0; k < 8; k++)
			c.potential_static_state.spec_constants[k] = (uint32_t)rnd64();
		c.potential_static_state.spec_constant_mask = (uint8_t)(rnd_n(3) ? rnd64() : 0);
		c.hash = rnd64();
		const Old::CompileMode mode = (Old::CompileMode)rnd_n(3);

		if (rnd_n(2))
		{
			prog.has[5] = true;
			prog.shaders[5].module = module_of(5);
			Old::Pipeline p = Old::build_compute_pipeline(&dev, c, mode);
			const bool old_ok = p.pipeline != VK_NULL_HANDLE;
			const bool new_ok = new_compute(dev, c, mode, new_rec);
			built += old_ok;
			refused += !old_ok;
			checks++;
			if ((old_ok != new_ok || old_rec != new_rec || (old_ok && p.dynamic_mask != 0)) && fails++ < 10)
				printf("FAIL compute %u: built %d/%d, %zu/%zu fields%s\n", i, old_ok, new_ok, old_rec.size(),
				       new_rec.size(), old_rec != new_rec ? " differ" : "");
		}
		else
		{
			/* vertex and fragment mostly, any stage set at times */
			const unsigned shape = rnd_n(4);
			for (int s = 0; s < 6; s++)
			{
				prog.has[s] = shape == 0 ? rnd_n(2) : (s == 0 || s == 4) && (shape != 1 || s == 4);
				prog.shaders[s].module = module_of(s);
			}
			uint32_t new_mask = 0;
			Old::Pipeline p = Old::build_graphics_pipeline(&dev, c, mode);
			const bool old_ok = p.pipeline != VK_NULL_HANDLE;
			const bool new_ok = new_graphics(dev, c, mode, new_rec, &new_mask);
			built += old_ok;
			refused += !old_ok;
			checks++;
			if ((old_ok != new_ok || old_rec != new_rec || (old_ok && p.dynamic_mask != new_mask)) && fails++ < 10)
				printf("FAIL graphics %u: built %d/%d, masks %x/%x, %zu/%zu fields%s\n", i, old_ok, new_ok,
				       p.dynamic_mask, new_mask, old_rec.size(), new_rec.size(), old_rec != new_rec ? " differ" : "");
		}
	}

	printf("%s: granite pipeline build, %u pipelines (%u built, %u refused), %u checks, %u differ\n",
	       fails ? "FAIL" : "PASS", n, built, refused, checks, fails);
	return fails != 0;
}
