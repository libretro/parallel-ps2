// The texture descriptor clean-up in drawing_kick_update_texture as
// gs_interface.cpp had it at aa13f0141 (the palette banks recorded and the CLUT
// marked read, which stay in C++, taken out), the reference
// pgs_upload_tex0_equiv checks pgs_util.c against.
#pragma once
#include <stdint.h>
#include "common.h"
#include "shaders/swizzle_utils.h"

namespace pgs_upload_tex0_reference
{
struct Descriptor
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEXABits> texa;
};
struct Registers
{
	Reg64<TEXABits> texa;
};

static uint32_t upload_tex0(Descriptor &desc, const Registers &registers)
{
	uint32_t psm = uint32_t(desc.tex0.desc.PSM);
	uint32_t cpsm = uint32_t(desc.tex0.desc.CPSM);

	// Fixup buggy case with PSMCT24, which is not supported.
	if (cpsm == PSMCT24)
	{
		cpsm = PSMCT32;
		desc.tex0.desc.CPSM = PSMCT32;
	}

	uint32_t csa_mask = 0;

	if (is_palette_format(psm))
	{

		// Only allowed CPSM formats are CT32 and CT16(S).
		if (cpsm != PSMCT32)
			desc.texa = registers.texa;
		else
			desc.tex0.desc.CSA &= 15;

		if (psm == PSMT8 || psm == PSMT8H)
			csa_mask = 0xffffu;
		else
			csa_mask = 1u;

		csa_mask <<= uint32_t(desc.tex0.desc.CSA);

		// For 32-bit color, read upper CLUT bank as well.
		if (cpsm == PSMCT32)
		{
			csa_mask &= 0xffff;
			csa_mask |= csa_mask << 16;
		}

	}
	else
	{
		// Don't care about palette.
		desc.tex0.desc.CPSM = 0;
		desc.tex0.desc.CSA = 0;
		// TODO: May be possible to replace TEXA with image view swizzle if 0 or 0xff.
		// 0x80 is more common alpha value on PS2 though, so probably not worth the hassle.
		if (psm != PSMCT32 && psm != PSMZ32)
			desc.texa = registers.texa;
	}

	// Only affects shading
	desc.tex0.desc.TCC = 0;
	desc.tex0.desc.TFX = 0;

	// Only affects palette upload
	desc.tex0.desc.CBP = 0;
	desc.tex0.desc.CSM = 0;
	desc.tex0.desc.CLD = 0;

	(void)psm;
	return csa_mask;
}
}
