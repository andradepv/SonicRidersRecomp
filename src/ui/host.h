// The few things the menu asks of Windows (kept apart: windows.h and raylib.h do not mix).
#pragma once
#include <filesystem>

namespace sr::ui
{
    // Starts this program again with the same arguments; the new one waits for this one to end.
    bool relaunch();
    void waitForPrevious(); // first thing in main()
    // False when another copy of the game is using these saves (its window is brought forward): two at once would write
    // over each other. Held until this program ends.
    bool claimSaves(const std::filesystem::path &saves);
    void openFolder(const std::filesystem::path &dir);
    bool systemSpeaksPortuguese();
}
