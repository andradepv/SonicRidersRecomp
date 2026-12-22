// Sonic Riders (PS2) static recompilation - native entry point.
//
// Flow: settings -> locate/extract the user's disc -> validate SLUS_213.31 ->
// configure PS2Recomp runtime I/O roots -> load ELF -> run.

#include "core/game_data.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/settings.h"

#include "ps2_runtime.h"
#include "sr_save_store.h"
#ifdef SR_HAVE_MENU
#include "ui/host.h"
#include "ui/menu.h"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    struct Cli
    {
        std::string iso;
        std::string gameDir;
        bool safeMode = false;
        bool skipFmv = false;
        bool validateOnly = false;
        bool extractOnly = false;
        bool noVerify = false;
        bool unbuffered = false;
        bool help = false;
    };

    void usage()
    {
        std::cout <<
            "SonicRidersRecomp " SR_VERSION "\n"
            "Usage: SonicRidersRecomp [options]\n"
            "  --iso <file>       Your Sonic Riders (USA, SLUS_213.31) disc image\n"
            "  --game-dir <dir>   Folder with the extracted disc (default: ./game next to the exe)\n"
            "  --extract          Only extract the ISO into --game-dir, then exit\n"
            "  --validate         Only validate the game files, then exit\n"
            "  --skip-fmv         Skip .SFD cutscenes\n"
            "  --safe-mode        Reset video settings to safe defaults\n"
            "  --no-verify        Skip the SHA-256 check of the boot ELF\n";
    }

    bool parse(int argc, char **argv, Cli &c)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::string a = argv[i];
            auto next = [&](std::string &out)
            {
                if (i + 1 >= argc) { std::cerr << a << " needs a value\n"; return false; }
                out = argv[++i];
                return true;
            };
            if (a == "--iso") { if (!next(c.iso)) return false; }
            else if (a == "--game-dir") { if (!next(c.gameDir)) return false; }
            else if (a == "--safe-mode") c.safeMode = true;
            else if (a == "--skip-fmv") c.skipFmv = true;
            else if (a == "--validate") c.validateOnly = true;
            else if (a == "--extract") c.extractOnly = true;
            else if (a == "--no-verify") c.noVerify = true;
            else if (a == "--unbuffered") c.unbuffered = true;
            else if (a == "--help" || a == "-h") c.help = true;
            else { std::cerr << "unknown option " << a << "\n"; return false; }
        }
        return true;
    }

    fs::path defaultGameDir()
    {
        // Prefer ./game beside the exe, then the repository's ./game (dev builds).
        for (fs::path p = sr::paths::executableDir(); !p.empty(); p = p.parent_path())
        {
            if (fs::exists(p / "game" / "SYSTEM.CNF")) return p / "game";
            if (p == p.parent_path()) break;
        }
        return sr::paths::executableDir() / "game";
    }
}

int main(int argc, char **argv)
{
    Cli cli;
    if (!parse(argc, argv, cli)) { usage(); return 2; }
    if (cli.help) { usage(); return 0; }
    if (cli.unbuffered)
    {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::cout.setf(std::ios::unitbuf);
    }

#ifdef SR_HAVE_MENU
    sr::ui::waitForPrevious(); // restarted from the menu
#endif
    sr::log::openFile(sr::paths::logsDir());
    sr::log::info("Sonic Riders Recomp " SR_VERSION);

    sr::Settings settings;
    const fs::path settingsPath = sr::paths::settingsFile();
    if (fs::exists(settingsPath))
    {
        std::string err;
        if (!settings.load(settingsPath, &err)) sr::log::warn("settings: " + err + " (using defaults)");
    }
    if (cli.safeMode)
    {
        sr::log::warn("--safe-mode: video settings reset to defaults");
        settings.resetVideo();
    }
    if (!cli.iso.empty()) settings.paths.isoPath = fs::absolute(cli.iso).string();
    if (!cli.gameDir.empty()) settings.paths.gameDir = fs::absolute(cli.gameDir).string();

    fs::path gameDir = settings.paths.gameDir.empty() ? defaultGameDir() : fs::path(settings.paths.gameDir);

    // Extract from ISO when asked, or when the game folder is missing.
    if (cli.extractOnly || (!fs::exists(gameDir / "SYSTEM.CNF") && !settings.paths.isoPath.empty()))
    {
        if (settings.paths.isoPath.empty())
        {
            sr::log::error("--extract needs --iso <file>");
            return 2;
        }
        sr::log::info("Extracting " + settings.paths.isoPath + " -> " + gameDir.string());
        std::string err;
        if (!sr::extractIso(settings.paths.isoPath, gameDir, &err))
        {
            sr::log::error("extraction failed: " + err);
            return 3;
        }
    }

    const auto v = sr::validateGameDir(gameDir, settings.boot.verifyDumpHash && !cli.noVerify);
    (v.bootable() ? sr::log::info(v.message) : sr::log::error(v.message));
    if (!v.bootable())
    {
        sr::log::error("Provide your own disc with --iso \"Sonic Riders.iso\" or --game-dir <folder>.");
        return 4;
    }
    settings.paths.gameDir = gameDir.string();
    {
        std::string err;
        if (!settings.save(settingsPath, &err)) sr::log::warn("could not save settings: " + err);
    }
    if (cli.validateOnly || cli.extractOnly) return 0;

#ifndef SR_HAVE_RECOMP_OUTPUT
    sr::log::error("This build has no recompiled game code. Run tools/recompile.ps1, then rebuild.");
    return 5;
#else
    try
    {
        const bool skipFmv = cli.skipFmv || settings.boot.skipFmv; // the option is for this run only
        PS2Runtime::IoPaths io;
        io.elfDirectory = gameDir;
        io.hostRoot = gameDir;
        io.cdRoot = gameDir;
        // Saves live in the user's folder. SR_SAVE_DIR: another place, for tests.
        const char *saveDir = std::getenv("SR_SAVE_DIR");
        const fs::path saves = saveDir && *saveDir ? fs::absolute(saveDir) : sr::paths::savesDir();
#ifdef SR_HAVE_MENU
        if (!sr::ui::claimSaves(saves))
        {
            sr::log::warn("the game is already open: showing that window instead");
            return 0;
        }
#endif
        sr::save::g_log = [](bool problem, const std::string &m) { problem ? sr::log::warn("[save] " + m) : sr::log::info("[save] " + m); };
        io.mcRoot = saves / "mc0";
        fs::create_directories(io.mcRoot);
        if (!saveDir || !*saveDir)
            for (const char *card : {"mc0", "mc1"}) // earlier versions kept them in the game's folder
                if (const int n = sr::save::importOnce(gameDir / card, saves / card))
                    sr::log::info("[save] imported " + std::to_string(n) + " save(s) from " + (gameDir / card).string());
        sr::log::info("[save] folder: " + saves.string());
        PS2Runtime::setIoPaths(io);

        std::vector<const char *> fromSettings;
        // The runtime takes these from the environment, where a test run may already have set them.
        {
            auto set = [&](const char *name, const std::string &value)
            {
                if (std::getenv(name)) return;
                _putenv_s(name, value.c_str());
                fromSettings.push_back(name);
            };
            const auto &video = settings.video;
            set("SR_WINDOW", std::to_string(video.windowWidth) + "x" + std::to_string(video.windowHeight));
            set("SR_FULLSCREEN", video.fullscreen ? "1" : "0");
            set("SR_VSYNC", video.vsync ? "1" : "0");
            set("SR_WIDESCREEN", video.widescreen ? "1" : "0");
            set("SR_GS_GPU", video.gpu ? "1" : "0");
            set("SR_GS_SCALE", std::to_string(video.internalScale));
            if (skipFmv) set("SR_SKIP_OPENING", "1");
        }

        PS2Runtime runtime;
#ifdef SR_HAVE_MENU
        sr::ui::installMenu(runtime, {&settings, settingsPath, saves, io.mcRoot});
#endif
        const std::string title = "Sonic Riders Recomp " SR_VERSION;
        if (!runtime.initialize(title.c_str()))
        {
            sr::log::error("PS2 runtime failed to initialise");
            return 1;
        }
        if (!runtime.loadELF(v.elfPath.string()))
        {
            sr::log::error("failed to load " + v.elfPath.string());
            return 1;
        }
        sr::log::info("Booting " + v.serial);
        runtime.run();
#ifdef SR_HAVE_MENU
        // The game has stopped: nothing writes to the card any more.
        if (sr::ui::leaving().restore) sr::save::restore(io.mcRoot, *sr::ui::leaving().restore);
        if (sr::ui::leaving().restart)
        {
            for (const char *name : fromSettings) _putenv_s(name, ""); // the settings may be others now
            if (!sr::ui::relaunch()) sr::log::error("could not start again");
        }
#endif
        std::cout.flush();
        std::_Exit(0);
    }
    catch (const std::exception &e)
    {
        sr::log::error(std::string("fatal: ") + e.what());
    }
    std::_Exit(1);
#endif
}
