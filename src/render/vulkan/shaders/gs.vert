#version 460
#extension GL_GOOGLE_include_directive : require
#include "gs_common.glsl"
layout(constant_id = 0) const int S = 1; // internal resolution multiplier
layout(location = 0) flat out uint vPrim;

// GS pixels are integer coordinates; Vulkan samples pixel centres: moving everything half a pixel makes the
// two agree, and the shared top-left rule does the rest. The viewport is 8192 wide, so this stays exact.
void main()
{
    const uint i = gl_VertexIndex / 6, corner = gl_VertexIndex % 6;
    vPrim = i;
    vec2 p;
    if ((prims[i].state & kSprite) != 0u)
    {
        const uint k = corner == 5u ? 3u : corner > 2u ? corner - 2u : corner; // 0 1 2, 1 2 3
        p = vec2(prims[i].pos[(k & 1u) != 0u ? 2 : 0], prims[i].pos[(k & 2u) != 0u ? 3 : 1]);
    }
    else
    {
        const uint k = min(corner, 2u);
        p = vec2(prims[i].pos[k * 2u], prims[i].pos[k * 2u + 1u]);
    }
    gl_Position = vec4((p * float(S) + 0.5) / 4096.0 - 1.0, 0.0, 1.0);
}
