// Device description, controller-type detection and the thin interfaces the platform layer
// (SDL3, Win32 keyboard) implements. Everything above these interfaces is testable with fakes.
#pragma once

#include "input/bindings.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sr::input
{
    using DeviceId = uint32_t;                       // SDL_JoystickID for gamepads
    constexpr DeviceId kInvalidDevice = 0;           // SDL never hands out 0
    constexpr DeviceId kKeyboardDevice = 0xFFFFFFFFu; // the keyboard pseudo-device
    inline constexpr const char *kKeyboardIdentity = "keyboard";

    // What the platform layer reports (mirrors SDL_GamepadType).
    enum class ReportedType : uint8_t
    {
        Unknown, Standard, Xbox360, XboxOne, PS3, PS4, PS5,
        SwitchPro, JoyConLeft, JoyConRight, JoyConPair, GameCube, Steam,
    };

    enum class ControllerType : uint8_t
    {
        Generic, Xbox360, XboxOne, XboxSeries, PS3, DualShock4, DualSense,
        SwitchPro, JoyCon, EightBitDo, GameCube, Steam, Keyboard,
    };

    enum class GlyphStyle : uint8_t
    {
        Auto, Xbox, PlayStation, Nintendo, PS2Classic, Keyboard,
    };

    struct DeviceInfo
    {
        DeviceId id = kInvalidDevice;
        std::string name;
        std::string guid;   // SDL GUID string (32 hex chars)
        std::string serial; // may be empty
        uint16_t vendor = 0;
        uint16_t product = 0;
        ReportedType reported = ReportedType::Unknown;
        bool hasRumble = false;
    };

    // Stable identity used for sticky slots: GUID, plus "/serial" when the device has one.
    std::string deviceIdentity(const DeviceInfo &d);

    ControllerType classify(const DeviceInfo &d);
    GlyphStyle glyphStyleFor(ControllerType t);

    const char *toString(ControllerType t);
    const char *toString(GlyphStyle g);
    bool parseGlyphStyle(const std::string &s, GlyphStyle &out);

    enum class RumbleResult : uint8_t { Ok, Unsupported, Failed };

    class IGamepadBackend
    {
    public:
        virtual ~IGamepadBackend() = default;
        // Polls hardware, handles hot-plug. Called from InputSystem::update() only.
        virtual void update() = 0;
        // Currently attached gamepads (valid until the next update()).
        virtual const std::vector<DeviceInfo> &devices() const = 0;
        // Latest state of an attached device; false if it is gone.
        virtual bool read(DeviceId id, RawGamepadState &out) = 0;
        // low = large/low-frequency motor, high = small/high-frequency motor, 0..0xFFFF.
        virtual RumbleResult rumble(DeviceId id, uint16_t low, uint16_t high, uint32_t durationMs) = 0;
    };

    class IKeyboardSource
    {
    public:
        virtual ~IKeyboardSource() = default;
        virtual void update() = 0;
        // False when the platform has no keyboard path (the keyboard never claims a slot then).
        virtual bool available() const = 0;
        virtual const KeyboardSnapshot &snapshot() const = 0;
    };
}
