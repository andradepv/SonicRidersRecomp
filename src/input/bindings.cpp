#include "input/bindings.h"

#include <algorithm>
#include <cmath>

namespace sr::input
{
    namespace
    {
        constexpr const char *kButtonNames[kGamepadButtonCount] = {
            "south", "east", "west", "north", "back", "guide", "start", "leftstick", "rightstick",
            "leftshoulder", "rightshoulder", "dpup", "dpdown", "dpleft", "dpright",
            "misc1", "rightpaddle1", "leftpaddle1", "rightpaddle2", "leftpaddle2", "touchpad",
            "misc2", "misc3", "misc4", "misc5", "misc6",
        };
        constexpr const char *kAxisNames[kGamepadAxisCount] = {
            "leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger",
        };

        struct KeyEntry
        {
            Key key;
            const char *name;
        };
        constexpr KeyEntry kKeys[] = {
#define SR_KEY(e, name, hid, sc, vk) {Key::e, name},
#include "input/key_table.inc"
#undef SR_KEY
        };

        bool isTrigger(GamepadAxis a) { return a == GamepadAxis::LeftTrigger || a == GamepadAxis::RightTrigger; }

        struct SourceValue
        {
            float value = 0.0f;
            bool pressed = false;
        };

        SourceValue evaluate(const Profile &p, const InputSource &s, const RawGamepadState *pad, const KeyboardSnapshot *kb)
        {
            switch (s.kind)
            {
            case InputSource::Kind::Button:
                if (pad && s.code < kGamepadButtonCount && pad->down(static_cast<GamepadButton>(s.code)))
                    return {1.0f, true};
                return {};
            case InputSource::Kind::AxisPositive:
            case InputSource::Kind::AxisNegative:
            {
                if (!pad || s.code >= kGamepadAxisCount)
                    return {};
                const auto axis = static_cast<GamepadAxis>(s.code);
                const float raw = pad->axis(axis);
                if (isTrigger(axis))
                {
                    if (s.kind == InputSource::Kind::AxisNegative)
                        return {}; // triggers have no negative half
                    const TriggerCalibration &cal = axis == GamepadAxis::LeftTrigger ? p.leftTrigger : p.rightTrigger;
                    const float v = applyTrigger(cal, raw);
                    return {v, v > 0.0f && v >= sanitized(cal).digitalThreshold};
                }
                const float v = std::clamp(s.kind == InputSource::Kind::AxisPositive ? raw : -raw, 0.0f, 1.0f);
                const float threshold = std::clamp(p.axisButtonThreshold, 0.01f, 1.0f);
                return {v, v >= threshold};
            }
            case InputSource::Kind::Key:
                if (kb && kb->down(static_cast<Key>(s.code)))
                    return {1.0f, true};
                return {};
            case InputSource::Kind::None:
                break;
            }
            return {};
        }

        // Strongest pressed source; value 0 when none is pressed.
        SourceValue evaluateAny(const Profile &p, const std::vector<InputSource> &list, const RawGamepadState *pad,
                                const KeyboardSnapshot *kb)
        {
            SourceValue best;
            for (const InputSource &s : list)
            {
                const SourceValue v = evaluate(p, s, pad, kb);
                if (v.pressed && (!best.pressed || v.value > best.value))
                    best = v;
            }
            return best;
        }

        void translateStick(const Profile &p, const StickBinding &b, const RawGamepadState *pad, const KeyboardSnapshot *kb,
                            uint8_t &outX, uint8_t &outY)
        {
            const SourceValue up = evaluateAny(p, b.up, pad, kb);
            const SourceValue down = evaluateAny(p, b.down, pad, kb);
            const SourceValue left = evaluateAny(p, b.left, pad, kb);
            const SourceValue right = evaluateAny(p, b.right, pad, kb);
            Vec2 v;
            if (up.pressed || down.pressed || left.pressed || right.pressed)
            {
                v.x = std::clamp(right.value - left.value, -1.0f, 1.0f);
                v.y = std::clamp(down.value - up.value, -1.0f, 1.0f);
            }
            else if (pad && b.physical != StickBinding::Physical::None)
            {
                const bool l = b.physical == StickBinding::Physical::Left;
                v = applyStick(b.calibration, pad->axis(l ? GamepadAxis::LeftX : GamepadAxis::RightX),
                               pad->axis(l ? GamepadAxis::LeftY : GamepadAxis::RightY));
            }
            outX = axisToByte(v.x);
            outY = axisToByte(v.y);
        }

        void appendSources(const StickBinding &b, std::vector<const std::vector<InputSource> *> &out)
        {
            out.push_back(&b.up);
            out.push_back(&b.down);
            out.push_back(&b.left);
            out.push_back(&b.right);
        }
    }

    const char *toString(GamepadButton b)
    {
        const auto i = static_cast<unsigned>(b);
        return i < kGamepadButtonCount ? kButtonNames[i] : "?";
    }

    const char *toString(GamepadAxis a)
    {
        const auto i = static_cast<unsigned>(a);
        return i < kGamepadAxisCount ? kAxisNames[i] : "?";
    }

    const char *toString(Key k)
    {
        for (const KeyEntry &e : kKeys)
            if (e.key == k)
                return e.name;
        return "";
    }

    std::optional<Key> parseKey(std::string_view name)
    {
        for (const KeyEntry &e : kKeys)
            if (name == e.name)
                return e.key;
        return std::nullopt;
    }

    const std::vector<Key> &allKeys()
    {
        static const std::vector<Key> keys = []
        {
            std::vector<Key> v;
            for (const KeyEntry &e : kKeys)
                v.push_back(e.key);
            return v;
        }();
        return keys;
    }

    std::string toString(const InputSource &s)
    {
        switch (s.kind)
        {
        case InputSource::Kind::Button:
            return std::string("pad:") + toString(static_cast<GamepadButton>(s.code));
        case InputSource::Kind::AxisPositive:
        case InputSource::Kind::AxisNegative:
        {
            const auto a = static_cast<GamepadAxis>(s.code);
            std::string out = std::string("pad:") + toString(a);
            if (!isTrigger(a))
                out += s.kind == InputSource::Kind::AxisPositive ? "+" : "-";
            return out;
        }
        case InputSource::Kind::Key:
            return std::string("key:") + toString(static_cast<Key>(s.code));
        case InputSource::Kind::None:
            break;
        }
        return "none";
    }

    std::optional<InputSource> parseInputSource(std::string_view text)
    {
        if (text.starts_with("key:"))
        {
            if (auto k = parseKey(text.substr(4)))
                return InputSource::key(*k);
            return std::nullopt;
        }
        if (!text.starts_with("pad:"))
            return std::nullopt;
        std::string_view name = text.substr(4);
        for (int i = 0; i < kGamepadButtonCount; ++i)
            if (name == kButtonNames[i])
                return InputSource::button(static_cast<GamepadButton>(i));
        char sign = 0;
        if (!name.empty() && (name.back() == '+' || name.back() == '-'))
        {
            sign = name.back();
            name.remove_suffix(1);
        }
        for (int i = 0; i < kGamepadAxisCount; ++i)
        {
            if (name != kAxisNames[i])
                continue;
            const auto a = static_cast<GamepadAxis>(i);
            if (isTrigger(a))
                return sign == '-' ? std::nullopt : std::optional<InputSource>(InputSource::axisPos(a));
            if (sign == '+')
                return InputSource::axisPos(a);
            if (sign == '-')
                return InputSource::axisNeg(a);
            return std::nullopt; // stick axes need a direction
        }
        return std::nullopt;
    }

    bool operator==(const StickCalibration &a, const StickCalibration &b)
    {
        return a.innerDeadzone == b.innerDeadzone && a.outerDeadzone == b.outerDeadzone && a.curve == b.curve &&
               a.exponent == b.exponent && a.invertX == b.invertX && a.invertY == b.invertY;
    }

    bool operator==(const TriggerCalibration &a, const TriggerCalibration &b)
    {
        return a.deadzone == b.deadzone && a.digitalThreshold == b.digitalThreshold;
    }

    bool operator==(const StickBinding &a, const StickBinding &b)
    {
        return a.physical == b.physical && a.calibration == b.calibration && a.up == b.up && a.down == b.down &&
               a.left == b.left && a.right == b.right;
    }

    bool Profile::operator==(const Profile &o) const
    {
        return name == o.name && buttons == o.buttons && leftStick == o.leftStick && rightStick == o.rightStick &&
               leftTrigger == o.leftTrigger && rightTrigger == o.rightTrigger &&
               axisButtonThreshold == o.axisButtonThreshold;
    }

    Profile defaultProfile()
    {
        using B = Ps2Button;
        using G = GamepadButton;
        Profile p;
        p.name = "default";
        auto bind = [&p](B b, std::initializer_list<InputSource> s) { p.bindings(b).assign(s); };
        bind(B::Select, {InputSource::button(G::Back), InputSource::key(Key::RightShift), InputSource::key(Key::Backspace)});
        bind(B::L3, {InputSource::button(G::LeftStick), InputSource::key(Key::LeftCtrl)});
        bind(B::R3, {InputSource::button(G::RightStick), InputSource::key(Key::RightCtrl)});
        bind(B::Start, {InputSource::button(G::Start), InputSource::key(Key::Return)});
        bind(B::Up, {InputSource::button(G::DpadUp), InputSource::key(Key::Up)});
        bind(B::Right, {InputSource::button(G::DpadRight), InputSource::key(Key::Right)});
        bind(B::Down, {InputSource::button(G::DpadDown), InputSource::key(Key::Down)});
        bind(B::Left, {InputSource::button(G::DpadLeft), InputSource::key(Key::Left)});
        bind(B::L2, {InputSource::axisPos(GamepadAxis::LeftTrigger), InputSource::key(Key::Num1)});
        bind(B::R2, {InputSource::axisPos(GamepadAxis::RightTrigger), InputSource::key(Key::Num3)});
        bind(B::L1, {InputSource::button(G::LeftShoulder), InputSource::key(Key::Q)});
        bind(B::R1, {InputSource::button(G::RightShoulder), InputSource::key(Key::E)});
        bind(B::Triangle, {InputSource::button(G::North), InputSource::key(Key::V)});
        bind(B::Circle, {InputSource::button(G::East), InputSource::key(Key::C)});
        bind(B::Cross, {InputSource::button(G::South), InputSource::key(Key::X), InputSource::key(Key::Space)});
        bind(B::Square, {InputSource::button(G::West), InputSource::key(Key::Z)});

        p.leftStick.physical = StickBinding::Physical::Left;
        p.leftStick.up = {InputSource::key(Key::W)};
        p.leftStick.down = {InputSource::key(Key::S)};
        p.leftStick.left = {InputSource::key(Key::A)};
        p.leftStick.right = {InputSource::key(Key::D)};

        p.rightStick.physical = StickBinding::Physical::Right;
        p.rightStick.up = {InputSource::key(Key::I)};
        p.rightStick.down = {InputSource::key(Key::K)};
        p.rightStick.left = {InputSource::key(Key::J)};
        p.rightStick.right = {InputSource::key(Key::L)};
        return p;
    }

    PadState translate(const Profile &profile, const RawGamepadState *pad, const KeyboardSnapshot *keyboard)
    {
        PadState out;
        out.connected = true;
        uint16_t held = 0;
        for (int i = 0; i < kPs2ButtonCount; ++i)
        {
            const auto b = static_cast<Ps2Button>(i);
            const SourceValue v = evaluateAny(profile, profile.bindings(b), pad, keyboard);
            if (!v.pressed)
                continue;
            held = static_cast<uint16_t>(held | buttonBit(b));
            const int pi = pressureIndexOf(b);
            if (pi >= 0)
            {
                const long scaled = std::lround(std::clamp(v.value, 0.0f, 1.0f) * 255.0f);
                out.pressure[static_cast<size_t>(pi)] = static_cast<uint8_t>(std::clamp(scaled, 1L, 255L));
            }
        }
        out.buttons = packButtons(held);
        translateStick(profile, profile.leftStick, pad, keyboard, out.lx, out.ly);
        translateStick(profile, profile.rightStick, pad, keyboard, out.rx, out.ry);
        return out;
    }

    bool gamepadActivity(const Profile &profile, const RawGamepadState &pad)
    {
        if (pad.buttons != 0)
            return true;
        const float lt = applyTrigger(profile.leftTrigger, pad.axis(GamepadAxis::LeftTrigger));
        const float rt = applyTrigger(profile.rightTrigger, pad.axis(GamepadAxis::RightTrigger));
        return (lt > 0.0f && lt >= sanitized(profile.leftTrigger).digitalThreshold) ||
               (rt > 0.0f && rt >= sanitized(profile.rightTrigger).digitalThreshold);
    }

    bool keyboardActivity(const Profile &profile, const KeyboardSnapshot &keyboard)
    {
        std::vector<const std::vector<InputSource> *> lists;
        for (const auto &l : profile.buttons)
            lists.push_back(&l);
        appendSources(profile.leftStick, lists);
        appendSources(profile.rightStick, lists);
        for (const auto *l : lists)
            for (const InputSource &s : *l)
                if (s.kind == InputSource::Kind::Key && keyboard.down(static_cast<Key>(s.code)))
                    return true;
        return false;
    }
}
