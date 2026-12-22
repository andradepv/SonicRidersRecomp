#include "input/pad_state.h"

#include <cstring>

namespace sr::input
{
    namespace
    {
        constexpr const char *kButtonNames[kPs2ButtonCount] = {
            "select", "l3", "r3", "start", "up", "right", "down", "left",
            "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square",
        };
    }

    int pressureIndexOf(Ps2Button b)
    {
        for (int i = 0; i < kPressureCount; ++i)
            if (kPressureOrder[i] == b)
                return i;
        return -1;
    }

    uint8_t PadState::pressureOf(Ps2Button b) const
    {
        const int i = pressureIndexOf(b);
        return i < 0 ? 0 : pressure[static_cast<size_t>(i)];
    }

    size_t writePadmanStatus(const PadState &state, PadMode mode, uint8_t *out, size_t size)
    {
        if (!out || size < 32)
            return 0;
        std::memset(out, 0, 32);
        out[0] = 0x00;
        out[1] = static_cast<uint8_t>(mode);
        out[2] = static_cast<uint8_t>(state.buttons & 0xFFu);
        out[3] = static_cast<uint8_t>(state.buttons >> 8);
        if (mode == PadMode::Digital)
        {
            out[4] = out[5] = out[6] = out[7] = kStickCentre;
            return 4;
        }
        out[4] = state.rx;
        out[5] = state.ry;
        out[6] = state.lx;
        out[7] = state.ly;
        if (mode == PadMode::Analog)
            return 8;
        for (int i = 0; i < kPressureCount; ++i)
            out[8 + i] = state.pressure[static_cast<size_t>(i)];
        return 20;
    }

    const char *toString(Ps2Button b)
    {
        const auto i = static_cast<unsigned>(b);
        return i < kPs2ButtonCount ? kButtonNames[i] : "?";
    }

    bool parsePs2Button(const char *name, Ps2Button &out)
    {
        if (!name)
            return false;
        for (int i = 0; i < kPs2ButtonCount; ++i)
        {
            if (std::strcmp(name, kButtonNames[i]) == 0)
            {
                out = static_cast<Ps2Button>(i);
                return true;
            }
        }
        return false;
    }
}
