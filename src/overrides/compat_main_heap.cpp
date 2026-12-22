// Compatibility fix: main game heap reservation (SLUS_213.31).
//
// At boot (FUN_002049e0 @ 0x204B50..0x204BA4) the game sizes its main heap as
//     size = 0x01F70000 - _end(0x00961380)            (~22.06 MB)
// takes it with malloc(size) (0x37DD20 -> _malloc_r, bound to the runtime HLE), stores
// the block in gp-0x6014 and calls heapInit(base, base + size) @ 0x00203DD0.
//
// PS2Recomp's guest heap is [end of ELF + pad, 0x01F00000): about 21.6 MB, because the top
// 1 MB is reserved for the runtime's async callback stacks. The malloc fails, the game
// initialises its heap at address 0 and every bump allocation lands on low memory and
// then the code/data segment (seen as a decompressor overwriting a callback pointer at
// 0x40E400 and an IndirectCall to garbage).
//
// Fix: wrap heapInit. When it is called with base == 0, reserve the largest block the
// runtime heap can still give (so nothing else is handed that memory later), store it
// where the game keeps the block pointer and initialise the heap over exactly that block
// (0x70000 bytes short of the request). Moving the base or extending the heap over the
// runtime's callback-stack area was tried and breaks boot (loaded-data relocation at
// 0x3097F0 writes into .data).

#include "core/log.h"
#include "ps2_runtime.h"

#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <thread>

namespace
{
    // Game heap bump allocator: a0 = alignment, a1 = size, returns v0 (no clearing).
    // 0x203F20 is its top-down counterpart (same block, list at gp-0x604C), same arguments.
    constexpr uint32_t kBumpAlloc = 0x00203E10u;
    constexpr uint32_t kTopAlloc = 0x00203F20u;
    PS2Runtime::RecompiledFunction g_bumpAlloc = nullptr;
    PS2Runtime::RecompiledFunction g_topAlloc = nullptr;

    void zeroResult(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, PS2Runtime::RecompiledFunction original)
    {
        const uint32_t size = (getRegU32(ctx, 5) + 3u) & ~3u;
        original(rdram, ctx, rt);
        const uint32_t p = getRegU32(ctx, 2) & 0x01FFFFFFu;
        if (p && size && p + size <= 0x02000000u)
            std::memset(rdram + p, 0, size);
    }

    void bumpAllocZeroed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) { zeroResult(rdram, ctx, rt, g_bumpAlloc); }
    void topAllocZeroed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) { zeroResult(rdram, ctx, rt, g_topAlloc); }
}

namespace sr::compat
{
    namespace
    {
        constexpr uint32_t kHeapInit = 0x00203DD0u;
        constexpr int32_t kHeapBlockGpOffset = -0x6014; // gp-0x6014: block returned by malloc
        constexpr uint32_t kMinHeap = 16u * 1024u * 1024u;
        constexpr uint32_t kStep = 64u * 1024u;

        PS2Runtime::RecompiledFunction g_originalHeapInit = nullptr;

        void setReg(R5900Context *ctx, int reg, uint32_t v)
        {
            ctx->r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(v)));
        }

        void heapInitWrapper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t base = getRegU32(ctx, 4);
            const uint32_t end = getRegU32(ctx, 5);
            if (base == 0 && end > kMinHeap)
            {
                const uint32_t requested = end; // base 0 => end == requested size
                // largest block the runtime heap can give, in 64 KB steps: this leaves a few KB
                // of runtime heap free, which the game's later small mallocs need (taking it
                // all, or moving the heap base, breaks boot).
                uint32_t size = requested;
                uint32_t block = 0;
                while (size >= kMinHeap && (block = rt->guestMalloc(size, 64u)) == 0)
                    size -= kStep;
                char msg[160];
                if (block)
                {
                    const uint32_t gp = getRegU32(ctx, 28);
                    const uint32_t slot = (gp + kHeapBlockGpOffset) & 0x01FFFFFFu;
                    std::memcpy(rdram + slot, &block, 4);
                    const uint32_t heapEnd = block + size;
                    setReg(ctx, 4, block);
                    setReg(ctx, 5, heapEnd);
                    std::snprintf(msg, sizeof(msg),
                                  "[compat] main heap: requested 0x%X bytes, runtime block 0x%X at 0x%08X, game heap 0x%08X-0x%08X",
                                  requested, size, block, block, heapEnd);
                    sr::log::warn(msg);
                }
                else
                {
                    std::snprintf(msg, sizeof(msg), "[compat] main heap: could not reserve even 0x%X bytes", kMinHeap);
                    sr::log::error(msg);
                }
            }
            g_originalHeapInit(rdram, ctx, rt);
        }
    }

    void installMainHeapFix(PS2Runtime &rt)
    {
        if (const char *z = std::getenv("SR_HEAP_ZERO"); z && *z && *z != '0')
        {
            g_bumpAlloc = rt.lookupFunction(kBumpAlloc);
            if (g_bumpAlloc && rt.replaceFunction(kBumpAlloc, &bumpAllocZeroed))
                sr::log::info("[compat] game heap bump allocator returns zeroed blocks");
            g_topAlloc = rt.lookupFunction(kTopAlloc);
            if (g_topAlloc && rt.replaceFunction(kTopAlloc, &topAllocZeroed))
                sr::log::info("[compat] game heap top allocator returns zeroed blocks");
        }
        // SR_WATCHDOG: log the game heap's remaining bytes (gp-0x6060; the bump allocator at
        // 0x203E10 has no bounds check, so a negative value means it overran its block).
        if (const char *w = std::getenv("SR_WATCHDOG"); w && *w && *w != '0')
        {
            uint8_t *rdram = rt.memory().getRDRAM();
            std::thread([rdram] {
                int32_t lowest = INT32_MAX;
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    int32_t remaining, cur;
                    std::memcpy(&remaining, rdram + 0x00475B10u, 4);
                    std::memcpy(&cur, rdram + 0x00475B18u, 4);
                    if (remaining < lowest) lowest = remaining;
                    char msg[128];
                    std::snprintf(msg, sizeof(msg), "[heap] game heap ptr=0x%08X remaining=%d (lowest %d)",
                                  static_cast<uint32_t>(cur), remaining, lowest);
                    sr::log::info(msg);
                }
            }).detach();
        }
        g_originalHeapInit = rt.lookupFunction(kHeapInit);
        if (g_originalHeapInit) rt.replaceFunction(kHeapInit, &heapInitWrapper);
    }
}
