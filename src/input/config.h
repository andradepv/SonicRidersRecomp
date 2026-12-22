// Persistent input configuration (input.json): profiles, per-slot profile + sticky device,
// rumble and glyph settings.
#pragma once

#include "input/bindings.h"
#include "input/device.h"
#include "input/json.h"
#include "input/rumble.h"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace sr::input
{
    struct InputConfig
    {
        static constexpr int kVersion = 1;

        RumbleSettings rumble;
        GlyphStyle glyphOverride = GlyphStyle::Auto; // Auto = per-device detection
        bool allowBackgroundInput = true;            // gamepads keep working while unfocused
        std::vector<Profile> profiles{defaultProfile()};
        std::array<std::string, kMaxPlayers> slotProfile{"default", "default", "default", "default"};
        std::array<std::string, kMaxPlayers> slotDevice{}; // sticky identities (GUID[/serial] or "keyboard")

        // Profile for a slot: by name, falling back to the first profile, then the built-in default.
        const Profile &profileForSlot(int slot) const;
        Profile *findProfile(const std::string &name);

        bool operator==(const InputConfig &) const;
    };

    json::Value toJson(const InputConfig &cfg);
    // Strict: unknown source names, wrong types or a newer version fail with a message and
    // leave `out` untouched. Missing keys keep their defaults.
    bool fromJson(const json::Value &v, InputConfig &out, std::string *error);

    // Atomic save (write temp + rename); creates parent folders.
    bool saveConfig(const InputConfig &cfg, const std::filesystem::path &path, std::string *error);
    bool loadConfig(InputConfig &cfg, const std::filesystem::path &path, std::string *error);

    // %APPDATA%\SonicRidersRecomp\input.json on Windows,
    // $XDG_CONFIG_HOME (or ~/.config)/SonicRidersRecomp/input.json elsewhere; empty if unknown.
    std::filesystem::path defaultConfigPath();
}
