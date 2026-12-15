/* Generated from git (shader.cpp before it was retired): the reflection
 * reader and the binder layout's setup as they were, over a stand-in
 * layout and pipeline layout. Regenerate rather than edit. */
#pragma once
#include <stdint.h>
#include <string.h>
#include "descriptor_binder.h"

namespace Old
{
#undef LOGE
#define LOGE(...) ((void)0)
enum { VULKAN_NUM_DESCRIPTOR_SETS = 4 };
/* a layout as ResourceLayout is: uint32_t words, a version */
struct Layout
{
	uint32_t words[85];
	enum { Version = 7 };
};
// Implicitly also checks for endian issues.
static const uint16_t reflection_magic[] = { 'G', 'R', 'A', Layout::Version };

static bool old_unserialize(Layout *self, const uint8_t *data, size_t size)
{
	if (size != sizeof(*self) + sizeof(reflection_magic))
	{
		LOGE("Reflection size mismatch.\n");
		return false;
	}

	if (memcmp(data, reflection_magic, sizeof(reflection_magic)) != 0)
	{
		LOGE("Magic mismatch.\n");
		return false;
	}

	memcpy(self, data + sizeof(reflection_magic), sizeof(*self));
	return true;
}


struct Allocator { granite_descriptor_allocator *a; granite_descriptor_allocator *get_set_allocator() const { return a; } };
struct Combined { uint64_t push_constant_layout_hash; uint32_t descriptor_set_mask, bindless_descriptor_set_mask; };
static void old_binder_layout(granite_binder_layout &binder_layout, uint64_t hash, const Combined &layout,
                              const granite_pipeline_layout &pipeline_layout, Allocator *const *set_allocators)
{
	binder_layout.hash = hash;
	binder_layout.push_constant_layout_hash = layout.push_constant_layout_hash;
	binder_layout.pipeline_layout = &pipeline_layout;
	for (unsigned i = 0; i < VULKAN_NUM_DESCRIPTOR_SETS; i++)
		binder_layout.allocators[i] = set_allocators[i]->get_set_allocator();
	binder_layout.descriptor_set_mask = layout.descriptor_set_mask;
	binder_layout.bindless_set_mask = layout.bindless_descriptor_set_mask;
}
#undef LOGE
}
