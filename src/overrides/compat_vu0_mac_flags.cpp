// Compatibility fix: functions that branch on the VU0 MAC flags (SLUS_213.31).
//
// The game's segment-versus-track test runs in VU0 macro mode and takes every decision from the
// sign/zero bits of the last FMAC result (cfc2 vi17). PS2Recomp translates the read, but no
// translated COP2 instruction writes ctx->vu0_mac_flags, so it is always 0 and "crosses the
// triangle" is never true: no ground, every racer falls through the track and respawns forever.
//
// Only three functions in the executable read that register (scan of .text for cfc2 vi17):
//   0x198D20  segment vs. collision mesh, with a per-group visibility cache in the mesh
//   0x199180  segment vs. collision mesh, start-point sphere test, no cache
//   0x11C390  4x4 affine inverse: returns 0 and a zero matrix when the determinant is 0
// All three are reimplemented here from the original instructions.
//
// 0x11C390 has a second upstream bug: PS2_PEXEW swaps words 0-1 and 2-3 instead of 0-2, so every
// inverse was wrong (a rotation gave zeros). It showed as racers steering off the track: the CPU
// takes its target into local space with this function. It is the only user of PEXEW in the game
// code; PEXEH, PROT3W, PINTH and PINTEH look wrong upstream too but the game never uses them.
//
// Collision mesh: u16 groupCount at +4; groups of 0x30 bytes at +0x10:
//   +0x00 float centre[3]   +0x10 float radius^2   +0x14 u32 strips     +0x18 u64 attributes
//   +0x20 u16 vertices/16   +0x22 u16 normals/16   +0x24 u8 stripCount  +0x25 u8 surface type
// Strip: u8 visible, u8 isStrip (1 = triangle strip, 0 = triangle list), u16 triangleCount.
// Hit record: +0x00 point, +0x10 normal*, +0x14 u16 flags (4 = hit), +0x18 u64 attributes,
//   +0x20 u16 surface type, +0x24 float t.

#include "core/log.h"
#include "ps2_runtime.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace
{
    constexpr uint32_t kRayMeshCached = 0x00198D20u;
    constexpr uint32_t kRayMesh = 0x00199180u;
    constexpr uint32_t kAffineInverse = 0x0011C390u;
    constexpr uint32_t kRamMask = 0x01FFFFFFu;

    template <typename T>
    T load(const uint8_t *rdram, uint32_t addr)
    {
        T v;
        std::memcpy(&v, rdram + (addr & kRamMask), sizeof(T));
        return v;
    }

    template <typename T>
    void store(uint8_t *rdram, uint32_t addr, T v)
    {
        std::memcpy(rdram + (addr & kRamMask), &v, sizeof(T));
    }

    struct Vec
    {
        float x, y, z, w;
    };

    Vec sub(const Vec &a, const Vec &b) { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }

    // VMULAx / VMADDAy / VMADDz accumulation order.
    float dot(const Vec &a, const Vec &b) { return ((a.x * b.x) + a.y * b.y) + a.z * b.z; }

    // VOPMULA / VOPMSUB
    Vec cross(const Vec &a, const Vec &b)
    {
        return {a.y * b.z - b.y * a.z, a.z * b.x - b.z * a.x, a.x * b.y - b.x * a.y, 0.0f};
    }

    // Edge passes when its cross product is negligible or points against the triangle normal.
    bool edgeOk(const Vec &normal, const Vec &c)
    {
        const float size = (std::fabs(c.x) + std::fabs(c.y)) + std::fabs(c.z);
        if (!std::signbit(0.01f - size)) return true;
        return std::signbit(dot(normal, c));
    }

    struct Segment
    {
        Vec start, dir;
        float best = 5.0f;
    };

    Segment beginSegment(uint8_t *rdram, uint32_t ray, uint32_t hit)
    {
        Segment s;
        s.start = load<Vec>(rdram, ray);
        s.dir = sub(load<Vec>(rdram, ray + 16u), s.start);
        store<uint16_t>(rdram, hit + 20u, 0u);
        return s;
    }

    float distance2(const Vec &p, const Vec &c)
    {
        const float dx = p.x - c.x, dy = p.y - c.y, dz = p.z - c.z;
        return ((dy * dy) + dx * dx) + dz * dz;
    }

    void testGroup(uint8_t *rdram, uint32_t mesh, uint32_t group, uint32_t hit, Segment &s)
    {
        uint32_t strips = load<uint32_t>(rdram, group + 0x14u);
        uint32_t vertex = mesh + load<uint16_t>(rdram, group + 0x20u) * 16u;
        uint32_t normalAddr = mesh + load<uint16_t>(rdram, group + 0x22u) * 16u;
        uint32_t stripCount = load<uint8_t>(rdram, group + 0x24u);
        // Counts of 0 wrap in the original (bne after the decrement); the data never has them.
        for (; stripCount != 0u; --stripCount, strips += 4u)
        {
            const uint32_t isStrip = load<uint8_t>(rdram, strips + 1u);
            const uint32_t step = 16u + (isStrip ^ 1u) * 32u;
            uint32_t odd = 0u;
            for (uint32_t n = load<uint16_t>(rdram, strips + 2u); n != 0u;
                 --n, vertex += step, normalAddr += 16u, odd ^= isStrip)
            {
                const Vec normal = load<Vec>(rdram, normalAddr);
                const Vec v0 = load<Vec>(rdram, vertex);
                const float approach = 0.0f - dot(s.dir, normal);
                const float height = dot(normal, sub(s.start, v0));
                if (!(approach > 0.0f) || !(height > 0.0f)) continue; // back face / start behind it

                const float t = height / approach;
                if (std::signbit(1.0f - t) || !(s.best - t > 0.0f)) continue;

                const Vec p{s.start.x + s.dir.x * t, s.start.y + s.dir.y * t, s.start.z + s.dir.z * t,
                            s.start.w + s.dir.w * t};
                const Vec a = sub(v0, p);
                const Vec b = sub(load<Vec>(rdram, vertex + (2u - odd) * 16u), p);
                const Vec c = sub(load<Vec>(rdram, vertex + (1u + odd) * 16u), p);
                if (!edgeOk(normal, cross(a, b)) || !edgeOk(normal, cross(b, c)) || !edgeOk(normal, cross(c, a)))
                    continue;

                s.best = t;
                store(rdram, hit, p);
                store<uint32_t>(rdram, hit + 16u, normalAddr);
                store<uint64_t>(rdram, hit + 24u, load<uint64_t>(rdram, group + 0x18u));
                store<float>(rdram, hit + 36u, t);
                store<uint16_t>(rdram, hit + 20u, static_cast<uint16_t>(load<uint16_t>(rdram, hit + 20u) | 4u));
                store<uint16_t>(rdram, hit + 32u, load<uint8_t>(rdram, group + 0x25u));
            }
            vertex += isStrip * 32u;
        }
    }

    // a0 = segment (two points), a1 = mesh, a2 = 0 rebuilds the visibility cache, a3 = hit record
    void rayMeshCached(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = getRegU32(ctx, 31);
        const uint32_t ray = getRegU32(ctx, 4), mesh = getRegU32(ctx, 5), hit = getRegU32(ctx, 7);
        const bool useCache = getRegU32(ctx, 6) != 0u;
        Segment s = beginSegment(rdram, ray, hit);
        const Vec end = load<Vec>(rdram, ray + 16u);
        uint32_t group = mesh + 0x10u;
        for (uint32_t n = load<uint16_t>(rdram, mesh + 4u); n != 0u; --n, group += 0x30u)
        {
            const uint32_t strips = load<uint32_t>(rdram, group + 0x14u);
            const uint8_t visible = load<uint8_t>(rdram, strips);
            if (useCache)
            {
                if ((visible & 1u) == 0u) continue;
            }
            else
            {
                const Vec centre = load<Vec>(rdram, group);
                const float radius2 = load<float>(rdram, group + 0x10u);
                if (!(distance2(s.start, centre) <= radius2) && !(distance2(end, centre) <= radius2))
                {
                    store<uint8_t>(rdram, strips, 0u);
                    continue;
                }
                store<uint8_t>(rdram, strips, static_cast<uint8_t>(visible | 1u));
            }
            testGroup(rdram, mesh, group, hit, s);
        }
    }

    // a0 = segment (two points), a1 = mesh, a2 = hit record
    void rayMesh(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = getRegU32(ctx, 31);
        const uint32_t ray = getRegU32(ctx, 4), mesh = getRegU32(ctx, 5), hit = getRegU32(ctx, 6);
        Segment s = beginSegment(rdram, ray, hit);
        uint32_t group = mesh + 0x10u;
        for (uint32_t n = load<uint16_t>(rdram, mesh + 4u); n != 0u; --n, group += 0x30u)
            if (distance2(s.start, load<Vec>(rdram, group)) < load<float>(rdram, group + 0x10u))
                testGroup(rdram, mesh, group, hit, s);
    }

    // a0 = destination, a1 = source: rows (a b c), (d e f), (g h i), translation. v0 = 0 when singular.
    void affineInverse(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = getRegU32(ctx, 31);
        const uint32_t dst = getRegU32(ctx, 4), src = getRegU32(ctx, 5);
        const Vec r0 = load<Vec>(rdram, src), r1 = load<Vec>(rdram, src + 16u);
        const Vec r2 = load<Vec>(rdram, src + 32u), t = load<Vec>(rdram, src + 48u);
        Vec o0{r1.y * r2.z - r1.z * r2.y, 0.0f - (r0.y * r2.z - r0.z * r2.y), r0.y * r1.z - r0.z * r1.y, 0.0f};
        Vec o1{0.0f - (r1.x * r2.z - r1.z * r2.x), r0.x * r2.z - r0.z * r2.x, 0.0f - (r0.x * r1.z - r0.z * r1.x), 0.0f};
        Vec o2{r1.x * r2.y - r1.y * r2.x, 0.0f - (r0.x * r2.y - r0.y * r2.x), r0.x * r1.y - r0.y * r1.x, 0.0f};
        const float det = (r0.x * o0.x + r1.x * o0.y) + r2.x * o0.z;
        if (det == 0.0f)
        {
            std::memset(rdram + (dst & kRamMask), 0, 64);
            setReturnS32(ctx, 0);
            return;
        }
        const float q = 1.0f / det;
        for (Vec *o : {&o0, &o1, &o2})
        {
            o->x *= q;
            o->y *= q;
            o->z *= q;
        }
        const float x = 0.0f - t.x, y = 0.0f - t.y, z = 0.0f - t.z;
        const Vec o3{(o0.x * x + o1.x * y) + o2.x * z, (o0.y * x + o1.y * y) + o2.y * z,
                     (o0.z * x + o1.z * y) + o2.z * z, 1.0f};
        store(rdram, dst, o0);
        store(rdram, dst + 16u, o1);
        store(rdram, dst + 32u, o2);
        store(rdram, dst + 48u, o3);
        setReturnS32(ctx, 1);
    }
}

namespace sr::compat
{
    void installVu0MacFlagFix(PS2Runtime &rt)
    {
        const bool ok = rt.replaceFunction(kRayMeshCached, &rayMeshCached) && rt.replaceFunction(kRayMesh, &rayMesh) &&
                        rt.replaceFunction(kAffineInverse, &affineInverse);
        if (ok)
            sr::log::info("[compat] track collision and matrix inverse: VU0 MAC flag tests done natively");
        else
            sr::log::warn("[compat] VU0 MAC flag fix not fully installed: racers will fall through the track");
    }
}
