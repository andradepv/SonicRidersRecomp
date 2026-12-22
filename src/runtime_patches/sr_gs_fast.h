// AVX2 rasteriser for triangles and sprites: eight pixels at a time, same arithmetic (and so the same
// VRAM contents, bit for bit) as GSCpuBackend::DrawTriangle/DrawSprite. See sr_gs_fast.cpp.
#pragma once
#include "runtime/gs/gs_types.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// The runtime is built with fast maths, which divides by multiplying with a rounded inverse: an edge through
// exactly pixel 339 then came out as 339.00000001 and drew that pixel. These rules need exact divisions.
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
namespace SrGsFast
{
    // GS coverage rule: a pixel is its integer coordinate, left and top edges are inside, right and bottom
    // edges are not, so neighbours never draw a shared edge twice. Vertices sit on a 1/16 grid, which keeps
    // every edge value an exact integer. (Upstream samples pixel centres and counts every edge.)
    inline int raw16(float v, int offset) { return static_cast<int>(std::lround(v * 16.0f)) - offset; }
    inline int ceil16(int v) { return (v + 15) >> 4; }
    struct TriangleEdges
    {
        struct Edge
        {
            double a, by, x, y; // a: change per 1/16 pixel to the right; by: per 1/16 pixel down
        } e[3];
        int minX, maxX, minY, maxY; // pixels
        bool any;
        TriangleEdges(const GSVertex *v, const GSDrawState &state)
        {
            const int ox = state.context.xyoffset.ofx, oy = state.context.xyoffset.ofy;
            const int x[3] = {raw16(v[0].x, ox), raw16(v[1].x, ox), raw16(v[2].x, ox)}, y[3] = {raw16(v[0].y, oy), raw16(v[1].y, oy), raw16(v[2].y, oy)};
            const int64_t area = int64_t(x[1] - x[0]) * (y[2] - y[0]) - int64_t(x[2] - x[0]) * (y[1] - y[0]);
            const double s = area < 0 ? -1.0 : 1.0;
            for (int i = 0; i < 3; ++i)
            {
                const int j = (i + 1) % 3;
                e[i] = {-s * (y[j] - y[i]), s * (x[j] - x[i]), double(x[i]), double(y[i])};
            }
            minX = ceil16(std::min({x[0], x[1], x[2]}));
            maxX = ceil16(std::max({x[0], x[1], x[2]})) - 1;
            minY = ceil16(std::min({y[0], y[1], y[2]}));
            maxY = ceil16(std::max({y[0], y[1], y[2]})) - 1;
            any = area != 0 && minX <= maxX && minY <= maxY;
        }
        // Narrows [from, to] to the covered pixels of row y; false when there are none.
        bool row(int y, int &from, int &to) const
        {
            double lo = from, hi = to;
            for (const Edge &k : e)
            {
                const double b = k.by * (y * 16.0 - k.y) - k.a * k.x; // value at x = 0; inside is positive
                if (k.a > 0.0)
                    lo = std::max(lo, std::ceil(-b / (k.a * 16.0)));
                else if (k.a < 0.0)
                    hi = std::min(hi, std::ceil(b / (-k.a * 16.0)) - 1.0);
                else if (b < 0.0 || (b == 0.0 && k.by < 0.0))
                    return false;
            }
            if (lo > hi)
                return false;
            from = static_cast<int>(lo);
            to = static_cast<int>(hi);
            return true;
        }
    };

    // Mipmapping (TEX1/MIPTBP). The level is LOD = K - log2|Q| * 2^L rounded to nearest, so level >= n exactly
    // when |Q| <= limit[n]: only comparisons per pixel, the same in both raster paths. The two "mip linear"
    // filters blend two levels on the GS; here they take the nearest one (the game does not use them).
    struct MipChain
    {
        int levels = 0; // highest level; 0 means no mipmapping
        float limit[7] = {};
        uint32_t tbp[7] = {}, tbw[7] = {};
        int level(float q) const
        {
            q = std::fabs(q);
            int n = 0;
            for (int i = 1; i <= levels; ++i)
                n += q <= limit[i] ? 1 : 0;
            return n;
        }
    };
    inline MipChain mipChain(const GSDrawState &state)
    {
        MipChain m;
        const GSContext &ctx = state.context;
        const uint64_t tex1 = ctx.tex1;
        if (!state.prim.tme || ((tex1 >> 6) & 7u) < 2u)
            return m;
        m.levels = std::min<int>(static_cast<int>((tex1 >> 2) & 7u), 6);
        if (m.levels == 0)
            return m;
        const bool fixedLod = (tex1 & 1u) != 0u;
        const double k = static_cast<double>(static_cast<int32_t>(static_cast<uint32_t>(tex1 >> 32) << 20) >> 20) / 16.0;
        const double scale = static_cast<double>(1u << ((tex1 >> 19) & 3u));
        for (int n = 1; n <= m.levels; ++n)
        {
            const double over = k - (n - 0.5);
            m.limit[n] = fixedLod ? (over >= 0.0 ? INFINITY : -1.0f) : static_cast<float>(std::exp2(over / scale));
        }
        const uint64_t mip[2] = {ctx.miptbp1, ctx.miptbp2};
        m.tbp[0] = ctx.tex0.tbp0;
        m.tbw[0] = ctx.tex0.tbw;
        for (int n = 1; n <= 6; ++n)
        {
            const uint64_t v = mip[(n - 1) / 3] >> (((n - 1) % 3) * 20);
            m.tbp[n] = static_cast<uint32_t>(v & 0x3FFFu);
            m.tbw[n] = static_cast<uint32_t>((v >> 14) & 0x3Fu);
        }
        if (((tex1 >> 9) & 1u) != 0u) // MTBA: levels 1-3 are packed right behind level 0
        {
            uint32_t bits = 32u, minHeight = 8u;
            switch (ctx.tex0.psm)
            {
            case GS_PSM_CT16: case GS_PSM_CT16S: bits = 16u; break;
            case GS_PSM_T8: bits = 8u; minHeight = 16u; break;
            case GS_PSM_T4: bits = 4u; minHeight = 16u; break;
            default: break;
            }
            uint32_t bp = m.tbp[0], bw = m.tbw[0], w = state.textureWidth, h = std::max<uint32_t>(state.textureHeight, minHeight);
            for (int n = 1; n <= 3; ++n)
            {
                bp += (((w * h * bits) >> 3) + 255u) >> 8;
                bw = std::max(bw >> 1, 1u);
                w = std::max(w >> 1, 1u);
                h = std::max(h >> 1, 1u);
                m.tbp[n] = bp;
                m.tbw[n] = bw;
            }
        }
        return m;
    }

    // Rounding, measured against PCSX2's software renderer with GS dumps (tests/gs_dump). Interpolated values
    // are truncated, so a barycentric 127.99999 must not become 127: a small step up before truncating.
    constexpr float kChannelStep = 1.0f / 128.0f; // colour and fog
    constexpr float kUvStep = 1.0f / 64.0f;       // UV in sixteenths of a texel
    constexpr float kStStep = 1.0f / 4096.0f;     // texels, after the division by Q

    // Dithering: signed DIMX entry added to each channel before a 16-bit frame drops the low bits.
    inline bool dithers(const GSDrawState &state) { return (state.dthe & 1u) != 0u && (state.context.frame.psm == GS_PSM_CT16 || state.context.frame.psm == GS_PSM_CT16S); }
    inline int ditherAt(uint64_t dimx, int x, int y)
    {
        const int v = static_cast<int>((dimx >> (((y & 3) * 4 + (x & 3)) * 4)) & 7u);
        return v >= 4 ? v - 8 : v;
    }

    struct Texels // how a texture format is addressed
    {
        const uint16_t *table = nullptr; // pixel index inside a page, [y & maskY][x & maskX]
        uint32_t shiftX = 0, shiftY = 0; // log2 of the page extent
        uint32_t bitsLog2 = 0, bitOffset = 0, valueMask = 0;
    };

    struct Setup // everything decoded from the draw state, reused while the state does not change
    {
        GSDrawState state{};
        const uint32_t *clut = nullptr;
        bool valid = false, supported = false;
        // targets
        const uint32_t *frameX = nullptr, *depthX = nullptr; // pixel index by column, page steps included
        const int32_t *frameY = nullptr, *depthY = nullptr;  // pixel index by row inside a page
        uint32_t frameBase = 0, depthBase = 0, frameStep = 0, depthStep = 0; // first pixel, pixels per page row
        uint32_t frameRowShift = 0, depthRowShift = 0;
        bool frame16 = false, depth16 = false, frame24 = false, depth24 = false;
        // texture
        Texels tex{};
        struct Level
        {
            uint32_t texBase = 0, texPageStride = 0;
            int32_t andU = 0, orU = 0, loU = 0, hiU = 0, andV = 0, orV = 0, loV = 0, hiV = 0;
        } level[7];
        MipChain mip{};
        bool dither = false;
        int32_t ditherRow[4][8] = {};
        int texKind = 0; // 0 palette, 1 CT32, 2 CT24, 3 CT16
    };

    bool available();
    // The addressing tables as words, for the GPU: targets are 2048 column parts then 64 row parts; textures
    // are one page of pixel indices. Offsets are in words.
    struct TableOffsets
    {
        uint32_t c32, c16, c16s, z32, z16, z16s, t32, t16, t16s, t8, t4;
        uint32_t target(uint32_t psm) const
        {
            switch (psm)
            {
            case GS_PSM_CT16: return c16;
            case GS_PSM_CT16S: return c16s;
            case GS_PSM_Z32: case GS_PSM_Z24: return z32;
            case GS_PSM_Z16: return z16;
            case GS_PSM_Z16S: return z16s;
            default: return c32;
            }
        }
        uint32_t texture(uint32_t psm) const
        {
            switch (psm)
            {
            case GS_PSM_CT16: return t16;
            case GS_PSM_CT16S: return t16s;
            case GS_PSM_T8: return t8;
            case GS_PSM_T4: return t4;
            default: return t32;
            }
        }
    };
    void exportTables(std::vector<uint32_t> &words, TableOffsets &offsets);
    // False when the state needs the reference path.
    bool prepare(Setup &setup, const GSDrawState &state, const uint32_t *clut);

    struct LastPixel // last covered pixel in raster order, for the texture page cache bookkeeping
    {
        int x = 0, y = 0;
        bool any = false;
    };
    struct Rows
    {
        int first, last;
    };
    void triangle(const Setup &setup, uint8_t *vram, const GSVertex *v, const TriangleEdges &edges, int minX, int maxX, Rows rows, LastPixel &last);
    // texU/texV: texel coordinate in the given mip level (before the bilinear half texel) by column from x0 and by row from y0.
    void sprite(const Setup &setup, uint8_t *vram, const GSVertex &v1, int x0, int x1, int y0, Rows rows, const float *texU, const float *texV, int level = 0);
}
#pragma float_control(pop)
