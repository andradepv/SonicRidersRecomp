// What the in-game menu (src/ui/menu.cpp) changes in the running game.
#pragma once
#include <atomic>

inline std::atomic<bool> g_srPaused{false};   // the emulated console stands still (EeScheduler.cpp): no time passes for it
inline std::atomic<int> g_srGsScale{-1};      // renderer to change to at the next frame (gs_cpu_backend.cpp): 0 the
                                              // CPU, 1 to 4 the graphics card at that internal resolution; -1: as is
