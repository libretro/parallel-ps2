#version 450
// SPDX-License-Identifier: LGPL-3.0+

layout(location = 0) in vec4 vPrev;
layout(location = 0) out vec4 FragColor;

void main()
{
    FragColor = vec4(vPrev.w);
}
