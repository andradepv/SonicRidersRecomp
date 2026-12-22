// Helpers of the code sr_vu1_gen2.h generates. They need the VU rounding set by SrVu1Fast::run():
// round toward zero, denormal operands and results as zero.
#pragma once
#include "sr_vu1_fast.h"

#pragma float_control(precise, on)
#pragma fp_contract(off)

// Infinities and NaNs become +-FLT_MAX; denormals are left to DAZ (arithmetic only).
static __forceinline __m128 vuSemi(__m128 v)
{
    __m128i b = _mm_castps_si128(v);
    b = _mm_min_epi32(b, _mm_set1_epi32(0x7F7FFFFF));
    b = _mm_min_epu32(b, _mm_set1_epi32(static_cast<int>(0xFF7FFFFFu)));
    return _mm_castsi128_ps(b);
}

static __forceinline __m128 vuFtoi(__m128 scaled)
{
    const __m128i i = _mm_cvttps_epi32(scaled);
    const __m128i high = _mm_castps_si128(_mm_cmpge_ps(scaled, _mm_set1_ps(2147483648.0f)));
    return _mm_castsi128_ps(_mm_xor_si128(i, high)); // 0x80000000 -> 0x7FFFFFFF when too large
}

static __forceinline int32_t vuLoad16(const uint8_t *p)
{
    int16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

static __forceinline uint32_t vuClip(__m128 fs, __m128 ft)
{
    const int32_t w = _mm_extract_epi32(_mm_castps_si128(ft), 3);
    const __m128i limit = _mm_set1_epi32((w & 0x7F800000) != 0 ? (w & 0x7FFFFFFF) : 0x007FFFFF);
    const __m128i a = _mm_castps_si128(fs);
    const uint32_t pos = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(a, limit))));
    const uint32_t neg = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_xor_si128(a, _mm_set1_epi32(static_cast<int>(0x80000000u))), limit))));
    return (pos & 1u) | ((neg & 1u) << 1) | ((pos & 2u) << 1) | ((neg & 2u) << 2) | ((pos & 4u) << 2) | ((neg & 4u) << 3);
}

// Q results, already as queueQ() stores them (normalised).
static __forceinline float vuDiv(float num, float den)
{
    if (den == 0.0f)
        return std::signbit(num) != std::signbit(den) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
    return normOp(num / den);
}
static __forceinline float vuSqrt(float v)
{
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(floatOf(bitsOf(v) & 0x7FFFFFFFu))));
}
static __forceinline float vuRsqrt(float num, float rad)
{
    const float den = vuSqrt(rad);
    if (den != 0.0f)
        return normOp(num / den);
    return std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
}

// MAC flags of an FMAC result, the way SrVu1Fast::fmac() derives them.
template <SrVu1Fast::Form F>
__declspec(noinline) static uint32_t macSlow(__m128 left, __m128 right, __m128 acc, uint32_t em)
{
    const __m256d l = _mm256_cvtps_pd(left), r = _mm256_cvtps_pd(right), a = _mm256_cvtps_pd(acc);
    __m256d exact;
    if constexpr (F == SrVu1Fast::FAdd)
        exact = _mm256_add_pd(l, r);
    else if constexpr (F == SrVu1Fast::FSub)
        exact = _mm256_sub_pd(l, r);
    else if constexpr (F == SrVu1Fast::FMadd)
        exact = _mm256_add_pd(a, _mm256_mul_pd(l, r));
    else if constexpr (F == SrVu1Fast::FMsub || F == SrVu1Fast::FOpmsub)
        exact = _mm256_sub_pd(a, _mm256_mul_pd(l, r));
    else
        exact = _mm256_mul_pd(l, r);
    if constexpr (F == SrVu1Fast::FOpmsub || F == SrVu1Fast::FOpmula)
        exact = _mm256_blend_pd(exact, _mm256_setzero_pd(), 0x8);
    const SrVu1Fast::ExactClass k = SrVu1Fast::classify(exact);
    return SrVu1Fast::elemToLane((k.zero | k.under) & em) | (SrVu1Fast::elemToLane(k.neg & em) << 4) | (SrVu1Fast::elemToLane(k.under & em) << 8) |
           (SrVu1Fast::elemToLane(k.over & em) << 12);
}
template <SrVu1Fast::Form F, uint32_t Em>
static __forceinline uint32_t macOf(__m128 result, __m128 left, __m128 right, __m128 acc)
{
    const __m128i a = _mm_and_si128(_mm_castps_si128(result), _mm_set1_epi32(0x7FFFFFFF));
    const __m128i odd = _mm_or_si128(_mm_cmpgt_epi32(_mm_set1_epi32(0x00800000), a), _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7F7FFFFE)));
    if (static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(odd))) & Em)
        return macSlow<F>(left, right, acc, Em);
    return SrVu1Fast::elemToLane(static_cast<uint32_t>(_mm_movemask_ps(result)) & Em) << 4;
}
