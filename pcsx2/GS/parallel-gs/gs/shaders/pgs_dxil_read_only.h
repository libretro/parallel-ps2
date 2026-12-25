/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's DXIL bank: the storage buffers it reads as SRVs.
 *
 * Every storage buffer of the bank is a UAV, read or written, so that a
 * buffer stays in one resource state from dispatch to dispatch. The ones
 * here cannot be: each lies in the buffer its own dispatch takes its
 * group counts from, and D3D12 has no state that is both unordered access
 * and indirect argument. They are SRVs (register t), and the buffer is in
 * the two read states at once.
 *
 * For the bank's converter (tests/pgs/pgs_dxil_conv.c), which declares
 * them so, and for what binds them (d3d12/pgs_vk_d3d12.c). MSVC C89. */
#ifndef PGS_DXIL_READ_ONLY_H_
#define PGS_DXIL_READ_ONLY_H_

#include <string.h>

/* 1 with its set and binding for a module of the bank that has one, by
 * the module's name */
static int pgs_dxil_read_only(const char *module, unsigned *set, unsigned *binding)
{
	/* the ubershaders' work list (DESCRIPTOR_SET_WORKGROUP_LIST) */
	if (!strncmp(module, "ubershader", 10))
	{
		*set = 2;
		*binding = 0;
		return 1;
	}
	/* BINDING_SINGLE_SAMPLE_HEURISTIC */
	if (!strncmp(module, "single_sample_heuristic", 23))
	{
		*set = 0;
		*binding = 20;
		return 1;
	}
	return 0;
}

/* The constant buffers of set 0 the dynamic ubershader and its variants
 * ("ubershader_dynamic...") read as SRVs, a bit a binding: the state
 * vectors (BINDING_STATE_VECTORS) and the texture infos
 * (BINDING_TEXTURE_INFO), which the shading reads at an index that differs
 * from pixel to pixel. A constant buffer is for reads all lanes share:
 * NVIDIA's constant cache serves the others one at a time. The rest of the
 * renderer reads both as the constant buffers they are, so what binds one
 * binds both views of it. */
#define PGS_DXIL_CONSTANT_SRVS ((1u << 9) | (1u << 15))

#endif
