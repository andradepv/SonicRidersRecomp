// The console's clock runs on Japan time whatever the owner's time zone; games convert it with the zone of the system
// settings (sceScfGetLocalTimefromRTC). The runtime gives the PC's zone in the settings but also local time in the
// clock, so the conversion was applied twice: a save made at 00:16 in Brazil was dated the day before.

#include "core/log.h"
#include "ps2_runtime.h"

#include <ctime>

namespace
{
    constexpr uint32_t kReadClock = 0x00111EE0u; // sceCdReadClock(sceCdCLOCK *)
    PS2Runtime::RecompiledFunction g_original = nullptr;

    void readClock(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t clock = getRegU32(ctx, 4) & 0x01FFFFFFu;
        g_original(rdram, ctx, rt);
        const std::time_t japan = std::time(nullptr) + 9 * 3600;
        std::tm t{};
        if (getRegU32(ctx, 2) != 1u || clock + 8u > 0x02000000u || gmtime_s(&t, &japan) != 0) return;
        const auto bcd = [](int v) { return static_cast<uint8_t>(v / 10 * 16 + v % 10); };
        uint8_t *out = rdram + clock; // status, second, minute, hour, pad, day, month, year
        out[1] = bcd(t.tm_sec);
        out[2] = bcd(t.tm_min);
        out[3] = bcd(t.tm_hour);
        out[5] = bcd(t.tm_mday);
        out[6] = bcd(t.tm_mon + 1);
        out[7] = bcd(t.tm_year % 100);
    }
}

namespace sr::compat
{
    void installClockFix(PS2Runtime &rt)
    {
        g_original = rt.lookupFunction(kReadClock);
        if (!g_original || !rt.replaceFunction(kReadClock, &readClock))
            sr::log::warn("[compat] clock fix not installed: save dates may be off by hours");
    }
}
