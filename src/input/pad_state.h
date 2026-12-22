// PS2 DualShock 2 pad state as PADMAN / libpad hand it to the game.
//
// Wire layout of the 32-byte status block scePadRead() fills (ps2sdk
// `struct padButtonStatus`):
//   [0]      0x00 = transfer OK
//   [1]      mode id: 0x41 digital, 0x73 analog (DualShock), 0x79 DualShock 2 pressure mode
//   [2..3]   button word, ACTIVE-LOW (0 = pressed), little-endian u16:
//            bit 0 Select, 1 L3, 2 R3, 3 Start, 4 Up, 5 Right, 6 Down, 7 Left,
//            bit 8 L2, 9 R2, 10 L1, 11 R1, 12 Triangle, 13 Circle, 14 Cross, 15 Square
//   [4..7]   right X, right Y, left X, left Y (0x00 = left/up, 0x80 = centre, 0xFF = right/down)
//   [8..19]  pressure: Right, Left, Up, Down, Triangle, Circle, Cross, Square, L1, R1, L2, R2
// Sony's SDK (SCE_PADLup = 1<<12 ...) uses the same two bytes byte-swapped and inverted;
// see toSceButtons().
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sr::input
{
    constexpr int kMaxPlayers = 4;

    // Enumerator value == bit index in the PADMAN button word.
    enum class Ps2Button : uint8_t
    {
        Select = 0, L3, R3, Start, Up, Right, Down, Left,
        L2, R2, L1, R1, Triangle, Circle, Cross, Square,
    };
    constexpr int kPs2ButtonCount = 16;

    constexpr uint16_t buttonBit(Ps2Button b) { return static_cast<uint16_t>(1u << static_cast<unsigned>(b)); }

    // Pressure bytes in PADMAN order (status bytes 8..19).
    constexpr int kPressureCount = 12;
    constexpr std::array<Ps2Button, kPressureCount> kPressureOrder = {
        Ps2Button::Right, Ps2Button::Left, Ps2Button::Up, Ps2Button::Down,
        Ps2Button::Triangle, Ps2Button::Circle, Ps2Button::Cross, Ps2Button::Square,
        Ps2Button::L1, Ps2Button::R1, Ps2Button::L2, Ps2Button::R2,
    };
    // Index into PadState::pressure for a button, or -1 (Select/L3/R3/Start have none).
    int pressureIndexOf(Ps2Button b);

    enum class PadMode : uint8_t
    {
        Digital = 0x41,
        Analog = 0x73,
        AnalogPressure = 0x79,
    };

    constexpr uint8_t kStickCentre = 0x80;

    struct PadState
    {
        bool connected = false;   // a device is attached to this player slot
        uint16_t buttons = 0xFFFF; // active-low, bit order above
        uint8_t rx = kStickCentre, ry = kStickCentre;
        uint8_t lx = kStickCentre, ly = kStickCentre;
        std::array<uint8_t, kPressureCount> pressure{}; // 0x00 released .. 0xFF fully pressed

        bool pressed(Ps2Button b) const { return (buttons & buttonBit(b)) == 0; }
        uint8_t pressureOf(Ps2Button b) const;
    };

    // Active-high bit set -> active-low PADMAN word.
    constexpr uint16_t packButtons(uint16_t activeHighMask) { return static_cast<uint16_t>(~activeHighMask); }

    // PADMAN active-low word -> Sony SDK active-high word (SCE_PADLup = 1<<12, SCE_PADRdown = 1<<6 ...),
    // i.e. what `0xffff ^ ((data[2] << 8) | data[3])` yields in game code.
    constexpr uint16_t toSceButtons(uint16_t activeLowWord)
    {
        const uint16_t swapped = static_cast<uint16_t>(((activeLowWord & 0xFFu) << 8) | (activeLowWord >> 8));
        return static_cast<uint16_t>(~swapped);
    }

    // Writes the scePadRead status block. `size` must be >= 32; the whole 32 bytes are written.
    // Digital mode keeps the stick bytes centred (a real pad sends none; consumers that read them
    // anyway, like PS2Recomp's Pad.cpp, must not see full deflection). Pressure bytes are only
    // filled in AnalogPressure mode. Returns the number of meaningful bytes (4, 8 or 20), 0 on error.
    size_t writePadmanStatus(const PadState &state, PadMode mode, uint8_t *out, size_t size);

    const char *toString(Ps2Button b);          // "cross", "l2", ...
    bool parsePs2Button(const char *name, Ps2Button &out);
}
