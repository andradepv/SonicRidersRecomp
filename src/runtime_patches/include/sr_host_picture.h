// The latest frame at the internal resolution, for the window (host thread only). Set by GSCpuBackend::Present
// when the graphics card draws above native resolution; valid until the next Present. Null pixels: use the
// native frame.
#pragma once
#include <cstdint>

struct SrHostPicture
{
    const uint8_t *pixels = nullptr; // RGBA8 rows, no padding
    uint32_t width = 0, height = 0;
    bool repeat = false; // no pixels, but the large frame already in the window is the one to show
};
inline SrHostPicture g_srHostPicture;
