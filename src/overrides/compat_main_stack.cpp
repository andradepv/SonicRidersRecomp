// Compatibility fix: keep the runtime's interrupt/callback stacks off the main thread stack.
//
// crt0 (0x1001A0..0x1001C8) calls SetupThread(gp, stack = -1, size = 0x10000). PS2Recomp
// then starts the main thread at sp = 0x02000000 - 0x10000 = 0x01FF0000, so the live stack
// grows down through [0x01FE0000, 0x01FF0000). SetupThread excludes [0x01FF0000, 0x02000000)
// from the async callback stack area, i.e. the part *above* sp, and the first 16 KB stack
// handed to an interrupt handler is [0x01FEC000, 0x01FF0000): the timer INTC handler
// (0x10D450) then overwrites the main thread's saved $ra and the thread "returns" to 0.
//
// Applied before execution starts (game overrides run inside loadELF, after the runtime
// resets the callback stack area): lowers the callback stack top below the real stack.

#include "core/log.h"
#include "ps2_runtime.h"

namespace sr::compat
{
    namespace
    {
        constexpr uint32_t kMainStackSize = 0x10000u; // crt0 SetupThread a2
        constexpr uint32_t kMainStackTop = 0x02000000u - kMainStackSize;
        constexpr uint32_t kMainStackBase = kMainStackTop - kMainStackSize;
    }

    void installMainStackFix(PS2Runtime &rt)
    {
        rt.excludeAsyncCallbackStackRange(kMainStackBase, 0x02000000u);
        sr::log::info("[compat] callback stacks kept below 0x01FE0000 (main stack 0x01FE0000-0x01FF0000)");
    }
}
