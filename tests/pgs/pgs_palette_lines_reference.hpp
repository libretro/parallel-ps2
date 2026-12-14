// The forwarded-palette line test as gs_interface.cpp had it at 073c46796:
// pgs_line_texels, pgs_texel_unwrapped and the stretch of
// rewrite_forwarded_clut_upload from the lines' positions to the texel
// span, with the render pass's arrays, scissor and texture source taken
// as arguments and the upload's fields given back. The reference
// pgs_palette_lines_equiv checks pgs_util.c against; the upload's fields
// are filled the same way from either.
#pragma once
#include <stdint.h>
#include <string.h>
#include <float.h>
#include "common.h"

namespace pgs_palette_lines_reference
{
struct TextureSource
{
	TEX0Bits tex0;
	CLAMPBits clamp;
};
struct ForwardedPalette
{
	uint32_t row, bias, width, x_offsets[4];
};

/* A float rounded to float at every step even where the FPU keeps more
 * (x87), so no wider intermediate decides a texel. */
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
#define PGS_STEP_FLOAT volatile float
#else
#define PGS_STEP_FLOAT float
#endif

/* The texel column a horizontal line puts on each of the pixels 0 to 7,
 * for a line from x = 0 with U u0 to x1 (1/16 pixel) with U u1 (1/16
 * texel), stepped the way the software rasterizer steps it: the start
 * truncated to 16.16, plus a step per pixel, U's rate as a float
 * truncated to 16.16 and to 21 significant bits. Returns 0 for a
 * coordinate below the texture. */
static int pgs_line_texels(int32_t x1, uint32_t u0, uint32_t u1, uint32_t *texels)
{
	PGS_STEP_FLOAT t0 = (float)(int32_t)(u0 << 12);
	PGS_STEP_FLOAT t1 = (float)(int32_t)(u1 << 12);
	PGS_STEP_FLOAT du = t1 - t0;
	PGS_STEP_FLOAT dx = (float)x1 * (1.0f / (float)PGS_SUBPIXELS);
	PGS_STEP_FLOAT dt = du / dx;
	const int32_t base = (int32_t)t0;
	int32_t sign = 0;
	int32_t step;
	float stepf;
	uint32_t bits;
	uint32_t k;

	if (!(dt > -134217728.0f && dt < 134217728.0f))
		return 0;
	/* the float's three low mantissa bits cleared, as eight steps hold */
	stepf = (float)(int32_t)dt;
	memcpy(&bits, &stepf, sizeof(bits));
	bits &= ~7u;
	memcpy(&stepf, &bits, sizeof(bits));
	step = (int32_t)stepf;
	for (k = 0; k < 8; k++)
	{
		const int32_t u = (int32_t)((uint32_t)base + (uint32_t)step * k);
		sign |= u;
		texels[k] = (uint32_t)u >> 16;
	}
	return sign >= 0;
}

/* Whether a texel coordinate reads itself under a wrap mode, for a texture
 * of 1 << size_log2 texels. */
static int pgs_texel_unwrapped(uint32_t t, uint32_t mode, uint32_t size_log2, uint32_t lo, uint32_t hi)
{
	if (size_log2 > 10)
		return 0;
	if (mode == CLAMPBits::REGION_CLAMP)
		return t >= lo && t <= hi;
	if (mode == CLAMPBits::REGION_REPEAT)
		return ((t & lo) | hi) == t && t < (1u << size_log2);
	return t < (1u << size_log2);
}


static bool forwarded_palette_lines(const VertexPosition *positions, const VertexAttribute *attributes,
                                    const TextureSource *source, const ivec2 &scissor_lo, const ivec2 &scissor_hi,
                                    ForwardedPalette &o)
{
	const VertexPosition &pos0 = positions[1];
	const VertexPosition &pos1 = positions[0];
	const VertexPosition &pos2 = positions[4];
	const VertexPosition &pos3 = positions[3];

	// Rows 0 and 1, each from x = 0 to past the seventh pixel.
	if (pos0.pos.x != 0 || pos0.pos.y != 0 || pos1.pos.x <= 7 * PGS_SUBPIXELS || pos1.pos.y != 0 ||
	    pos2.pos.x != 0 || pos2.pos.y != PGS_SUBPIXELS || pos3.pos.x <= 7 * PGS_SUBPIXELS || pos3.pos.y != PGS_SUBPIXELS)
		return false;

	// They write pixels 0 to 7 of both rows and nothing else, so the next
	// palette drawn there replaces all of this one.
	if (scissor_lo.x > 0 || scissor_lo.y > 0 || scissor_hi.y < 1 ||
	    scissor_hi.x < 7)
		return false;
	if (scissor_hi.x > 7 &&
	    (((pos1.pos.x + PGS_SUBPIXELS - 1) >> PGS_SUBPIXEL_BITS) != 8 ||
	     ((pos3.pos.x + PGS_SUBPIXELS - 1) >> PGS_SUBPIXEL_BITS) != 8))
		return false;

	const VertexAttribute &attr0 = attributes[1];
	const VertexAttribute &attr1 = attributes[0];
	const VertexAttribute &attr2 = attributes[4];
	const VertexAttribute &attr3 = attributes[3];

	// All entries come from one row of the source.
	if (attr0.uv.y != attr1.uv.y || attr0.uv.y != attr2.uv.y || attr0.uv.y != attr3.uv.y)
		return false;

	if (source->tex0.PSM != PSMCT32)
		return false;

	uint32_t texels[16];
	if (!pgs_line_texels(pos1.pos.x, attr0.uv.x, attr1.uv.x, texels) ||
	    !pgs_line_texels(pos3.pos.x, attr2.uv.x, attr3.uv.x, texels + 8))
		return false;

	// The row, stepped the same way: a constant V truncated from its float.
	PGS_STEP_FLOAT v_float = (float)(int32_t)((uint32_t)attr0.uv.y << 12);
	uint32_t row = (uint32_t)(int32_t)v_float >> 16;
	if (!pgs_texel_unwrapped(row, source->clamp.WMT, source->tex0.TH, source->clamp.MINV, source->clamp.MAXV))
		return false;

	uint32_t lo = texels[0], hi = texels[0];
	uint32_t i;
	for (i = 0; i < 16; i++)
	{
		if (!pgs_texel_unwrapped(texels[i], source->clamp.WMS, source->tex0.TW, source->clamp.MINU, source->clamp.MAXU))
			return false;
		lo = texels[i] < lo ? texels[i] : lo;
		hi = texels[i] > hi ? texels[i] : hi;
	}
	if (hi - lo > 255)
		return false;

	o.row = row;
	o.bias = lo;
	o.width = hi - lo + 1;
	for (i = 0; i < 4; i++)
		o.x_offsets[i] = (texels[4 * i] - lo) | ((texels[4 * i + 1] - lo) << 8) |
		                 ((texels[4 * i + 2] - lo) << 16) | ((texels[4 * i + 3] - lo) << 24);
	return true;
}
}
