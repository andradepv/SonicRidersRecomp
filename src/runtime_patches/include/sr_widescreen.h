// Shape of the picture, shared by the window (runtime_patches/ps2_runtime.cpp) and the game side
// (overrides/widescreen.cpp).
#pragma once
#include <atomic>

inline constexpr float kSrTvAspect = 4.0f / 3.0f;
inline std::atomic<float> g_srWindowAspect{kSrTvAspect}; // window -> game: shape a race may fill
inline std::atomic<bool> g_srWidescreen{false};           // the user's choice; false: races are 4:3 too
inline float (*g_srPictureAspect)() = nullptr;           // game -> window: shape of the current picture; unset: 4:3
