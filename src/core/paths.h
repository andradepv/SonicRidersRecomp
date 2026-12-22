#pragma once
#include <filesystem>

namespace sr::paths
{
    // %APPDATA%/SonicRidersRecomp on Windows, $XDG_DATA_HOME/SonicRidersRecomp elsewhere.
    std::filesystem::path userDataDir();
    std::filesystem::path settingsFile(); // userDataDir()/settings.toml
    std::filesystem::path savesDir();     // userDataDir()/saves  (memory card 0 root)
    std::filesystem::path logsDir();      // userDataDir()/logs
    std::filesystem::path executableDir();
}
