#include "input/edit.h"

#include <algorithm>
#include <cmath>

namespace sr::input
{
    bool isKind(const InputSource &s, BindingKind kind)
    {
        return kind == BindingKind::Gamepad ? s.isGamepad() : s.kind == InputSource::Kind::Key;
    }

    BindingCapture::Result BindingCapture::feed(const RawGamepadState &pad, const KeyboardSnapshot &keys)
    {
        constexpr float kPressed = 0.6f, kLetGo = 0.4f;
        std::vector<InputSource> pressed, touched; // touched: not fully let go
        if (m_kind == BindingKind::Gamepad)
        {
            for (int i = 0; i < kGamepadButtonCount; ++i)
                if (const auto b = static_cast<GamepadButton>(i); b != GamepadButton::Guide && pad.down(b)) // Guide belongs to the system
                    pressed.push_back(InputSource::button(b));
            touched = pressed;
            for (int i = 0; i < kGamepadAxisCount; ++i)
            {
                const auto a = static_cast<GamepadAxis>(i);
                const float v = pad.axis(a);
                const InputSource s = v >= 0.0f ? InputSource::axisPos(a) : InputSource::axisNeg(a);
                if (std::fabs(v) >= kPressed) pressed.push_back(s);
                if (std::fabs(v) >= kLetGo) touched.push_back(s);
            }
        }
        else
        {
            for (const Key k : allKeys())
                if (k != Key::Escape && keys.down(k)) pressed.push_back(InputSource::key(k));
            touched = pressed;
        }

        auto has = [](const std::vector<InputSource> &v, const InputSource &s) { return std::find(v.begin(), v.end(), s) != v.end(); };
        if (m_first)
        {
            m_first = false;
            m_held = touched;
            if (keys.down(Key::Escape)) m_held.push_back(InputSource::key(Key::Escape));
            return Result::Waiting;
        }
        const InputSource escape = InputSource::key(Key::Escape);
        if (keys.down(Key::Escape))
        {
            if (!has(m_held, escape)) return Result::Cancelled;
            touched.push_back(escape);
        }
        std::erase_if(m_held, [&](const InputSource &s) { return !has(touched, s); });
        for (const InputSource &s : pressed)
            if (!has(m_held, s))
            {
                m_source = s;
                return Result::Done;
            }
        return Result::Waiting;
    }

    Profile &editableProfile(InputConfig &cfg, int slot)
    {
        const size_t s = static_cast<size_t>(std::clamp(slot, 0, kMaxPlayers - 1));
        const Profile current = cfg.profileForSlot(static_cast<int>(s));
        bool shared = !cfg.findProfile(cfg.slotProfile[s]); // the slot names a missing profile and is using a stand-in
        for (size_t i = 0; i < cfg.slotProfile.size(); ++i)
            shared = shared || (i != s && cfg.slotProfile[i] == cfg.slotProfile[s]);
        if (!shared) return *cfg.findProfile(cfg.slotProfile[s]);

        std::string name = "player" + std::to_string(s + 1);
        auto usedByOther = [&](const std::string &n) {
            for (size_t i = 0; i < cfg.slotProfile.size(); ++i)
                if (i != s && cfg.slotProfile[i] == n) return true;
            return false;
        };
        while (usedByOther(name)) name += "_";
        cfg.slotProfile[s] = name;
        Profile *own = cfg.findProfile(name);
        if (!own)
        {
            cfg.profiles.emplace_back();
            own = &cfg.profiles.back();
        }
        *own = current;
        own->name = name;
        return *own;
    }

    std::vector<InputSource> &targetBindings(Profile &p, int target)
    {
        if (target < kPs2ButtonCount) return p.buttons[static_cast<size_t>(std::max(target, 0))];
        const int d = std::min(target, kTargetCount - 1) - kPs2ButtonCount;
        StickBinding &stick = d < 4 ? p.leftStick : p.rightStick;
        std::vector<InputSource> *const dirs[] = {&stick.up, &stick.down, &stick.left, &stick.right};
        return *dirs[d % 4];
    }

    const std::vector<InputSource> &targetBindings(const Profile &p, int target)
    {
        return targetBindings(const_cast<Profile &>(p), target);
    }

    int bind(Profile &p, int target, const InputSource &source)
    {
        int from = -1;
        for (int i = 0; i < kTargetCount; ++i)
            if (std::erase(targetBindings(p, i), source) != 0 && i != target) from = i;
        const BindingKind kind = source.isGamepad() ? BindingKind::Gamepad : BindingKind::Keyboard;
        unbind(p, target, kind);
        auto &list = targetBindings(p, target);
        list.insert(kind == BindingKind::Gamepad ? list.begin() : list.end(), source); // the order input.json uses
        return from;
    }

    void unbind(Profile &p, int target, BindingKind kind)
    {
        std::erase_if(targetBindings(p, target), [kind](const InputSource &s) { return isKind(s, kind); });
    }

    StickMeasure::Step StickMeasure::feed(float x, float y, float seconds)
    {
        if (m_step == Step::Done || m_step == Step::Failed) return m_step;
        const float reach = std::sqrt(x * x + y * y);
        m_time += seconds;
        if (m_step == Step::Rest)
        {
            // The first moment is the thumb leaving the stick, which springs back past the centre.
            if (m_time > kRestSeconds * 0.4f) m_rest = std::max(m_rest, reach);
            if (m_time < kRestSeconds) return m_step;
            m_time = 0.0f;
            return m_step = m_rest < 0.4f ? Step::Turn : Step::Failed; // still held
        }
        const int eighth = static_cast<int>(std::floor((std::atan2(y, x) / 6.2831853f + 1.0f) * 8.0f + 0.5f)) % 8;
        m_reach[static_cast<size_t>(eighth)] = std::max(m_reach[static_cast<size_t>(eighth)], reach);
        const float shortest = *std::min_element(m_reach.begin(), m_reach.end());
        if (shortest > 0.6f && m_time > kTurnSeconds * 0.3f) return m_step = Step::Done; // all round, and time for a second turn
        if (m_time >= kTurnSeconds) m_step = Step::Failed;
        return m_step;
    }

    float StickMeasure::progress() const
    {
        if (m_step == Step::Rest) return std::min(m_time / kRestSeconds, 1.0f);
        if (m_step != Step::Turn) return 1.0f;
        return static_cast<float>(std::count_if(m_reach.begin(), m_reach.end(), [](float r) { return r > 0.6f; })) / 8.0f;
    }

    void StickMeasure::apply(StickCalibration &cal) const
    {
        if (m_step != Step::Done) return;
        cal.innerDeadzone = std::clamp(m_rest * 1.3f + 0.04f, 0.05f, 0.5f);
        cal.outerDeadzone = std::clamp(*std::min_element(m_reach.begin(), m_reach.end()) * 0.97f, 0.6f, 1.0f);
        cal = sanitized(cal);
    }
}
