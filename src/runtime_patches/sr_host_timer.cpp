// Host timer setup for vblank pacing. Windows 11 drops a process back to 15.6 ms waits while its window is
// covered or minimised, which makes a vblank miss its period; ask for 1 ms waits at all times.
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")

void srHostTimerSetup()
{
    timeBeginPeriod(1);
    PROCESS_POWER_THROTTLING_STATE s{};
    s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    s.ControlMask = 0x4u /* IGNORE_TIMER_RESOLUTION */ | PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    s.StateMask = 0u; // both off: keep the resolution, no efficiency mode
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof(s));
}
#else
void srHostTimerSetup() {}
#endif
