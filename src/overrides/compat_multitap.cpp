// Multitap connection query (game helper at 0x2067F0, libmtap-style).
//
// int mtapConnection(int port, int *connected, int *slots)
//   copies a 128-byte status block that MTAPMAN.IRX DMAs into EE RAM (0x8A52C0),
//   returns 0 if the block's "valid" word is 0, else writes connected[port] (word 6+port)
//   and slots[port] (word 10+port) and returns 1.
//
// The runtime does not emulate MTAPMAN's status DMA, so the block stays zero and the
// helper returns without writing the outputs. The pad poller (0x205470) then combines
// two uninitialised stack words into its multitap mask (gp-0x6008), which is >= 4 most
// frames, and skips the whole pad update: Start on the title screen is seen ~1.5x/s at
// random instead of every frame.
//
// Until multitap is supported (M7, 4 players), answer like a PS2 with no multitap:
// both ports report "not connected", one slot each.

#include "core/log.h"
#include "ps2_runtime.h"

#include <cstring>

namespace
{
    constexpr uint32_t kMtapConnection = 0x002067F0u;

    void mtapConnection(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = getRegU32(ctx, 31);
        const uint32_t connected = getRegU32(ctx, 5);
        const uint32_t slots = getRegU32(ctx, 6);
        auto store = [rdram](uint32_t addr, uint32_t value) {
            const uint32_t a = addr & 0x01FFFFFFu;
            if (addr != 0 && a + 4 <= 0x02000000u)
                std::memcpy(rdram + a, &value, 4);
        };
        store(connected, 0u);
        store(slots, 1u);
        setReturnS32(ctx, 1);
    }
}

namespace sr::compat
{
    void installMultitapFix(PS2Runtime &rt)
    {
        if (rt.replaceFunction(kMtapConnection, &mtapConnection))
            sr::log::info("[compat] multitap query answers 'no multitap' (MTAPMAN status DMA not emulated)");
    }
}
