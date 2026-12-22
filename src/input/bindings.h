// Remappable bindings: physical inputs (gamepad buttons/axes, keyboard keys) -> PS2 pad.
// Pure logic; the SDL layer only fills RawGamepadState / KeyboardSnapshot.
#pragma once

#include "input/calibration.h"
#include "input/pad_state.h"

#include <array>
#include <bitset>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sr::input
{
    // Same order/values as SDL_GamepadButton (static_assert'ed in the SDL backend).
    // Positional: South is the bottom face button (Xbox A / PlayStation Cross / Nintendo B).
    enum class GamepadButton : uint8_t
    {
        South, East, West, North, Back, Guide, Start, LeftStick, RightStick,
        LeftShoulder, RightShoulder, DpadUp, DpadDown, DpadLeft, DpadRight,
        Misc1, RightPaddle1, LeftPaddle1, RightPaddle2, LeftPaddle2, Touchpad,
        Misc2, Misc3, Misc4, Misc5, Misc6,
        Count
    };
    constexpr int kGamepadButtonCount = static_cast<int>(GamepadButton::Count);

    // Same order/values as SDL_GamepadAxis.
    enum class GamepadAxis : uint8_t
    {
        LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger,
        Count
    };
    constexpr int kGamepadAxisCount = static_cast<int>(GamepadAxis::Count);

    enum class Key : uint16_t
    {
        None = 0,
#define SR_KEY(e, name, hid, sc, vk) e = hid,
#include "input/key_table.inc"
#undef SR_KEY
    };
    constexpr int kKeySpace = 256; // HID usages fit in a byte

    struct RawGamepadState
    {
        uint32_t buttons = 0;              // bit i = GamepadButton i held
        std::array<float, kGamepadAxisCount> axes{}; // sticks -1..1 (+Y down), triggers 0..1
        bool down(GamepadButton b) const { return (buttons >> static_cast<unsigned>(b)) & 1u; }
        float axis(GamepadAxis a) const { return axes[static_cast<size_t>(a)]; }
    };

    struct KeyboardSnapshot
    {
        std::bitset<kKeySpace> keys;
        bool down(Key k) const { return static_cast<unsigned>(k) < kKeySpace && keys.test(static_cast<unsigned>(k)); }
        void set(Key k, bool d) { if (static_cast<unsigned>(k) < kKeySpace) keys.set(static_cast<unsigned>(k), d); }
    };

    // One physical input. Text form (used in input.json):
    //   "pad:south" | "pad:dpup" ...           gamepad button
    //   "pad:leftx+" | "pad:lefty-" ...        one direction of a stick axis
    //   "pad:lefttrigger" | "pad:righttrigger" trigger (uses the profile's trigger calibration)
    //   "key:space" | "key:lshift" ...         keyboard key
    struct InputSource
    {
        enum class Kind : uint8_t { None, Button, AxisPositive, AxisNegative, Key };
        Kind kind = Kind::None;
        uint16_t code = 0;

        static InputSource button(GamepadButton b) { return {Kind::Button, static_cast<uint16_t>(b)}; }
        static InputSource axisPos(GamepadAxis a) { return {Kind::AxisPositive, static_cast<uint16_t>(a)}; }
        static InputSource axisNeg(GamepadAxis a) { return {Kind::AxisNegative, static_cast<uint16_t>(a)}; }
        static InputSource key(Key k) { return {Kind::Key, static_cast<uint16_t>(k)}; }

        bool isGamepad() const { return kind == Kind::Button || kind == Kind::AxisPositive || kind == Kind::AxisNegative; }
        bool operator==(const InputSource &) const = default;
    };

    std::string toString(const InputSource &s);
    std::optional<InputSource> parseInputSource(std::string_view text);

    const char *toString(GamepadButton b);
    const char *toString(GamepadAxis a);
    const char *toString(Key k);     // "" for unknown
    std::optional<Key> parseKey(std::string_view name);
    // All keys of key_table.inc, in table order (for UIs / enumeration).
    const std::vector<Key> &allKeys();

    struct StickBinding
    {
        enum class Physical : uint8_t { None, Left, Right };
        Physical physical = Physical::None; // which gamepad stick drives it
        StickCalibration calibration;
        // Digital/analog direction overrides (keys, d-pad, ...). When any is active they replace
        // the physical stick for that frame.
        std::vector<InputSource> up, down, left, right;
    };

    struct Profile
    {
        std::string name = "default";
        std::array<std::vector<InputSource>, kPs2ButtonCount> buttons; // index = Ps2Button
        StickBinding leftStick;
        StickBinding rightStick;
        TriggerCalibration leftTrigger;
        TriggerCalibration rightTrigger;
        float axisButtonThreshold = 0.5f; // stick axis used as a button: pressed at/above this

        std::vector<InputSource> &bindings(Ps2Button b) { return buttons[static_cast<size_t>(b)]; }
        const std::vector<InputSource> &bindings(Ps2Button b) const { return buttons[static_cast<size_t>(b)]; }
        bool operator==(const Profile &) const;
    };

    bool operator==(const StickCalibration &a, const StickCalibration &b);
    bool operator==(const TriggerCalibration &a, const TriggerCalibration &b);
    bool operator==(const StickBinding &a, const StickBinding &b);

    // Positional DualShock layout for gamepads + a full keyboard layout (see docs/INPUT.md).
    Profile defaultProfile();

    // Evaluates a profile. Either device may be null: sources of a missing device read as idle.
    // The result has connected = true; the caller decides connection.
    PadState translate(const Profile &profile, const RawGamepadState *pad, const KeyboardSnapshot *keyboard);

    // True if any gamepad button is held or a trigger is past its threshold (stick motion
    // never counts, so drift cannot claim a slot).
    bool gamepadActivity(const Profile &profile, const RawGamepadState &pad);
    // True if any key bound anywhere in the profile is held.
    bool keyboardActivity(const Profile &profile, const KeyboardSnapshot &keyboard);
}
