// Sonic Riders patch: the IPU's YCbCr to RGB conversion of one macroblock (16x16 luma, 8x8 Cb and Cr).
// `scalar` is the upstream arithmetic, kept as the reference: tests/core_tests.cpp checks that both agree.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <smmintrin.h>

namespace sr::ipu
{
    // ITU-R BT.601 studio range, in the IPU's 1/128 fixed-point coefficients.
    inline void cscRgb32Scalar(const uint8_t *luma, const uint8_t *cb, const uint8_t *cr, uint32_t th0, uint32_t th1, uint8_t *out)
    {
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
            {
                const int lum = 0x95 * (luma[y * 16 + x] - 16);
                const int u = cb[(y / 2) * 8 + x / 2] - 128;
                const int v = cr[(y / 2) * 8 + x / 2] - 128;
                const int r = std::clamp((lum + 0xCC * v) >> 7, 0, 255);
                const int g = std::clamp((lum - 0x68 * v - 0x32 * u) >> 7, 0, 255);
                const int b = std::clamp((lum + 0x102 * u) >> 7, 0, 255);
                const uint32_t top = static_cast<uint32_t>(std::max(r, std::max(g, b)));
                *out++ = static_cast<uint8_t>(r);
                *out++ = static_cast<uint8_t>(g);
                *out++ = static_cast<uint8_t>(b);
                *out++ = top < th0 ? 0u : (top < th1 ? 0x40u : 0x80u);
            }
    }

    inline void cscRgb32(const uint8_t *luma, const uint8_t *cb, const uint8_t *cr, uint32_t th0, uint32_t th1, uint8_t *out)
    {
        const __m128i zero = _mm_setzero_si128();
        const __m128i t0 = _mm_set1_epi16(static_cast<short>(th0)), t1 = _mm_set1_epi16(static_cast<short>(th1)); // 9 bits
        for (int y = 0; y < 16; ++y, luma += 16)
        {
            const uint8_t *cbRow = cb + (y / 2) * 8, *crRow = cr + (y / 2) * 8;
            for (int x = 0; x < 16; x += 8, out += 32)
            {
                int32_t u4, v4;
                std::memcpy(&u4, cbRow + x / 2, 4);
                std::memcpy(&v4, crRow + x / 2, 4);
                const __m128i u = _mm_sub_epi32(_mm_cvtepu8_epi32(_mm_cvtsi32_si128(u4)), _mm_set1_epi32(128));
                const __m128i v = _mm_sub_epi32(_mm_cvtepu8_epi32(_mm_cvtsi32_si128(v4)), _mm_set1_epi32(128));
                const __m128i ru = _mm_mullo_epi32(v, _mm_set1_epi32(0xCC));
                const __m128i gu = _mm_sub_epi32(zero, _mm_add_epi32(_mm_mullo_epi32(v, _mm_set1_epi32(0x68)), _mm_mullo_epi32(u, _mm_set1_epi32(0x32))));
                const __m128i bu = _mm_mullo_epi32(u, _mm_set1_epi32(0x102));
                const __m128i y8 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(luma + x));
                const auto lum = [](__m128i v32) { return _mm_mullo_epi32(_mm_sub_epi32(v32, _mm_set1_epi32(16)), _mm_set1_epi32(0x95)); };
                const __m128i lo = lum(_mm_cvtepu8_epi32(y8)), hi = lum(_mm_cvtepu8_epi32(_mm_srli_si128(y8, 4)));
                // One chroma sample serves two pixels; the saturating packs are the clamp to 0..255.
                const auto channel = [&](__m128i c)
                {
                    const __m128i a = _mm_srai_epi32(_mm_add_epi32(lo, _mm_unpacklo_epi32(c, c)), 7);
                    const __m128i b = _mm_srai_epi32(_mm_add_epi32(hi, _mm_unpackhi_epi32(c, c)), 7);
                    return _mm_cvtepu8_epi16(_mm_packus_epi16(_mm_packs_epi32(a, b), zero));
                };
                const __m128i r = channel(ru), g = channel(gu), b = channel(bu);
                const __m128i top = _mm_max_epi16(r, _mm_max_epi16(g, b));
                __m128i alpha = _mm_blendv_epi8(_mm_set1_epi16(0x80), _mm_set1_epi16(0x40), _mm_cmplt_epi16(top, t1));
                alpha = _mm_andnot_si128(_mm_cmplt_epi16(top, t0), alpha);
                const __m128i rg = _mm_or_si128(r, _mm_slli_epi16(g, 8)), ba = _mm_or_si128(b, _mm_slli_epi16(alpha, 8));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out), _mm_unpacklo_epi16(rg, ba));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 16), _mm_unpackhi_epi16(rg, ba));
            }
        }
    }
}
