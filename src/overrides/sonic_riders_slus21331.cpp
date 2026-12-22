// Game-specific runtime overrides for Sonic Riders (USA, SLUS_213.31).
//
// Every fix for recompiled code lives here (never in generated/), keyed by the
// ELF name + entry point + CRC32 so it can never apply to another build.
// Add bindings as bring-up finds them, e.g.:
//   ps2_game_overrides::bindAddressHandler(rt, 0x00123456, "sceCdRead");

#include "game_overrides.h"
#include "ps2_runtime.h"

#include <iostream>

namespace sr::bringup
{
    void installGsDumpIfRequested(PS2Runtime &rt); // bringup_gsdump.cpp
    void startSamplerIfRequested(PS2Runtime &rt);          // bringup_sampler.cpp
    void installSyscallTracerIfRequested(PS2Runtime &rt);  // syscall_tracer.cpp
    void installWatchIfRequested(PS2Runtime &rt);          // bringup_watch.cpp
    void startPineIfRequested(PS2Runtime &rt);             // bringup_pine.cpp
}

namespace sr::render
{
    void installWidescreen(PS2Runtime &rt); // widescreen.cpp
}
namespace sr::fmv
{
    void installFmvSkipIfRequested(PS2Runtime &rt); // fmv_skip.cpp
}
namespace sr::compat
{
    void installMultitapFix(PS2Runtime &rt);      // compat_multitap.cpp
    void installVif1MarkIrq(PS2Runtime &rt);      // compat_vif1_mark_irq.cpp
    void installThreadPriorityFix(PS2Runtime &rt); // compat_thread_priority.cpp
    void installMainHeapFix(PS2Runtime &rt);       // compat_main_heap.cpp
    void installMainStackFix(PS2Runtime &rt);      // compat_main_stack.cpp
    void installVu0MacFlagFix(PS2Runtime &rt);     // compat_vu0_mac_flags.cpp
    void installClockFix(PS2Runtime &rt);          // compat_clock.cpp
}

namespace sr::input_glue
{
    void installPadInput(PS2Runtime &rt); // pad_input.cpp
}

namespace sr::hle
{
    void installLibsdrHle(PS2Runtime &rt); // hle_libsdr.cpp
}

namespace
{
    constexpr uint32_t kEntry = 0x00100008u;
    constexpr uint32_t kCrc32 = 0x0E2997B9u;

    void applySonicRidersUsa(PS2Runtime &rt)
    {
        std::cout << "[sonic_riders] SLUS_213.31 overrides active" << std::endl;
        sr::compat::installThreadPriorityFix(rt);
        sr::compat::installMainHeapFix(rt);
        sr::compat::installMainStackFix(rt);
        sr::compat::installMultitapFix(rt);
        sr::compat::installVu0MacFlagFix(rt);
        sr::compat::installClockFix(rt);
        sr::compat::installVif1MarkIrq(rt);
        sr::fmv::installFmvSkipIfRequested(rt);
        sr::render::installWidescreen(rt);
        sr::hle::installLibsdrHle(rt);
        sr::input_glue::installPadInput(rt);
        sr::bringup::startSamplerIfRequested(rt);
        sr::bringup::installSyscallTracerIfRequested(rt);
        sr::bringup::installWatchIfRequested(rt);
        sr::bringup::installGsDumpIfRequested(rt);
        sr::bringup::startPineIfRequested(rt);
    }
}

PS2_REGISTER_GAME_OVERRIDE("Sonic Riders (USA)", "SLUS_213.31", kEntry, kCrc32, &applySonicRidersUsa)
