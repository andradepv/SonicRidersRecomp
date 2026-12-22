// Texture upload pacing: delivers the VIF1 i-bit interrupt to the game's handlers in stream order.
//
// The game streams textures through a GIF (PATH3) DMA chain whose tags carry the IRQ bit at each
// point where the next upload would overwrite VRAM still needed by pending draws. With D_CHCR.TIE
// set the chain stops there and the GIF DMAC handler (0x128970, AddDmacHandler cause 2) resumes it
// only once the drawing progress, which the VIF1 draw list reports through MARK + i-bit VIFcodes
// to the VIF1 INTC handler (0x128AD0, AddIntcHandler cause 5), has passed the slot. When it has not,
// the GIF handler sets a pending flag and the VIF1 handler resumes the chain later; the VIF1 handler
// in turn keeps VIF1 stalled (no FBRST.STC) while a texture it needs is still missing.
//
// The runtime raised neither interrupt in stream order: the VIF1 one never, the GIF one only after
// the whole frame had been interpreted. Every texture after the first pause was then never
// uploaded and drew whatever the VRAM ring held ("Press Start" as a blue bar, garbage Player Entry
// panels). src/runtime_patches/ps2_vif1_interpreter.cpp calls this hook between the i-bit VIFcode
// and the next one; the hook runs the game's own handlers right there, GIF stops first, so the
// uploads they release reach the GS at the same point of the draw stream as on hardware.
// The handlers are the game's code, unchanged; they are leaf routines (no stack use).

#include "core/log.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_syscalls.h"
#include "runtime/ps2_memory.h"

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ps2x_ext
{
    using Vif1IrqHook = void (*)(PS2Memory &memory, uint32_t vifcode);
    extern Vif1IrqHook g_vif1IrqHook;
    using IrqFilter = bool (*)(bool dmac, uint32_t cause);
    extern IrqFilter g_irqFilter; // src/runtime_patches/EeScheduler.cpp
}

namespace
{
    constexpr uint32_t kGifDmacHandler = 0x00128970u;  // AddDmacHandler(2, ...)
    constexpr uint32_t kVif1IntcHandler = 0x00128AD0u; // AddIntcHandler(5, ...)
    constexpr uint32_t kHandlerArg = 0x00480000u;      // argument both were registered with
    constexpr uint32_t kGameGp = 0x0047BB70u;
    constexpr uint32_t kHandlerSp = 0x01F00FF0u;       // unused low slot of the callback stack area
    constexpr uint32_t kCauseGif = 2u;

    PS2Runtime *g_rt = nullptr;
    PS2Runtime::RecompiledFunction g_gifHandler = nullptr;
    PS2Runtime::RecompiledFunction g_vifHandler = nullptr;
    thread_local int g_depth = 0;
    thread_local int g_gifStops = 0; // GIF chain stops raised by the handlers' own D2_CHCR writes
    thread_local bool g_gifQueued = false; // a stop raised by the game's own code, queued by the scheduler
    std::atomic<uint64_t> g_irqs{0};
    bool g_trace = false;
    uint64_t g_traceFrom = 1;

    void traceStep(const char *what)
    {
        const uint64_t n = g_irqs.load(std::memory_order_relaxed);
        if (!g_trace || n < g_traceFrom || n >= g_traceFrom + 300)
            return;
        char m[120];
        std::snprintf(m, sizeof(m), "[vif1irq] %s after #%llu depth=%d queued=%d gifchcr=%08X", what, static_cast<unsigned long long>(n),
                      g_depth, g_gifQueued ? 1 : 0, g_rt->memory().readIORegister(0x1000A000u));
        sr::log::info(m);
    }

    void runHandler(PS2Runtime::RecompiledFunction fn, uint32_t pc, uint32_t cause)
    {
        R5900Context c{};
        c.pc = pc;
        SET_GPR_U32(&c, 4, cause);
        SET_GPR_U32(&c, 5, kHandlerArg);
        SET_GPR_U32(&c, 28, kGameGp);
        SET_GPR_U32(&c, 29, kHandlerSp);
        SET_GPR_U32(&c, 31, 0u);
        // Recompiled code returns at block boundaries with pc set to the next block; keep
        // dispatching until the handler's final jr $ra (ra = 0).
        uint8_t *rdram = g_rt->memory().getRDRAM();
        for (int steps = 0; steps < 4096; ++steps)
        {
            fn(rdram, &c, g_rt);
            if (c.pc == 0u)
                return;
            fn = g_rt->lookupFunction(c.pc);
            if (!fn)
                break;
        }
        static bool warned = false;
        if (!warned)
        {
            warned = true;
            char m[96];
            std::snprintf(m, sizeof(m), "[compat] interrupt handler 0x%08X did not return (pc=0x%08X)", pc, c.pc);
            sr::log::warn(m);
        }
    }

    // PS2Runtime::Store32 drains the completed DMAC causes right after the handler's D2_CHCR write
    // and queues them for after the whole VIF1 transfer. That is too late for a stop met while the
    // draw list is being interpreted: with four or more texture batches in a frame (Player Entry)
    // the batches after the next stop were uploaded only once everything had been drawn.
    bool takeGifStop(bool dmac, uint32_t cause)
    {
        if (!dmac || cause != kCauseGif)
            return false;
        traceStep("gif cause");
        if (g_depth == 0)
        {
            g_gifQueued = true; // normal delivery, unless the draw list gets to an i-bit first (below)
            return false;
        }
        ++g_gifStops;
        return true;
    }

    // Replaces 0x128970 for the scheduler's queued delivery. On hardware the frame's first GIF stop
    // interrupts at once, before VIF1 reaches its first MARK; here VIF1 is interpreted inside the
    // game's kick, before anything queued can run. Screens with a video start the chain with a stop
    // that only MARK 0x8001 releases, so the handler must have run by then (Normal Race: every menu
    // texture was missing). onVif1Irq then runs it early and the queued call has nothing left to do.
    void gifHandlerQueued(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        traceStep("queued handler");
        if (!g_gifQueued)
        {
            SET_GPR_U32(ctx, 2, 0u);
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        g_gifQueued = false;
        g_gifHandler(rdram, ctx, runtime);
    }

    // Runs the GIF handler for each GIF chain stop raised so far; other completed channels are
    // dispatched the usual (queued) way. Returns whether a GIF stop was handled.
    bool serviceGifStops(PS2Memory &mem)
    {
        for (uint32_t cause : mem.consumeCompletedDmacCauses())
            ps2_syscalls::dispatchDmacHandlersForCause(mem.getRDRAM(), g_rt, cause); // GIF ones land in takeGifStop
        if (g_gifStops == 0)
            return false;
        // The handler reads the channel's current state, so one run covers what has stopped by now.
        g_gifStops = 0;
        runHandler(g_gifHandler, kGifDmacHandler, kCauseGif);
        return true;
    }

    void onVif1Irq(PS2Memory &mem, uint32_t code)
    {
        if (g_depth != 0) // an i-bit met while a handler's own DMA kick is being interpreted
            return;
        struct DepthGuard
        {
            DepthGuard() { ++g_depth; }
            ~DepthGuard() { --g_depth; }
        } guard;
        const uint64_t n = g_irqs.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n == 1)
            sr::log::info("[compat] first VIF1 i-bit interrupt delivered (texture upload pacing active)");
        if (g_trace && (n & (n - 1)) == 0)
        {
            char m[64];
            std::snprintf(m, sizeof(m), "[vif1irq] count %llu", static_cast<unsigned long long>(n));
            sr::log::info(m);
        }

        if (g_gifQueued) // stop from the frame's initial GIF kick
        {
            g_gifQueued = false;
            ++g_gifStops;
        }
        const bool early = serviceGifStops(mem);
        const uint32_t mark = mem.readIORegister(0x10003C30u), stat = mem.readIORegister(0x10003C00u);
        runHandler(g_vifHandler, kVif1IntcHandler, 5u);    // reads MARK, may resume the GIF chain
        int resumed = 0;
        for (; resumed < 256 && serviceGifStops(mem); ++resumed) // the resumed chain's next stops
        {
        }
        if (g_trace && n >= g_traceFrom && n < g_traceFrom + 300)
        {
            const uint8_t *r = mem.getRDRAM();
            auto h = [r](uint32_t a) { uint16_t v; std::memcpy(&v, r + a, 2); return v; };
            char msg[200];
            std::snprintf(msg, sizeof(msg),
                          "[vif1irq] #%llu code=%08X stat=%08X mark=%04X early=%d resumedStops=%d | 478=%u 47a=%u 47c=%u 47e=%u 480=%d 482=%u 484=%u gifchcr=%08X",
                          static_cast<unsigned long long>(n), code, stat, mark, early ? 1 : 0, resumed, h(0x480478), h(0x48047A),
                          h(0x48047C), h(0x48047E), static_cast<int16_t>(h(0x480480)), h(0x480482), h(0x480484),
                          mem.readIORegister(0x1000A000u));
            sr::log::info(msg);
        }
    }
}

namespace sr::compat
{
    void installVif1MarkIrq(PS2Runtime &rt)
    {
        if (const char *v = std::getenv("SR_NO_VIF1_IRQ"); v && *v && *v != '0')
            return;
        g_rt = &rt;
        g_gifHandler = rt.lookupFunction(kGifDmacHandler);
        g_vifHandler = rt.lookupFunction(kVif1IntcHandler);
        if (!g_gifHandler || !g_vifHandler)
        {
            sr::log::warn("[compat] VIF1 interrupt handlers not found; texture upload pacing disabled");
            return;
        }
        if (const char *t = std::getenv("SR_TRACE_VIF1IRQ"); t && *t)
        {
            g_trace = true;
            g_traceFrom = std::strtoull(t, nullptr, 10);
        }
        if (!rt.replaceFunction(kGifDmacHandler, &gifHandlerQueued))
            return;
        ps2x_ext::g_vif1IrqHook = &onVif1Irq;
        ps2x_ext::g_irqFilter = &takeGifStop;
        sr::log::info("[compat] VIF1 i-bit interrupts delivered in stream order (handlers 0x128AD0/0x128970)");
    }
}
