// SR_VBLANK_STATS=1: how late vblanks fire and how long the EE waited, every 5 s (EeScheduler.cpp).
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>

struct SrVBlankStats
{
    using Clock = std::chrono::steady_clock;
    const bool on = std::getenv("SR_VBLANK_STATS") != nullptr;
    Clock::time_point last{}, report{};
    double waited = 0.0, late = 0.0, lateMax = 0.0, lost = 0.0, busyMax = 0.0, waitSum = 0.0;
    int count = 0, dropped = 0, slow = 0;
    static double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
    void vblank(Clock::time_point now, Clock::time_point deadline, bool reanchored)
    {
        if (!on)
            return;
        if (report == Clock::time_point{})
            last = report = now;
        const double l = ms(now - deadline), busy = ms(now - last) - waited;
        late += l;
        lateMax = std::max(lateMax, l);
        busyMax = std::max(busyMax, busy);
        slow += busy > 16.7;
        waitSum += waited;
        if (reanchored)
            ++dropped, lost += l;
        last = now;
        waited = 0.0;
        ++count;
        if (ms(now - report) < 5000.0)
            return;
        std::fprintf(stderr, "[vblank] %d in %.1fs: late avg=%.2fms max=%.1fms, re-anchored %d (%.0fms lost), EE wait avg=%.2fms, busy max=%.1fms, busy>16.7ms %d\n",
                     count, ms(now - report) / 1000.0, late / count, lateMax, dropped, lost, waitSum / count, busyMax, slow);
        late = lateMax = lost = busyMax = waitSum = 0.0;
        count = dropped = slow = 0;
        report = now;
    }
    struct Wait
    {
        SrVBlankStats &s;
        Clock::time_point t0 = Clock::now();
        ~Wait() { s.waited += ms(Clock::now() - t0); }
    };
};
