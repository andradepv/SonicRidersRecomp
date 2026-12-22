// Bring-up sampling profiler (Windows). Enabled with SR_WATCHDOG=1.
//
// Every 20 ms it suspends each other thread of the process, unwinds its native stack
// with RtlVirtualUnwind (allocation-free, so it cannot deadlock on a heap lock held by
// the suspended thread), resumes it, and only then symbolises the frames from the PDB.
// Recompiled functions are named after their guest address (sub_/FUN_/entry_...), so
// the report shows where the EE is spinning and which runtime stub it is waiting in.

#include "core/log.h"
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "dbghelp.lib")

namespace sr::bringup
{
    namespace
    {
        constexpr int kMaxFrames = 48;

        struct Sample
        {
            DWORD tid = 0;
            int count = 0;
            DWORD64 pc[kMaxFrames]{};
        };

        int unwind(CONTEXT ctx, DWORD64 *out)
        {
            int n = 0;
            while (ctx.Rip && n < kMaxFrames)
            {
                out[n++] = ctx.Rip;
                DWORD64 imageBase = 0;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
                if (!fn)
                {
                    // Leaf function: return address is at [rsp].
                    ctx.Rip = *reinterpret_cast<DWORD64 *>(ctx.Rsp);
                    ctx.Rsp += 8;
                    continue;
                }
                PVOID handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fn, &ctx, &handlerData, &establisher, nullptr);
            }
            return n;
        }

        std::string lineOf(HANDLE proc, DWORD64 addr)
        {
            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(line);
            DWORD disp = 0;
            if (!SymGetLineFromAddr64(proc, addr, &disp, &line) || !line.FileName)
                return {};
            std::string f = line.FileName;
            const size_t slash = f.find_last_of("/\\");
            if (slash != std::string::npos)
                f = f.substr(slash + 1);
            return f + ":" + std::to_string(line.LineNumber);
        }

        std::string symbol(HANDLE proc, DWORD64 addr)
        {
            alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256]{};
            auto *si = reinterpret_cast<SYMBOL_INFO *>(buf);
            si->SizeOfStruct = sizeof(SYMBOL_INFO);
            si->MaxNameLen = 255;
            DWORD64 disp = 0;
            if (SymFromAddr(proc, addr, &disp, si))
                return si->Name;
            char hex[32];
            std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(addr));
            return hex;
        }

        bool isGuest(const std::string &s)
        {
            return s.rfind("sub_", 0) == 0 || s.rfind("FUN_", 0) == 0 || s.rfind("entry_", 0) == 0 ||
                   s.rfind("thunk_", 0) == 0;
        }

        PS2Runtime *g_rt = nullptr;

        const char *waitName(EeWaitReason r)
        {
            switch (r)
            {
            case EeWaitReason::None: return "-";
            case EeWaitReason::Sleep: return "sleep";
            case EeWaitReason::Semaphore: return "sema";
            case EeWaitReason::EventFlag: return "evflag";
            case EeWaitReason::VSync: return "vsync";
            case EeWaitReason::External: return "external";
            case EeWaitReason::Mpeg: return "mpeg";
            }
            return "?";
        }

        const char *statusName(EeThreadStatus st)
        {
            switch (st)
            {
            case EeThreadStatus::Running: return "RUN";
            case EeThreadStatus::Ready: return "READY";
            case EeThreadStatus::Waiting: return "WAIT";
            case EeThreadStatus::WaitingSuspended: return "WAITSUSP";
            case EeThreadStatus::Suspended: return "SUSP";
            case EeThreadStatus::Dormant: return "DORMANT";
            }
            return "?";
        }

        void dumpKernel()
        {
            if (!g_rt) return;
            const EeKernelSnapshot snap = g_rt->eeScheduler().snapshot();
            char line[256];
            std::snprintf(line, sizeof(line), "[kernel] cycle=%llu running=%d threads=%zu",
                          static_cast<unsigned long long>(snap.eeCycle), snap.runningThreadId, snap.threads.size());
            sr::log::info(line);
            for (const auto &t : snap.threads)
            {
                std::snprintf(line, sizeof(line),
                              "  T%-3d %-8s %-8s id=%-3d prio=%-3d pc=%08x ra=%08x entry=%08x depth=%u",
                              t.id, statusName(t.status), waitName(t.waitReason), t.waitId, t.currentPriority,
                              t.pc, t.ra, t.entry, t.invocationDepth);
                sr::log::info(line);
            }
            for (const auto &sm : snap.semaphores)
                if (sm.waiters)
                {
                    std::snprintf(line, sizeof(line), "  sema %d count=%d/%d waiters=%u", sm.id, sm.count,
                                  sm.maxCount, sm.waiters);
                    sr::log::info(line);
                }
        }

        // SR_SAMPLE_EE=1: only the thread that runs the game, about every millisecond, symbolised
        // when each window ends. Self time per function, time including callees, and lines.
        void runEeOnly(HANDLE proc, DWORD self, DWORD pid)
        {
            const int windowS = std::getenv("SR_SAMPLE_WINDOW") ? std::atoi(std::getenv("SR_SAMPLE_WINDOW")) : 5;
            const size_t topN = std::getenv("SR_SAMPLE_TOP") ? std::strtoul(std::getenv("SR_SAMPLE_TOP"), nullptr, 10) : 40u;
            HANDLE ee = nullptr;
            const auto grab = [](HANDLE th, Sample &s)
            {
                if (SuspendThread(th) == DWORD(-1)) return;
                CONTEXT c{};
                c.ContextFlags = CONTEXT_FULL;
                if (GetThreadContext(th, &c)) s.count = unwind(c, s.pc);
                ResumeThread(th);
            };
            while (!ee)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                THREADENTRY32 te{sizeof(te)};
                for (BOOL ok = Thread32First(snap, &te); ok && !ee; ok = Thread32Next(snap, &te))
                {
                    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
                    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                    if (!th) continue;
                    Sample s;
                    grab(th, s);
                    for (int i = 0; i < s.count && !ee; ++i)
                        if (symbol(proc, s.pc[i]) == "EeScheduler::run") ee = th;
                    if (ee != th) CloseHandle(th);
                }
                CloseHandle(snap);
            }
            std::map<DWORD64, std::string> names;
            const auto name = [&](DWORD64 pc) -> const std::string &
            {
                auto [it, fresh] = names.try_emplace(pc);
                if (fresh) it->second = symbol(proc, pc).substr(0, 90);
                return it->second;
            };
            std::vector<Sample> samples;
            samples.reserve(16384);
            auto windowStart = std::chrono::steady_clock::now();
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                samples.emplace_back();
                grab(ee, samples.back());
                if (std::chrono::steady_clock::now() - windowStart < std::chrono::seconds(windowS)) continue;
                std::map<std::string, int> own, incl, lines;
                int idle = 0;
                for (const auto &s : samples)
                {
                    if (!s.count) continue;
                    bool waiting = false;
                    for (int i = 0; i < s.count && i < 12; ++i) waiting |= name(s.pc[i]) == "EeScheduler::waitForEvent";
                    if (waiting) { ++idle; continue; }
                    ++own[name(s.pc[0])];
                    ++lines[name(s.pc[0]) + " " + lineOf(proc, s.pc[0])];
                    std::vector<std::string> seen;
                    for (int i = 0; i < s.count; ++i)
                        if (std::find(seen.begin(), seen.end(), name(s.pc[i])) == seen.end())
                        {
                            seen.push_back(name(s.pc[i]));
                            ++incl[seen.back()];
                        }
                }
                const double all = static_cast<double>(std::max<size_t>(samples.size(), 1));
                char line[256];
                std::snprintf(line, sizeof(line), "[ee] %zu samples, waiting %.1f%%", samples.size(), idle * 100.0 / all);
                sr::log::info(line);
                const auto print = [&](const char *title, const std::map<std::string, int> &m)
                {
                    std::vector<std::pair<int, std::string>> top;
                    for (const auto &[k, v] : m) top.emplace_back(v, k);
                    std::sort(top.rbegin(), top.rend());
                    for (size_t i = 0; i < top.size() && i < topN; ++i)
                    {
                        std::snprintf(line, sizeof(line), "[ee] %s %5.1f%%  %s", title, top[i].first * 100.0 / all, top[i].second.c_str());
                        sr::log::info(line);
                    }
                };
                print("self", own);
                print("incl", incl);
                print("line", lines);
                samples.clear();
                windowStart = std::chrono::steady_clock::now();
            }
        }

        void run()
        {
            const HANDLE proc = GetCurrentProcess();
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
            SymInitialize(proc, nullptr, TRUE);
            const DWORD self = GetCurrentThreadId();
            const DWORD pid = GetCurrentProcessId();
            if (std::getenv("SR_SAMPLE_EE")) runEeOnly(proc, self, pid);

            std::map<std::string, int> hits;  // "guest <- native" -> samples
            int total = 0;
            auto lastReport = std::chrono::steady_clock::now();

            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                std::vector<Sample> samples;
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                THREADENTRY32 te{sizeof(te)};
                for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                {
                    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
                    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                           FALSE, te.th32ThreadID);
                    if (!th) continue;
                    Sample s;
                    s.tid = te.th32ThreadID;
                    if (SuspendThread(th) != DWORD(-1))
                    {
                        CONTEXT c{};
                        c.ContextFlags = CONTEXT_FULL;
                        if (GetThreadContext(th, &c)) s.count = unwind(c, s.pc);
                        ResumeThread(th);
                    }
                    CloseHandle(th);
                    if (s.count) samples.push_back(s);
                }
                CloseHandle(snap);

                // Symbolise outside the suspension window. Only threads running guest code count.
                static const bool sampleAll = std::getenv("SR_SAMPLE_ALL") != nullptr;
                for (const auto &s : samples)
                {
                    if (sampleAll)
                    {
                        // Every thread, leaf + two callers: finds native hot spots (GS raster, VU1, DMA).
                        const std::string leaf0 = symbol(proc, s.pc[0]);
                        static const char *kIdle[] = {"Wait", "Delay", "Sleep", "GetMessage", "Remove", "NtUserMsg"};
                        bool idle = false;
                        for (const char *k : kIdle) idle |= leaf0.find(k) != std::string::npos;
                        if (idle)
                        {
                            // Sleeping polls (sleep_for/yield loops) look idle but pace the game:
                            // record their first non-OS caller frames.
                            if (leaf0.find("Delay") != std::string::npos || leaf0.find("Alert") != std::string::npos)
                            {
                                std::string chain;
                                int shown = 0;
                                for (int i = 1; i < s.count && shown < 4; ++i)
                                {
                                    std::string n = symbol(proc, s.pc[i]);
                                    if (n.find("Rtl") == 0 || n.find("Sleep") == 0 || n.find("std::this_thread") == 0 ||
                                        n.find("_Thrd") == 0 || n.find("Zw") == 0 || n.find("Nt") == 0)
                                        continue;
                                    chain += (shown++ ? " <- " : "") + n;
                                }
                                ++hits["  wait T" + std::to_string(s.tid) + " " + leaf0.substr(0, 20) + ": " + chain];
                            }
                            continue;
                        }
                        // Busy samples: per thread (with its outermost known frame) and per function.
                        std::string root;
                        for (int i = s.count - 1; i >= 0 && root.empty(); --i)
                        {
                            std::string n = symbol(proc, s.pc[i]);
                            if (n.find("Thunk") == std::string::npos && n.find("RtlUser") == std::string::npos &&
                                n.find("0x") != 0)
                                root = n;
                        }
                        ++hits["thread T" + std::to_string(s.tid) + " (" + root + ")"];
                        std::string key = "  fn " + leaf0;
                        if (s.count > 1) key += " <- " + symbol(proc, s.pc[1]);
                        if (key.size() > 90) key.resize(90);
                        key += " [T" + std::to_string(s.tid) + "]";
                        ++hits[key];
                        // Self time by leaf function alone (callers merged).
                        std::string self = "  self " + leaf0;
                        if (self.size() > 80) self.resize(80);
                        ++hits[self + " [T" + std::to_string(s.tid) + "]"];
                        static const bool sampleLines = std::getenv("SR_SAMPLE_LINES") != nullptr;
                        if (sampleLines)
                        {
                            const std::string ln = lineOf(proc, s.pc[0]);
                            if (!ln.empty())
                                ++hits["  line " + ln];
                        }
                        // Owner: first frame that is not OS/CRT/STL plumbing (who called the heap, lock, clock).
                        {
                            static const char *kPlumb[] = {"Rtl", "Nt", "Zw", "Query_perf", "malloc", "free", "Mtx_",
                                                           "std::", "_", "operator new", "operator delete", "memcpy",
                                                           "memset", "memmove", "Cnd_", "Thrd", "xtime", "Xtime"};
                            std::string own;
                            for (int i = 0; i < s.count && i < 16 && own.empty(); ++i)
                            {
                                const std::string n = symbol(proc, s.pc[i]);
                                bool plumb = n.find("0x") == 0;
                                for (const char *k : kPlumb) plumb |= n.rfind(k, 0) == 0;
                                if (!plumb) own = n.substr(0, 70) + (i ? " (via " + leaf0.substr(0, 30) + ")" : "");
                            }
                            if (!own.empty()) ++hits["  own T" + std::to_string(s.tid) + " " + own];
                        }
                        // Coarse category per thread: which subsystem owns the sample.
                        {
                            static const std::pair<const char *, const char *> kCats[] = {
                                {"SrVu1Fast", "vu1"}, {"VU1Interp", "vu1"}, {"VU1", "vu1"},
                                {"GSCpu", "gs-raster"}, {"GS::", "gs"}, {"Gs", "gs"},
                                {"Vif", "vif/dma"}, {"Dma", "vif/dma"}, {"DMA", "vif/dma"},
                                {"Spu", "audio"}, {"Audio", "audio"}, {"Sound", "audio"},
                                {"Present", "present"}, {"Draw", "present"}};
                            std::string cat;
                            for (int i = 0; i < s.count && i < 12 && cat.empty(); ++i)
                            {
                                const std::string n = symbol(proc, s.pc[i]);
                                if (isGuest(n)) { cat = "guest " + (i == 0 ? std::string("code") : "-> " + leaf0.substr(0, 40)); break; }
                                for (const auto &[k, v] : kCats)
                                    if (n.find(k) != std::string::npos) { cat = std::string(v) + ": " + n.substr(0, 60); break; }
                            }
                            if (cat.empty()) cat = "other " + leaf0.substr(0, 50);
                            ++hits["  cat T" + std::to_string(s.tid) + " " + cat];
                        }
                        ++total;
                        continue;
                    }
                    std::string leaf = symbol(proc, s.pc[0]), guest, runtimeFrame;
                    for (int i = 0; i < s.count && guest.empty(); ++i)
                    {
                        std::string name = symbol(proc, s.pc[i]);
                        if (isGuest(name)) guest = name;
                        else if (runtimeFrame.empty() &&
                                 (name.find("EeScheduler::") != std::string::npos ||
                                  name.find("ps2_syscalls::") != std::string::npos ||
                                  name.find("ps2_stubs::") != std::string::npos))
                            runtimeFrame = name;
                    }
                    if (guest.empty())
                    {
                        // Runtime-only stacks: keep those inside the EE scheduler/runtime.
                        std::string chain;
                        bool runtimeStack = false;
                        for (int i = 0; i < s.count && i < 6; ++i)
                        {
                            std::string name = symbol(proc, s.pc[i]);
                            runtimeStack |= name.find("EeScheduler") != std::string::npos ||
                                            name.find("PS2Runtime") != std::string::npos;
                            if (i < 4) chain += (i ? " <- " : "") + name;
                        }
                        if (runtimeStack)
                        {
                            ++hits["[native] " + chain];
                            ++total;
                        }
                        continue;
                    }
                    // Threads parked in a runtime wait primitive are reported by that primitive.
                    ++hits[guest + "  <-  " + (runtimeFrame.empty() ? leaf : runtimeFrame)];
                    ++total;
                }

                static const int windowS = std::getenv("SR_SAMPLE_WINDOW") ? std::atoi(std::getenv("SR_SAMPLE_WINDOW")) : 5;
                static const size_t topN = std::getenv("SR_SAMPLE_TOP") ? std::strtoul(std::getenv("SR_SAMPLE_TOP"), nullptr, 10) : 30u;
                if (std::chrono::steady_clock::now() - lastReport > std::chrono::seconds(windowS))
                {
                    dumpKernel();
                    std::vector<std::pair<int, std::string>> top;
                    for (auto &[k, v] : hits) top.emplace_back(v, k);
                    std::sort(top.rbegin(), top.rend());
                    sr::log::info("[sampler] top guest hot spots (" + std::to_string(total) + " samples):");
                    for (size_t i = 0; i < top.size() && i < (sampleAll ? topN : 12u); ++i)
                        sr::log::info("  " + std::to_string(top[i].first * 100 / total) + "% " + std::to_string(top[i].first) + "  " + top[i].second);
                    hits.clear();
                    total = 0;
                    lastReport = std::chrono::steady_clock::now();
                }
            }
        }
    }

    void startSamplerIfRequested(PS2Runtime &rt)
    {
        g_rt = &rt;
        static std::atomic<bool> started{false};
        const char *v = std::getenv("SR_WATCHDOG");
        if (!v || !*v || *v == '0' || started.exchange(true)) return;
        sr::log::warn("SR_WATCHDOG set: bring-up sampling profiler running (costs performance)");
        std::thread(run).detach();
    }
}
#else
namespace sr::bringup
{
    void startSamplerIfRequested(PS2Runtime &) {}
}
#endif
