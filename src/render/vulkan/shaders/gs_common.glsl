// Above native resolution (S > 1) every GS pixel has S*S samples in a second buffer, one 32-bit word each:
// 16-bit colour is kept there with 8 bits per channel (no dithering or banding; the average loss is applied,
// because passes that reread the frame add it up and the game looks right only with it), depth as a number,
// 32-bit formats as they are. The first sample of each pixel is also written to native memory.
// Shared by the GS shaders: buffers and records written by sr_gs_vulkan.cpp (keep both in step).
#extension GL_EXT_shader_16bit_storage : require
#extension GL_EXT_shader_explicit_arithmetic_types_int16 : require
#extension GL_EXT_scalar_block_layout : require

const uint kVramWords = 1u << 20; // 4 MB
const uint fTme = 1u, fIip = 2u, fFst = 4u, fFge = 8u, fAbe = 16u, fLinear = 32u, fPabe = 64u, fDither = 128u, fAem = 256u, fFba = 512u;
const uint fFrame16 = 1024u, fFrame24 = 2048u, fDepth16 = 4096u, fDepth24 = 8192u, fZmask = 16384u, fTcc = 32768u, fTexHi = 65536u, fFrame32 = 131072u;
const uint kSprite = 0x80000000u;

struct Level
{
    uint base, stride;
    ivec4 u, v; // and, or, lowest, highest
};
struct State
{
    uint flags, texKind, tfx, test;
    uint alpha, alphaFix, fbmsk, clut; // clut: first word of the palette
    uint frameBase, frameStep, frameTable, depthBase;
    uint depthStep, depthTable, fogColor, texa;
    uint texTable, shiftX, shiftY, bitsLog2;
    uint bitOffset, valueMask, mipLevels, dimx0;
    uint dimx1, scissorX0, scissorY0, scissorX1;
    uint scissorY1, truncation, pad1, pad2; // truncation: what a dithered 16-bit write loses on average
    vec2 texSize;
    float limit[6];
    Level level[7];
};
struct Prim
{
    uint state;
    float pos[6];              // relative to the drawing offset
    float a0, b0, a1, b1, wind, inv; // barycentric setup
    uint rgba[3];
    uint fog;
    uvec2 z[3];                // doubles
    float stq[9];              // sprites: u0, v0, lodScale, stepU, stepV, level
};
layout(set = 0, binding = 2, scalar) readonly buffer Prims { Prim prims[]; };
layout(set = 0, binding = 3, scalar) readonly buffer States { State states[]; };
