// The menu over the game: Esc, F1 or both stick buttons (L3+R3). The game stands still while it is open.
#pragma once
#include "core/settings.h"
#include "sr_save_store.h"

#include <filesystem>
#include <optional>

class PS2Runtime;

namespace sr::ui
{
    struct MenuContext
    {
        Settings *settings = nullptr; // changed and written as the user changes things
        std::filesystem::path settingsFile;
        std::filesystem::path saves, card;
    };

    // Before PS2Runtime::initialize().
    void installMenu(PS2Runtime &rt, const MenuContext &context);

    // What the user asked for, once PS2Runtime::run() has returned.
    struct Leaving
    {
        bool restart = false;
        std::optional<sr::save::Backup> restore; // put back before starting again
    };
    const Leaving &leaving();
}
