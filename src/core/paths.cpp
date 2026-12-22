#include "core/paths.h"

#include <cstdlib>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#endif

namespace sr::paths
{
    namespace fs = std::filesystem;

    static fs::path ensure(const fs::path &p)
    {
        std::error_code ec;
        fs::create_directories(p, ec);
        return p;
    }

    fs::path userDataDir()
    {
#ifdef _WIN32
        if (const wchar_t *dir = _wgetenv(L"SR_USER_DIR"); dir && *dir) // another place, for tests
            return ensure(fs::absolute(dir));
        PWSTR wide = nullptr;
        fs::path base;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &wide)))
            base = wide;
        CoTaskMemFree(wide);
        if (base.empty())
            base = fs::temp_directory_path();
#else
        fs::path base;
        if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
            base = xdg;
        else if (const char *home = std::getenv("HOME"); home && *home)
            base = fs::path(home) / ".local" / "share";
        else
            base = fs::temp_directory_path();
#endif
        return ensure(base / "SonicRidersRecomp");
    }

    fs::path settingsFile() { return userDataDir() / "settings.toml"; }
    fs::path savesDir() { return ensure(userDataDir() / "saves"); }
    fs::path logsDir() { return ensure(userDataDir() / "logs"); }

    fs::path executableDir()
    {
#ifdef _WIN32
        wchar_t buf[MAX_PATH * 4];
        DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        if (n > 0)
            return fs::path(std::wstring(buf, n)).parent_path();
#endif
        std::error_code ec;
        return fs::current_path(ec);
    }
}
