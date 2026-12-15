/* Generated from git (render_pass.hpp and device.hpp before the records
 * moved to pipeline_records.h): the record layouts as they were, which
 * the pipeline list on disk holds. Regenerate rather than edit. */
#pragma once
#include <stdint.h>

namespace Old
{
enum { VULKAN_NUM_ATTACHMENTS = 8, VULKAN_NUM_USER_SPEC_CONSTANTS = 8 };
struct RenderPassSignature
{
	uint32_t formats[VULKAN_NUM_ATTACHMENTS];
	uint32_t samples[VULKAN_NUM_ATTACHMENTS];
	uint32_t num_color;
};
	struct ComputePipelineRecord
{
	uint64_t program_hash;
	uint64_t pipeline_hash;
	uint32_t static_words[3];
	uint32_t spec_constants[VULKAN_NUM_USER_SPEC_CONSTANTS];
	uint32_t spec_masks;       /* the specialisation constant mask */
	uint32_t subgroup_size_tag;
};	struct GraphicsPipelineRecord
{
	uint64_t program_hash;
	uint64_t pipeline_hash;
	uint64_t render_pass_hash;
	uint32_t static_words[3];
	uint32_t spec_constants[VULKAN_NUM_USER_SPEC_CONSTANTS];
	uint32_t spec_masks;       /* the specialisation constant mask */
	uint32_t subgroup_size_tag;
	uint32_t blend_constants[4]; /* the floats' bits */
	RenderPassSignature pass;
};}
