#version 450
// SPDX-License-Identifier: LGPL-3.0+
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_samplerless_texture_functions : require
#include "upscaler_motion.h"

layout(set = 0, binding = 1) uniform texture2D uDepth;
layout(location = 0) in vec4 vPrev;
layout(location = 1) flat in uint vFlags;
layout(location = 0) out vec4 FragColor;

void main()
{
    if ((vFlags & UPSCALER_TRI_DEPTH_TEST) != 0u &&
        vPrev.w < texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).x * (1.0 - 1.0 / 1048576.0))
        discard;

    if (registers.pass == UPSCALER_PASS_MASK)
        FragColor = vec4((vFlags & UPSCALER_TRI_TRANSLUCENT) != 0u ? 1.0 : 0.0);
    else
        FragColor = vec4(gl_FragCoord.xy - registers.jitter - vPrev.xy / vPrev.z, 0.0, 0.0);
}
