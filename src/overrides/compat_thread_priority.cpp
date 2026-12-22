// Compatibility fix: EE thread priority 0.
//
// The real EE kernel accepts priorities 0..127 (0 = highest). PS2Recomp's EeScheduler
// rejects 0 in createThread/changePriority with KE_ILLEGAL_PRIORITY (-403). Sonic Riders
// creates its four CD/IOP worker threads (entries 0x21BFB8, 0x21C0A8, 0x21C1B0, 0x21C2A0)
// at priority 0; when that fails the main thread sleeps forever waiting for them.
//
// Workaround without touching the submodule: map priority 0 -> 1 (the highest the runtime
// accepts; no other Sonic Riders thread uses 1, so relative order is preserved), and put
// the guest's ThreadParam back as it was afterwards. Remove once fixed upstream.

#include "ps2_runtime.h"
#include "ps2_syscalls.h"

#include <cstring>

namespace sr::compat
{
    namespace
    {
        constexpr uint32_t kCreateThreadWrapper = 0x001022E0u;         // syscall 0x20
        constexpr uint32_t kChangeThreadPriorityWrapper = 0x00102370u; // syscall 0x29
        constexpr uint32_t kParamPriorityOffset = 20;                  // ee_thread_t.initial_priority
    }

    // Replacements registered with replaceFunction() stand in for a whole guest function, so
    // like the generated syscall stubs they must "return" by setting pc = $ra first; otherwise
    // a reschedule resumes the thread at the wrapper's entry and the syscall runs again.
    void CreateThreadPrio0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        ctx->pc = getRegU32(ctx, 31);
        const uint32_t param = getRegU32(ctx, 4) & 0x01FFFFFFu;
        int32_t prio = 0;
        const bool inRange = param + kParamPriorityOffset + 4 <= 0x02000000u;
        if (inRange)
            std::memcpy(&prio, rdram + param + kParamPriorityOffset, 4);
        if (inRange && prio == 0)
        {
            const int32_t one = 1;
            std::memcpy(rdram + param + kParamPriorityOffset, &one, 4);
            ps2_syscalls::CreateThread(rdram, ctx, rt);
            std::memcpy(rdram + param + kParamPriorityOffset, &prio, 4);
            return;
        }
        ps2_syscalls::CreateThread(rdram, ctx, rt);
    }

    void ChangeThreadPriorityPrio0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        ctx->pc = getRegU32(ctx, 31);
        if (getRegU32(ctx, 5) == 0)
            ctx->r[5] = _mm_insert_epi32(ctx->r[5], 1, 0); // a1 = new priority
        ps2_syscalls::ChangeThreadPriority(rdram, ctx, rt);
    }

    void installThreadPriorityFix(PS2Runtime &rt)
    {
        rt.replaceFunction(kCreateThreadWrapper, &CreateThreadPrio0);
        rt.replaceFunction(kChangeThreadPriorityWrapper, &ChangeThreadPriorityPrio0);
    }
}
