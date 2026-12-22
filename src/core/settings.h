#pragma once
#include <filesystem>
#include <string>

namespace sr
{
    // Persistent user settings (settings.toml). Only keys that the current
    // milestone actually honours are listed; new sections are added as the
    // matching subsystem lands, never as dead switches.
    struct Settings
    {
        struct Paths
        {
            std::string isoPath;  // user's disc image (read-only)
            std::string gameDir;  // extracted disc folder (cdrom0:)
        } paths;

        struct Video
        {
            int windowWidth = 1280;
            int windowHeight = 720;
            bool fullscreen = false;
            bool vsync = true;
            bool widescreen = true; // races fill a wide window (Hor+); false: always 4:3
            bool gpu = true;       // draw on the graphics card (Vulkan); false: on the CPU
            int internalScale = 0; // samples per console pixel and direction, 1 to 4; 0: match the monitor
        } video;

        struct Boot
        {
            bool skipFmv = false;
            bool verifyDumpHash = true;
        } boot;

        struct Ui
        {
            std::string language = "auto"; // of the menu: auto (the system's), pt or en
            bool menuHint = true;          // say how to open the menu, until it has been opened once
        } ui;

        // Restore everything video-related to safe defaults (--safe-mode).
        void resetVideo() { video = Video{}; }

        bool load(const std::filesystem::path &file, std::string *error = nullptr);
        bool save(const std::filesystem::path &file, std::string *error = nullptr) const; // atomic
    };
}
