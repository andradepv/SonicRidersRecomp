// Widescreen races (Hor+): more to see at the sides, same height, nothing stretched. SR_WIDESCREEN=1
// (main.cpp sets it from settings.toml) or the in-game menu; otherwise the window asks for 4:3 and nothing changes.
//
// The game keeps drawing 640x448; only what those 640 columns stand for changes, and the window shows them
// as wide as g_srPictureAspect says.
//
// 3D: every camera builds its matrix with 0x126EE0 (matrix, angle, aspect, near, far), where x is scaled by
//   cot(angle/2)/aspect and y by cot(angle/2). A larger aspect is therefore Hor+ by itself. The clip planes
//   (0x134E10) are derived from that same matrix, so culling follows.
// 2D: sprites (0x12C110, 0x12FF30) turn screen coordinates into GS ones with an offset and a scale at 0x480330
//   (x offset, x scale, y offset, y scale), written once at start-up (0x127410). Setting the x pair for the length
//   of a call narrows the sprite by the same factor the window widens it:
//   - HUD: towards the centre of the screen, so it keeps its 4:3 layout;
//   - sprites that sit on a point of the world (labels over the rivals and the like): around their own centre,
//     because that point was projected with the wide camera;
//   - sprites that cover the whole width (backgrounds, loading): untouched.
//   Flat polygons (0x12D220, 0x12E600: fades and lines in the world) are not touched either.
// Menus and videos are 4:3 paintings and are shown as such. The picture is wide from the first call of the race
// camera until the scene number (0x473C00: 8 in a race, 1 in the menus) changes, so the pause stays wide.

#include "core/log.h"
#include "ps2_runtime.h"
#include "sr_widescreen.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

namespace
{
    constexpr uint32_t kSetPerspective = 0x00126EE0u;
    constexpr uint32_t kRaceCameraReturn = 0x00191A60u;
    constexpr uint32_t kSprite = 0x0012C110u;
    constexpr uint32_t kQuads = 0x0012FF30u;
    constexpr uint32_t kSpriteXform = 0x00480330u;
    constexpr uint32_t kScene = 0x00473C00u;
    constexpr uint32_t kSpriteFlat = 0x00474FF0u;   // 0x12C110: 1 without texture
    constexpr uint32_t kQuadsTextured = 0x00475090u; // 0x12FF30: 1 with texture
    constexpr uint32_t kFlatVertex = 12u, kTexturedVertex = 20u; // x, y, colour, and u, v with a texture
    constexpr uint32_t kMovieStatus = 0x0024DC68u; // polled while a video plays (fmv_skip.cpp); returns 2 then
    constexpr uint64_t kIdle = 4;                  // vblanks; a race sets its camera every one or two
    // Code whose sprites sit on a point of the world: 0x19A840, 0x19B050 (labels) and 0x1AA4D0 (an effect).
    constexpr uint32_t kInWorld[][2] = {{0x0019A840u, 0x0019AC50u}, {0x0019B050u, 0x0019B420u}, {0x001AA4D0u, 0x001AD300u}};

    // The helpers that build a sprite for those functions (hooked only for SR_WIDE_SITES). Their caller tells which part of the HUD it is.
    constexpr uint32_t kHelper[] = {0x0019A430u, 0x0019A840u, 0x0019AC60u, 0x0019B050u, 0x002AF220u, 0x002AF4D0u, 0x002AF770u};
    constexpr int kHelpers = 7;

    PS2Runtime::RecompiledFunction g_helper[kHelpers] = {};
    uint32_t g_caller = 0; // return address of the helper being run

    template <int I>
    void helper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        g_caller = getRegU32(ctx, 31);
        g_helper[I](rdram, ctx, rt);
    }

    PS2Runtime *g_runtime = nullptr;
    PS2Runtime::RecompiledFunction g_setPerspective = nullptr, g_sprite = nullptr, g_quads = nullptr, g_movieStatus = nullptr;
    std::atomic<float> g_aspect{kSrTvAspect};  // of the race camera in use
    std::atomic<uint32_t> g_raceScene{0};      // scene number the race camera was last used in; 0: none
    std::atomic<uint64_t> g_cameraTick{0}, g_movieTick{0};

    float loadF(const uint8_t *rdram, uint32_t addr)
    {
        float v;
        std::memcpy(&v, rdram + (addr & 0x01FFFFFFu), 4);
        return v;
    }

    uint32_t loadU(uint32_t addr)
    {
        uint32_t v;
        std::memcpy(&v, g_runtime->memory().getRDRAM() + addr, 4);
        return v;
    }

    uint64_t now() { return g_runtime->memory().gs().vsyncTick.load(std::memory_order_relaxed); }

    // Called by the game's threads and by the window.
    float pictureAspect()
    {
        // Leaving the race forgets it: Story comes back to scene 8 for the card with the next race's goal, a 4:3
        // painting, long before the camera of that race is first used.
        uint32_t scene = g_raceScene.load(std::memory_order_relaxed);
        const auto forget = [&] { g_raceScene.compare_exchange_strong(scene, 0, std::memory_order_relaxed); return kSrTvAspect; };
        if (scene == 0) return kSrTvAspect;
        if (loadU(kScene) != scene) return forget();
        const uint64_t tick = now(), movie = g_movieTick.load(std::memory_order_relaxed);
        if (movie != 0 && tick <= movie + kIdle && tick > g_cameraTick.load(std::memory_order_relaxed) + kIdle) return forget();
        return g_aspect.load(std::memory_order_relaxed);
    }

    void movieStatus(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        g_movieStatus(rdram, ctx, rt);
        if (getRegU32(ctx, 2) == 2u) g_movieTick.store(now(), std::memory_order_relaxed);
    }

    void setPerspective(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (getRegU32(ctx, 31) == kRaceCameraReturn)
        {
            const float aspect = g_srWindowAspect.load(std::memory_order_relaxed);
            g_aspect.store(aspect, std::memory_order_relaxed);
            g_cameraTick.store(now(), std::memory_order_relaxed);
            g_raceScene.store(loadU(kScene), std::memory_order_relaxed);
            ctx->f[12] *= aspect / kSrTvAspect;
        }
        g_setPerspective(rdram, ctx, rt);
    }

    // Diagnostic (SR_WIDE_SITES=1): where each sprite function is called from and what area it covers.
    struct Area { float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f; uint32_t n = 0; };
    void note(uint32_t function, uint32_t site, float x0, float x1, float y0, float y1, uint64_t tick)
    {
        static const bool on = std::getenv("SR_WIDE_SITES") != nullptr;
        if (!on) return;
        static std::map<uint64_t, Area> areas;
        static uint64_t next = 0;
        Area &a = areas[(uint64_t(function) << 32) | site];
        a.x0 = std::min(a.x0, x0); a.x1 = std::max(a.x1, x1); a.y0 = std::min(a.y0, y0); a.y1 = std::max(a.y1, y1); ++a.n;
        if (tick < next) return;
        next = tick + 300;
        for (const auto &[key, v] : areas)
            std::printf("[site] %llu %08x %08x n %u x %.0f..%.0f y %.0f..%.0f\n", static_cast<unsigned long long>(tick), static_cast<uint32_t>(key >> 32),
                        static_cast<uint32_t>(key), v.n, v.x0, v.x1, v.y0, v.y1);
        std::fflush(stdout);
        areas.clear();
    }

    void drawSprite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, PS2Runtime::RecompiledFunction draw, uint32_t vertices, uint32_t count,
                    uint32_t vertexSize)
    {
        const float aspect = pictureAspect();
        if (aspect == kSrTvAspect || count == 0 || count > 4096u)
            return draw(rdram, ctx, rt);

        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (uint32_t i = 0; i < count; ++i)
        {
            const float x = loadF(rdram, vertices + i * vertexSize), y = loadF(rdram, vertices + i * vertexSize + 4u);
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
        const uint32_t site = getRegU32(ctx, 31);
        note(site, g_caller, x0, x1, y0, y1, now());
        if (x0 <= 1.0f && x1 >= 639.0f && y0 <= 1.0f && y1 >= 447.0f)
            return draw(rdram, ctx, rt);

        const float narrow = kSrTvAspect / aspect;
        float centre = 320.0f;
        for (const auto &range : kInWorld)
            if (site >= range[0] && site < range[1]) centre = (x0 + x1) * 0.5f;
        const float base[2] = {loadF(rdram, kSpriteXform), loadF(rdram, kSpriteXform + 4u)};
        const float narrowed[2] = {base[0] + base[1] * centre * (1.0f - narrow), base[1] * narrow};
        std::memcpy(rdram + kSpriteXform, narrowed, 8);
        draw(rdram, ctx, rt);
        std::memcpy(rdram + kSpriteXform, base, 8);
    }

    // (kind, vertices, count, ...) and (vertices of a pair of corners, count)
    void sprite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        drawSprite(rdram, ctx, rt, g_sprite, getRegU32(ctx, 5), getRegU32(ctx, 6), loadU(kSpriteFlat) == 1u ? kFlatVertex : kTexturedVertex);
    }
    void quads(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        drawSprite(rdram, ctx, rt, g_quads, getRegU32(ctx, 4), getRegU32(ctx, 5), loadU(kQuadsTextured) == 1u ? kTexturedVertex : kFlatVertex);
    }
}

namespace sr::render
{
    void installWidescreen(PS2Runtime &rt)
    {
        g_runtime = &rt;
        g_setPerspective = rt.lookupFunction(kSetPerspective);
        g_sprite = rt.lookupFunction(kSprite);
        g_quads = rt.lookupFunction(kQuads);
        g_movieStatus = rt.lookupFunction(kMovieStatus);
        bool ok = g_setPerspective && g_sprite && g_quads && g_movieStatus && rt.replaceFunction(kMovieStatus, &movieStatus) && rt.replaceFunction(kSetPerspective, &setPerspective) &&
                  rt.replaceFunction(kSprite, &sprite) && rt.replaceFunction(kQuads, &quads);
        const PS2Runtime::RecompiledFunction helpers[] = {&helper<0>, &helper<1>, &helper<2>, &helper<3>, &helper<4>, &helper<5>, &helper<6>};
        for (int i = 0; i < kHelpers && ok && std::getenv("SR_WIDE_SITES"); ++i)
        {
            g_helper[i] = rt.lookupFunction(kHelper[i]);
            ok = g_helper[i] && rt.replaceFunction(kHelper[i], helpers[i]);
        }
        if (ok)
            g_srPictureAspect = &pictureAspect;
        if (ok)
            sr::log::info("[wide] ready: races can fill the window (Hor+), HUD keeps its shape");
        else
            sr::log::warn("[wide] not fully installed: the picture may be stretched");
    }
}
