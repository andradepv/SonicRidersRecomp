#include "ui/host.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <cstdlib>
#include <functional>
#include <iterator>
#include <string>

namespace sr::ui
{
    namespace
    {
        constexpr const wchar_t *kWaitFor = L"SR_WAIT_PID";
    }

    bool relaunch()
    {
        wchar_t exe[MAX_PATH * 4];
        const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        if (n == 0 || n >= std::size(exe)) return false;
        std::wstring command = GetCommandLineW();
        SetEnvironmentVariableW(kWaitFor, std::to_wstring(GetCurrentProcessId()).c_str());
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
        AllowSetForegroundWindow(pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }

    void waitForPrevious()
    {
        wchar_t text[16];
        const DWORD n = GetEnvironmentVariableW(kWaitFor, text, static_cast<DWORD>(std::size(text)));
        if (n == 0 || n >= std::size(text)) return;
        SetEnvironmentVariableW(kWaitFor, nullptr);
        if (HANDLE previous = OpenProcess(SYNCHRONIZE, FALSE, std::wcstoul(text, nullptr, 10)))
        {
            WaitForSingleObject(previous, 10000);
            CloseHandle(previous);
        }
    }

    bool claimSaves(const std::filesystem::path &saves)
    {
        std::wstring name = std::filesystem::weakly_canonical(saves).wstring();
        CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
        name = L"Local\\SonicRidersRecomp-" + std::to_wstring(std::hash<std::wstring>{}(name));
        const HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str()); // kept open on purpose
        if (!mutex || GetLastError() != ERROR_ALREADY_EXISTS) return true;
        CloseHandle(mutex);
        for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, L"GLFW30", nullptr)) != nullptr;)
        {
            wchar_t title[64] = {};
            GetWindowTextW(w, title, static_cast<int>(std::size(title)));
            if (std::wstring(title).rfind(L"Sonic Riders Recomp", 0) != 0) continue;
            if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
            SetForegroundWindow(w);
            break;
        }
        return false;
    }

    void openFolder(const std::filesystem::path &dir)
    {
        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    bool systemSpeaksPortuguese() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE; }
}
#else
namespace sr::ui
{
    bool relaunch() { return false; }
    void waitForPrevious() {}
    bool claimSaves(const std::filesystem::path &) { return true; }
    void openFolder(const std::filesystem::path &) {}
    bool systemSpeaksPortuguese() { return false; }
}
#endif
