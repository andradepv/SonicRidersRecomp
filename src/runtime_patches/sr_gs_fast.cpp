// See sr_gs_fast.h. Compiled with /arch:AVX2; callers check available() first.
#include "sr_gs_fast.h"
#include "runtime/gs/ps2_gs_common.h"
#include "runtime/gs/ps2_gs_memory.h"
#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <intrin.h>
#include <memory>

#pragma float_control(precise, on)
#pragma fp_contract(off)
#define SR_INLINE __forceinline

namespace SrGsFast
{
    namespace
    {
        constexpr uint32_t kVram = 4u << 20;

        struct TargetTables
        {
            uint32_t x[2048 + 16];
            int32_t y[64];
        };
        struct Tables
        {
            TargetTables c32, z32, c16, c16s, z16, z16s;
            uint16_t t32[32 * 64], t16[64 * 64], t16s[64 * 64], t8[64 * 128 + 1], t4[128 * 128 + 1];
            bool ok = true;
        };

        // Swizzle tables, taken from the reference addressing so both agree by construction. Target tables
        // rely on a pixel's offset being a column part plus a row part, which is checked here.
        const Tables &tables()
        {
            static const std::unique_ptr<Tables> t = []()
            {
                auto p = std::make_unique<Tables>();
                auto target = [&](TargetTables &out, uint32_t psm, uint32_t pageRows, uint32_t bytes)
                {
                    const GSMem::PixelOffsetFn fn = GSMem::TargetPixelOffset(psm);
                    if (!fn)
                    {
                        p->ok = false;
                        return;
                    }
                    auto at = [&](uint32_t x, uint32_t y) { return static_cast<int32_t>(fn(0u, 32u, x, y) / bytes); };
                    for (uint32_t x = 0; x < 2048u + 16u; ++x)
                        out.x[x] = static_cast<uint32_t>(at(x % 2048u, 0u)) + (x / 2048u) * 32u * 64u * pageRows;
                    for (uint32_t y = 0; y < 64u; ++y)
                        out.y[y] = y < pageRows ? at(0u, y) - at(0u, 0u) : 0;
                    for (uint32_t y = 0; y < pageRows; ++y)
                        for (uint32_t x = 0; x < 2048u; ++x)
                            p->ok = p->ok && static_cast<int32_t>(out.x[x]) + out.y[y] == at(x, y);
                };
                target(p->c32, GS_PSM_CT32, 32u, 4u);
                target(p->z32, GS_PSM_Z32, 32u, 4u);
                target(p->c16, GS_PSM_CT16, 64u, 2u);
                target(p->c16s, GS_PSM_CT16S, 64u, 2u);
                target(p->z16, GS_PSM_Z16, 64u, 2u);
                target(p->z16s, GS_PSM_Z16S, 64u, 2u);
                for (uint32_t y = 0; y < 32u; ++y)
                    for (uint32_t x = 0; x < 64u; ++x)
                        p->t32[y * 64u + x] = static_cast<uint16_t>(p->c32.x[x] + p->c32.y[y]);
                for (uint32_t y = 0; y < 64u; ++y)
                    for (uint32_t x = 0; x < 64u; ++x)
                    {
                        p->t16[y * 64u + x] = static_cast<uint16_t>(p->c16.x[x] + p->c16.y[y]);
                        p->t16s[y * 64u + x] = static_cast<uint16_t>(p->c16s.x[x] + p->c16s.y[y]);
                    }
                // T8/T4 have no offset function: find each pixel by writing it into a scratch page.
                std::unique_ptr<uint8_t[]> scratch(new uint8_t[kVram]());
                auto findNonZero = [&]() -> uint32_t
                {
                    for (uint32_t i = 0; i < 8192u; i += 32u)
                    {
                        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(scratch.get() + i));
                        if (_mm256_testz_si256(v, v))
                            continue;
                        const uint32_t m = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, _mm256_setzero_si256())));
                        return i + static_cast<uint32_t>(std::countr_one(m));
                    }
                    p->ok = false;
                    return 0u;
                };
                for (uint32_t y = 0; y < 64u; ++y)
                    for (uint32_t x = 0; x < 128u; ++x)
                    {
                        GSMem::WriteP8(scratch.get(), 0u, 2u, x, y, 0xFFu);
                        const uint32_t at = findNonZero();
                        scratch[at] = 0u;
                        p->t8[y * 128u + x] = static_cast<uint16_t>(at);
                    }
                for (uint32_t y = 0; y < 128u; ++y)
                    for (uint32_t x = 0; x < 128u; ++x)
                    {
                        GSMem::WriteP4(scratch.get(), 0u, 2u, x, y, 0xFu);
                        const uint32_t at = findNonZero();
                        p->t4[y * 128u + x] = static_cast<uint16_t>(at * 2u + (scratch[at] == 0xF0u ? 1u : 0u));
                        scratch[at] = 0u;
                    }
                return p;
            }();
            return *t;
        }

        SR_INLINE __m256i set1(uint32_t v) { return _mm256_set1_epi32(static_cast<int>(v)); }
        SR_INLINE __m128i count(uint32_t v) { return _mm_cvtsi32_si128(static_cast<int>(v)); }
        SR_INLINE __m256i clamp255(__m256i v) { return _mm256_min_epi32(_mm256_max_epi32(v, _mm256_setzero_si256()), set1(255u)); }

        // pix are pixel indices of a 16-bit or 32-bit format.
        SR_INLINE __m256i read16(const uint8_t *vram, __m256i pix)
        {
            const __m256i dw = _mm256_and_si256(_mm256_srli_epi32(pix, 1), set1(kVram / 4u - 1u));
            const __m256i sh = _mm256_slli_epi32(_mm256_and_si256(pix, set1(1u)), 4);
            return _mm256_and_si256(_mm256_srlv_epi32(_mm256_i32gather_epi32(reinterpret_cast<const int *>(vram), dw, 4), sh), set1(0xFFFFu));
        }
        SR_INLINE __m256i read32(const uint8_t *vram, __m256i pix)
        {
            return _mm256_i32gather_epi32(reinterpret_cast<const int *>(vram), _mm256_and_si256(pix, set1(kVram / 4u - 1u)), 4);
        }
        SR_INLINE __m256i expand5551(__m256i c)
        {
            const __m256i r = _mm256_slli_epi32(_mm256_and_si256(c, set1(0x1Fu)), 3);
            const __m256i g = _mm256_slli_epi32(_mm256_and_si256(c, set1(0x3E0u)), 6);
            const __m256i b = _mm256_slli_epi32(_mm256_and_si256(c, set1(0x7C00u)), 9);
            const __m256i a = _mm256_slli_epi32(_mm256_and_si256(c, set1(0x8000u)), 16);
            return _mm256_or_si256(_mm256_or_si256(r, g), _mm256_or_si256(b, a));
        }

        template <int Kind>
        SR_INLINE __m256i texel(const Setup &s, const Setup::Level &l, const uint8_t *vram, __m256i u, __m256i v)
        {
            const Texels &t = s.tex;
            const __m256i sx = _mm256_and_si256(u, set1((1u << t.shiftX) - 1u));
            const __m256i sy = _mm256_and_si256(v, set1((1u << t.shiftY) - 1u));
            const __m256i idx = _mm256_or_si256(_mm256_sll_epi32(sy, count(t.shiftX)), sx);
            const __m256i in = _mm256_and_si256(_mm256_i32gather_epi32(reinterpret_cast<const int *>(t.table), idx, 2), set1(0xFFFFu));
            const __m256i pageRow = _mm256_mullo_epi32(_mm256_srl_epi32(v, count(t.shiftY)), set1(l.texPageStride));
            const __m256i pageCol = _mm256_srl_epi32(u, count(t.shiftX));
            const __m256i pix = _mm256_add_epi32(_mm256_add_epi32(in, set1(l.texBase)), _mm256_sll_epi32(_mm256_add_epi32(pageRow, pageCol), count(t.shiftX + t.shiftY)));
            const uint32_t per = 5u - t.bitsLog2;
            const __m256i dw = _mm256_and_si256(_mm256_srl_epi32(pix, count(per)), set1(kVram / 4u - 1u));
            __m256i raw = _mm256_i32gather_epi32(reinterpret_cast<const int *>(vram), dw, 4);
            if constexpr (Kind == 1)
                return raw;
            else if constexpr (Kind == 0)
            {
                const __m256i sh = _mm256_add_epi32(_mm256_sll_epi32(_mm256_and_si256(pix, set1((1u << per) - 1u)), count(t.bitsLog2)), set1(t.bitOffset));
                raw = _mm256_and_si256(_mm256_srlv_epi32(raw, sh), set1(t.valueMask));
                return _mm256_i32gather_epi32(reinterpret_cast<const int *>(s.clut), raw, 4);
            }
            else
            {
                const __m256i ta0 = set1(static_cast<uint32_t>(s.state.texa.ta0) << 24);
                const __m256i aem = s.state.texa.aem ? _mm256_set1_epi32(-1) : _mm256_setzero_si256();
                __m256i rgb, high = _mm256_setzero_si256();
                if constexpr (Kind == 2)
                    rgb = _mm256_and_si256(raw, set1(0xFFFFFFu));
                else
                {
                    const __m256i c = expand5551(_mm256_srlv_epi32(raw, _mm256_slli_epi32(_mm256_and_si256(pix, set1(1u)), 4)));
                    rgb = _mm256_and_si256(c, set1(0xFFFFFFu));
                    high = _mm256_srai_epi32(c, 31);
                }
                const __m256i transparent = _mm256_and_si256(aem, _mm256_cmpeq_epi32(rgb, _mm256_setzero_si256()));
                const __m256i low = _mm256_andnot_si256(transparent, ta0);
                return _mm256_or_si256(rgb, _mm256_blendv_epi8(low, set1(static_cast<uint32_t>(s.state.texa.ta1) << 24), high));
            }
        }

        SR_INLINE __m256i wrap(__m256i c, int32_t andM, int32_t orM, int32_t lo, int32_t hi)
        {
            c = _mm256_or_si256(_mm256_and_si256(c, _mm256_set1_epi32(andM)), _mm256_set1_epi32(orM));
            return _mm256_min_epi32(_mm256_max_epi32(c, _mm256_set1_epi32(lo)), _mm256_set1_epi32(hi));
        }

        struct Color
        {
            __m256i r, g, b, a;
        };

        SR_INLINE Color unpack(__m256i c)
        {
            const __m256i m = set1(0xFFu);
            return {_mm256_and_si256(c, m), _mm256_and_si256(_mm256_srli_epi32(c, 8), m), _mm256_and_si256(_mm256_srli_epi32(c, 16), m), _mm256_srli_epi32(c, 24)};
        }

        // Four texels weighted as lerpChannel does: weights of 4 bits, each step truncated.
        SR_INLINE __m256i mix(__m256i a, __m256i b, __m256i f) { return _mm256_add_epi32(a, _mm256_srai_epi32(_mm256_madd_epi16(_mm256_sub_epi32(b, a), f), 4)); }
        SR_INLINE __m256i lerp(__m256i c00, __m256i c10, __m256i c01, __m256i c11, __m256i fx, __m256i fy) { return mix(mix(c00, c10, fx), mix(c01, c11, fx), fy); }

        template <int Kind>
        SR_INLINE Color sample(const Setup &s, const Setup::Level &l, const uint8_t *vram, __m256 tu, __m256 tv)
        {
            if (!s.state.linearFilter)
                return unpack(texel<Kind>(s, l, vram, wrap(_mm256_cvttps_epi32(tu), l.andU, l.orU, l.loU, l.hiU), wrap(_mm256_cvttps_epi32(tv), l.andV, l.orV, l.loV, l.hiV)));
            const __m256 half = _mm256_set1_ps(0.5f);
            tu = _mm256_sub_ps(tu, half);
            tv = _mm256_sub_ps(tv, half);
            const __m256i u0 = _mm256_cvttps_epi32(_mm256_floor_ps(tu)), v0 = _mm256_cvttps_epi32(_mm256_floor_ps(tv));
            const __m256 sixteen = _mm256_set1_ps(16.0f);
            const __m256i fx = _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_sub_ps(tu, _mm256_cvtepi32_ps(u0)), sixteen)), fy = _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_sub_ps(tv, _mm256_cvtepi32_ps(v0)), sixteen));
            const __m256i one = set1(1u);
            const __m256i wu0 = wrap(u0, l.andU, l.orU, l.loU, l.hiU), wu1 = wrap(_mm256_add_epi32(u0, one), l.andU, l.orU, l.loU, l.hiU);
            const __m256i wv0 = wrap(v0, l.andV, l.orV, l.loV, l.hiV), wv1 = wrap(_mm256_add_epi32(v0, one), l.andV, l.orV, l.loV, l.hiV);
            const Color a = unpack(texel<Kind>(s, l, vram, wu0, wv0)), b = unpack(texel<Kind>(s, l, vram, wu1, wv0));
            const Color c = unpack(texel<Kind>(s, l, vram, wu0, wv1)), d = unpack(texel<Kind>(s, l, vram, wu1, wv1));
            return {lerp(a.r, b.r, c.r, d.r, fx, fy), lerp(a.g, b.g, c.g, d.g, fx, fy), lerp(a.b, b.b, c.b, d.b, fx, fy), lerp(a.a, b.a, c.a, d.a, fx, fy)};
        }
        SR_INLINE Color sampleAny(const Setup &s, const Setup::Level &l, const uint8_t *vram, __m256 tu, __m256 tv)
        {
            switch (s.texKind)
            {
            case 0: return sample<0>(s, l, vram, tu, tv);
            case 1: return sample<1>(s, l, vram, tu, tv);
            case 2: return sample<2>(s, l, vram, tu, tv);
            default: return sample<3>(s, l, vram, tu, tv);
            }
        }

        // Eight pixels with their own mip levels; tu and tv are level 0 coordinates.
        SR_INLINE Color sampleMip(const Setup &s, const uint8_t *vram, __m256 tu, __m256 tv, __m256 q, __m256i alive)
        {
            const __m256 mag = _mm256_andnot_ps(_mm256_set1_ps(-0.0f), q);
            __m256i level = _mm256_setzero_si256();
            for (int n = 1; n <= s.mip.levels; ++n)
                level = _mm256_sub_epi32(level, _mm256_castps_si256(_mm256_cmp_ps(mag, _mm256_set1_ps(s.mip.limit[n]), _CMP_LE_OQ)));
            Color out{};
            uint32_t left = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(alive)));
            alignas(32) int32_t lanes[8];
            _mm256_store_si256(reinterpret_cast<__m256i *>(lanes), level);
            for (bool first = true; left != 0u; first = false)
            {
                const int n = lanes[std::countr_zero(left)];
                const __m256i here = _mm256_cmpeq_epi32(level, _mm256_set1_epi32(n));
                left &= ~static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(here)));
                const __m256 scale = _mm256_set1_ps(1.0f / static_cast<float>(1 << n));
                const Color c = sampleAny(s, s.level[n], vram, _mm256_mul_ps(tu, scale), _mm256_mul_ps(tv, scale));
                if (first)
                    out = c;
                else
                    out = {_mm256_blendv_epi8(out.r, c.r, here), _mm256_blendv_epi8(out.g, c.g, here), _mm256_blendv_epi8(out.b, c.b, here), _mm256_blendv_epi8(out.a, c.a, here)};
            }
            return out;
        }

        SR_INLINE __m256i mul8(__m256i a, __m256i b) { return _mm256_madd_epi16(a, b); } // |a| < 2^15, 0 <= b < 2^15

        SR_INLINE Color combine(const GSTex0Reg &tex, const Color &v, const Color &t)
        {
            const __m256i m255 = set1(255u);
            auto mod = [&](__m256i x, __m256i y) { return _mm256_min_epi32(_mm256_srli_epi32(mul8(x, y), 7), m255); };
            auto high = [&](__m256i x, __m256i y) { return _mm256_min_epi32(_mm256_add_epi32(_mm256_srli_epi32(mul8(x, y), 7), v.a), m255); };
            const bool tcc = tex.tcc != 0u;
            switch (tex.tfx)
            {
            case 0: return {mod(t.r, v.r), mod(t.g, v.g), mod(t.b, v.b), tcc ? mod(t.a, v.a) : v.a};
            case 2: return {high(t.r, v.r), high(t.g, v.g), high(t.b, v.b), tcc ? _mm256_min_epi32(_mm256_add_epi32(t.a, v.a), m255) : v.a};
            case 3: return {high(t.r, v.r), high(t.g, v.g), high(t.b, v.b), tcc ? t.a : v.a};
            default: return {t.r, t.g, t.b, tcc ? t.a : v.a};
            }
        }

        struct Row // one row's addressing
        {
            __m256i frame, depth, dither;
        };
        SR_INLINE Row rowOf(const Setup &s, int y)
        {
            const uint32_t uy = static_cast<uint32_t>(y);
            const uint32_t f = s.frameBase + (uy >> s.frameRowShift) * s.frameStep + static_cast<uint32_t>(s.frameY[uy & ((1u << s.frameRowShift) - 1u)]);
            const uint32_t z = s.depthBase + (uy >> s.depthRowShift) * s.depthStep + static_cast<uint32_t>(s.depthY[uy & ((1u << s.depthRowShift) - 1u)]);
            return {set1(f), set1(z), _mm256_loadu_si256(reinterpret_cast<const __m256i *>(s.ditherRow[uy & 3u]))};
        }

        // Depth test for eight pixels: the lanes of cover that pass.
        SR_INLINE __m256i depthTest(const Setup &s, const uint8_t *vram, const Row &row, int x, __m256i z, __m256i cover, __m256i &zpix)
        {
            const uint32_t ztst = static_cast<uint32_t>((s.state.context.test >> 17) & 3u);
            zpix = _mm256_add_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i *>(s.depthX + x)), row.depth);
            if (ztst == 0u)
                return _mm256_setzero_si256();
            if (ztst == 1u)
                return cover;
            __m256i zraw = s.depth16 ? read16(vram, zpix) : read32(vram, zpix);
            if (s.depth24)
                zraw = _mm256_and_si256(zraw, set1(0xFFFFFFu));
            const __m256i ge = _mm256_cmpeq_epi32(_mm256_max_epu32(z, zraw), z);
            const __m256i pass = ztst == 2u ? ge : _mm256_andnot_si256(_mm256_cmpeq_epi32(z, zraw), ge);
            return _mm256_and_si256(cover, pass);
        }

        SR_INLINE void store(uint8_t *vram, __m256i pix, __m256i value, __m256i lanes, bool half)
        {
            uint32_t mask = static_cast<uint32_t>(_mm256_movemask_ps(_mm256_castsi256_ps(lanes)));
            if (!mask)
                return;
            alignas(32) uint32_t addr[8], word[8];
            _mm256_store_si256(reinterpret_cast<__m256i *>(addr), pix);
            _mm256_store_si256(reinterpret_cast<__m256i *>(word), value);
            for (; mask; mask &= mask - 1u)
            {
                const uint32_t i = static_cast<uint32_t>(std::countr_zero(mask));
                if (half)
                {
                    const uint16_t v = static_cast<uint16_t>(word[i]);
                    std::memcpy(vram + ((addr[i] * 2u) & (kVram - 2u)), &v, 2);
                }
                else
                    std::memcpy(vram + ((addr[i] * 4u) & (kVram - 4u)), &word[i], 4);
            }
        }

        // Everything after texturing: fog, alpha and destination alpha tests, blending, masks and stores.
        SR_INLINE void output(const Setup &s, uint8_t *vram, const Row &row, int x, __m256i alive, Color c, __m256i fog, __m256i z, __m256i zpix)
        {
            const GSDrawState &state = s.state;
            const GSContext &ctx = state.context;
            const __m256i ones = _mm256_set1_epi32(-1);
            if (state.prim.fge)
            {
                auto apply = [&](__m256i in, uint8_t fc) { return _mm256_add_epi32(set1(fc), _mm256_srai_epi32(mul8(_mm256_sub_epi32(in, set1(fc)), fog), 8)); };
                c.r = apply(c.r, state.fogR);
                c.g = apply(c.g, state.fogG);
                c.b = apply(c.b, state.fogB);
            }
            __m256i wRgb = alive, wAlpha = alive, wDepth = alive;
            const uint64_t test = ctx.test;
            if (test & 1u)
            {
                const __m256i ref = set1(static_cast<uint32_t>((test >> 4) & 0xFFu));
                __m256i pass = ones;
                switch ((test >> 1) & 7u)
                {
                case 0: pass = _mm256_setzero_si256(); break;
                case 1: break;
                case 2: pass = _mm256_cmpgt_epi32(ref, c.a); break;
                case 3: pass = _mm256_xor_si256(_mm256_cmpgt_epi32(c.a, ref), ones); break;
                case 4: pass = _mm256_cmpeq_epi32(c.a, ref); break;
                case 5: pass = _mm256_xor_si256(_mm256_cmpgt_epi32(ref, c.a), ones); break;
                case 6: pass = _mm256_cmpgt_epi32(c.a, ref); break;
                case 7: pass = _mm256_xor_si256(_mm256_cmpeq_epi32(c.a, ref), ones); break;
                }
                const __m256i ok = _mm256_and_si256(alive, pass);
                switch ((test >> 12) & 3u)
                {
                case 1: wDepth = ok; break;
                case 2: wRgb = wAlpha = ok; break;
                case 3:
                    wDepth = ok;
                    if (ctx.frame.psm == GS_PSM_CT32)
                        wAlpha = ok;
                    break;
                default: wRgb = wAlpha = wDepth = ok; break;
                }
                if (_mm256_testz_si256(_mm256_or_si256(wRgb, wDepth), _mm256_or_si256(wRgb, wDepth)))
                    return;
            }
            const __m256i fpix = _mm256_add_epi32(_mm256_loadu_si256(reinterpret_cast<const __m256i *>(s.frameX + x)), row.frame);
            const bool date = ((test >> 14) & 1u) != 0u && !s.frame24;
            const bool splitAlpha = !s.frame16 && !s.frame24; // RGB_ONLY keeps the destination alpha
            const bool needsDest = date || ctx.frame.fbmsk != 0u || state.prim.abe || s.frame24 || splitAlpha;
            __m256i raw = _mm256_setzero_si256(), dest = raw;
            if (needsDest)
            {
                raw = s.frame16 ? read16(vram, fpix) : read32(vram, fpix);
                dest = s.frame16 ? expand5551(raw) : s.frame24 ? _mm256_or_si256(_mm256_and_si256(raw, set1(0xFFFFFFu)), set1(0x80000000u)) : raw;
            }
            if (date)
            {
                const __m256i bit = _mm256_srai_epi32(s.frame16 ? _mm256_slli_epi32(raw, 16) : raw, 31);
                const __m256i ok = ((test >> 15) & 1u) ? bit : _mm256_xor_si256(bit, ones);
                wRgb = _mm256_and_si256(wRgb, ok);
                wAlpha = _mm256_and_si256(wAlpha, ok);
                wDepth = _mm256_and_si256(wDepth, ok);
            }
            if (state.prim.abe)
            {
                const uint64_t alpha = ctx.alpha;
                const Color d = unpack(dest);
                const uint32_t asel = alpha & 3u, bsel = (alpha >> 2) & 3u, csel = (alpha >> 4) & 3u, dsel = (alpha >> 6) & 3u;
                const __m256i ca = csel == 0u ? c.a : csel == 1u ? d.a : set1(static_cast<uint32_t>((alpha >> 32) & 0xFFu));
                auto pick = [](uint32_t sel, __m256i cs, __m256i cd) { return sel == 0u ? cs : sel == 1u ? cd : _mm256_setzero_si256(); };
                const __m256i keep = state.pabe ? _mm256_cmpgt_epi32(set1(0x80u), c.a) : _mm256_setzero_si256();
                auto blend = [&](__m256i cs, __m256i cd)
                {
                    const __m256i diff = _mm256_sub_epi32(pick(asel, cs, cd), pick(bsel, cs, cd));
                    const __m256i v = clamp255(_mm256_add_epi32(_mm256_srai_epi32(mul8(diff, ca), 7), pick(dsel, cs, cd)));
                    return _mm256_blendv_epi8(v, cs, keep);
                };
                c.r = blend(c.r, d.r);
                c.g = blend(c.g, d.g);
                c.b = blend(c.b, d.b);
            }
            if (s.dither)
            {
                c.r = clamp255(_mm256_add_epi32(c.r, row.dither));
                c.g = clamp255(_mm256_add_epi32(c.g, row.dither));
                c.b = clamp255(_mm256_add_epi32(c.b, row.dither));
            }
            if ((ctx.fba & 1u) != 0u && !s.frame24)
                c.a = _mm256_or_si256(c.a, _mm256_and_si256(wAlpha, set1(0x80u)));
            __m256i pixel = _mm256_or_si256(_mm256_or_si256(c.r, _mm256_slli_epi32(c.g, 8)), _mm256_or_si256(_mm256_slli_epi32(c.b, 16), _mm256_slli_epi32(c.a, 24)));
            if (ctx.frame.fbmsk != 0u)
                pixel = _mm256_or_si256(_mm256_andnot_si256(set1(ctx.frame.fbmsk), pixel), _mm256_and_si256(dest, set1(ctx.frame.fbmsk)));
            if (splitAlpha)
                pixel = _mm256_blendv_epi8(pixel, dest, _mm256_andnot_si256(wAlpha, set1(0xFF000000u)));
            if (s.frame16)
            {
                const __m256i r = _mm256_and_si256(_mm256_srli_epi32(pixel, 3), set1(0x1Fu)), g = _mm256_and_si256(_mm256_srli_epi32(pixel, 6), set1(0x3E0u));
                const __m256i b = _mm256_and_si256(_mm256_srli_epi32(pixel, 9), set1(0x7C00u)), a = _mm256_and_si256(_mm256_srli_epi32(pixel, 16), set1(0x8000u));
                pixel = _mm256_or_si256(_mm256_or_si256(r, g), _mm256_or_si256(b, a));
            }
            else if (s.frame24)
                pixel = _mm256_or_si256(_mm256_and_si256(pixel, set1(0xFFFFFFu)), _mm256_and_si256(raw, set1(0xFF000000u)));
            store(vram, fpix, pixel, _mm256_or_si256(wRgb, wAlpha), s.frame16);
            if (ctx.zbuf.zmask)
                return;
            if (s.depth24)
                z = _mm256_or_si256(_mm256_and_si256(z, set1(0xFFFFFFu)), _mm256_and_si256(read32(vram, zpix), set1(0xFF000000u)));
            store(vram, zpix, z, wDepth, s.depth16);
        }

        // static_cast<uint32_t>(double) for four lanes: truncate, then read the low mantissa bits.
        SR_INLINE __m128i toU32(__m256d v)
        {
            const __m256d t = _mm256_add_pd(_mm256_round_pd(v, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC), _mm256_set1_pd(6755399441055744.0));
            const __m256i i = _mm256_permutevar8x32_epi32(_mm256_castpd_si256(t), _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6));
            return _mm256_castsi256_si128(i);
        }

        const TargetTables *targetTables(uint32_t psm, bool &half, bool &rgb24)
        {
            const Tables &t = tables();
            half = rgb24 = false;
            switch (psm)
            {
            case GS_PSM_CT24: rgb24 = true; return &t.c32;
            case GS_PSM_CT32: return &t.c32;
            case GS_PSM_Z24: rgb24 = true; return &t.z32;
            case GS_PSM_Z32: return &t.z32;
            case GS_PSM_CT16: half = true; return &t.c16;
            case GS_PSM_CT16S: half = true; return &t.c16s;
            case GS_PSM_Z16: half = true; return &t.z16;
            case GS_PSM_Z16S: half = true; return &t.z16s;
            default: return nullptr;
            }
        }

        void wrapConstants(uint32_t mode, int size, int lo, int hi, int32_t &andM, int32_t &orM, int32_t &cl, int32_t &ch)
        {
            andM = -1;
            orM = 0;
            cl = INT_MIN;
            ch = INT_MAX;
            switch (mode)
            {
            case 0: andM = size - 1; break;
            case 1: cl = 0; ch = size - 1; break;
            case 2: cl = lo; ch = hi; break;
            default: andM = lo; orM = hi; break;
            }
        }
    }

    bool available()
    {
        static const bool ok = []()
        {
            if (const char *v = std::getenv("SR_GS_FAST"); v && v[0] == '0')
                return false;
            int r[4];
            __cpuid(r, 0);
            if (r[0] < 7)
                return false;
            __cpuid(r, 1);
            if ((r[2] & (1 << 27)) == 0 || (_xgetbv(0) & 6u) != 6u)
                return false;
            __cpuidex(r, 7, 0);
            return (r[1] & (1 << 5)) != 0 && tables().ok;
        }();
        return ok;
    }

    void exportTables(std::vector<uint32_t> &words, TableOffsets &o)
    {
        const Tables &t = tables();
        words.clear();
        auto target = [&](const TargetTables &tt)
        {
            const uint32_t at = static_cast<uint32_t>(words.size());
            words.insert(words.end(), tt.x, tt.x + 2048);
            for (const int32_t y : tt.y)
                words.push_back(static_cast<uint32_t>(y));
            return at;
        };
        auto texture = [&](const uint16_t *from, uint32_t count)
        {
            const uint32_t at = static_cast<uint32_t>(words.size());
            words.insert(words.end(), from, from + count);
            return at;
        };
        o.c32 = target(t.c32);
        o.c16 = target(t.c16);
        o.c16s = target(t.c16s);
        o.z32 = target(t.z32);
        o.z16 = target(t.z16);
        o.z16s = target(t.z16s);
        o.t32 = texture(t.t32, 32u * 64u);
        o.t16 = texture(t.t16, 64u * 64u);
        o.t16s = texture(t.t16s, 64u * 64u);
        o.t8 = texture(t.t8, 64u * 128u);
        o.t4 = texture(t.t4, 128u * 128u);
    }

    bool prepare(Setup &s, const GSDrawState &state, const uint32_t *clut)
    {
        if (s.valid && s.clut == clut && std::memcmp(&s.state, &state, sizeof(state)) == 0)
            return s.supported;
        std::memcpy(static_cast<void *>(&s.state), &state, sizeof(state));
        s.clut = clut;
        s.valid = true;
        s.supported = false;
        const Tables &t = tables();
        const GSContext &ctx = state.context;
        const uint32_t fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
        const TargetTables *frame = targetTables(ctx.frame.psm, s.frame16, s.frame24);
        const TargetTables *depth = targetTables(ctx.zbuf.psm, s.depth16, s.depth24);
        if (!frame || !depth || ctx.scissor.x1 >= 2048u)
            return false;
        auto place = [&](const TargetTables *tt, bool half, uint32_t pageBase, const uint32_t *&x, const int32_t *&y, uint32_t &base, uint32_t &step, uint32_t &rowShift)
        {
            const uint32_t pagePixels = half ? 4096u : 2048u;
            const uint32_t block = GSInternal::framePageBaseToBlock(pageBase);
            x = tt->x;
            y = tt->y;
            rowShift = half ? 6u : 5u;
            base = block * (pagePixels / 32u);
            step = fbw * pagePixels;
        };
        place(frame, s.frame16, ctx.frame.fbp, s.frameX, s.frameY, s.frameBase, s.frameStep, s.frameRowShift);
        place(depth, s.depth16, ctx.zbuf.zbp, s.depthX, s.depthY, s.depthBase, s.depthStep, s.depthRowShift);
        s.dither = dithers(state);
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 8; ++x)
                s.ditherRow[y][x] = ditherAt(state.dimx, x, y);
        s.mip = mipChain(state);
        if (state.prim.tme)
        {
            const GSTex0Reg &tex = ctx.tex0;
            Texels &e = s.tex;
            e = {t.t32, 6u, 5u, 5u, 0u, 0xFFFFFFFFu};
            s.texKind = 0;
            uint32_t blockPixels = 64u, strideShift = 0u;
            switch (tex.psm)
            {
            case GS_PSM_CT32: s.texKind = 1; break;
            case GS_PSM_CT24: s.texKind = 2; break;
            case GS_PSM_CT16:
            case GS_PSM_CT16S:
                s.texKind = 3;
                e = {tex.psm == GS_PSM_CT16 ? t.t16 : t.t16s, 6u, 6u, 4u, 0u, 0xFFFFu};
                blockPixels = 128u;
                break;
            case GS_PSM_T8: e = {t.t8, 7u, 6u, 3u, 0u, 0xFFu}; blockPixels = 256u; strideShift = 1u; break;
            case GS_PSM_T4: e = {t.t4, 7u, 7u, 2u, 0u, 0xFu}; blockPixels = 512u; strideShift = 1u; break;
            case GS_PSM_T8H: e.bitOffset = 24u; e.valueMask = 0xFFu; break;
            case GS_PSM_T4HL: e.bitOffset = 24u; e.valueMask = 0xFu; break;
            case GS_PSM_T4HH: e.bitOffset = 28u; e.valueMask = 0xFu; break;
            default: return false;
            }
            if (s.texKind == 0 && !clut)
                return false;
            const uint64_t clamp = ctx.clamp;
            for (int n = 0; n <= s.mip.levels; ++n)
            {
                Setup::Level &l = s.level[n];
                l.texBase = (n == 0 ? tex.tbp0 : s.mip.tbp[n]) * blockPixels;
                l.texPageStride = (n == 0 ? tex.tbw : s.mip.tbw[n]) >> strideShift;
                wrapConstants(clamp & 3u, std::max(state.textureWidth >> n, 1), static_cast<int>((clamp >> 4) & 0x3FFu) >> n, static_cast<int>((clamp >> 14) & 0x3FFu) >> n, l.andU, l.orU, l.loU, l.hiU);
                wrapConstants((clamp >> 2) & 3u, std::max(state.textureHeight >> n, 1), static_cast<int>((clamp >> 24) & 0x3FFu) >> n, static_cast<int>((clamp >> 34) & 0x3FFu) >> n, l.andV, l.orV, l.loV, l.hiV);
            }
        }
        s.supported = true;
        return true;
    }

    void triangle(const Setup &s, uint8_t *vram, const GSVertex *v, const TriangleEdges &edges, int minX, int maxX, Rows rows, LastPixel &last)
    {
        const GSDrawState &state = s.state;
        const GSVertex &v0 = v[0], &v1 = v[1], &v2 = v[2];
        const float ofx = static_cast<float>(state.context.xyoffset.ofx) / 16.0f, ofy = static_cast<float>(state.context.xyoffset.ofy) / 16.0f;
        const float fx0 = v0.x - ofx, fy0 = v0.y - ofy, fx1 = v1.x - ofx, fy1 = v1.y - ofy, fx2 = v2.x - ofx, fy2 = v2.y - ofy;
        const float denom = (fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2);
        const __m256 wind = _mm256_set1_ps(denom < 0.0f ? -1.0f : 1.0f);
        const __m256 inv = _mm256_set1_ps(1.0f / std::fabs(denom));
        const __m256 a0 = _mm256_set1_ps(fy1 - fy2), a1 = _mm256_set1_ps(fy2 - fy0), x2 = _mm256_set1_ps(fx2);
        const __m256 one = _mm256_set1_ps(1.0f);
        const __m256 lane = _mm256_setr_ps(0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f);
        const __m256i laneI = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
        const bool tme = state.prim.tme, iip = state.prim.iip, fst = state.prim.fst, fge = state.prim.fge;

        struct Attr
        {
            __m256 a, b, c;
        };
        auto attr = [](float a, float b, float c) { return Attr{_mm256_set1_ps(a), _mm256_set1_ps(b), _mm256_set1_ps(c)}; };
        const Attr aS = fst ? attr(v0.u, v1.u, v2.u) : attr(v0.s, v1.s, v2.s), aT = fst ? attr(v0.v, v1.v, v2.v) : attr(v0.t, v1.t, v2.t), aQ = attr(v0.q, v1.q, v2.q);
        const Attr aR = attr(v0.r, v1.r, v2.r), aG = attr(v0.g, v1.g, v2.g), aB = attr(v0.b, v1.b, v2.b), aA = attr(v0.a, v1.a, v2.a), aF = attr(v0.fog, v1.fog, v2.fog);
        const __m256d z0 = _mm256_set1_pd(v0.z), z1 = _mm256_set1_pd(v1.z), z2 = _mm256_set1_pd(v2.z);
        const Color flat{set1(v2.r), set1(v2.g), set1(v2.b), set1(v2.a)};
        const __m256 texW = _mm256_set1_ps(static_cast<float>(state.textureWidth)), texH = _mm256_set1_ps(static_cast<float>(state.textureHeight));

        for (int y = rows.first; y <= rows.last; ++y)
        {
            const float py = static_cast<float>(y);
            const float f0 = (fx2 - fx1) * (py - fy2), f1 = (fx0 - fx2) * (py - fy2);
            int from = minX, to = maxX;
            if (!edges.row(y, from, to))
                continue;
            const __m256i lo = _mm256_set1_epi32(from - 1), hi = _mm256_set1_epi32(to + 1);
            const __m256 c0 = _mm256_set1_ps(f0), c1 = _mm256_set1_ps(f1);
            const Row row = rowOf(s, y);
            for (int x = from & ~7; x <= to; x += 8)
            {
                const __m256i xi = _mm256_add_epi32(_mm256_set1_epi32(x), laneI);
                const __m256 dx = _mm256_sub_ps(_mm256_add_ps(_mm256_set1_ps(static_cast<float>(x)), lane), x2);
                const __m256 w0 = _mm256_mul_ps(_mm256_mul_ps(_mm256_add_ps(_mm256_mul_ps(a0, dx), c0), wind), inv);
                const __m256 w1 = _mm256_mul_ps(_mm256_mul_ps(_mm256_add_ps(_mm256_mul_ps(a1, dx), c1), wind), inv);
                const __m256 w2 = _mm256_sub_ps(_mm256_sub_ps(one, w0), w1);
                const __m256i cover = _mm256_and_si256(_mm256_cmpgt_epi32(xi, lo), _mm256_cmpgt_epi32(hi, xi));
                last.any = true;
                last.y = y;
                last.x = to;

                auto zLane = [&](__m128 l0, __m128 l1, __m128 l2)
                {
                    const __m256d z = _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(z0, _mm256_cvtps_pd(l0)), _mm256_mul_pd(z1, _mm256_cvtps_pd(l1))), _mm256_mul_pd(z2, _mm256_cvtps_pd(l2)));
                    return toU32(_mm256_add_pd(z, _mm256_set1_pd(0.5)));
                };
                const __m256i z = _mm256_inserti128_si256(_mm256_castsi128_si256(zLane(_mm256_castps256_ps128(w0), _mm256_castps256_ps128(w1), _mm256_castps256_ps128(w2))),
                                                          zLane(_mm256_extractf128_ps(w0, 1), _mm256_extractf128_ps(w1, 1), _mm256_extractf128_ps(w2, 1)), 1);
                __m256i zpix;
                const __m256i alive = depthTest(s, vram, row, x, z, cover, zpix);
                if (_mm256_testz_si256(alive, alive))
                    continue;

                auto at = [&](const Attr &t) { return _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(t.a, w0), _mm256_mul_ps(t.b, w1)), _mm256_mul_ps(t.c, w2)); };
                auto channel = [&](const Attr &t) { return clamp255(_mm256_cvttps_epi32(_mm256_add_ps(at(t), _mm256_set1_ps(kChannelStep)))); };
                Color c = iip ? Color{channel(aR), channel(aG), channel(aB), channel(aA)} : flat;
                if (tme)
                {
                    __m256 tu, tv, lodQ = one;
                    if (fst)
                    {
                        const __m256 sixteenth = _mm256_set1_ps(1.0f / 16.0f), step = _mm256_set1_ps(kUvStep);
                        tu = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(_mm256_cvttps_epi32(_mm256_add_ps(at(aS), step)), set1(0xFFFFu))), sixteenth);
                        tv = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(_mm256_cvttps_epi32(_mm256_add_ps(at(aT), step)), set1(0xFFFFu))), sixteenth);
                    }
                    else
                    {
                        const __m256 q = at(aQ);
                        lodQ = q;
                        const __m256 mag = _mm256_andnot_ps(_mm256_set1_ps(-0.0f), q);
                        const __m256 invQ = _mm256_div_ps(one, _mm256_blendv_ps(one, q, _mm256_cmp_ps(mag, _mm256_set1_ps(1.0e-8f), _CMP_GT_OQ)));
                        const __m256 step = _mm256_set1_ps(kStStep);
                        tu = _mm256_add_ps(_mm256_mul_ps(_mm256_mul_ps(at(aS), invQ), texW), step);
                        tv = _mm256_add_ps(_mm256_mul_ps(_mm256_mul_ps(at(aT), invQ), texH), step);
                    }
                    c = combine(state.context.tex0, c, s.mip.levels ? sampleMip(s, vram, tu, tv, lodQ, alive) : sampleAny(s, s.level[0], vram, tu, tv));
                }
                output(s, vram, row, x, alive, c, fge ? channel(aF) : _mm256_setzero_si256(), z, zpix);
            }
        }
    }

    void sprite(const Setup &s, uint8_t *vram, const GSVertex &v1, int x0, int x1, int y0, Rows rows, const float *texU, const float *texV, int level)
    {
        const GSDrawState &state = s.state;
        const __m256i laneI = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7), lo = _mm256_set1_epi32(x0 - 1), hi = _mm256_set1_epi32(x1 + 1);
        const Color flat{set1(v1.r), set1(v1.g), set1(v1.b), set1(v1.a)};
        const __m256i z = set1(static_cast<uint32_t>(v1.z)), fog = set1(v1.fog);
        for (int y = rows.first; y <= rows.last; ++y)
        {
            const Row row = rowOf(s, y);
            for (int x = x0 & ~7; x <= x1; x += 8)
            {
                const __m256i xi = _mm256_add_epi32(_mm256_set1_epi32(x), laneI);
                const __m256i cover = _mm256_and_si256(_mm256_cmpgt_epi32(xi, lo), _mm256_cmpgt_epi32(hi, xi));
                __m256i zpix;
                const __m256i alive = depthTest(s, vram, row, x, z, cover, zpix);
                if (_mm256_testz_si256(alive, alive))
                    continue;
                Color c = flat;
                if (state.prim.tme)
                {
                    const int from = std::max(x, x0), to = std::min(x + 7, x1);
                    alignas(32) float u[8] = {};
                    for (int i = from; i <= to; ++i)
                        u[i - x] = texU[i - x0];
                    c = combine(state.context.tex0, c, sampleAny(s, s.level[level], vram, _mm256_load_ps(u), _mm256_set1_ps(texV[y - y0])));
                }
                output(s, vram, row, x, alive, c, fog, z, zpix);
            }
        }
    }
}
