// Win32 keyboard source: polls GetAsyncKeyState for the keys in key_table.inc.
//
// Works regardless of which library owns the game window (raylib/GLFW today), because it reads
// global key state, gated by a focus predicate so typing in another application never reaches
// the game. Letter/digit/punctuation keys are positional: their set-1 scancode is translated
// to the active keyboard layout's virtual key every update (AZERTY users keep WASD positions).
// Windows only; other platforms currently have no keyboard source.
#pragma once

#ifdef _WIN32

#include "input/device.h"

#include <functional>

namespace sr::input
{
    class Win32KeyboardSource final : public IKeyboardSource
    {
    public:
        using FocusPredicate = std::function<bool()>;

        // Default predicate: the foreground window belongs to this process.
        explicit Win32KeyboardSource(FocusPredicate hasFocus = {});

        static bool processOwnsForeground();
        // processOwnsForeground() || the foreground window is this process's console
        // (conhost or the Windows Terminal window hosting it). Used by sr_input_test.
        static bool processOrConsoleForeground();

        void update() override;
        bool available() const override { return true; }
        const KeyboardSnapshot &snapshot() const override { return m_snapshot; }

    private:
        FocusPredicate m_hasFocus;
        KeyboardSnapshot m_snapshot;
    };
}

#endif
