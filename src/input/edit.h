// What a settings screen needs to change an InputConfig: waiting for the next input, putting it in a profile and
// measuring a stick. Pure logic (tests/input); the screen itself is src/ui/menu.cpp.
#pragma once
#include "input/config.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace sr::input
{
    enum class BindingKind : uint8_t { Gamepad, Keyboard };
    bool isKind(const InputSource &s, BindingKind kind);

    // Waits for the next button, trigger, stick direction or key. What is already held when it starts (the button that
    // opened the screen, a drifting stick) does not count until it is let go. Escape cancels, so it cannot be bound.
    class BindingCapture
    {
    public:
        enum class Result : uint8_t { Waiting, Done, Cancelled };
        void start(BindingKind kind) { *this = {}; m_kind = kind; }
        Result feed(const RawGamepadState &pad, const KeyboardSnapshot &keys);
        InputSource source() const { return m_source; }
        BindingKind kind() const { return m_kind; }

    private:
        BindingKind m_kind = BindingKind::Gamepad;
        bool m_first = true;
        std::vector<InputSource> m_held; // since before the start
        InputSource m_source;
    };

    // The slot's own profile: a profile shared with another player is copied first ("player2"), so that changing one
    // player's controls leaves the others alone.
    Profile &editableProfile(InputConfig &cfg, int slot);

    // One line of the controls list: a PS2 button, or a direction of a stick.
    constexpr int kTargetCount = kPs2ButtonCount + 8; // buttons, then left up/down/left/right, right up/down/left/right
    std::vector<InputSource> &targetBindings(Profile &p, int target);
    const std::vector<InputSource> &targetBindings(const Profile &p, int target);

    // Makes `source` the only input of its kind for the target. An input does one thing only: it is taken from any
    // other target that had it; returns that target, or -1.
    int bind(Profile &p, int target, const InputSource &source);
    void unbind(Profile &p, int target, BindingKind kind);

    // "Let go of the stick" then "turn it all the way round": finds the deadzones.
    class StickMeasure
    {
    public:
        enum class Step : uint8_t { Rest, Turn, Done, Failed };
        static constexpr float kRestSeconds = 1.5f, kTurnSeconds = 10.0f;
        void start() { *this = {}; }
        Step feed(float x, float y, float seconds); // seconds since the last call
        Step step() const { return m_step; }
        float progress() const; // of the current step, 0..1
        void apply(StickCalibration &cal) const; // after Done

    private:
        Step m_step = Step::Rest;
        float m_time = 0.0f, m_rest = 0.0f;
        std::array<float, 8> m_reach{}; // furthest in each eighth of the turn
    };
}
