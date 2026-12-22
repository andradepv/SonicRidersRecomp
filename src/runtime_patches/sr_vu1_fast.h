// Shared by sr_vu1_fast.cpp and the ahead-of-time translated VU1 microprograms
// (generated/vu1_aot, produced from the user's own game at runtime, never committed).
#pragma once
// Fast VU1 executor for the Sonic Riders port (added to ps2_runtime by CMakeLists.txt).
//
// The upstream VU1Interpreter models every pipeline cycle by cycle: each result is queued and
// committed later, and every cycle scans all pipeline slots. In a race that costs ~800 host
// cycles per instruction pair and caps the game at 2-3 frames per second.
//
// This executor keeps the same observable model but evaluates it lazily:
//   * stalls use the reference decoder's own usage/latency tables (DecodedInstructionPair) and
//     the same per-lane ready times, so the cycle count matches the reference;
//   * VF/VI/ACC results are written immediately. Every read of a pending register stalls until
//     its ready cycle, so no instruction can observe the difference;
//   * MAC/status/clip flags, Q and P keep their delayed visibility and are committed lazily, in
//     ready-cycle order, only when the cycle passes their ready time;
//   * XGKICK uses the reference's own PATH1 copy routine, advanced only when something could
//     observe it (a store into VU memory, the next XGKICK, or the end of the program).
// The arithmetic is the reference's: operands are normalised the same way, FMAC results are
// computed in float with the reference's double-precision overflow/underflow classification,
// and the elementary-function polynomials are identical.
//
// On by default. SR_VU1_FAST=0 runs the reference interpreter only; SR_VU1_FAST=verify runs both on every
// microprogram start and reports any difference in registers, VU memory or GIF packets.

#include "runtime/ps2_vu1.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <intrin.h>
#include <limits>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace srvu1
{
    constexpr uint8_t laneBit(uint32_t component) { return static_cast<uint8_t>(1u << (3u - component)); }

    inline uint32_t bitsOf(float v)
    {
        uint32_t b;
        std::memcpy(&b, &v, 4);
        return b;
    }
    inline float floatOf(uint32_t b)
    {
        float v;
        std::memcpy(&v, &b, 4);
        return v;
    }

    inline float normOp(float value)
    {
        uint32_t bits = bitsOf(value);
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if (exponent == 0u)
            bits &= 0x80000000u;
        else if (exponent == 0xFFu)
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        return floatOf(bits);
    }

    // normalizeFmacExactResult(): flags Z=1 S=2 U=4 O=8; the float value only changes when the
    // exact result is zero, out of range or below the normal range.
    inline uint8_t classifyExact(float &value, double exact)
    {
        const bool negative = std::signbit(exact);
        const double magnitude = std::fabs(exact);
        uint8_t flags = negative ? 0x2u : 0u;
        const uint32_t sign = negative ? 0x80000000u : 0u;
        if (magnitude == 0.0)
        {
            flags |= 0x1u;
            value = floatOf(sign);
        }
        else if (magnitude > static_cast<double>(std::numeric_limits<float>::max()))
        {
            flags |= 0x8u;
            value = floatOf(sign | 0x7F7FFFFFu);
        }
        else if (magnitude < static_cast<double>(std::numeric_limits<float>::min()))
        {
            flags |= 0x5u;
            value = floatOf(sign);
        }
        return flags;
    }

    inline uint8_t classifyProduct(double exact)
    {
        float ignored = 0.0f;
        return static_cast<uint8_t>(classifyExact(ignored, exact) & 0xFu);
    }

    inline int32_t vuFloatToInt(float value, float scale)
    {
        const double scaled = static_cast<double>(value) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }

    inline float vuEatan(float value)
    {
        constexpr float coefficients[] = {
            0.999999344348907f, -0.333298563957214f, 0.199465364217758f, -0.13085337519646f,
            0.096420042216778f, -0.055909886956215f, 0.021861229091883f, -0.004054057877511f};
        constexpr float quarterPi = 0.785398185253143f;
        const float squared = value * value;
        float polynomial = coefficients[7];
        for (int index = 6; index >= 0; --index)
            polynomial = coefficients[index] + squared * polynomial;
        return quarterPi + value * polynomial;
    }

    inline float vuEsin(float value)
    {
        constexpr float coefficients[] = {1.0f, -0.166666567325592f, 0.008333025500178f,
                                          -0.000198074136279f, 0.000002601886990f};
        const float squared = value * value;
        float polynomial = coefficients[4];
        for (int index = 3; index >= 0; --index)
            polynomial = coefficients[index] + squared * polynomial;
        return value * polynomial;
    }

    inline float vuEexp(float value)
    {
        constexpr float coefficients[] = {0.249998688697815f, 0.031257584691048f, 0.002591371303424f,
                                          0.000171562001924f, 0.000005430199963f, 0.000000690600018f};
        float polynomial = coefficients[5];
        for (int index = 4; index >= 0; --index)
            polynomial = coefficients[index] + value * polynomial;
        polynomial = 1.0f + value * polynomial;
        polynomial *= polynomial;
        polynomial *= polynomial;
        return polynomial != 0.0f ? 1.0f / polynomial : std::numeric_limits<float>::max();
    }

    inline uint8_t destOf(uint32_t i) { return static_cast<uint8_t>((i >> 21) & 0xFu); }
    inline uint8_t ftOf(uint32_t i) { return static_cast<uint8_t>((i >> 16) & 0x1Fu); }
    inline uint8_t fsOf(uint32_t i) { return static_cast<uint8_t>((i >> 11) & 0x1Fu); }
    inline uint8_t fdOf(uint32_t i) { return static_cast<uint8_t>((i >> 6) & 0x1Fu); }
    inline uint8_t vitOf(uint32_t i) { return static_cast<uint8_t>((i >> 16) & 0xFu); }
    inline uint8_t visOf(uint32_t i) { return static_cast<uint8_t>((i >> 11) & 0xFu); }
    inline uint8_t vidOf(uint32_t i) { return static_cast<uint8_t>((i >> 6) & 0xFu); }
    inline int16_t imm11Of(uint32_t i) { return static_cast<int16_t>(static_cast<int32_t>(i << 21) >> 21); }

    inline void applyDest(float *dst, const float *result, uint8_t dest)
    {
        if (dest & 0x8u) dst[0] = result[0];
        if (dest & 0x4u) dst[1] = result[1];
        if (dest & 0x2u) dst[2] = result[2];
        if (dest & 0x1u) dst[3] = result[3];
    }

    // ---- verification support -------------------------------------------------------------
    struct CapturedPackets
    {
        bool active = false;
        bool suppress = false;
        bool discard = false; // replay timing: drop the packets
        std::vector<std::vector<uint8_t>> packets;
    };
    inline CapturedPackets g_capture;
    inline uint64_t g_replayImage = 0; // tests/vu1_replay: hash of the image being replayed (no PS2Memory there)

    inline std::atomic<uint64_t> g_verifiedRuns{0}, g_mismatchRuns{0};

    // SR_VU1_STATS: where the fast executor spends its time (rdtsc per phase).
    struct FastProfile
    {
        uint64_t tsc[6] = {};
        uint64_t pairs = 0, runs = 0;
        uint64_t aotDone = 0, aotHandoff = 0, vuCycles = 0;
        std::unordered_map<uint64_t, uint64_t> handoffAt; // (image hash << 16) ^ pc
        uint64_t lastReport = 0;
    };
    inline FastProfile g_prof;

    // FNV-1a of VU code memory (same as the SR_VU1_STATS image hash in ps2_vu1_core.cpp).
    inline uint64_t hashCode(const uint8_t *code, uint32_t size)
    {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i < size; i += 8)
        {
            uint64_t w;
            std::memcpy(&w, code + i, 8);
            h = (h ^ w) * 1099511628211ull;
        }
        return h;
    }
    inline const bool g_profOn = std::getenv("SR_VU1_STATS") != nullptr;
}

using namespace srvu1;

struct SrVu1Fast
{
    using V = VU1Interpreter;

    enum class Mode
    {
        Off,
        On,
        Verify
    };

    static Mode mode()
    {
        static const Mode m = []
        {
            const char *v = std::getenv("SR_VU1_FAST");
            if (v && std::strcmp(v, "0") == 0)
                return Mode::Off;
            if (v && std::strcmp(v, "verify") == 0)
            {
                std::fprintf(stderr, "[vu1fast] verification mode: fast and reference executors compared on every program\n");
                return Mode::Verify;
            }
            if (v && std::strcmp(v, "1") == 0)
                return Mode::On;
            return Mode::On; // bit-exact against the reference on every program checked (verify mode)
        }();
        return m;
    }

    // ---- delayed-visibility state (flags, Q, P) --------------------------------------------
    struct FlagEntry
    {
        uint64_t ready, issue;
        uint32_t mac, status, extra, clip;
        bool wMac, wStatus, wSticky, wClip;
    };
    struct Pending
    {
        Pending() {} // flags stay uninitialised: programs start 200 thousand times a second
        FlagEntry flags[16];
        uint32_t flagHead = 0, flagCount = 0;
        bool fdivValid = false;
        uint64_t fdivReady = 0;
        float fdivValue = 0.0f;
        uint32_t fdivDi = 0;
        bool efuValid[2] = {false, false};
        uint64_t efuReady[2] = {0, 0};
        float efuValue[2] = {0.0f, 0.0f};
        uint64_t nextDue = std::numeric_limits<uint64_t>::max();
        uint64_t kickCycle = 0; // cycles of PATH1 progress applied so far
    };

    struct Ctx
    {
        V &vu;
        VU1State &st;
        uint8_t *data;
        uint32_t dataSize;
        Pending p;
        uint64_t cyc;
        // Results still in flight between two blocks of sr_vu1_gen2.h code.
        uint32_t pendMac[16], pendClip[16];
        float pendQ;
        bool relaxed; // set by that code: STATUS and exact cycle counts are not kept
    };

    static void recomputeDue(Ctx &c)
    {
        uint64_t next = std::numeric_limits<uint64_t>::max();
        if (c.p.flagCount)
            next = c.p.flags[c.p.flagHead].ready; // FIFO: ready = issue + 4, monotonic
        if (c.p.fdivValid)
            next = std::min(next, c.p.fdivReady);
        for (int k = 0; k < 2; ++k)
            if (c.p.efuValid[k])
                next = std::min(next, c.p.efuReady[k]);
        c.p.nextDue = next;
    }

    static void commitFlag(Ctx &c, const FlagEntry &e)
    {
        VU1State &st = c.st;
        if (e.wMac)
            st.mac = e.mac;
        if (e.wStatus)
        {
            const uint32_t current = e.status & 0xFu;
            st.status = (st.status & 0xFF0u) | current | ((current | e.extra) << 6);
        }
        if (e.wSticky)
            st.status = (st.status & 0x03Fu) | (e.status & 0xFC0u);
        if (e.wClip)
            st.clip = e.clip;
    }

    // Commit everything visible at cycle `upTo`, in the order the reference's per-cycle commits
    // would apply it (by ready cycle; within a cycle flags, then Q, then P).
    static void commitDue(Ctx &c, uint64_t upTo)
    {
        while (c.p.nextDue <= upTo)
        {
            const uint64_t r = c.p.nextDue;
            while (c.p.flagCount && c.p.flags[c.p.flagHead].ready == r)
            {
                commitFlag(c, c.p.flags[c.p.flagHead]);
                c.p.flagHead = (c.p.flagHead + 1u) & 15u;
                --c.p.flagCount;
            }
            if (c.p.fdivValid && c.p.fdivReady == r)
            {
                c.st.q = c.p.fdivValue;
                const uint32_t di = c.p.fdivDi & 0x30u;
                c.st.status = (c.st.status & 0xFCFu) | di | (di << 6);
                c.p.fdivValid = false;
            }
            for (int k = 0; k < 2; ++k)
                if (c.p.efuValid[k] && c.p.efuReady[k] == r)
                {
                    c.st.p = c.p.efuValue[k];
                    c.p.efuValid[k] = false;
                }
            recomputeDue(c);
        }
    }

    static FlagEntry &pushFlag(Ctx &c)
    {
        if (c.p.flagCount == 16u)
            commitDue(c, c.cyc); // translated code defers commits to the pairs that read them
        if (c.p.flagCount == 16u)
        {
            // Cannot happen: 16 entries span at least 8 cycles, so the oldest is visible.
            commitFlag(c, c.p.flags[c.p.flagHead]);
            c.p.flagHead = (c.p.flagHead + 1u) & 15u;
            --c.p.flagCount;
        }
        FlagEntry &e = c.p.flags[(c.p.flagHead + c.p.flagCount) & 15u];
        ++c.p.flagCount;
        e = {};
        e.issue = c.cyc;
        e.ready = c.cyc + V::kFmacLatency;
        if (e.ready < c.p.nextDue)
            c.p.nextDue = e.ready;
        return e;
    }

    template <typename F>
    static void forSameCycleFlags(Ctx &c, F &&fn)
    {
        for (uint32_t k = 0; k < c.p.flagCount; ++k)
        {
            FlagEntry &e = c.p.flags[(c.p.flagHead + k) & 15u];
            if (e.issue == c.cyc)
                fn(e);
        }
    }

    static void queueQ(Ctx &c, float value, uint32_t latency, uint32_t statusDi)
    {
        uint32_t ignored = 0;
        c.p.fdivValid = true;
        c.p.fdivReady = c.cyc + latency;
        c.p.fdivValue = c.vu.normalizeResult(value, ignored);
        c.p.fdivDi = statusDi & 0x30u;
        if (c.p.fdivReady < c.p.nextDue)
            c.p.nextDue = c.p.fdivReady;
    }

    static void queueP(Ctx &c, float value, uint32_t latency)
    {
        uint32_t ignored = 0;
        value = c.vu.normalizeResult(value, ignored);
        for (int k = 0; k < 2; ++k)
            if (!c.p.efuValid[k])
            {
                c.p.efuValid[k] = true;
                c.p.efuReady[k] = c.cyc + latency;
                c.p.efuValue[k] = value;
                c.vu.m_efuResourceReady = c.cyc + (latency > 0u ? latency - 1u : 0u);
                if (c.p.efuReady[k] < c.p.nextDue)
                    c.p.nextDue = c.p.efuReady[k];
                return;
            }
        c.vu.reportReservedInstruction(false, 0xFFFFFFF9u);
    }

    // ---- PATH1 ----------------------------------------------------------------------------
    // One progressXgkick() per cycle, with the middle of each tag's data copied in one go (tags and
    // the packet's end stay in the reference's code).
    static void kickCatchUp(Ctx &c, uint64_t upTo)
    {
        auto &x = c.vu.m_xgkick;
        while (x.active && c.p.kickCycle < upTo)
        {
            if (x.cycleCredit < 2u && x.currentTagEnd > x.copiedBytes + 16u)
            {
                const uint64_t credit = x.cycleCredit + (upTo - c.p.kickCycle);
                const uint32_t qwords = static_cast<uint32_t>(std::min<uint64_t>(credit / 2u, (x.currentTagEnd - x.copiedBytes) / 16u - 1u));
                if (qwords)
                {
                    c.p.kickCycle += 2ull * qwords - x.cycleCredit;
                    x.cycleCredit = 0u;
                    uint32_t left = qwords * 16u;
                    while (left)
                    {
                        const uint32_t from = (x.sourceAddress + x.copiedBytes) % c.dataSize;
                        const uint32_t n = std::min(left, c.dataSize - from);
                        std::memcpy(x.packet.data() + x.copiedBytes, c.data + from, n);
                        x.copiedBytes += n;
                        left -= n;
                    }
                    continue;
                }
            }
            c.vu.progressXgkick();
            ++c.p.kickCycle;
        }
    }
    __declspec(noinline) static void kickBulk(Ctx &c, uint64_t upTo) { kickCatchUp(c, upTo); }
    // Waits for PATH1 to drain, starting at cycle `now`; returns the cycle it was idle.
    __declspec(noinline) static uint64_t kickWait(Ctx &c, uint64_t now)
    {
        kickCatchUp(c, now);
        if (!c.vu.m_xgkick.active)
            return now;
        kickCatchUp(c, std::numeric_limits<uint64_t>::max());
        return c.p.kickCycle;
    }

    static void store(Ctx &c, uint32_t addr, const uint32_t words[4], uint8_t laneMask)
    {
        // The reference commits a store at the next cycle boundary, before PATH1 copies its
        // next qword: bring PATH1 up to this cycle first.
        if (c.vu.m_xgkick.active)
            kickCatchUp(c, c.cyc);
        uint32_t old[4];
        std::memcpy(old, c.data + addr, 16);
        for (uint32_t component = 0; component < 4u; ++component)
            if (laneMask & laneBit(component))
                old[component] = words[component];
        std::memcpy(c.data + addr, old, 16);
    }

    // ---- upper (FMAC) ---------------------------------------------------------------------
    enum Form : uint8_t
    {
        FAdd,
        FSub,
        FMadd,
        FMsub,
        FMul,
        FOpmsub,
        FOpmula
    };
    enum Src : uint8_t
    {
        SBc,
        SQ,
        SI,
        SVt
    };

    // Vectorised FMAC: float results exactly as the reference computes them (separate multiply
    // and add, round-toward-zero set by run()), and the reference's double-precision
    // classification of every lane done at once with AVX. SR_VU1_FAST=verify checks parity.
    static __forceinline __m128 normV(__m128 v)
    {
        const __m128i b = _mm_castps_si128(v);
        const __m128i e = _mm_and_si128(b, _mm_set1_epi32(0x7F800000));
        const __m128i sign = _mm_and_si128(b, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        __m128i r = _mm_blendv_epi8(b, sign, _mm_cmpeq_epi32(e, _mm_setzero_si128()));
        r = _mm_blendv_epi8(r, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF)), _mm_cmpeq_epi32(e, _mm_set1_epi32(0x7F800000)));
        return _mm_castsi128_ps(r);
    }

    // 4-bit element mask (bit k = element k = x,y,z,w) <-> VU lane mask (x = 0x8).
    static inline uint32_t elemToLane(uint32_t m)
    {
        static constexpr uint8_t t[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        return t[m & 15u];
    }
    static inline __m128i elemMask(uint32_t m)
    {
        alignas(16) static const int32_t t[16][4] = {
            {0, 0, 0, 0}, {-1, 0, 0, 0}, {0, -1, 0, 0}, {-1, -1, 0, 0}, {0, 0, -1, 0}, {-1, 0, -1, 0}, {0, -1, -1, 0}, {-1, -1, -1, 0},
            {0, 0, 0, -1}, {-1, 0, 0, -1}, {0, -1, 0, -1}, {-1, -1, 0, -1}, {0, 0, -1, -1}, {-1, 0, -1, -1}, {0, -1, -1, -1}, {-1, -1, -1, -1}};
        return _mm_load_si128(reinterpret_cast<const __m128i *>(t[m & 15u]));
    }

    struct ExactClass
    {
        uint32_t neg, zero, under, over; // element masks
    };
    static inline ExactClass classify(__m256d exact)
    {
        const __m256d mag = _mm256_andnot_pd(_mm256_set1_pd(-0.0), exact);
        ExactClass k;
        k.neg = static_cast<uint32_t>(_mm256_movemask_pd(exact));
        k.zero = static_cast<uint32_t>(_mm256_movemask_pd(_mm256_cmp_pd(mag, _mm256_setzero_pd(), _CMP_EQ_OQ)));
        k.over = static_cast<uint32_t>(_mm256_movemask_pd(_mm256_cmp_pd(mag, _mm256_set1_pd(static_cast<double>(std::numeric_limits<float>::max())), _CMP_GT_OQ)));
        k.under = static_cast<uint32_t>(_mm256_movemask_pd(_mm256_cmp_pd(mag, _mm256_set1_pd(static_cast<double>(std::numeric_limits<float>::min())), _CMP_LT_OQ))) & ~k.zero;
        return k;
    }
    static inline uint32_t stickyFlags(const ExactClass &k, uint32_t em)
    {
        uint32_t f = 0;
        if ((k.zero | k.under) & em) f |= 0x1u;
        if (k.neg & em) f |= 0x2u;
        if (k.under & em) f |= 0x4u;
        if (k.over & em) f |= 0x8u;
        return f;
    }

    static __forceinline void fmac(Ctx &c, uint32_t instr, Form form, Src src, uint8_t bc, bool toAcc, bool productSum)
    {
        VU1State &st = c.st;
        const uint8_t dest = destOf(instr);
        const uint8_t fs = fsOf(instr), ft = ftOf(instr), fd = fdOf(instr);
        const uint32_t em = elemToLane(dest); // the table is its own inverse
        const __m128 vs = normV(_mm_loadu_ps(st.vf[fs]));
        const __m128 vt = normV(_mm_loadu_ps(st.vf[ft]));
        const __m128 acc = normV(_mm_loadu_ps(st.acc));
        __m128 b;
        switch (src)
        {
        case SBc:
        {
            alignas(16) float t[4];
            _mm_store_ps(t, vt);
            b = _mm_set1_ps(t[bc]);
            break;
        }
        case SQ: b = _mm_set1_ps(normOp(st.q)); break;
        case SI: b = _mm_set1_ps(normOp(st.i)); break;
        default: b = vt; break;
        }
        __m128 left = vs, right = b;
        if (form == FOpmsub || form == FOpmula)
        {
            left = _mm_shuffle_ps(vs, vs, _MM_SHUFFLE(3, 0, 2, 1)); // y z x w
            right = _mm_shuffle_ps(vt, vt, _MM_SHUFFLE(3, 1, 0, 2)); // z x y w
        }
        __m128 result;
        switch (form)
        {
        case FAdd: result = _mm_add_ps(vs, b); break;
        case FSub: result = _mm_sub_ps(vs, b); break;
        // The reference (MSVC /fp:fast /arch:AVX2) contracts acc +- a*b into one fused
        // multiply-add; match its single rounding.
        case FMadd: result = _mm_fmadd_ps(left, right, acc); break;
        case FOpmsub:
        case FMsub: result = _mm_fnmadd_ps(left, right, acc); break;
        default: result = _mm_mul_ps(left, right); break; // FMul, FOpmula
        }
        if (form == FOpmsub || form == FOpmula)
            result = _mm_blend_ps(result, _mm_setzero_ps(), 0x8); // w = +0
        if (dest == 0u)
            return;

        // Fast path: when every dest lane of the (round-toward-zero) float result - and of the
        // product for product-sum ops - is a normal number below FLT_MAX, the reference's
        // double-precision classification can only report the sign: the exact value has the
        // same sign, is at least as large (so not below FLT_MIN) and, rounded to double, at
        // most the next float up (so not above FLT_MAX). Nothing is replaced either.
        auto outOfRange = [](__m128 v)
        {
            const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7FFFFFFF));
            const __m128i bad = _mm_or_si128(_mm_cmpgt_epi32(_mm_set1_epi32(0x00800000), a),
                                             _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7F7FFFFE)));
            return static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(bad)));
        };
        const uint32_t emElems = static_cast<uint32_t>(dest & 0x8u ? 1u : 0u) | (dest & 0x4u ? 2u : 0u) | (dest & 0x2u ? 4u : 0u) | (dest & 0x1u ? 8u : 0u);
        __m128 prodF = _mm_setzero_ps();
        if (productSum)
            prodF = _mm_mul_ps(left, right);
        if ((outOfRange(result) & emElems) == 0u && (!productSum || (outOfRange(prodF) & emElems) == 0u))
        {
            const uint32_t neg = static_cast<uint32_t>(_mm_movemask_ps(result)) & emElems;
            FlagEntry &e = pushFlag(c);
            e.mac = elemToLane(neg) << 4;
            e.status = neg ? 0x2u : 0u;
            e.extra = productSum && (static_cast<uint32_t>(_mm_movemask_ps(prodF)) & emElems) ? 0x2u : 0u;
            e.wMac = true;
            e.wStatus = true;
        }
        else
        {
            const __m256d accD = _mm256_cvtps_pd(acc);
            const __m256d prodD = _mm256_mul_pd(_mm256_cvtps_pd(left), _mm256_cvtps_pd(right)); // exact
            __m256d exact;
            switch (form)
            {
            case FAdd: exact = _mm256_add_pd(_mm256_cvtps_pd(vs), _mm256_cvtps_pd(b)); break;
            case FSub: exact = _mm256_sub_pd(_mm256_cvtps_pd(vs), _mm256_cvtps_pd(b)); break;
            case FMadd: exact = _mm256_add_pd(accD, prodD); break;
            case FOpmsub:
            case FMsub: exact = _mm256_sub_pd(accD, prodD); break;
            default: exact = prodD; break;
            }
            if (form == FOpmsub || form == FOpmula)
                exact = _mm256_blend_pd(exact, _mm256_setzero_pd(), 0x8);

            const ExactClass k = classify(exact);
            // Values replaced by the classification (dest lanes only, as the reference).
            const __m128i signBits = elemMask(k.neg);
            const __m128i signWord = _mm_and_si128(signBits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
            __m128i rb = _mm_castps_si128(result);
            rb = _mm_blendv_epi8(rb, signWord, elemMask((k.zero | k.under) & em));
            rb = _mm_blendv_epi8(rb, _mm_or_si128(signWord, _mm_set1_epi32(0x7F7FFFFF)), elemMask(k.over & em));
            result = _mm_castsi128_ps(rb);

            const uint32_t zeroL = elemToLane((k.zero | k.under) & em);
            const uint32_t negL = elemToLane(k.neg & em);
            const uint32_t underL = elemToLane(k.under & em);
            const uint32_t overL = elemToLane(k.over & em);
            uint32_t extra = 0u;
            if (productSum)
                extra = stickyFlags(classify(prodD), em);
            FlagEntry &e = pushFlag(c);
            e.mac = zeroL | (negL << 4) | (underL << 8) | (overL << 12);
            e.status = stickyFlags(k, em);
            e.extra = extra;
            e.wMac = true;
            e.wStatus = true;
        }
        float *dst = toAcc ? st.acc : st.vf[fd];
        const __m128 old = _mm_loadu_ps(dst);
        _mm_storeu_ps(dst, _mm_blendv_ps(old, result, _mm_castsi128_ps(elemMask(em))));
    }

    // FMAC-class upper ops (the ones fmac() runs), for the ahead-of-time translator.
    struct FmacInfo
    {
        Form form;
        Src src;
        uint8_t bc;
        bool toAcc, productSum;
    };
    static bool fmacInfo(uint32_t instr, FmacInfo &f)
    {
        const bool acc = (instr & 0x3Fu) >= 0x3Cu;
        const uint32_t op = acc ? ((instr & 0x3u) | ((instr >> 4) & 0x7Cu)) : (instr & 0x3Fu);
        f.toAcc = acc;
        f.bc = static_cast<uint8_t>(op & 3u);
        f.productSum = false;
        switch (op)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: f.form = FAdd; f.src = SBc; return true;
        case 0x04: case 0x05: case 0x06: case 0x07: f.form = FSub; f.src = SBc; return true;
        case 0x08: case 0x09: case 0x0A: case 0x0B: f.form = FMadd; f.src = SBc; f.productSum = true; return true;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: f.form = FMsub; f.src = SBc; f.productSum = true; return true;
        case 0x18: case 0x19: case 0x1A: case 0x1B: f.form = FMul; f.src = SBc; return true;
        case 0x1C: f.form = FMul; f.src = SQ; break;
        case 0x1E: f.form = FMul; f.src = SI; break;
        case 0x20: f.form = FAdd; f.src = SQ; break;
        case 0x21: f.form = FMadd; f.src = SQ; f.productSum = true; break;
        case 0x22: f.form = FAdd; f.src = SI; break;
        case 0x23: f.form = FMadd; f.src = SI; f.productSum = true; break;
        case 0x24: f.form = FSub; f.src = SQ; break;
        case 0x25: f.form = FMsub; f.src = SQ; f.productSum = true; break;
        case 0x26: f.form = FSub; f.src = SI; break;
        case 0x27: f.form = FMsub; f.src = SI; f.productSum = true; break;
        case 0x28: f.form = FAdd; f.src = SVt; break;
        case 0x29: f.form = FMadd; f.src = SVt; f.productSum = true; break;
        case 0x2A: f.form = FMul; f.src = SVt; break;
        case 0x2C: f.form = FSub; f.src = SVt; break;
        case 0x2D: f.form = FMsub; f.src = SVt; f.productSum = true; break;
        case 0x2E:
            f.src = SVt;
            f.form = acc ? FOpmula : FOpmsub;
            f.productSum = !acc;
            break;
        default:
            return false;
        }
        f.bc = 0;
        return true;
    }
    template <uint32_t I, Form F, Src S, uint8_t B, bool A, bool P>
    static __forceinline void fmacK(Ctx &c) { fmac(c, I, F, S, B, A, P); }

    // Lower op with a constant encoding, for the ahead-of-time translator: the common ops are
    // expanded here (same statements as execLower() with the fields folded), others call it.
    template <uint32_t I>
    static __forceinline void lowerK(Ctx &c)
    {
        constexpr uint32_t hi = (I >> 25) & 0x7Fu;
        constexpr uint8_t dest = static_cast<uint8_t>((I >> 21) & 0xFu);
        constexpr uint8_t ft = static_cast<uint8_t>((I >> 16) & 0x1Fu), fs = static_cast<uint8_t>((I >> 11) & 0x1Fu);
        constexpr uint8_t it = static_cast<uint8_t>((I >> 16) & 0xFu), is = static_cast<uint8_t>((I >> 11) & 0xFu), id = static_cast<uint8_t>((I >> 6) & 0xFu);
        constexpr int16_t imm11 = static_cast<int16_t>(static_cast<int32_t>(I << 21) >> 21);
        constexpr int firstLane = (dest & 0x8) ? 0 : (dest & 0x4) ? 1 : (dest & 0x2) ? 2 : 3;
        constexpr uint32_t f6 = I & 0x3Fu;
        constexpr uint32_t f2 = (I & 0x3u) | ((I >> 4) & 0x7Cu);
        VU1State &st = c.st;
        auto loadQ = [&](uint32_t addr)
        {
            if (addr + 16u <= c.dataSize)
            {
                float t[4];
                std::memcpy(t, c.data + addr, 16);
                applyDest(st.vf[ft], t, dest);
            }
        };
        auto storeQ = [&](uint32_t addr)
        {
            if (addr + 16u <= c.dataSize)
            {
                uint32_t w[4];
                std::memcpy(w, st.vf[fs], 16);
                store(c, addr, w, dest);
            }
        };
        auto relTarget = [&] { return (st.pc + 8u + static_cast<uint32_t>(imm11 * 8)) & c.vu.microAddressMask(); };
        if constexpr (I == 0x00000000u || I == 0x8000033Cu)
            return;
        else if constexpr (hi == 0x00u) // LQ
            loadQ(qwAddr(c, st.vi[is] + imm11));
        else if constexpr (hi == 0x01u) // SQ
            storeQ(qwAddr(c, st.vi[it] + imm11));
        else if constexpr (hi == 0x04u) // ILW
        {
            const uint32_t addr = qwAddr(c, st.vi[is] + imm11);
            if (addr + 16u <= c.dataSize)
            {
                uint32_t v;
                std::memcpy(&v, c.data + addr + firstLane * 4, 4);
                if constexpr (it != 0)
                    st.vi[it] = static_cast<int16_t>(v & 0xFFFFu);
            }
        }
        else if constexpr (hi == 0x05u) // ISW
        {
            const uint32_t addr = qwAddr(c, st.vi[is] + imm11);
            if (addr + 16u <= c.dataSize)
            {
                const uint32_t val = static_cast<uint16_t>(st.vi[it] & 0xFFFF);
                const uint32_t words[4] = {val, val, val, val};
                store(c, addr, words, dest);
            }
        }
        else if constexpr (hi == 0x08u || hi == 0x09u) // IADDIU ISUBIU
        {
            constexpr int16_t imm = static_cast<int16_t>(static_cast<int16_t>(I & 0x7FF) | ((I >> 10) & 0x7800));
            if constexpr (it != 0)
                st.vi[it] = static_cast<int16_t>(hi == 0x08u ? st.vi[is] + imm : st.vi[is] - imm);
        }
        else if constexpr (hi == 0x20u) // B
            branchTo(c, relTarget());
        else if constexpr (hi == 0x21u) // BAL
        {
            const uint32_t target = relTarget();
            if constexpr (it != 0)
                st.vi[it] = static_cast<int32_t>((st.pc + 16u) / 8u);
            branchTo(c, target);
        }
        else if constexpr (hi == 0x28u || hi == 0x29u) // IBEQ IBNE
        {
            const bool eq = static_cast<int16_t>(c.vu.readBranchVi(is)) == static_cast<int16_t>(c.vu.readBranchVi(it));
            if (eq == (hi == 0x28u))
                branchTo(c, relTarget());
        }
        else if constexpr (hi >= 0x2Cu && hi <= 0x2Fu) // IBLTZ IBGTZ IBLEZ IBGEZ
        {
            const int16_t v = static_cast<int16_t>(c.vu.readBranchVi(is));
            const bool take = hi == 0x2Cu ? v < 0 : hi == 0x2Du ? v > 0 : hi == 0x2Eu ? v <= 0 : v >= 0;
            if (take)
                branchTo(c, relTarget());
        }
        else if constexpr (hi == 0x40u && f6 == 0x30u) { if constexpr (id != 0) st.vi[id] = static_cast<int16_t>(st.vi[is] + st.vi[it]); }
        else if constexpr (hi == 0x40u && f6 == 0x31u) { if constexpr (id != 0) st.vi[id] = static_cast<int16_t>(st.vi[is] - st.vi[it]); }
        else if constexpr (hi == 0x40u && f6 == 0x32u)
        {
            constexpr int16_t imm5 = static_cast<int16_t>(static_cast<int32_t>((I >> 6) & 0x1F) << 27 >> 27);
            if constexpr (it != 0)
                st.vi[it] = static_cast<int16_t>(st.vi[is] + imm5);
        }
        else if constexpr (hi == 0x40u && f6 == 0x34u) { if constexpr (id != 0) st.vi[id] = st.vi[is] & st.vi[it]; }
        else if constexpr (hi == 0x40u && f6 == 0x35u) { if constexpr (id != 0) st.vi[id] = st.vi[is] | st.vi[it]; }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x30u) // MOVE
        {
            float t[4];
            std::memcpy(t, st.vf[fs], 16);
            applyDest(st.vf[ft], t, dest);
        }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x31u) // MR32
        {
            float t[4] = {st.vf[fs][1], st.vf[fs][2], st.vf[fs][3], st.vf[fs][0]};
            applyDest(st.vf[ft], t, dest);
        }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x34u) // LQI
        {
            loadQ(qwAddr(c, static_cast<uint16_t>(st.vi[is])));
            if constexpr (is != 0)
                st.vi[is] = static_cast<int16_t>(st.vi[is] + 1);
        }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x35u) // SQI
        {
            storeQ(qwAddr(c, static_cast<uint16_t>(st.vi[it])));
            if constexpr (it != 0)
                st.vi[it] = static_cast<int16_t>(st.vi[it] + 1);
        }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x3Cu) // MTIR
        {
            if constexpr (it != 0)
                st.vi[it] = static_cast<int16_t>(bitsOf(st.vf[fs][(I >> 21) & 0x3u]) & 0xFFFFu);
        }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x3Eu) // ILWR
        {
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[is]));
            if (addr + 16u <= c.dataSize)
            {
                uint32_t v;
                std::memcpy(&v, c.data + addr + firstLane * 4, 4);
                if constexpr (it != 0)
                    st.vi[it] = static_cast<int16_t>(v & 0xFFFFu);
            }
        }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x3Fu) // ISWR
        {
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[is]));
            if (addr + 16u <= c.dataSize)
            {
                const uint32_t val = static_cast<uint16_t>(st.vi[it] & 0xFFFF);
                const uint32_t w[4] = {val, val, val, val};
                store(c, addr, w, dest);
            }
        }
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x68u) { if constexpr (it != 0) st.vi[it] = static_cast<int32_t>(st.top & 0x3FFu); }  // XTOP
        else if constexpr (hi == 0x40u && f6 >= 0x3Cu && f2 == 0x69u) { if constexpr (it != 0) st.vi[it] = static_cast<int32_t>(st.itop & 0x3FFu); } // XITOP
        else
            execLower(c, I);
    }

    __declspec(noinline) static void execUpper(Ctx &c, uint32_t instr)
    {
        VU1State &st = c.st;
        c.vu.m_currentUpperInstruction = instr;
        const uint8_t op = static_cast<uint8_t>(instr & 0x3Fu);
        const uint8_t dest = destOf(instr);
        const uint8_t fs = fsOf(instr), ft = ftOf(instr), fd = fdOf(instr);
        auto minmax = [&](float *dst, bool isMax, Src src, uint8_t bc)
        {
            float vs[4], b[4], r[4];
            for (int k = 0; k < 4; ++k)
                vs[k] = normOp(st.vf[fs][k]);
            if (src == SBc)
                b[0] = b[1] = b[2] = b[3] = normOp(normOp(st.vf[ft][bc]));
            else if (src == SI)
                b[0] = b[1] = b[2] = b[3] = normOp(st.i);
            else
                for (int k = 0; k < 4; ++k)
                    b[k] = normOp(st.vf[ft][k]);
            for (int k = 0; k < 4; ++k)
                r[k] = isMax ? ((vs[k] > b[k]) ? vs[k] : b[k]) : ((vs[k] < b[k]) ? vs[k] : b[k]);
            applyDest(dst, r, dest);
        };

        if (op < 0x3Cu)
        {
            const uint8_t bc = static_cast<uint8_t>(op & 3u);
            switch (op)
            {
            case 0x00: case 0x01: case 0x02: case 0x03: fmac(c, instr, FAdd, SBc, bc, false, false); return;
            case 0x04: case 0x05: case 0x06: case 0x07: fmac(c, instr, FSub, SBc, bc, false, false); return;
            case 0x08: case 0x09: case 0x0A: case 0x0B: fmac(c, instr, FMadd, SBc, bc, false, true); return;
            case 0x0C: case 0x0D: case 0x0E: case 0x0F: fmac(c, instr, FMsub, SBc, bc, false, true); return;
            case 0x10: case 0x11: case 0x12: case 0x13: minmax(st.vf[fd], true, SBc, bc); return;
            case 0x14: case 0x15: case 0x16: case 0x17: minmax(st.vf[fd], false, SBc, bc); return;
            case 0x18: case 0x19: case 0x1A: case 0x1B: fmac(c, instr, FMul, SBc, bc, false, false); return;
            case 0x1C: fmac(c, instr, FMul, SQ, 0, false, false); return;
            case 0x1D: minmax(st.vf[fd], true, SI, 0); return;
            case 0x1E: fmac(c, instr, FMul, SI, 0, false, false); return;
            case 0x1F: minmax(st.vf[fd], false, SI, 0); return;
            case 0x20: fmac(c, instr, FAdd, SQ, 0, false, false); return;
            case 0x21: fmac(c, instr, FMadd, SQ, 0, false, true); return;
            case 0x22: fmac(c, instr, FAdd, SI, 0, false, false); return;
            case 0x23: fmac(c, instr, FMadd, SI, 0, false, true); return;
            case 0x24: fmac(c, instr, FSub, SQ, 0, false, false); return;
            case 0x25: fmac(c, instr, FMsub, SQ, 0, false, true); return;
            case 0x26: fmac(c, instr, FSub, SI, 0, false, false); return;
            case 0x27: fmac(c, instr, FMsub, SI, 0, false, true); return;
            case 0x28: fmac(c, instr, FAdd, SVt, 0, false, false); return;
            case 0x29: fmac(c, instr, FMadd, SVt, 0, false, true); return;
            case 0x2A: fmac(c, instr, FMul, SVt, 0, false, false); return;
            case 0x2B: minmax(st.vf[fd], true, SVt, 0); return;
            case 0x2C: fmac(c, instr, FSub, SVt, 0, false, false); return;
            case 0x2D: fmac(c, instr, FMsub, SVt, 0, false, true); return;
            case 0x2E: fmac(c, instr, FOpmsub, SVt, 0, false, true); return;
            case 0x2F: minmax(st.vf[fd], false, SVt, 0); return;
            default: c.vu.reportReservedInstruction(true, instr); return;
            }
        }

        const uint8_t sp = static_cast<uint8_t>((instr & 0x3u) | ((instr >> 4) & 0x7Cu));
        const uint8_t bc = static_cast<uint8_t>(sp & 3u);
        float *vtDest = st.vf[ft];
        switch (sp)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: fmac(c, instr, FAdd, SBc, bc, true, false); return;
        case 0x04: case 0x05: case 0x06: case 0x07: fmac(c, instr, FSub, SBc, bc, true, false); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: fmac(c, instr, FMadd, SBc, bc, true, true); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: fmac(c, instr, FMsub, SBc, bc, true, true); return;
        case 0x10: case 0x11: case 0x12: case 0x13:
        {
            static constexpr float kScale[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
            float r[4];
            for (int k = 0; k < 4; ++k)
            {
                int32_t iv;
                std::memcpy(&iv, &st.vf[fs][k], 4);
                r[k] = sp == 0x10 ? static_cast<float>(iv) : static_cast<float>(iv) / kScale[sp & 3u];
            }
            applyDest(vtDest, r, dest);
            return;
        }
        case 0x14: case 0x15: case 0x16: case 0x17:
        {
            static constexpr float kScale[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
            float r[4];
            for (int k = 0; k < 4; ++k)
            {
                const int32_t iv = vuFloatToInt(normOp(st.vf[fs][k]), kScale[sp & 3u]);
                std::memcpy(&r[k], &iv, 4);
            }
            applyDest(vtDest, r, dest);
            return;
        }
        case 0x18: case 0x19: case 0x1A: case 0x1B: fmac(c, instr, FMul, SBc, bc, true, false); return;
        case 0x1C: fmac(c, instr, FMul, SQ, 0, true, false); return;
        case 0x1D:
        {
            float r[4];
            for (int k = 0; k < 4; ++k)
                r[k] = std::fabs(normOp(st.vf[fs][k]));
            applyDest(vtDest, r, dest);
            return;
        }
        case 0x1E: fmac(c, instr, FMul, SI, 0, true, false); return;
        case 0x1F: // CLIP
        {
            const uint32_t wBits = bitsOf(st.vf[ft][3]);
            const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
            auto exceeds = [limit](float value, uint32_t signMask)
            { return static_cast<int32_t>(bitsOf(value) ^ signMask) > limit; };
            uint32_t flags = 0u;
            if (exceeds(st.vf[fs][0], 0u)) flags |= 0x01u;
            if (exceeds(st.vf[fs][0], 0x80000000u)) flags |= 0x02u;
            if (exceeds(st.vf[fs][1], 0u)) flags |= 0x04u;
            if (exceeds(st.vf[fs][1], 0x80000000u)) flags |= 0x08u;
            if (exceeds(st.vf[fs][2], 0u)) flags |= 0x10u;
            if (exceeds(st.vf[fs][2], 0x80000000u)) flags |= 0x20u;
            c.vu.m_workingClip = ((c.vu.m_workingClip << 6) | (flags & 0x3Fu)) & 0xFFFFFFu;
            FlagEntry &e = pushFlag(c);
            e.clip = c.vu.m_workingClip;
            e.wClip = true;
            return;
        }
        case 0x20: fmac(c, instr, FAdd, SQ, 0, true, false); return;
        case 0x21: fmac(c, instr, FMadd, SQ, 0, true, true); return;
        case 0x22: fmac(c, instr, FAdd, SI, 0, true, false); return;
        case 0x23: fmac(c, instr, FMadd, SI, 0, true, true); return;
        case 0x24: fmac(c, instr, FSub, SQ, 0, true, false); return;
        case 0x25: fmac(c, instr, FMsub, SQ, 0, true, true); return;
        case 0x26: fmac(c, instr, FSub, SI, 0, true, false); return;
        case 0x27: fmac(c, instr, FMsub, SI, 0, true, true); return;
        case 0x28: fmac(c, instr, FAdd, SVt, 0, true, false); return;
        case 0x29: fmac(c, instr, FMadd, SVt, 0, true, true); return;
        case 0x2A: fmac(c, instr, FMul, SVt, 0, true, false); return;
        case 0x2C: fmac(c, instr, FSub, SVt, 0, true, false); return;
        case 0x2D: fmac(c, instr, FMsub, SVt, 0, true, true); return;
        case 0x2E: fmac(c, instr, FOpmula, SVt, 0, true, false); return;
        case 0x2F: case 0x30: return; // NOP
        default: c.vu.reportReservedInstruction(true, instr); return;
        }
    }

    // ---- lower ----------------------------------------------------------------------------
    static uint32_t qwAddr(Ctx &c, int32_t index) { return (static_cast<uint32_t>(index) * 16u) & (c.dataSize - 1u); }

    static void branchTo(Ctx &c, uint32_t target)
    {
        c.st.branchPending = true;
        c.st.branchTarget = target;
        c.st.branchDelay = 1;
    }

    __declspec(noinline) static void execLower(Ctx &c, uint32_t instr)
    {
        VU1State &st = c.st;
        if (instr == 0x00000000u || instr == 0x8000033Cu)
            return;
        const uint8_t opHi = static_cast<uint8_t>((instr >> 25) & 0x7Fu);
        const uint32_t pcMask = c.vu.microAddressMask();
        const uint8_t dest = destOf(instr);
        auto relTarget = [&] { return (st.pc + 8u + static_cast<uint32_t>(imm11Of(instr) * 8)) & pcMask; };
        auto firstLane = [&]() -> int { return (dest & 0x8) ? 0 : (dest & 0x4) ? 1 : (dest & 0x2) ? 2 : 3; };

        switch (opHi)
        {
        case 0x00: // LQ
        {
            const uint32_t addr = qwAddr(c, st.vi[visOf(instr)] + imm11Of(instr));
            if (addr + 16u <= c.dataSize)
            {
                float tmp[4];
                std::memcpy(tmp, c.data + addr, 16);
                applyDest(st.vf[ftOf(instr)], tmp, dest);
            }
            return;
        }
        case 0x01: // SQ
        {
            const uint32_t addr = qwAddr(c, st.vi[vitOf(instr)] + imm11Of(instr));
            if (addr + 16u <= c.dataSize)
            {
                uint32_t words[4];
                std::memcpy(words, st.vf[fsOf(instr)], 16);
                store(c, addr, words, dest);
            }
            return;
        }
        case 0x04: // ILW
        {
            const uint32_t addr = qwAddr(c, st.vi[visOf(instr)] + imm11Of(instr));
            if (addr + 16u <= c.dataSize)
            {
                uint32_t v;
                std::memcpy(&v, c.data + addr + firstLane() * 4, 4);
                if (const uint8_t it = vitOf(instr))
                    st.vi[it] = static_cast<int16_t>(v & 0xFFFFu);
            }
            return;
        }
        case 0x05: // ISW
        {
            const uint32_t addr = qwAddr(c, st.vi[visOf(instr)] + imm11Of(instr));
            if (addr + 16u <= c.dataSize)
            {
                const uint32_t val = static_cast<uint16_t>(st.vi[vitOf(instr)] & 0xFFFF);
                const uint32_t words[4] = {val, val, val, val};
                store(c, addr, words, dest);
            }
            return;
        }
        case 0x08: // IADDIU
        case 0x09: // ISUBIU
        {
            const int16_t imm = static_cast<int16_t>(static_cast<int16_t>(instr & 0x7FF) | ((instr >> 10) & 0x7800));
            if (const uint8_t it = vitOf(instr))
                st.vi[it] = static_cast<int16_t>(opHi == 0x08 ? st.vi[visOf(instr)] + imm : st.vi[visOf(instr)] - imm);
            return;
        }
        case 0x10: st.vi[1] = ((st.clip & 0xFFFFFFu) == (instr & 0xFFFFFFu)) ? 1 : 0; return; // FCEQ
        case 0x11: // FCSET
        {
            c.vu.m_workingClip = instr & 0xFFFFFFu;
            forSameCycleFlags(c, [](FlagEntry &e) { e.wClip = false; });
            FlagEntry &e = pushFlag(c);
            e.clip = c.vu.m_workingClip;
            e.wClip = true;
            return;
        }
        case 0x12: st.vi[1] = ((st.clip & (instr & 0xFFFFFFu)) != 0) ? 1 : 0; return;            // FCAND
        case 0x13: st.vi[1] = ((st.clip | (instr & 0xFFFFFFu)) == 0xFFFFFFu) ? 1 : 0; return;    // FCOR
        case 0x14: case 0x15: case 0x16: case 0x17:
        {
            const uint16_t imm12 = static_cast<uint16_t>((((instr >> 21) & 0x1u) << 11) | (instr & 0x7FFu));
            const uint8_t it = vitOf(instr);
            if (opHi == 0x15) // FSSET
            {
                forSameCycleFlags(c, [](FlagEntry &e) { e.wStatus = false; });
                FlagEntry &e = pushFlag(c);
                e.status = static_cast<uint32_t>(imm12) & 0xFC0u;
                e.wSticky = true;
                return;
            }
            if (!it)
                return;
            if (opHi == 0x14) st.vi[it] = ((st.status & 0xFFFu) == imm12) ? 1 : 0;
            else if (opHi == 0x16) st.vi[it] = static_cast<int32_t>((st.status & 0xFFFu) & imm12);
            else st.vi[it] = static_cast<int32_t>((st.status & 0xFFFu) | imm12);
            return;
        }
        case 0x18: case 0x1A: case 0x1B: // FMEQ FMAND FMOR
        {
            const uint8_t it = vitOf(instr);
            if (!it)
                return;
            const uint32_t s = static_cast<uint16_t>(st.vi[visOf(instr)]);
            if (opHi == 0x18) st.vi[it] = ((st.mac & 0xFFFFu) == s) ? 1 : 0;
            else if (opHi == 0x1A) st.vi[it] = static_cast<int32_t>(st.mac & s);
            else st.vi[it] = static_cast<int32_t>(st.mac | s);
            return;
        }
        case 0x1C: if (const uint8_t it = vitOf(instr)) st.vi[it] = static_cast<int32_t>(st.clip & 0x0FFFu); return; // FCGET
        case 0x20: branchTo(c, relTarget()); return; // B
        case 0x21: // BAL
        {
            const uint32_t target = relTarget();
            if (const uint8_t it = vitOf(instr))
                st.vi[it] = static_cast<int32_t>((st.pc + 16u) / 8u);
            branchTo(c, target);
            return;
        }
        case 0x24: branchTo(c, (static_cast<uint32_t>(static_cast<uint16_t>(c.vu.readBranchVi(visOf(instr)))) * 8u) & pcMask); return; // JR
        case 0x25: // JALR
        {
            const uint32_t target = (static_cast<uint32_t>(static_cast<uint16_t>(c.vu.readBranchVi(visOf(instr)))) * 8u) & pcMask;
            if (const uint8_t it = vitOf(instr))
                st.vi[it] = static_cast<int32_t>((st.pc + 16u) / 8u);
            branchTo(c, target);
            return;
        }
        case 0x28: case 0x29:
        {
            const bool eq = static_cast<int16_t>(c.vu.readBranchVi(visOf(instr))) == static_cast<int16_t>(c.vu.readBranchVi(vitOf(instr)));
            if (eq == (opHi == 0x28))
                branchTo(c, relTarget());
            return;
        }
        case 0x2C: case 0x2D: case 0x2E: case 0x2F:
        {
            const int16_t v = static_cast<int16_t>(c.vu.readBranchVi(visOf(instr)));
            const bool take = opHi == 0x2C ? v < 0 : opHi == 0x2D ? v > 0 : opHi == 0x2E ? v <= 0 : v >= 0;
            if (take)
                branchTo(c, relTarget());
            return;
        }
        case 0x40:
            break;
        default:
            c.vu.reportReservedInstruction(false, instr);
            return;
        }

        const uint8_t funct = static_cast<uint8_t>(instr & 0x3Fu);
        const uint8_t vfT = ftOf(instr), vfS = fsOf(instr);
        const uint8_t viT = vitOf(instr), viS = visOf(instr), viD = vidOf(instr);
        switch (funct)
        {
        case 0x30: if (viD) st.vi[viD] = static_cast<int16_t>(st.vi[viS] + st.vi[viT]); return;
        case 0x31: if (viD) st.vi[viD] = static_cast<int16_t>(st.vi[viS] - st.vi[viT]); return;
        case 0x32:
        {
            const int16_t imm5 = static_cast<int16_t>(static_cast<int32_t>((instr >> 6) & 0x1F) << 27 >> 27);
            if (viT) st.vi[viT] = static_cast<int16_t>(st.vi[viS] + imm5);
            return;
        }
        case 0x34: if (viD) st.vi[viD] = st.vi[viS] & st.vi[viT]; return;
        case 0x35: if (viD) st.vi[viD] = st.vi[viS] | st.vi[viT]; return;
        case 0x3C: case 0x3D: case 0x3E: case 0x3F:
            break;
        default:
            c.vu.reportReservedInstruction(false, instr);
            return;
        }

        const uint8_t f2 = static_cast<uint8_t>((instr & 0x3u) | ((instr >> 4) & 0x7Cu));
        const uint32_t comp = (instr >> 21) & 0x3u;
        switch (f2)
        {
        case 0x30: { float t[4]; std::memcpy(t, st.vf[vfS], 16); applyDest(st.vf[vfT], t, dest); return; } // MOVE
        case 0x31: { float t[4] = {st.vf[vfS][1], st.vf[vfS][2], st.vf[vfS][3], st.vf[vfS][0]}; applyDest(st.vf[vfT], t, dest); return; } // MR32
        case 0x34: // LQI
        {
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[viS]));
            if (addr + 16u <= c.dataSize) { float t[4]; std::memcpy(t, c.data + addr, 16); applyDest(st.vf[vfT], t, dest); }
            if (viS) st.vi[viS] = static_cast<int16_t>(st.vi[viS] + 1);
            return;
        }
        case 0x35: // SQI
        {
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[viT]));
            if (addr + 16u <= c.dataSize) { uint32_t w[4]; std::memcpy(w, st.vf[vfS], 16); store(c, addr, w, dest); }
            if (viT) st.vi[viT] = static_cast<int16_t>(st.vi[viT] + 1);
            return;
        }
        case 0x36: // LQD
        {
            if (viS) st.vi[viS] = static_cast<int16_t>(st.vi[viS] - 1);
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[viS]));
            if (addr + 16u <= c.dataSize) { float t[4]; std::memcpy(t, c.data + addr, 16); applyDest(st.vf[vfT], t, dest); }
            return;
        }
        case 0x37: // SQD
        {
            if (viT) st.vi[viT] = static_cast<int16_t>(st.vi[viT] - 1);
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[viT]));
            if (addr + 16u <= c.dataSize) { uint32_t w[4]; std::memcpy(w, st.vf[vfS], 16); store(c, addr, w, dest); }
            return;
        }
        case 0x38: // DIV
        {
            const float num = normOp(st.vf[vfS][(instr >> 21) & 0x3]);
            const float den = normOp(st.vf[vfT][(instr >> 23) & 0x3]);
            uint32_t di = 0u;
            float r;
            if (den == 0.0f)
            {
                di = num == 0.0f ? 0x10u : 0x20u;
                r = std::signbit(num) != std::signbit(den) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            }
            else
                r = num / den;
            queueQ(c, r, 7u, di);
            return;
        }
        case 0x39: // SQRT
        {
            const float val = normOp(st.vf[vfT][(instr >> 23) & 0x3]);
            queueQ(c, std::sqrt(std::fabs(val)), 7u, val < 0.0f ? 0x10u : 0u);
            return;
        }
        case 0x3A: // RSQRT
        {
            const float num = normOp(st.vf[vfS][(instr >> 21) & 0x3]);
            const float rad = normOp(st.vf[vfT][(instr >> 23) & 0x3]);
            const float den = std::sqrt(std::fabs(rad));
            uint32_t di = rad < 0.0f ? 0x10u : 0u;
            float r;
            if (den != 0.0f)
                r = num / den;
            else
            {
                di = num == 0.0f ? 0x10u : 0x20u;
                r = std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            }
            queueQ(c, r, 13u, di);
            return;
        }
        case 0x3B: return; // WAITQ (the stall was applied before execution)
        case 0x3C: // MTIR
        {
            const uint32_t fval = bitsOf(st.vf[vfS][comp]);
            if (viT) st.vi[viT] = static_cast<int16_t>(fval & 0xFFFFu);
            return;
        }
        case 0x3D: // MFIR
        {
            const int32_t val = static_cast<int16_t>(st.vi[viS] & 0xFFFF);
            float r[4];
            std::memcpy(&r[0], &val, 4);
            r[1] = r[2] = r[3] = r[0];
            applyDest(st.vf[vfT], r, dest);
            return;
        }
        case 0x3E: // ILWR
        {
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[viS]));
            if (addr + 16u <= c.dataSize)
            {
                uint32_t v;
                std::memcpy(&v, c.data + addr + firstLane() * 4, 4);
                if (viT) st.vi[viT] = static_cast<int16_t>(v & 0xFFFFu);
            }
            return;
        }
        case 0x3F: // ISWR
        {
            const uint32_t addr = qwAddr(c, static_cast<uint16_t>(st.vi[viS]));
            if (addr + 16u <= c.dataSize)
            {
                const uint32_t val = static_cast<uint16_t>(st.vi[viT] & 0xFFFF);
                const uint32_t w[4] = {val, val, val, val};
                store(c, addr, w, dest);
            }
            return;
        }
        case 0x40: // RNEXT
        {
            const uint32_t x = (st.r >> 4) & 1u, y = (st.r >> 22) & 1u;
            st.r = (((st.r << 1) ^ x ^ y) & 0x007FFFFFu) | 0x3F800000u;
            const float v = floatOf(st.r);
            const float r[4] = {v, v, v, v};
            applyDest(st.vf[vfT], r, dest);
            return;
        }
        case 0x41: { const float v = floatOf(st.r); const float r[4] = {v, v, v, v}; applyDest(st.vf[vfT], r, dest); return; } // RGET
        case 0x42: st.r = 0x3F800000u | (bitsOf(st.vf[vfS][comp]) & 0x007FFFFFu); return;                                    // RINIT
        case 0x43: st.r = 0x3F800000u | ((st.r ^ bitsOf(st.vf[vfS][comp])) & 0x007FFFFFu); return;                         // RXOR
        case 0x64: { const float r[4] = {st.p, st.p, st.p, st.p}; applyDest(st.vf[vfT], r, dest); return; }                 // MFP
        case 0x68: if (viT) st.vi[viT] = static_cast<int32_t>(st.top & 0x3FFu); return;                                     // XTOP
        case 0x69: if (viT) st.vi[viT] = static_cast<int32_t>(st.itop & 0x3FFu); return;                                    // XITOP
        case 0x6C: // XGKICK
            c.vu.startXgkick(static_cast<uint16_t>(st.vi[viS]));
            c.p.kickCycle = c.cyc;
            return;
        case 0x70: case 0x71: case 0x72: case 0x73:
        {
            const float x = normOp(st.vf[vfS][0]), y = normOp(st.vf[vfS][1]), z = normOp(st.vf[vfS][2]);
            const float sum = x * x + y * y + z * z;
            if (f2 == 0x70) queueP(c, sum, 11u);
            else if (f2 == 0x71) queueP(c, sum != 0.0f ? 1.0f / sum : sum, 18u);
            else if (f2 == 0x72) queueP(c, std::sqrt(sum), 18u);
            else
            {
                const float len = std::sqrt(sum);
                queueP(c, len != 0.0f ? 1.0f / len : len, 24u);
            }
            return;
        }
        case 0x74: { const float x = normOp(st.vf[vfS][0]), y = normOp(st.vf[vfS][1]); queueP(c, x != 0.0f ? vuEatan(y / x) : 0.0f, 54u); return; }
        case 0x75: { const float x = normOp(st.vf[vfS][0]), z = normOp(st.vf[vfS][2]); queueP(c, x != 0.0f ? vuEatan(z / x) : 0.0f, 54u); return; }
        case 0x76:
        {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
                sum += normOp(st.vf[vfS][k]);
            queueP(c, sum, 12u);
            return;
        }
        case 0x78: { const float v = normOp(st.vf[vfS][comp]); queueP(c, v >= 0.0f ? std::sqrt(v) : v, 12u); return; } // ESQRT
        case 0x79: // ERSQRT
        {
            float r = normOp(st.vf[vfS][comp]);
            if (r >= 0.0f)
            {
                r = std::sqrt(r);
                if (r != 0.0f)
                    r = 1.0f / r;
            }
            queueP(c, r, 18u);
            return;
        }
        case 0x7A: { const float v = normOp(st.vf[vfS][comp]); queueP(c, v != 0.0f ? 1.0f / v : v, 12u); return; } // ERCPR
        case 0x7B: return;                                                                                       // WAITP
        case 0x7C: queueP(c, vuEsin(normOp(st.vf[vfS][comp])), 29u); return;
        case 0x7D: queueP(c, vuEatan(normOp(st.vf[vfS][comp])), 54u); return;
        case 0x7E: queueP(c, vuEexp(normOp(st.vf[vfS][comp])), 44u); return;
        default:
            c.vu.reportReservedInstruction(false, instr);
            return;
        }
    }

    static inline void resetVf0(VU1State &st)
    {
        st.vf[0][0] = 0.0f;
        st.vf[0][1] = 0.0f;
        st.vf[0][2] = 0.0f;
        st.vf[0][3] = 1.0f;
    }

    // Compact per-pair scheduling info derived from the reference decoder's usage tables, built
    // lazily per pair and dropped whenever the reference decode cache is rebuilt.
    struct Compact
    {
        uint8_t nRead;
        uint8_t readReg[4], readLanes[4];
        uint16_t viRead;
        uint8_t accRead;
        bool fdivWait, efuPipe, waitP, xgkick, branchPipe, delaysBranch;
        uint8_t upReg, upLanes, upLat;   // upper VF write (reg 0 = none)
        uint8_t loReg, loLanes, loLat;   // lower VF write as marked by markPairWrites (0 = none)
        uint16_t viWrite;
        uint8_t viLat;
        uint8_t writtenVi;               // lowest VI written (branch-delay bookkeeping)
        uint8_t accWrite;
        uint8_t drainLat;                // max latency the reference would keep queued
    };
    // ---- ahead-of-time translated microcode (generated/vu1_aot) -----------------------------
    // aot<H>() runs the image with FNV hash H from st.pc. Returns 1 when the program ended
    // (st.pc set like the reference), 2 when the run must continue in the loop below from
    // st.pc (pair it does not translate, unknown jump target, budget or stop request), with
    // every piece of state exactly as the loop would have it.
    using AotFn = int (*)(Ctx &c, uint64_t budgetEnd, uint64_t &maxWriteReady);
    template <uint64_t H>
    static int aot(Ctx &c, uint64_t budgetEnd, uint64_t &maxWriteReady);
    template <uint64_t H, uint32_t PC>
    static void pairK(Ctx &c, uint64_t &maxWriteReady); // one translated pair (generated)
    struct AotGen;                                             // sr_vu1_fast.cpp
    struct AotGen2;                                            // sr_vu1_gen2.h
    static void retranslate(V &vu, const uint8_t *code, uint32_t codeSize, const char *dir);
    static std::string translate(V &vu, uint64_t hash, uint32_t codeSize, const std::set<uint32_t> &entries, std::string &note);
    static AotFn aotFind(uint64_t hash);                       // sr_vu1_fast.cpp
    static void aotNote(V &vu, uint64_t hash, const uint8_t *code, uint32_t codeSize, uint32_t pc); // SR_VU1_AOT_EMIT
    static bool aotEnabled()
    {
        static const bool on = []
        {
            const char *v = std::getenv("SR_VU1_AOT");
            return !(v && std::strcmp(v, "0") == 0);
        }();
        return on;
    }
    static const char *aotEmitDir()
    {
        static const char *dir = std::getenv("SR_VU1_AOT_EMIT");
        return dir;
    }

    struct CompactTable
    {
        Compact pairs[V::kMaxDecodedPairs];
        uint8_t built[V::kMaxDecodedPairs];
        uint64_t generation = ~0ull;
        const void *code = nullptr;
        uint64_t hash = 0;
        AotFn aot = nullptr;
    };
    static CompactTable &table()
    {
        static CompactTable t;
        return t;
    }

    static const Compact &compactFor(V &vu, uint32_t index, const V::DecodedInstructionPair &d)
    {
        CompactTable &t = table();
        if (t.built[index])
            return t.pairs[index];
        Compact &k = t.pairs[index];
        k = {};
        const V::InstructionUsage *usages[2] = {&d.upperUsage, &d.lowerUsage};
        for (const V::InstructionUsage *u : usages)
        {
            for (uint32_t r = 0; r < u->vfReadCount && k.nRead < 4; ++r)
            {
                k.readReg[k.nRead] = u->vfRead[r].reg;
                k.readLanes[k.nRead] = u->vfRead[r].lanes;
                ++k.nRead;
            }
            k.viRead |= static_cast<uint16_t>(u->viRead & 0xFFFEu);
            k.accRead |= u->accRead;
        }
        const auto &lu = d.lowerUsage, &uu = d.upperUsage;
        k.fdivWait = lu.pipeline == V::PipelineFdiv || lu.waitQ;
        k.efuPipe = lu.pipeline == V::PipelineEfu;
        k.waitP = lu.waitP;
        k.xgkick = lu.pipeline == V::PipelineXgkick;
        k.branchPipe = lu.pipeline == V::PipelineBranch;
        k.delaysBranch = lu.delaysNextBranchRead;
        if (uu.vfWrite.reg != 0u)
        {
            k.upReg = uu.vfWrite.reg;
            k.upLanes = uu.vfWrite.lanes;
            k.upLat = uu.vfLatency ? uu.vfLatency : uu.latency;
        }
        if (lu.vfWrite.reg != 0u && d.suppressedLowerVf != lu.vfWrite.reg)
        {
            k.loReg = lu.vfWrite.reg;
            k.loLanes = lu.vfWrite.lanes;
            k.loLat = lu.vfLatency ? lu.vfLatency : lu.latency;
        }
        k.viWrite = static_cast<uint16_t>(lu.viWrite & 0xFFFEu);
        k.viLat = lu.viLatency ? lu.viLatency : lu.latency;
        if (k.viWrite)
        {
            unsigned long reg;
            _BitScanForward(&reg, k.viWrite);
            k.writtenVi = static_cast<uint8_t>(reg);
        }
        k.accWrite = uu.accWrite;
        uint32_t drain = 0;
        if (k.upReg && k.upLanes) drain = std::max<uint32_t>(drain, k.upLat);
        if (k.loReg && k.loLanes && (k.upReg == 0u || k.loReg != k.upReg)) drain = std::max<uint32_t>(drain, k.loLat);
        if (k.writtenVi) drain = std::max<uint32_t>(drain, k.viLat);
        if (k.accWrite) drain = std::max<uint32_t>(drain, V::kAccForwardLatency);
        k.drainLat = static_cast<uint8_t>(drain);
        t.built[index] = 1;
        return k;
    }

    static uint64_t readyCycleCompact(Ctx &c, const Compact &k)
    {
        V &vu = c.vu;
        uint64_t ready = c.cyc;
        for (uint32_t n = 0; n < k.nRead; ++n)
        {
            const auto &r = vu.m_vfReady[k.readReg[n]];
            const uint8_t lanes = k.readLanes[n];
            if (lanes & 0x8u) ready = std::max(ready, r[0]);
            if (lanes & 0x4u) ready = std::max(ready, r[1]);
            if (lanes & 0x2u) ready = std::max(ready, r[2]);
            if (lanes & 0x1u) ready = std::max(ready, r[3]);
        }
        for (uint32_t m = k.viRead; m; m &= m - 1u)
        {
            unsigned long reg;
            _BitScanForward(&reg, m);
            ready = std::max(ready, vu.m_viReady[reg]);
        }
        if (k.accRead)
            for (uint32_t lane = 0; lane < 4u; ++lane)
                if (k.accRead & laneBit(lane))
                    ready = std::max(ready, vu.m_accReady[lane]);
        if (k.fdivWait && c.p.fdivValid)
            ready = std::max(ready, c.p.fdivReady);
        if (k.efuPipe)
            ready = std::max(ready, vu.m_efuResourceReady);
        if (k.waitP)
            for (int e = 0; e < 2; ++e)
                if (c.p.efuValid[e])
                    ready = std::max(ready, c.p.efuReady[e]);
        return ready;
    }

    // markPairWrites() with the compact info (lower first, then upper, like the reference).
    static void markWrites(Ctx &c, const Compact &k)
    {
        V &vu = c.vu;
        const uint64_t cyc = c.cyc;
        if (k.loReg)
        {
            auto &r = vu.m_vfReady[k.loReg];
            const uint64_t t = cyc + k.loLat;
            if (k.loLanes & 0x8u) r[0] = t;
            if (k.loLanes & 0x4u) r[1] = t;
            if (k.loLanes & 0x2u) r[2] = t;
            if (k.loLanes & 0x1u) r[3] = t;
        }
        if (k.upReg)
        {
            auto &r = vu.m_vfReady[k.upReg];
            const uint64_t t = cyc + k.upLat;
            if (k.upLanes & 0x8u) r[0] = t;
            if (k.upLanes & 0x4u) r[1] = t;
            if (k.upLanes & 0x2u) r[2] = t;
            if (k.upLanes & 0x1u) r[3] = t;
        }
        for (uint32_t m = k.viWrite; m; m &= m - 1u)
        {
            unsigned long reg;
            _BitScanForward(&reg, m);
            vu.m_viReady[reg] = cyc + k.viLat;
        }
        if (k.accWrite)
            for (uint32_t lane = 0; lane < 4u; ++lane)
                if (k.accWrite & laneBit(lane))
                    vu.m_accReady[lane] = cyc + V::kAccForwardLatency;
    }

    // Stall: the reference's calculatePairReadyCycle() against the lazily-tracked pipelines.
    static uint64_t readyCycle(Ctx &c, const V::DecodedInstructionPair &d)
    {
        V &vu = c.vu;
        uint64_t ready = c.cyc;
        const V::InstructionUsage *usages[2] = {&d.upperUsage, &d.lowerUsage};
        for (const V::InstructionUsage *u : usages)
        {
            for (uint32_t index = 0; index < u->vfReadCount; ++index)
            {
                const auto &a = u->vfRead[index];
                const auto &r = vu.m_vfReady[a.reg];
                if (a.lanes & 0x8u) ready = std::max(ready, r[0]);
                if (a.lanes & 0x4u) ready = std::max(ready, r[1]);
                if (a.lanes & 0x2u) ready = std::max(ready, r[2]);
                if (a.lanes & 0x1u) ready = std::max(ready, r[3]);
            }
            for (uint32_t m = u->viRead & 0xFFFEu; m; m &= m - 1u)
            {
                unsigned long reg;
                _BitScanForward(&reg, m);
                ready = std::max(ready, vu.m_viReady[reg]);
            }
            if (u->accRead)
                for (uint32_t k = 0; k < 4u; ++k)
                    if (u->accRead & laneBit(k))
                        ready = std::max(ready, vu.m_accReady[k]);
        }
        const auto &lu = d.lowerUsage;
        if ((lu.pipeline == V::PipelineFdiv || lu.waitQ) && c.p.fdivValid)
            ready = std::max(ready, c.p.fdivReady);
        if (lu.pipeline == V::PipelineEfu)
            ready = std::max(ready, vu.m_efuResourceReady);
        if (lu.waitP)
            for (int k = 0; k < 2; ++k)
                if (c.p.efuValid[k])
                    ready = std::max(ready, c.p.efuReady[k]);
        return ready;
    }

    // Runs the program like VU1Interpreter::run(). Returns false when it stopped without
    // reaching the end (budget, stop request or reserved instruction).
    static bool run(V &vu, uint8_t *vuCode, uint32_t codeSize, uint8_t *vuData, uint32_t dataSize,
                    PS2Memory *memory, uint32_t maxCycles)
    {
        VU1State &st = vu.m_state;
        CompactTable &ct = table();
        const bool emitting = aotEmitDir() != nullptr;

        // Translated image lookup, keyed on the code-memory generation: when the image is
        // translated, the reference's decode cache (2048 pairs decoded after every microcode
        // upload) is not needed at all.
        AotFn aotFn = nullptr;
        uint64_t imageHash = 0;
        if ((aotEnabled() || emitting) && memory && vuCode == memory->getVU1Code())
        {
            static uint64_t aGen = ~0ull, aHash = 0;
            static const void *aCode = nullptr;
            static AotFn aFn = nullptr;
            const uint64_t gen = memory->getVU1CodeGeneration();
            if (gen != aGen || aCode != vuCode)
            {
                aGen = gen;
                aCode = vuCode;
                aHash = hashCode(vuCode, codeSize);
                aFn = aotEnabled() ? aotFind(aHash) : nullptr;
            }
            aotFn = aFn;
            imageHash = aHash;
        }
        else if (!memory && g_replayImage && aotEnabled())
        {
            aotFn = aotFind(g_replayImage);
            imageHash = g_replayImage;
        }
        if (dataSize != 0x4000u)
            aotFn = nullptr; // translated addresses assume VU1's 16 KB
        // Rounding is already toward zero (VU1Interpreter::run); the translated code also relies on
        // denormals reading and rounding to zero.
        struct MxcsrGuard
        {
            unsigned int saved = _mm_getcsr();
            MxcsrGuard() { _mm_setcsr(saved | 0x8040u); }
            ~MxcsrGuard() { _mm_setcsr(saved); }
        } mxcsrGuard;

        bool cacheUsable = false;
        auto validateCache = [&]
        {
            // Make sure the reference's decode cache describes this code (rebuilds on uploads).
            (void)vu.getDecodedInstructionPairForPc(vuCode, codeSize, memory, st.pc & ~7u);
            cacheUsable = vu.m_decodedCodeCacheValid && vu.m_cachedVuCode == vuCode;
            if (cacheUsable && (ct.generation != vu.m_cachedCodeGeneration || ct.code != vuCode))
            {
                std::memset(ct.built, 0, sizeof(ct.built));
                ct.generation = vu.m_cachedCodeGeneration;
                ct.code = vuCode;
            }
        };
        if (emitting)
        {
            validateCache();
            if (cacheUsable && imageHash)
                aotNote(vu, imageHash, vuCode, codeSize, st.pc);
        }

        Ctx c{vu, st, vuData, dataSize, {}, vu.m_cycle};
        c.relaxed = false;
        const uint64_t startCycle = c.cyc;
        c.p.kickCycle = c.cyc;
        const uint64_t budgetEnd = c.cyc + maxCycles;
        bool programEnded = false;
        uint64_t maxWriteReady = 0;

        const uint64_t runT0 = g_profOn ? __rdtsc() : 0;
        uint64_t mark = runT0;
        auto lap = [&](int slot)
        {
            if (!g_profOn) return;
            const uint64_t now = __rdtsc();
            g_prof.tsc[slot] += now - mark;
            mark = now;
        };
        lap(5);
        verify().relaxed = false;
        if (aotFn && !st.branchPending && !st.ebit && !st.haltAfterDelaySlot && c.cyc < budgetEnd)
        {
            if (aotFn(c, budgetEnd, maxWriteReady) == 1)
                programEnded = true;
            verify().relaxed = c.relaxed;
            if (g_profOn)
            {
                ++(programEnded ? g_prof.aotDone : g_prof.aotHandoff);
                if (!programEnded)
                    ++g_prof.handoffAt[(imageHash << 16) ^ st.pc];
            }
            lap(1);
        }
        if (!programEnded)
        {
            if (!emitting)
                validateCache();
            if (emitting && aotFn && cacheUsable && !st.branchPending && !st.ebit)
                aotNote(vu, imageHash, vuCode, codeSize, st.pc);
            lap(5); // decode-cache validation (rebuilds after microcode uploads)
        }
        while (!programEnded && c.cyc < budgetEnd && !vu.m_stopRequested)
        {
            commitDue(c, c.cyc);
            if (st.pc + 8u > codeSize)
                break;
            V::DecodedInstructionPair fallback;
            const uint32_t pairIndex = st.pc / 8u;
            const V::DecodedInstructionPair *dp;
            if (cacheUsable && (st.pc & 7u) == 0u && pairIndex < V::kMaxDecodedPairs)
                dp = &vu.m_decodedCodeCache[pairIndex];
            else
            {
                fallback = vu.decodeInstructionPair(vuCode, st.pc);
                dp = &fallback;
            }
            const V::DecodedInstructionPair &d = *dp;
            if (d.upperUsage.reserved || d.lowerUsage.reserved)
            {
                vu.reportReservedInstruction(d.upperUsage.reserved, d.upperUsage.reserved ? d.upper : d.lower);
                break;
            }

            const Compact *kp = (dp != &fallback) ? &compactFor(vu, pairIndex, d) : nullptr;
            uint64_t ready = kp ? readyCycleCompact(c, *kp) : readyCycle(c, d);
            if (ready > c.cyc)
            {
                if (ready >= budgetEnd)
                {
                    c.cyc = budgetEnd;
                    break;
                }
                c.cyc = ready;
                commitDue(c, c.cyc);
            }
            if (d.lowerUsage.pipeline == V::PipelineXgkick && vu.m_xgkick.active)
            {
                // The reference waits one cycle at a time until PATH1 has drained.
                kickCatchUp(c, c.cyc);
                while (vu.m_xgkick.active)
                {
                    ++c.cyc;
                    kickCatchUp(c, c.cyc);
                }
                if (c.cyc >= budgetEnd)
                {
                    c.cyc = budgetEnd;
                    break;
                }
                commitDue(c, c.cyc);
            }

            lap(0);
            uint8_t writtenVi = 0u;
            int32_t oldVi = 0;
            if (const uint32_t w = d.lowerUsage.viWrite & 0xFFFEu)
            {
                unsigned long reg;
                _BitScanForward(&reg, w);
                writtenVi = static_cast<uint8_t>(reg);
                oldVi = st.vi[reg];
            }

            vu.m_cycle = c.cyc; // markPairWrites / startXgkick read it
            if (d.iBit)
            {
                execUpper(c, d.upper);
                st.i = normOp(floatOf(d.lower));
                lap(1);
            }
            else if (d.upperVfShadowReg != 0u)
            {
                float oldVf[4], upperVf[4];
                std::memcpy(oldVf, st.vf[d.upperVfShadowReg], 16);
                execUpper(c, d.upper);
                std::memcpy(upperVf, st.vf[d.upperVfShadowReg], 16);
                std::memcpy(st.vf[d.upperVfShadowReg], oldVf, 16);
                execLower(c, d.lower);
                std::memcpy(st.vf[d.upperVfShadowReg], upperVf, 16);
            }
            else
            {
                execUpper(c, d.upper);
                lap(1);
                resetVf0(st);
                execLower(c, d.lower);
                lap(2);
            }

            vu.m_viBranchBackupValid = false;
            if (kp)
            {
                markWrites(c, *kp);
                maxWriteReady = std::max<uint64_t>(maxWriteReady, c.cyc + kp->drainLat);
            }
            else
            {
                vu.markPairWrites(d);
                const auto &uw = d.upperUsage.vfWrite, &lw = d.lowerUsage.vfWrite;
                if (uw.reg != 0u && uw.lanes != 0u)
                    maxWriteReady = std::max<uint64_t>(maxWriteReady, c.cyc + (d.upperUsage.vfLatency ? d.upperUsage.vfLatency : d.upperUsage.latency));
                if (lw.reg != 0u && lw.lanes != 0u && d.suppressedLowerVf != lw.reg && (uw.reg == 0u || lw.reg != uw.reg))
                    maxWriteReady = std::max<uint64_t>(maxWriteReady, c.cyc + (d.lowerUsage.vfLatency ? d.lowerUsage.vfLatency : d.lowerUsage.latency));
                if (writtenVi != 0u)
                    maxWriteReady = std::max<uint64_t>(maxWriteReady, c.cyc + (d.lowerUsage.viLatency ? d.lowerUsage.viLatency : d.lowerUsage.latency));
                if (d.upperUsage.accWrite != 0u)
                    maxWriteReady = std::max<uint64_t>(maxWriteReady, c.cyc + V::kAccForwardLatency);
            }
            if (writtenVi != 0u && d.lowerUsage.delaysNextBranchRead)
                vu.recordViWriteForBranch(writtenVi, oldVi);
            resetVf0(st);
            st.vi[0] = 0;

            uint32_t nextPc = st.pc + 8u;
            if (nextPc >= codeSize)
                nextPc = 0u;
            st.pc = nextPc;
            if (st.branchPending)
            {
                if (st.branchDelay == 0u)
                {
                    st.pc = st.branchTarget & vu.microAddressMask();
                    st.branchPending = false;
                    if (cacheUsable && emitting && imageHash)
                        aotNote(vu, imageHash, vuCode, codeSize, st.pc); // jump targets become entries
                }
                else
                    --st.branchDelay;
            }

            const bool dHalt = d.dBit && st.dBitEnabled;
            const bool tHalt = d.tBit && st.tBitEnabled;
            const bool haltBit = dHalt || tHalt;
            const bool haltBranch = haltBit && d.lowerUsage.pipeline == V::PipelineBranch;
            if (st.haltAfterDelaySlot)
            {
                st.stoppedByD = vu.m_pendingHaltD;
                st.stoppedByT = vu.m_pendingHaltT;
                programEnded = true;
            }
            else if (st.ebit)
                programEnded = true;
            else if (haltBit && !haltBranch)
            {
                st.stoppedByD = dHalt;
                st.stoppedByT = tHalt;
                programEnded = true;
            }
            else if (d.eBit)
                st.ebit = true;
            else if (haltBranch)
            {
                st.haltAfterDelaySlot = true;
                vu.m_pendingHaltD = dHalt;
                vu.m_pendingHaltT = tHalt;
            }

            ++c.cyc;
            lap(3);
            if (g_profOn) ++g_prof.pairs;
            if (programEnded)
                break;
        }
        lap(4);
        if (g_profOn)
        {
            ++g_prof.runs;
            g_prof.vuCycles += c.cyc - startCycle;
            if (runT0 - g_prof.lastReport > 18000000000ull)
            {
                g_prof.lastReport = runT0;
                uint64_t sum = 0;
                for (uint64_t t : g_prof.tsc) sum += t;
                if (sum && g_prof.runs)
                    std::fprintf(stderr, "[vu1fast] %.1f tsc/vucycle %.0f tsc/run: loop-stall=%.0f%% aot+upper=%.0f%% lower=%.0f%% post=%.0f%% drain=%.0f%% cachecheck=%.0f%% (%.1f loop pairs/run) aot: %llu done, %llu handed over, of %llu runs\n",
                                 g_prof.vuCycles ? double(sum) / g_prof.vuCycles : 0.0, double(sum) / g_prof.runs, 100.0 * g_prof.tsc[0] / sum, 100.0 * g_prof.tsc[1] / sum,
                                 100.0 * g_prof.tsc[2] / sum, 100.0 * g_prof.tsc[3] / sum, 100.0 * g_prof.tsc[4] / sum,
                                 100.0 * g_prof.tsc[5] / sum, double(g_prof.pairs) / g_prof.runs,
                                 static_cast<unsigned long long>(g_prof.aotDone), static_cast<unsigned long long>(g_prof.aotHandoff),
                                 static_cast<unsigned long long>(g_prof.runs));
                {
                    std::vector<std::pair<uint64_t, uint64_t>> v(g_prof.handoffAt.begin(), g_prof.handoffAt.end());
                    std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.second > b.second; });
                    for (size_t n = 0; n < v.size() && n < 6; ++n)
                        std::fprintf(stderr, "[vu1fast]   handoff pc=0x%04llx (image ..%012llx) x%llu\n",
                                     static_cast<unsigned long long>(v[n].first & 0xFFFF), static_cast<unsigned long long>(v[n].first >> 16),
                                     static_cast<unsigned long long>(v[n].second));
                }
                g_prof = FastProfile{};
                g_prof.lastReport = runT0;
            }
        }

        // Drain: the reference's flushPipelines() advances until every pipeline is idle.
        uint64_t end = c.cyc;
        if (vu.m_xgkick.active)
        {
            end = kickWait(c, c.cyc);
        }
        if (programEnded)
        {
            uint64_t lastReady = 0;
            if (c.p.flagCount)
                lastReady = c.p.flags[(c.p.flagHead + c.p.flagCount - 1u) & 15u].ready;
            if (c.p.fdivValid) lastReady = std::max(lastReady, c.p.fdivReady);
            for (int k = 0; k < 2; ++k)
                if (c.p.efuValid[k]) lastReady = std::max(lastReady, c.p.efuReady[k]);
            end = std::max(end, lastReady);
            end = std::max(end, maxWriteReady);
            commitDue(c, std::numeric_limits<uint64_t>::max() - 1u);
            st.ebit = false;
            st.haltAfterDelaySlot = false;
            vu.m_pendingHaltD = false;
            vu.m_pendingHaltT = false;
        }
        else
        {
            // Not expected in practice (the budget is 65536 cycles): commit what is pending so
            // nothing is lost; the reference would keep it queued.
            static bool warned = false;
            if (!warned)
            {
                warned = true;
                std::fprintf(stderr, "[vu1fast] program stopped before its end (pc=0x%x); pending results committed early\n", st.pc);
            }
            commitDue(c, std::numeric_limits<uint64_t>::max() - 1u);
        }
        vu.m_cycle = programEnded ? end : c.cyc;
        st.cycles = vu.m_cycle;
        return programEnded;
    }

    // ---- verification -----------------------------------------------------------------------
    struct Snapshot
    {
        VU1State st;
        std::vector<uint8_t> data;
        uint64_t cycle;
        uint32_t workingClip;
        uint64_t efuReady;
        std::array<std::array<uint64_t, 4>, 32> vfReady;
        std::array<uint64_t, 16> viReady;
        std::array<uint64_t, 4> accReady;
        bool viBackupValid;
        uint8_t viBackupReg;
        int32_t viBackupValue;
    };

    static Snapshot take(V &vu, const uint8_t *data, uint32_t size)
    {
        Snapshot s;
        s.st = vu.m_state;
        s.data.assign(data, data + size);
        s.cycle = vu.m_cycle;
        s.workingClip = vu.m_workingClip;
        s.efuReady = vu.m_efuResourceReady;
        s.vfReady = vu.m_vfReady;
        s.viReady = vu.m_viReady;
        s.accReady = vu.m_accReady;
        s.viBackupValid = vu.m_viBranchBackupValid;
        s.viBackupReg = vu.m_viBranchBackupReg;
        s.viBackupValue = vu.m_viBranchBackupValue;
        return s;
    }

    static void restore(V &vu, const Snapshot &s, uint8_t *data)
    {
        vu.m_state = s.st;
        std::memcpy(data, s.data.data(), s.data.size());
        vu.m_cycle = s.cycle;
        vu.m_workingClip = s.workingClip;
        vu.m_efuResourceReady = s.efuReady;
        vu.m_vfReady = s.vfReady;
        vu.m_viReady = s.viReady;
        vu.m_accReady = s.accReady;
        vu.m_viBranchBackupValid = s.viBackupValid;
        vu.m_viBranchBackupReg = s.viBackupReg;
        vu.m_viBranchBackupValue = s.viBackupValue;
    }

    struct VerifyState
    {
        bool active = false;
        bool relaxed = false; // the fast run used translated code of the second generation
        uint64_t cycleDiffs = 0;
        int64_t cycleDelta = 0;
        uint32_t startPc = 0;
        Snapshot fast;
        std::vector<std::vector<uint8_t>> fastPackets;
    };
    static VerifyState &verify()
    {
        static VerifyState v;
        return v;
    }

    static void report(const char *what, uint32_t startPc, const std::string &detail)
    {
        static std::mutex m;
        static int printed = 0;
        std::lock_guard lock(m);
        if (printed++ < 40)
            std::fprintf(stderr, "[vu1fast] MISMATCH %s (program start pc=0x%04x): %s\n", what, startPc, detail.c_str());
    }

    static bool compare(V &vu, const uint8_t *data, uint32_t size)
    {
        VerifyState &v = verify();
        const VU1State &f = v.fast.st, &r = vu.m_state;
        bool ok = true;
        char buf[256];
        for (int reg = 0; reg < 32; ++reg)
            for (int k = 0; k < 4; ++k)
                if (bitsOf(f.vf[reg][k]) != bitsOf(r.vf[reg][k]))
                {
                    std::snprintf(buf, sizeof(buf), "vf%d[%d] fast=%08x ref=%08x", reg, k, bitsOf(f.vf[reg][k]), bitsOf(r.vf[reg][k]));
                    report("VF", v.startPc, buf);
                    ok = false;
                }
        for (int reg = 0; reg < 16; ++reg)
            if (f.vi[reg] != r.vi[reg])
            {
                std::snprintf(buf, sizeof(buf), "vi%d fast=%d ref=%d", reg, f.vi[reg], r.vi[reg]);
                report("VI", v.startPc, buf);
                ok = false;
            }
        for (int k = 0; k < 4; ++k)
            if (bitsOf(f.acc[k]) != bitsOf(r.acc[k]))
            {
                std::snprintf(buf, sizeof(buf), "acc[%d] fast=%08x ref=%08x", k, bitsOf(f.acc[k]), bitsOf(r.acc[k]));
                report("ACC", v.startPc, buf);
                ok = false;
            }
        auto cmpScalar = [&](const char *name, uint32_t a, uint32_t b)
        {
            if (a != b)
            {
                std::snprintf(buf, sizeof(buf), "%s fast=%08x ref=%08x", name, a, b);
                report(name, v.startPc, buf);
                ok = false;
            }
        };
        cmpScalar("Q", bitsOf(f.q), bitsOf(r.q));
        cmpScalar("P", bitsOf(f.p), bitsOf(r.p));
        cmpScalar("I", bitsOf(f.i), bitsOf(r.i));
        cmpScalar("R", f.r, r.r);
        cmpScalar("MAC", f.mac, r.mac);
        if (!v.relaxed)
            cmpScalar("STATUS", f.status, r.status); // sr_vu1_gen2.h code only runs images that never read it
        cmpScalar("CLIP", f.clip, r.clip);
        cmpScalar("PC", f.pc, r.pc);
        if (!v.relaxed)
            cmpScalar("CYCLES", static_cast<uint32_t>(f.cycles), static_cast<uint32_t>(r.cycles));
        else if (f.cycles != r.cycles)
            ++v.cycleDiffs, v.cycleDelta += static_cast<int64_t>(f.cycles - r.cycles);
        for (uint32_t off = 0; off < size; off += 4)
            if (std::memcmp(v.fast.data.data() + off, data + off, 4) != 0)
            {
                uint32_t a, b;
                std::memcpy(&a, v.fast.data.data() + off, 4);
                std::memcpy(&b, data + off, 4);
                std::snprintf(buf, sizeof(buf), "vumem[0x%04x] fast=%08x ref=%08x", off, a, b);
                report("VUMEM", v.startPc, buf);
                ok = false;
                break;
            }
        const auto &fp = v.fastPackets, &rp = g_capture.packets;
        if (fp.size() != rp.size())
        {
            std::snprintf(buf, sizeof(buf), "packet count fast=%zu ref=%zu", fp.size(), rp.size());
            report("GIF", v.startPc, buf);
            ok = false;
        }
        for (size_t n = 0; n < std::min(fp.size(), rp.size()); ++n)
            if (fp[n] != rp[n])
            {
                size_t at = 0;
                while (at < std::min(fp[n].size(), rp[n].size()) && fp[n][at] == rp[n][at])
                    ++at;
                std::snprintf(buf, sizeof(buf), "packet %zu differs at byte %zu (sizes fast=%zu ref=%zu)", n, at, fp[n].size(), rp[n].size());
                report("GIF", v.startPc, buf);
                ok = false;
                break;
            }
        return ok;
    }
};

