// SPDX-License-Identifier: LGPL-3.0+

// The motion pass of a frontend's temporal upscaler (pgs_upscaler.h):
// the frame's triangles drawn three times, each into one target.
// - UPSCALER_PASS_DEPTH: what keeps a depth, the nearest (a MAX blend).
// - UPSCALER_PASS_MOTION: over the depth, how far each pixel's surface
//   moved since the frame before, in pixels.
// - UPSCALER_PASS_MASK: 1 where the last drawn is blended over what is
//   behind it.

#define UPSCALER_PASS_DEPTH 0u
#define UPSCALER_PASS_MOTION 1u
#define UPSCALER_PASS_MASK 2u

// PGS_UPSCALER_TRI_*
#define UPSCALER_TRI_DEPTH_WRITE 1u
#define UPSCALER_TRI_DEPTH_TEST 2u
#define UPSCALER_TRI_MOTION 4u
#define UPSCALER_TRI_TRANSLUCENT 8u

layout(push_constant) uniform Registers
{
    vec2 scale;  // 2 / the picture's size
    vec2 jitter; // what the frame was moved by, in pixels
    uint pass;
} registers;
