// Six small helpers as gs_renderer.cpp had them at 8624881f0:
// deduce_effectice_z_psm, copy_is_fused_nibble, copy_pipeline_key,
// upload_clut_format, align_coarse_tiles and
// render_pass_instance_might_field_render, with the renderer's copy
// descriptor and render pass as stand-ins. The reference
// pgs_renderer_helpers_equiv checks pgs_util.c against.
#pragma once
#include <stdint.h>
#include "common.h"
#include "shaders/swizzle_utils.h"

namespace pgs_renderer_helpers_reference
{
struct CopyDescriptor
{
	Reg64<BITBLTBUFBits> bitbltbuf;
	Reg64<TRXPOSBits> trxpos;
	Reg64<TRXREGBits> trxreg;
	Reg64<TRXDIRBits> trxdir;
};
struct RenderPass
{
	struct Instance
	{
		uint32_t base_y;
		uint32_t coarse_tiles_height;
	};
	Instance instances[8];
	uint32_t coarse_tile_size_log2;
};

static uint32_t deduce_effectice_z_psm(uint32_t color_psm, uint32_t depth_psm)
{
	// Somewhat speculative, and may not be relevant anymore.
	// Probably only really relevant if color is Z swizzle and depth needs to be CT swizzle (?).

	if (color_psm == PSMCT32 || color_psm == PSMCT24 || color_psm == PSMCT16S) // Group 1
	{
		if (depth_psm == PSMCT32)
			return PSMZ32;
		else if (depth_psm == PSMCT24)
			return PSMZ24;
		else if (depth_psm == PSMCT16 || depth_psm == PSMCT16S)
			return PSMZ16S;
	}
	else if (color_psm == PSMZ32 || color_psm == PSMZ24 || color_psm == PSMZ16S)
	{
		// Whacky group 1 (does this make sense? Does color or depth win?)
		if (depth_psm == PSMZ32)
			return PSMCT32;
		else if (depth_psm == PSMZ24)
			return PSMCT24;
		else if (depth_psm == PSMZ16S || depth_psm == PSMZ16)
			return PSMCT16S;
	}

#if 0
	// Trying to fix up anything here only seems to cause issues.
	// FIXME: Figure out what is supposed to happen.
	else if (color_psm == PSMCT16) // Group 2
		return PSMZ16;
	else if (color_psm == PSMZ16) // Whacky group 2
		return PSMCT16;
#endif

	return depth_psm;
}

static bool copy_is_fused_nibble(const CopyDescriptor &desc)
{
	// One thread will write two values in PSMT4 mode.
	bool is_fused_nibble = desc.bitbltbuf.desc.DPSM == PSMT4;

	// If the address offsets are quirky (i.e., do not align to an 8x8 block),
	// the fused nibble approach is not going to work (without extremely hackery).
	// Fallback to atomics in this case to get sub-byte writes.
	if (is_fused_nibble && ((desc.trxpos.desc.DSAX | desc.trxpos.desc.DSAY |
	                         desc.trxreg.desc.RRW | desc.trxreg.desc.RRH) & 7) != 0)
		is_fused_nibble = false;

	// If we need to handle broken case of different BPP in local copies,
	// have to deal with it in the fallback path.
	if (is_fused_nibble && desc.trxdir.desc.XDIR == LOCAL_TO_LOCAL &&
	    get_bits_per_pixel(desc.bitbltbuf.desc.SPSM) != 4)
	{
		is_fused_nibble = false;
	}

	return is_fused_nibble;
}

static uint32_t copy_pipeline_key(const CopyDescriptor &desc)
{
	// One thread will write two values in PSMT4 mode.
	bool is_fused_nibble = copy_is_fused_nibble(desc);

	uint32_t key = 0;
	key |= desc.bitbltbuf.desc.SPSM << 0;
	key |= desc.bitbltbuf.desc.DPSM << 8;
	key |= desc.trxdir.desc.XDIR << 16;
	key |= int(is_fused_nibble) << 24;

	return key;
}

static uint32_t upload_clut_format(uint32_t psm, uint32_t cpsm)
{
	if (psm != PSMT8 && psm != PSMT8H && psm != PSMT4 && psm != PSMT4HH && psm != PSMT4HL)
		return 0;
	return (cpsm == PSMCT16 || cpsm == PSMCT16S) ? PSMCT16 : PSMCT32;
}

static uint32_t align_coarse_tiles(uint32_t num_tiles, uint32_t hier_binning)
{
	return (num_tiles + hier_binning - 1) & ~(hier_binning - 1);
}

static bool render_pass_instance_might_field_render(const RenderPass &rp, uint32_t instance)
{
	// Some "field" rendered games actually render the frame in full res first, then downsample.
	// In this case, we can deduce we should use normal snapping rules.
	// Very shaky heuristic since it obviously cannot catch every case.
	const RenderPass::Instance &inst = rp.instances[instance];
	bool is_tall_render_pass = (inst.base_y + (inst.coarse_tiles_height << rp.coarse_tile_size_log2)) > 256;
	return !is_tall_render_pass;
}
}
