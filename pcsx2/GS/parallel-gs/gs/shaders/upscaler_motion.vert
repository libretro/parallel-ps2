#version 450
// SPDX-License-Identifier: LGPL-3.0+
#extension GL_GOOGLE_include_directive : require
#include "upscaler_motion.h"

// pgs_upscaler_triangle: an instance each, a strip of three vertices
layout(set = 0, binding = 0, std430) readonly buffer Triangles
{
    float data[];
} triangles;

layout(location = 0) out vec4 vPrev; // where it was times a weight, the weight, its depth
layout(location = 1) flat out uint vFlags;

void main()
{
    uint base = uint(gl_InstanceIndex) * 20u;
    uint corner = base + uint(gl_VertexIndex) * 3u;
    uint flags = floatBitsToUint(triangles.data[base + 18u]);
    uint wanted = registers.pass == UPSCALER_PASS_DEPTH ? UPSCALER_TRI_DEPTH_WRITE :
        registers.pass == UPSCALER_PASS_MOTION ? UPSCALER_TRI_MOTION :
        (UPSCALER_TRI_MOTION | UPSCALER_TRI_TRANSLUCENT);

    vPrev = vec4(triangles.data[corner + 9u], triangles.data[corner + 10u], triangles.data[corner + 11u],
                 triangles.data[corner + 2u]);
    vFlags = flags;
    // (no area: nothing drawn)
    if ((flags & wanted) == 0u)
        gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);
    else
        gl_Position = vec4(vec2(triangles.data[corner], triangles.data[corner + 1u]) * registers.scale - 1.0, 0.0, 1.0);
}
