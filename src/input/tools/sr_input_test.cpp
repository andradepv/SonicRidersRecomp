// sr_input_test: opens SDL3, lists connected pads and prints live P1..P4 PS2 pad state.
//
//   sr_input_test [--db gamecontrollerdb.txt]... [--config input.json] [--rumble]
//                 [--write-config out.json]
//
// Press any button on a pad (or a bound key while this console is focused) to claim a slot.
// With --rumble, hold L1+R1 on a claimed pad: L2 drives the small motor, R2 the large one.
// Exit with Esc or Ctrl+C.
#include "input/config.h"
#include "input/input_system.h"
#include "input/sdl_gamepad_backend.h"
#ifdef _WIN32
#include "input/win32_keyboard.h"
#endif

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <conio.h>
#include <windows.h>
#endif

using namespace sr::input;

namespace
{
    std::atomic<bool> g_quit{false};

#ifdef _WIN32
    BOOL WINAPI onConsoleCtrl(DWORD type)
    {
        if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT)
        {
            g_quit = true;
            return TRUE;
        }
        return FALSE;
    }

    std::filesystem::path exeDir()
    {
        wchar_t buf[MAX_PATH * 4];
        const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        return n ? std::filesystem::path(std::wstring(buf, n)).parent_path() : std::filesystem::path();
    }

    void enableAnsi()
    {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        if (GetConsoleMode(out, &mode))
            SetConsoleMode(out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        SetConsoleOutputCP(CP_UTF8);
    }

    bool escapePressed()
    {
        bool esc = false;
        while (_kbhit())
        {
            const int c = _getch();
            if (c == 27)
                esc = true;
            else if (c == 0 || c == 0xE0)
                (void)_getch(); // extended key: swallow second byte
        }
        return esc;
    }
#else
    void onSignal(int) { g_quit = true; }
    std::filesystem::path exeDir() { return {}; }
    void enableAnsi() {}
    bool escapePressed() { return false; }
#endif

    const char *eventName(InputSystem::Event::Type t)
    {
        switch (t)
        {
        case InputSystem::Event::Type::DeviceAdded: return "connected";
        case InputSystem::Event::Type::DeviceRemoved: return "disconnected";
        case InputSystem::Event::Type::SlotClaimed: return "claimed";
        case InputSystem::Event::Type::SlotReattached: return "re-attached to";
        case InputSystem::Event::Type::SlotDisconnected: return "lost device on";
        }
        return "?";
    }

    const char *rumbleName(RumbleResult r)
    {
        switch (r)
        {
        case RumbleResult::Ok: return "ok";
        case RumbleResult::Unsupported: return "unsupported";
        case RumbleResult::Failed: return "failed";
        }
        return "?";
    }

    std::string heldButtons(const PadState &s)
    {
        std::string out;
        for (int i = 0; i < kPs2ButtonCount; ++i)
        {
            const auto b = static_cast<Ps2Button>(i);
            if (s.pressed(b))
            {
                if (!out.empty())
                    out += ' ';
                out += toString(b);
            }
        }
        return out.empty() ? "-" : out;
    }

    void usage()
    {
        std::printf("usage: sr_input_test [--db gamecontrollerdb.txt]... [--config input.json] [--rumble]\n"
                    "                     [--write-config out.json]\n");
    }
}

int main(int argc, char **argv)
{
    std::vector<std::filesystem::path> dbFiles;
    std::filesystem::path configPath, writeConfigPath;
    bool rumbleTest = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--db" && i + 1 < argc)
            dbFiles.emplace_back(argv[++i]);
        else if (a == "--config" && i + 1 < argc)
            configPath = argv[++i];
        else if (a == "--write-config" && i + 1 < argc)
            writeConfigPath = argv[++i];
        else if (a == "--rumble")
            rumbleTest = true;
        else
        {
            usage();
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }
    if (dbFiles.empty()) // default search: ./config and <exe>/config
    {
        dbFiles.push_back(std::filesystem::path("config") / "gamecontrollerdb.txt");
        if (!exeDir().empty())
            dbFiles.push_back(exeDir() / "config" / "gamecontrollerdb.txt");
    }

    InputConfig cfg;
    if (!configPath.empty())
    {
        std::string err;
        if (!loadConfig(cfg, configPath, &err))
        {
            std::fprintf(stderr, "config: %s\n", err.c_str());
            return 1;
        }
    }
    if (!writeConfigPath.empty())
    {
        std::string err;
        if (!saveConfig(cfg, writeConfigPath, &err))
        {
            std::fprintf(stderr, "write-config: %s\n", err.c_str());
            return 1;
        }
        std::printf("wrote %s\n", writeConfigPath.string().c_str());
        return 0;
    }

    SdlGamepadBackend::Options opts;
    opts.mappingFiles = dbFiles;
    opts.allowBackgroundEvents = cfg.allowBackgroundInput;
    std::string err;
    std::unique_ptr<SdlGamepadBackend> pads = SdlGamepadBackend::create(opts, &err);
    if (!pads)
    {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }

#ifdef _WIN32
    SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
    Win32KeyboardSource keyboard(&Win32KeyboardSource::processOrConsoleForeground);
    IKeyboardSource *kb = &keyboard;
#else
    std::signal(SIGINT, onSignal);
    IKeyboardSource *kb = nullptr; // no keyboard source on this platform yet
#endif

    InputSystem input(pads.get(), kb);
    input.setConfig(cfg);
    enableAnsi();
    std::printf("\x1b[2J");

    std::deque<std::string> log;
    auto lastDraw = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    while (!g_quit)
    {
        input.update();
        for (const auto &e : input.drainEvents())
        {
            char line[256];
            if (e.slot >= 0)
                std::snprintf(line, sizeof(line), "%s %s P%d", e.name.c_str(), eventName(e.type), e.slot + 1);
            else
                std::snprintf(line, sizeof(line), "%s %s", e.name.c_str(), eventName(e.type));
            log.push_back(line);
            if (log.size() > 6)
                log.pop_front();
        }

        if (rumbleTest)
        {
            for (int p = 0; p < kMaxPlayers; ++p)
            {
                const PadState s = input.pollPad(p);
                MotorCommand cmd;
                if (s.connected && s.pressed(Ps2Button::L1) && s.pressed(Ps2Button::R1))
                {
                    cmd.small = s.pressed(Ps2Button::L2);
                    cmd.large = s.pressureOf(Ps2Button::R2);
                }
                input.setMotors(p, cmd);
            }
        }

        if (escapePressed())
            break;

        const auto now = std::chrono::steady_clock::now();
        if (now - lastDraw >= std::chrono::milliseconds(50))
        {
            lastDraw = now;
            std::string out = "\x1b[H";
            auto line = [&out](const std::string &s) { out += s + "\x1b[K\n"; };
            const auto &rep = pads->report();
            line("sr_input_test  SDL " + rep.sdlVersion + "  mappings from files: " + std::to_string(rep.mappingsAdded) +
                 (rumbleTest ? "  [rumble test: hold L1+R1, L2=small R2=large]" : "") + "   Esc/Ctrl+C quits");
            for (const auto &w : rep.warnings)
                line("  warning: " + w);
            line("");
            line("Devices:");
            const auto devs = input.devices();
            if (devs.empty())
                line("  (none)");
            for (const auto &d : devs)
            {
                char buf[512];
                std::snprintf(buf, sizeof(buf), "  #%-10u %-34.34s %-12s vid=%04x pid=%04x rumble=%s %s",
                              d.info.id, d.info.name.c_str(), toString(d.type), d.info.vendor, d.info.product,
                              d.info.hasRumble ? "yes" : "no",
                              d.slot >= 0 ? ("-> P" + std::to_string(d.slot + 1)).c_str() : "(press a button to join)");
                line(buf);
            }
            for (const auto &u : pads->unmappedJoysticks())
                line("  unmapped joystick (needs a gamecontrollerdb.txt entry): " + u);
            line("");
            for (int p = 0; p < kMaxPlayers; ++p)
            {
                const auto info = input.slotInfo(p);
                const PadState s = input.pollPad(p);
                char buf[512];
                if (!info.reserved)
                    std::snprintf(buf, sizeof(buf), "P%d: free", p + 1);
                else if (!info.connected)
                    std::snprintf(buf, sizeof(buf), "P%d: reserved for %s (disconnected)", p + 1, info.identity.c_str());
                else
                    std::snprintf(buf, sizeof(buf), "P%d: %s [%s, glyphs=%s, rumble=%s]", p + 1, info.name.c_str(),
                                  toString(info.type), toString(info.glyph), rumbleName(input.lastRumbleResult(p)));
                line(buf);
                std::snprintf(buf, sizeof(buf),
                              "    word=%04X sce=%04X  L(%3u,%3u) R(%3u,%3u)  press L2=%3u R2=%3u X=%3u  held: %s",
                              s.buttons, toSceButtons(s.buttons), s.lx, s.ly, s.rx, s.ry, s.pressureOf(Ps2Button::L2),
                              s.pressureOf(Ps2Button::R2), s.pressureOf(Ps2Button::Cross), heldButtons(s).c_str());
                line(buf);
            }
            line("");
            line("Events:");
            for (const auto &l : log)
                line("  " + l);
            out += "\x1b[J";
            std::fwrite(out.data(), 1, out.size(), stdout);
            std::fflush(stdout);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    input.stopAllRumble();
    std::printf("\nbye\n");
    return 0;
}
