// PS2 DualShock 2 actuators -> host rumble (pure).
//
// A DualShock 2 has a small motor (on/off) and a large motor (speed 0..255). libpad drives them
// with scePadSetActAlign(port, slot, align[6]) once, then scePadSetActDirect(port, slot, act[6])
// per change: align[i] names the actuator fed by act[i] (0 = small, 1 = large, 0xFF = unused).
#pragma once

#include <array>
#include <cstdint>

namespace sr::input
{
    struct RumbleSettings
    {
        bool enabled = true;
        float intensity = 1.0f; // global slider 0..1
    };

    struct MotorCommand
    {
        bool small = false; // small motor on
        uint8_t large = 0;  // large motor speed
        bool operator==(const MotorCommand &) const = default;
    };

    struct RumbleOutput
    {
        uint16_t low = 0;  // SDL low_frequency_rumble  <- large motor
        uint16_t high = 0; // SDL high_frequency_rumble <- small motor
        bool operator==(const RumbleOutput &) const = default;
        bool active() const { return low || high; }
    };

    using ActuatorAlign = std::array<uint8_t, 6>;
    // What libpad-using games normally pass: byte 0 -> small motor, byte 1 -> large motor.
    constexpr ActuatorAlign kDefaultActAlign = {0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF};

    // Small motor: libpad documents 0 = stop, 1 = run; any value with bit 0 set is treated as run.
    MotorCommand decodeActDirect(const uint8_t act[6], const ActuatorAlign &align);

    RumbleOutput translateRumble(const MotorCommand &cmd, const RumbleSettings &settings);
}
