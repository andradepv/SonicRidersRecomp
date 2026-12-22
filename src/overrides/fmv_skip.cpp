// Optional skip of the intro movies (TITLE_P.SFD, played at boot, and OPENING.SFD), for testing and for players who
// want it: SR_SKIP_OPENING=1.
//
// The movie task (state machine at 0x280370, task block at *(gp-0x6018)) plays the
// movie whose index into the table at 0x408C60 is task->sub->id (+0x10 -> +0x04):
// 0 TITLE_P, 1 OPENING, 2 STORY, 3 ENDING, 4/5 TUTO_P, 6..11 MENU01-06.
// While playing, the task polls the Sofdec handle status (0x24DC68) and then ANDs the
// pad's newly-pressed buttons with sub->skipMask (+0x08); a hit sets bit 0x10 in
// sub->flags (+0x0C), and the task then stops the movie through its normal path.
// The hook sets that same "skip requested" bit right after the status poll, exactly as
// a button press would. No game data is changed.
// Only the movie of the boot is skipped, once: the same file is "Title" in Extra > Theater, preview included, and
// there the player asked for it.

#include "core/log.h"
#include "ps2_runtime.h"

#include <cstdlib>
#include <cstring>

namespace
{
    constexpr uint32_t kPlayerGetStatus = 0x0024DC68u;
    constexpr uint32_t kMovieTaskPtr = 0x00475B58u; // gp-0x6018
    constexpr uint32_t kStatusPlaying = 2u;
    constexpr uint32_t kSkipRequested = 0x10u;
    constexpr uint32_t kMovieOpening = 1u; // ids 0 (TITLE_P, the boot intro) and 1 (OPENING)

    PS2Runtime::RecompiledFunction g_original = nullptr;
    bool g_done = false; // game thread only

    uint32_t read32(const uint8_t *rdram, uint32_t addr)
    {
        const uint32_t a = addr & 0x01FFFFFFu;
        if (addr == 0 || a + 4 > 0x02000000u) return 0;
        uint32_t v;
        std::memcpy(&v, rdram + a, 4);
        return v;
    }

    void getStatusSkippingOpening(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        g_original(rdram, ctx, rt);
        if (g_done || getRegU32(ctx, 2) != kStatusPlaying) return;
        const uint32_t task = read32(rdram, kMovieTaskPtr);
        const uint32_t sub = read32(rdram, task + 0x10);
        if (task && sub && read32(rdram, sub + 4) <= kMovieOpening)
        {
            const uint32_t flags = read32(rdram, sub + 0x0C);
            if (!(flags & kSkipRequested))
            {
                const uint32_t v = flags | kSkipRequested;
                std::memcpy(rdram + ((sub + 0x0C) & 0x01FFFFFFu), &v, 4);
                g_done = true;
                sr::log::info("[fmv] SR_SKIP_OPENING: intro movie skip requested");
            }
        }
    }
}

namespace sr::fmv
{
    void installFmvSkipIfRequested(PS2Runtime &rt)
    {
        const char *v = std::getenv("SR_SKIP_OPENING");
        if (!v || !*v || *v == '0') return;
        g_original = rt.lookupFunction(kPlayerGetStatus);
        if (g_original && rt.replaceFunction(kPlayerGetStatus, &getStatusSkippingOpening))
            sr::log::info("[fmv] opening movie will be skipped (SR_SKIP_OPENING)");
    }
}
