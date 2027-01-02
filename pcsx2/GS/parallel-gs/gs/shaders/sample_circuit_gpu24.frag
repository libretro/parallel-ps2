// SPDX-License-Identifier: LGPL-3.0+

// A display circuit in PSGPU24, the PS1 driver's movie format: three
// bytes a pixel, packed into the halfwords of a 16-bit buffer. Nothing
// draws in it - a frame is uploaded and a circuit pointed at it - so
// there are no super-sampled layers to read and no promoted image: pixel
// x of a row is bytes 3x..3x+2 of that row, read from the two halfwords
// they lie in. Alpha is the display's 0x80.
//
// One module for every device and no specialization constants (the
// memory's size is pushed), so that one build serves Vulkan, D3D12 and
// Metal: halfwords are taken out of the 32-bit view, as the shaders
// without 16-bit storage do.

#version 450

// (the shared structures, without the 16-bit and 8-bit types)
#define PGS_NO_16BIT
#define PGS_NO_8BIT
#include "data_structures.h"
#include "swizzle_utils.h"
#include "utils.h"

layout(location = 0) out vec4 FragColor;

layout(set = 0, binding = 0) readonly buffer VRAM32
{
    uint data[];
} vram32;

// sample_circuit.frag's registers, and the memory's size in bytes less one.
// Bits 16..19 and 20..23 of phase_stride are the scanout's scale log2s
// and bit 25 says the image is that much larger than the display.
layout(push_constant) uniform Registers
{
    uint fbp;
    uint fbw;
    uint dbx;
    uint dby;
    uint phase;
    uint phase_stride;
    uint vram_mask;
} registers;

uint load_halfword(uint x, uint y)
{
    uint addr = swizzle_PS2(x, y, registers.fbp * PGS_BLOCKS_PER_PAGE, registers.fbw, PSMCT16, registers.vram_mask);
    return bitfieldExtract(vram32.data[addr >> 1u], int((addr & 1u) << 4u), 16);
}

void main()
{
    uint scale_x_log2 = (registers.phase_stride >> 16u) & 0xfu;
    uint scale_y_log2 = (registers.phase_stride >> 20u) & 0xfu;
    bool scaled = ((registers.phase_stride >> 25u) & 1u) != 0u;
    uint phase_stride = registers.phase_stride & 0xffffu;
    uvec2 coord = uvec2(gl_FragCoord.xy);

    if (scale_x_log2 == 0u)
        scale_x_log2 = 1u;
    if (scale_y_log2 == 0u)
        scale_y_log2 = scale_x_log2;
    if (scaled)
        coord >>= uvec2(scale_x_log2, scale_y_log2);

    uint y = coord.y * phase_stride + registers.dby + registers.phase;
    uint first = registers.dbx + ((coord.x * 3u) >> 1u);
    uint lo = load_halfword(first, y);
    uint hi = load_halfword(first + 1u, y);
    uint rgb = (coord.x & 1u) != 0u ? ((lo >> 8u) | (hi << 8u)) : (lo | ((hi & 0xffu) << 16u));

    FragColor = unpackUnorm4x8((rgb & 0xffffffu) | 0x80000000u);
}
