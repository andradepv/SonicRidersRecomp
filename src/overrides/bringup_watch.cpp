// Bring-up guest-memory write watchpoint (Windows x64 hardware breakpoint).
// Enabled with SR_WATCH_ADDR=0x0040E400 (guest address, 4-byte aligned).
//
// Arms DR0 as a 4-byte write watch on the host address backing that guest word, on every
// thread of the process (re-armed periodically so new threads are covered). A vectored
// exception handler records each hit (host RIP + short native stack + new value); a
// background thread symbolizes and logs them, so the writer function (recompiled guest
// function, runtime HLE or DMA memcpy) is identified by name.

#include "core/log.h"
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>

#pragma comment(lib, "dbghelp.lib")

namespace sr::bringup
{
    namespace
    {
        struct Hit
        {
            uint32_t value;
            DWORD tid;
            void *stack[8];
            USHORT frames;
        };

        constexpr uint32_t kMaxHits = 256;
        unsigned long long g_armAfterMs = 0; // SR_WATCH_AFTER=seconds: ignore hits before then
        Hit g_hits[kMaxHits];
        std::atomic<uint32_t> g_hitCount{0};
        uintptr_t g_hostAddr = 0;
        uint32_t g_guestAddr = 0;
        bool g_filterValue = false;
        uint32_t g_wantValue = 0;

        LONG CALLBACK onException(EXCEPTION_POINTERS *info)
        {
            if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
            if ((info->ContextRecord->Dr6 & 1u) == 0) return EXCEPTION_CONTINUE_SEARCH;
            info->ContextRecord->Dr6 = 0;
            if (g_armAfterMs && GetTickCount64() < g_armAfterMs) return EXCEPTION_CONTINUE_EXECUTION;
            if (g_filterValue)
            {
                uint32_t now = 0;
                std::memcpy(&now, reinterpret_cast<const void *>(g_hostAddr), 4);
                if (now != g_wantValue) return EXCEPTION_CONTINUE_EXECUTION;
            }
            const uint32_t idx = g_hitCount.fetch_add(1);
            if (idx < kMaxHits)
            {
                Hit &h = g_hits[idx];
                std::memcpy(&h.value, reinterpret_cast<const void *>(g_hostAddr), 4);
                h.tid = GetCurrentThreadId();
                h.frames = 0;
                // Frame 0 = the instruction after the store (trap fires after the write).
                h.stack[0] = reinterpret_cast<void *>(info->ContextRecord->Rip);
                CONTEXT c = *info->ContextRecord;
                for (USHORT i = 1; i < 8; ++i)
                {
                    DWORD64 imageBase = 0;
                    auto *fn = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
                    if (!fn) break;
                    void *handlerData = nullptr;
                    DWORD64 establisher = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fn, &c, &handlerData, &establisher, nullptr);
                    if (!c.Rip) break;
                    h.stack[i] = reinterpret_cast<void *>(c.Rip);
                    h.frames = i;
                }
                h.frames += 1;
            }
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        void armThread(DWORD tid)
        {
            HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, tid);
            if (!th) return;
            if (SuspendThread(th) != static_cast<DWORD>(-1))
            {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (GetThreadContext(th, &ctx))
                {
                    ctx.Dr0 = g_hostAddr;
                    // L0=1, RW0=01 (write), LEN0=11 (4 bytes)
                    ctx.Dr7 = (ctx.Dr7 & ~0x000F0003ull) | 0x1ull | (0x1ull << 16) | (0x3ull << 18);
                    SetThreadContext(th, &ctx);
                }
                ResumeThread(th);
            }
            CloseHandle(th);
        }

        std::string symbol(HANDLE proc, void *pc)
        {
            alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256]{};
            auto *sym = reinterpret_cast<SYMBOL_INFO *>(buf);
            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
            sym->MaxNameLen = 255;
            DWORD64 disp = 0;
            if (SymFromAddr(proc, reinterpret_cast<DWORD64>(pc), &disp, sym)) return std::string(sym->Name) + "+0x" + std::to_string(disp);
            char tmp[32];
            std::snprintf(tmp, sizeof(tmp), "%p", pc);
            return tmp;
        }

        void watcherLoop()
        {
            HANDLE proc = GetCurrentProcess();
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            SymInitialize(proc, nullptr, TRUE);
            std::set<DWORD> armed;
            uint32_t printed = 0;
            const DWORD self = GetCurrentThreadId();
            for (;;)
            {
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                THREADENTRY32 te{sizeof(te)};
                if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te))
                {
                    do
                    {
                        if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != self &&
                            armed.insert(te.th32ThreadID).second)
                            armThread(te.th32ThreadID);
                    } while (Thread32Next(snap, &te));
                }
                if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);

                const uint32_t n = std::min(g_hitCount.load(), kMaxHits);
                for (; printed < n; ++printed)
                {
                    const Hit &h = g_hits[printed];
                    std::string chain;
                    for (USHORT i = 0; i < h.frames && i < 6; ++i) chain += (i ? " <- " : "") + symbol(proc, h.stack[i]);
                    char head[96];
                    std::snprintf(head, sizeof(head), "[watch] #%u guest[%08x] = %08x tid=%lu  ", printed, g_guestAddr,
                                  h.value, static_cast<unsigned long>(h.tid));
                    sr::log::info(std::string(head) + chain);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
    }

    void installWatchIfRequested(PS2Runtime &rt)
    {
        const char *v = std::getenv("SR_WATCH_ADDR");
        if (!v || !*v) return;
        g_guestAddr = static_cast<uint32_t>(std::strtoul(v, nullptr, 0)) & ~3u;
        if (const char *fv = std::getenv("SR_WATCH_VALUE"); fv && *fv)
        {
            g_filterValue = true;
            g_wantValue = static_cast<uint32_t>(std::strtoul(fv, nullptr, 0));
        }
        if (const char *av = std::getenv("SR_WATCH_AFTER"); av && *av)
            g_armAfterMs = GetTickCount64() + static_cast<unsigned long long>(std::strtod(av, nullptr) * 1000.0);
        g_hostAddr = reinterpret_cast<uintptr_t>(rt.memory().getRDRAM() + (g_guestAddr & 0x01FFFFFFu));
        AddVectoredExceptionHandler(1, &onException);
        std::thread(watcherLoop).detach();
        char msg[96];
        std::snprintf(msg, sizeof(msg), "[watch] write watch on guest %08x (host %p)", g_guestAddr,
                      reinterpret_cast<void *>(g_hostAddr));
        sr::log::info(msg);
    }
}
#else
namespace sr::bringup
{
    void installWatchIfRequested(PS2Runtime &) {}
}
#endif
