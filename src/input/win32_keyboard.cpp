#ifdef _WIN32

#include "input/win32_keyboard.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace sr::input
{
    namespace
    {
        struct KeyWin32
        {
            Key key;
            UINT scancode; // layout-dependent keys
            UINT vk;       // fixed keys
        };
        constexpr KeyWin32 kKeyMap[] = {
#define SR_KEY(e, name, hid, sc, vk) {Key::e, sc, vk},
#include "input/key_table.inc"
#undef SR_KEY
        };
    }

    Win32KeyboardSource::Win32KeyboardSource(FocusPredicate hasFocus)
        : m_hasFocus(hasFocus ? std::move(hasFocus) : FocusPredicate(&Win32KeyboardSource::processOwnsForeground))
    {
    }

    bool Win32KeyboardSource::processOwnsForeground()
    {
        HWND fg = GetForegroundWindow();
        if (!fg)
            return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        return pid == GetCurrentProcessId();
    }

    bool Win32KeyboardSource::processOrConsoleForeground()
    {
        if (processOwnsForeground())
            return true;
        HWND fg = GetForegroundWindow();
        HWND console = GetConsoleWindow();
        if (!fg || !console)
            return false;
        // Windows Terminal hosts a pseudo-console window owned by the terminal's top-level window.
        return fg == console || GetWindow(console, GW_OWNER) == fg || GetAncestor(console, GA_ROOTOWNER) == fg;
    }

    void Win32KeyboardSource::update()
    {
        m_snapshot = KeyboardSnapshot{};
        if (!m_hasFocus())
            return;
        HWND fg = GetForegroundWindow();
        const HKL layout = GetKeyboardLayout(fg ? GetWindowThreadProcessId(fg, nullptr) : 0);
        for (const KeyWin32 &k : kKeyMap)
        {
            const UINT vk = k.vk ? k.vk : MapVirtualKeyExW(k.scancode, MAPVK_VSC_TO_VK_EX, layout);
            if (vk && (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000))
                m_snapshot.set(k.key, true);
        }
    }
}

#endif
