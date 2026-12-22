// Bring-up syscall tracer for SLUS_213.31. Enabled with SR_TRACE_SYSCALLS=1.
//
// Wraps the libkernel syscall wrappers (addresses verified against the $v1 syscall
// number in each wrapper) with a logger that prints the caller ($ra), the running EE
// thread and a0..a3, then forwards to the runtime's own HLE handler unchanged.

#include "ps2_runtime.h"
#include "ps2_syscalls.h"
#include "runtime/ee_scheduler.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace sr::compat
{
    void CreateThreadPrio0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);
    void ChangeThreadPriorityPrio0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);
}

namespace sr::bringup
{
    namespace
    {
        std::mutex g_mutex;

        int runningThread(PS2Runtime *rt)
        {
            return rt->eeScheduler().snapshot().runningThreadId;
        }

        // SR_TRACE_SYSCALLS_AFTER=seconds: stay silent until then (e.g. to look at a race only).
        bool quiet()
        {
            static const auto t0 = std::chrono::steady_clock::now();
            static const double after = [] {
                const char *v = std::getenv("SR_TRACE_SYSCALLS_AFTER");
                return v ? std::atof(v) : 0.0;
            }();
            return after > 0.0 &&
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < after;
        }

        void trace(const char *name, R5900Context *ctx, PS2Runtime *rt)
        {
            if (quiet()) return;
            std::lock_guard lock(g_mutex);
            const double ts = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            std::printf("[sys] %.4f ", ts);
            std::printf("[sys] T%d %-18s ra=%08x a0=%08x a1=%08x a2=%08x a3=%08x\n", runningThread(rt), name,
                        getRegU32(ctx, 31), getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6),
                        getRegU32(ctx, 7));
            std::fflush(stdout);
        }

        void traceResult(const char *name, R5900Context *ctx)
        {
            if (quiet()) return;
            std::lock_guard lock(g_mutex);
            std::printf("[sys]    %-18s -> v0=%d (0x%08x)\n", name, static_cast<int32_t>(getRegU32(ctx, 2)),
                        getRegU32(ctx, 2));
            std::fflush(stdout);
        }

        void dumpThreadParam(uint8_t *rdram, uint32_t addr)
        {
            // ee_thread_t: status, func, stack, stack_size, gp_reg, initial_priority, current_priority, attr, option
            const uint32_t a = addr & 0x01FFFFFFu;
            if (a + 36 > 0x02000000u) return;
            uint32_t w[9];
            std::memcpy(w, rdram + a, sizeof(w));
            std::lock_guard lock(g_mutex);
            std::printf("[sys]    param@%08x func=%08x stack=%08x size=%08x gp=%08x prio=%d attr=%08x option=%08x\n",
                        addr, w[1], w[2], w[3], w[4], static_cast<int32_t>(w[5]), w[7], w[8]);
            std::fflush(stdout);
        }

#define SR_TRACE_WRAP(NAME, HANDLER)                                              \
    void trace_##NAME(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)          \
    {                                                                             \
        trace(#NAME, ctx, rt);                                                    \
        if (std::strcmp(#NAME, "CreateThread") == 0)                              \
            dumpThreadParam(rdram, getRegU32(ctx, 4));                            \
        ctx->pc = getRegU32(ctx, 31); /* return like the generated stubs do */    \
        HANDLER(rdram, ctx, rt);                                                  \
        traceResult(#NAME, ctx);                                                  \
    }

        SR_TRACE_WRAP(AddIntcHandler, ps2_syscalls::AddIntcHandler)
        SR_TRACE_WRAP(AddIntcHandler2, ps2_syscalls::AddIntcHandler2)
        SR_TRACE_WRAP(AddDmacHandler, ps2_syscalls::AddDmacHandler)
        SR_TRACE_WRAP(AddDmacHandler2, ps2_syscalls::AddDmacHandler2)
        SR_TRACE_WRAP(EnableIntc, ps2_syscalls::EnableIntc)
        SR_TRACE_WRAP(EnableDmac, ps2_syscalls::EnableDmac)
        SR_TRACE_WRAP(CreateThread, sr::compat::CreateThreadPrio0)
        SR_TRACE_WRAP(StartThread, ps2_syscalls::StartThread)
        SR_TRACE_WRAP(SleepThread, ps2_syscalls::SleepThread)
        SR_TRACE_WRAP(WakeupThread, ps2_syscalls::WakeupThread)
        SR_TRACE_WRAP(iWakeupThread, ps2_syscalls::iWakeupThread)
        SR_TRACE_WRAP(CreateSema, ps2_syscalls::CreateSema)
        SR_TRACE_WRAP(WaitSema, ps2_syscalls::WaitSema)
        SR_TRACE_WRAP(SignalSema, ps2_syscalls::SignalSema)
        SR_TRACE_WRAP(iSignalSema, ps2_syscalls::iSignalSema)
        SR_TRACE_WRAP(SetVSyncFlag, ps2_syscalls::SetVSyncFlag)
        SR_TRACE_WRAP(ChangeThreadPriority, sr::compat::ChangeThreadPriorityPrio0)
        SR_TRACE_WRAP(RotateThreadReadyQueue, ps2_syscalls::RotateThreadReadyQueue)
        SR_TRACE_WRAP(ReferThreadStatus, ps2_syscalls::ReferThreadStatus)
        SR_TRACE_WRAP(SuspendThread, ps2_syscalls::SuspendThread)
        SR_TRACE_WRAP(ResumeThread, ps2_syscalls::ResumeThread)
#undef SR_TRACE_WRAP

        struct Hook
        {
            uint32_t addr;
            PS2Runtime::RecompiledFunction fn;
        };

        // SLUS_213.31 libkernel wrapper addresses (0x1021D0 / 0x102200 are the "2" variants:
        // same syscall number, second copy in the wrapper table).
        const Hook kHooks[] = {
            {0x001021C0, trace_AddIntcHandler},  {0x001021D0, trace_AddIntcHandler2},
            {0x001021F0, trace_AddDmacHandler},  {0x00102200, trace_AddDmacHandler2},
            {0x00102220, trace_EnableIntc},      {0x00102240, trace_EnableDmac},
            {0x001022E0, trace_CreateThread},    {0x00102300, trace_StartThread},
            {0x00102400, trace_SleepThread},     {0x00102410, trace_WakeupThread},
            {0x00102420, trace_iWakeupThread},   {0x001024E0, trace_CreateSema},
            {0x00102520, trace_WaitSema},        {0x00102500, trace_SignalSema},
            {0x00102510, trace_iSignalSema},     {0x00102850, trace_SetVSyncFlag},
            {0x00102370, trace_ChangeThreadPriority}, {0x00102390, trace_RotateThreadReadyQueue},
            {0x001023E0, trace_ReferThreadStatus},    {0x00102450, trace_SuspendThread},
            {0x00102470, trace_ResumeThread},
        };
    }

    namespace
    {
        // Generic guest-function entry tracer: SR_TRACE_FUNCS=0x311270,0x305048 (max 32).
        struct FuncHook
        {
            uint32_t addr;
            PS2Runtime::RecompiledFunction original;
            uint32_t calls;
        };
        FuncHook g_funcs[32];
        int g_funcCount = 0;

        void traceFunc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t pc = ctx->pc;
            for (int i = 0; i < g_funcCount; ++i)
            {
                if (g_funcs[i].addr != pc) continue;
                // first 400 calls, then every SR_TRACE_FUNCS_EVERY-th (default 0 = stop)
                static const uint32_t every = [] {
                    const char *e = std::getenv("SR_TRACE_FUNCS_EVERY");
                    return e ? static_cast<uint32_t>(std::strtoul(e, nullptr, 0)) : 0u;
                }();
                const uint32_t n = ++g_funcs[i].calls;
                const bool log = n <= 400 || (every && n % every == 0);
                if (log)
                {
                    std::lock_guard lock(g_mutex);
                    static const auto t0 = std::chrono::steady_clock::now();
                    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    std::printf("[fn] %9.3f #%u T%d %08x ra=%08x a0=%08x a1=%08x a2=%08x a3=%08x t0=%08x sp=%08x\n",
                                secs, n, runningThread(rt), pc, getRegU32(ctx, 31), getRegU32(ctx, 4), getRegU32(ctx, 5),
                                getRegU32(ctx, 6), getRegU32(ctx, 7), getRegU32(ctx, 8), getRegU32(ctx, 29));
                    if (std::getenv("SR_TRACE_FUNCS_DUMP"))
                    {
                        // 64 bytes at *a0 (state/struct argument)
                        const uint32_t a = getRegU32(ctx, 4) & 0x01FFFFFFu;
                        if (a + 64 <= 0x02000000u)
                        {
                            uint32_t w[16];
                            std::memcpy(w, rdram + a, sizeof(w));
                            std::printf("[fn]    *a0:");
                            for (uint32_t x : w) std::printf(" %08x", x);
                            std::printf("\n");
                        }
                    }
                    std::fflush(stdout);
                }
                g_funcs[i].original(rdram, ctx, rt);
                if (log && std::getenv("SR_TRACE_FUNCS_RET"))
                {
                    // meaningful for leaf functions/stubs that return synchronously
                    std::lock_guard lock(g_mutex);
                    std::printf("[fn]    #%u %08x -> v0=%08x\n", n, pc, getRegU32(ctx, 2));
                    std::fflush(stdout);
                }
                return;
            }
            std::printf("[fn] traceFunc: no hook for pc=%08x\n", pc);
        }
    }

    void installFunctionTracerIfRequested(PS2Runtime &rt)
    {
        const char *v = std::getenv("SR_TRACE_FUNCS");
        if (!v || !*v) return;
        const char *p = v;
        while (*p && g_funcCount < 32)
        {
            char *end = nullptr;
            const uint32_t addr = static_cast<uint32_t>(std::strtoul(p, &end, 0));
            if (end == p) break;
            auto original = rt.lookupFunction(addr);
            if (original && rt.replaceFunction(addr, &traceFunc))
            {
                g_funcs[g_funcCount++] = {addr, original, 0};
                std::printf("[fn] tracing %08x\n", addr);
            }
            p = (*end == ',') ? end + 1 : end;
        }
    }

    void installSyscallTracerIfRequested(PS2Runtime &rt)
    {
        installFunctionTracerIfRequested(rt);
        const char *v = std::getenv("SR_TRACE_SYSCALLS");
        if (!v || !*v || *v == '0') return;
        int ok = 0;
        for (const auto &h : kHooks) ok += rt.replaceFunction(h.addr, h.fn) ? 1 : 0;
        std::printf("[sys] syscall tracer installed on %d/%zu wrappers\n", ok, std::size(kHooks));
    }
}
