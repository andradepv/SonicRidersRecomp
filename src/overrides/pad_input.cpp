// Pad input integration: sr_input (SDL3 gamepads + Win32 keyboard) -> libpad.
//
// * PSPadBackend::readState is replaced at link time (see docs/INPUT.md): ps2_pad.cpp.obj
//   defines only that symbol, so the linker takes this definition and never pulls the
//   raylib-based one out of ps2_runtime.lib. Each PS2 port maps to one sr_input player.
// * scePadSetActAlign / scePadSetActDirect (bound as stubs at fixed addresses in
//   config/sonic_riders.generated.toml) are replaced so the game's vibration reaches the pad.

#include "core/log.h"
#include "input/config.h"
#include "input/input_system.h"
#include "input/pad_state.h"
#include "input/sdl_gamepad_backend.h"
#ifdef _WIN32
#include "input/win32_keyboard.h"
#endif

#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_pad.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <memory>
#include <string>

namespace
{
    constexpr uint32_t kPadSetActDirect = 0x0010F708u; // scePadSetActDirect(port, slot, act[6])
    constexpr uint32_t kPadSetActAlign = 0x0010F7D0u;  // scePadSetActAlign(port, slot, align[6])

    struct InputHost
    {
        std::unique_ptr<sr::input::SdlGamepadBackend> gamepads;
#ifdef _WIN32
        std::unique_ptr<sr::input::Win32KeyboardSource> keyboard;
#endif
        std::unique_ptr<sr::input::InputSystem> system;
    };

    InputHost *g_host = nullptr;
    std::atomic<bool> g_loggedFirstRead{false};

    // Scripted input for unattended bring-up/differential runs (no desktop focus needed):
    //   SR_INPUT_SCRIPT="start@40+0.2,cross@55,start@70+0.2"
    // button@seconds[+duration] on player 1, seconds counted from the first pad read.
    // Frame-based (deterministic regardless of speed; frames = player-1 pad reads):
    //   button#frame[+frames]        one press
    //   button*period[#start[+frames]][~end] a press every `period` frames from `start` (mash),
    //                                      until frame `end` if given
    struct ScriptedPress
    {
        uint16_t bit;
        double from, to;
        bool logged = false;
        bool frames = false;
        uint64_t period = 0;
        double until = 0; // mash end frame (0 = never)
    };
    std::atomic<uint64_t> g_port0Reads{0};
    std::atomic<uint64_t> g_padReads{0};
    std::vector<ScriptedPress> g_script;
    std::chrono::steady_clock::time_point g_scriptEpoch;
    std::atomic<bool> g_scriptStarted{false};

    void parseInputScript()
    {
        using B = sr::input::Ps2Button;
        static const struct { const char *name; B b; } kNames[] = {
            {"select", B::Select}, {"l3", B::L3}, {"r3", B::R3}, {"start", B::Start},
            {"up", B::Up}, {"right", B::Right}, {"down", B::Down}, {"left", B::Left},
            {"l2", B::L2}, {"r2", B::R2}, {"l1", B::L1}, {"r1", B::R1},
            {"triangle", B::Triangle}, {"circle", B::Circle}, {"cross", B::Cross}, {"square", B::Square},
        };
        const char *env = std::getenv("SR_INPUT_SCRIPT");
        if (!env || !*env) return;
        std::string all(env);
        size_t pos = 0;
        while (pos < all.size())
        {
            size_t end = all.find(',', pos);
            if (end == std::string::npos) end = all.size();
            const std::string item = all.substr(pos, end - pos);
            pos = end + 1;
            const size_t mark = item.find_first_of("@#*");
            if (mark == std::string::npos) continue;
            const std::string name = item.substr(0, mark);
            if (item[mark] != '@')
            {
                ScriptedPress sp{};
                sp.frames = true;
                double start = 0, len = 8;
                if (item[mark] == '*')
                {
                    sp.period = std::strtoull(item.c_str() + mark + 1, nullptr, 10);
                    if (const size_t h = item.find('#', mark); h != std::string::npos) start = std::atof(item.c_str() + h + 1);
                }
                else
                    start = std::atof(item.c_str() + mark + 1);
                if (const size_t plus = item.find('+', mark); plus != std::string::npos) len = std::atof(item.c_str() + plus + 1);
                if (const size_t tilde = item.find('~', mark); tilde != std::string::npos) sp.until = std::atof(item.c_str() + tilde + 1);
                sp.from = start;
                sp.to = start + len;
                for (const auto &n : kNames)
                    if (name == n.name)
                    {
                        sp.bit = sr::input::buttonBit(n.b);
                        g_script.push_back(sp);
                    }
                continue;
            }
            const size_t at = mark;
            double t = std::atof(item.c_str() + at + 1), d = 0.15;
            if (const size_t plus = item.find('+', at); plus != std::string::npos) d = std::atof(item.c_str() + plus + 1);
            for (const auto &n : kNames)
                if (name == n.name) g_script.push_back({sr::input::buttonBit(n.b), t, t + d});
        }
        if (!g_script.empty())
            sr::log::info("[input] SR_INPUT_SCRIPT: " + std::to_string(g_script.size()) + " scripted presses on player 1");
    }

    void applyInputScript(int port, sr::input::PadState &s)
    {
        if (port != 0 || g_script.empty()) return;
        if (!g_scriptStarted.exchange(true)) g_scriptEpoch = std::chrono::steady_clock::now();
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_scriptEpoch).count();
        const uint64_t frame = g_port0Reads.fetch_add(1, std::memory_order_relaxed);
        for (auto &p : g_script)
        {
            if (p.frames)
            {
                const double f = static_cast<double>(frame);
                bool on = false;
                if (p.period && f >= p.from && (p.until <= 0 || f < p.until))
                    on = static_cast<double>((frame - static_cast<uint64_t>(p.from)) % p.period) < (p.to - p.from);
                else if (!p.period)
                    on = f >= p.from && f < p.to;
                if (on)
                {
                    s.connected = true;
                    s.buttons = static_cast<uint16_t>(s.buttons & ~p.bit);
                }
                continue;
            }
            if (now >= p.from && now < p.to)
            {
                if (!p.logged)
                {
                    p.logged = true;
                    sr::log::info("[input] scripted press bit 0x" + std::to_string(p.bit) + " at t=" +
                                  std::to_string(now) + "s (pad reads so far " + std::to_string(g_padReads.load()) + ")");
                }
                s.connected = true;
                s.buttons = static_cast<uint16_t>(s.buttons & ~p.bit);
            }
        }
        if (frame % 600 == 0)
            sr::log::info("[input] frame " + std::to_string(frame));
    }

    const uint8_t *guestBytes(uint8_t *rdram, uint32_t addr, uint32_t len)
    {
        const uint32_t a = addr & 0x01FFFFFFu;
        if (!rdram || addr == 0 || a + len > 0x02000000u) return nullptr;
        return rdram + a;
    }

    void padSetActDirect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = getRegU32(ctx, 31);
        const int port = static_cast<int>(getRegU32(ctx, 4));
        if (g_host && port >= 0 && port < 2)
            if (const uint8_t *act = guestBytes(rdram, getRegU32(ctx, 6), 6))
                g_host->system->setActDirect(port, act);
        setReturnS32(ctx, 1);
    }

    void padSetActAlign(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = getRegU32(ctx, 31);
        const int port = static_cast<int>(getRegU32(ctx, 4));
        if (g_host && port >= 0 && port < 2)
            if (const uint8_t *align = guestBytes(rdram, getRegU32(ctx, 6), 6))
                g_host->system->setActAlign(port, align);
        setReturnS32(ctx, 1);
    }
}

namespace
{
    constexpr uint32_t kDebugPadAddr = 0x000F0000u; // below the ELF, unused by the game
    constexpr uint32_t kDebugPadMagic = 0x44415053u; // "SPAD"
    const uint8_t *g_debugPad = nullptr; // set only with SR_PINE
    std::atomic<bool> g_menuOpen{false}, g_waitRelease{false};

    // The packet the test tools write, if any: 8 bytes as libpad has them. Player 2's is 64 bytes further on.
    bool debugPacket(uint8_t out[8], int port = 0)
    {
        uint32_t magic = 0;
        if (!g_debugPad || port < 0 || port > 1) return false;
        const uint8_t *packet = g_debugPad + port * 64;
        std::memcpy(&magic, packet + 32, 4);
        if (magic != kDebugPadMagic) return false;
        std::memcpy(out, packet, 8);
        return true;
    }
}

bool PSPadBackend::readState(int port, int slot, uint8_t *data, size_t size)
{
    (void)slot; // no multitap in the runtime yet: slot is always 0
    if (!data || size < 32 || !g_host)
        return false;
    if (!g_loggedFirstRead.exchange(true))
        sr::log::info("[input] libpad reads served by sr_input (PSPadBackend replaced)");
    {
        const uint64_t n = g_padReads.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n == 1 || n == 10 || n == 100 || n == 1000 || n == 10000 || n == 100000)
            sr::log::info("[input] pad read #" + std::to_string(n) + " (port " + std::to_string(port) + ")");
    }
    sr::input::PadState s = g_host->system->pollPad(port);
    applyInputScript(port, s);
    sr::input::writePadmanStatus(s, sr::input::PadMode::Analog, data, size);
    debugPacket(data, port); // test tools (tools/oracle_pad.py) drive the players by writing pad packets to guest RAM
    // What closed the menu is still held for a moment: the game must not take it as its own.
    if (g_waitRelease && port == 0 && data[2] == 0xFF && data[3] == 0xFF)
        g_waitRelease = false;
    if (g_menuOpen || g_waitRelease)
        sr::input::writePadmanStatus(sr::input::PadState{.connected = s.connected}, sr::input::PadMode::Analog, data, size);
    return true; // neutral pad when nothing is attached: never fall back to raylib
}

namespace sr::input_glue
{
    // For the in-game menu (src/ui/menu.cpp). Null until the game has started.
    sr::input::InputSystem *system() { return g_host ? g_host->system.get() : nullptr; }

    void setMenuOpen(bool open)
    {
        if (!g_host) return;
        if (!open) g_waitRelease = true;
        g_menuOpen = open;
        g_host->system->setMenuOpen(open);
    }

    // Every gamepad together, plus the test tools' pad in its usual positions.
    sr::input::RawGamepadState menuPad(int player)
    {
        using B = sr::input::GamepadButton;
        using A = sr::input::GamepadAxis;
        if (!g_host) return {};
        sr::input::RawGamepadState raw = g_host->system->rawGamepad(player);
        uint8_t pk[8];
        if (player > 0 || !debugPacket(pk)) return raw;
        constexpr B kButtons[] = {B::Back, B::LeftStick, B::RightStick, B::Start, B::DpadUp, B::DpadRight, B::DpadDown, B::DpadLeft,
                                  B::Count, B::Count, B::LeftShoulder, B::RightShoulder, B::North, B::East, B::South, B::West};
        const unsigned word = ~(pk[2] | pk[3] << 8) & 0xFFFFu; // PADMAN bit order (input/pad_state.h)
        for (unsigned i = 0; i < 16; ++i)
            if ((word >> i & 1u) && kButtons[i] != B::Count) raw.buttons |= 1u << static_cast<unsigned>(kButtons[i]);
        if (word & 0x100u) raw.axes[static_cast<size_t>(A::LeftTrigger)] = 1.0f;
        if (word & 0x200u) raw.axes[static_cast<size_t>(A::RightTrigger)] = 1.0f;
        const auto stick = [&](A a, uint8_t v) { if (v != 0x80) raw.axes[static_cast<size_t>(a)] = std::max(-1.0f, (v - 128) / 127.0f); };
        stick(A::RightX, pk[4]);
        stick(A::RightY, pk[5]);
        stick(A::LeftX, pk[6]);
        stick(A::LeftY, pk[7]);
        return raw;
    }

    void installPadInput(PS2Runtime &rt)
    {
        if (g_host) return;
        parseInputScript();
        if (const char *pine = std::getenv("SR_PINE"); pine && *pine)
            g_debugPad = rt.memory().getRDRAM() + kDebugPadAddr;
        auto host = std::make_unique<InputHost>();

        std::string error;
        sr::input::SdlGamepadBackend::Options options;
        host->gamepads = sr::input::SdlGamepadBackend::create(options, &error);
        if (!host->gamepads)
            sr::log::warn("[input] SDL gamepads unavailable: " + error + " (keyboard only)");
#ifdef _WIN32
        host->keyboard = std::make_unique<sr::input::Win32KeyboardSource>();
        sr::input::IKeyboardSource *keyboard = host->keyboard.get();
#else
        sr::input::IKeyboardSource *keyboard = nullptr;
#endif
        host->system = std::make_unique<sr::input::InputSystem>(host->gamepads.get(), keyboard);

        sr::input::InputConfig cfg;
        const auto path = sr::input::defaultConfigPath();
        if (sr::input::loadConfig(cfg, path, &error))
            sr::log::info("[input] profile loaded: " + path.string());
        else
        {
            sr::log::info("[input] default bindings (" + error + ")");
            std::string saveError;
            if (!sr::input::saveConfig(cfg, path, &saveError))
                sr::log::warn("[input] could not write " + path.string() + ": " + saveError);
        }
        host->system->setConfig(cfg);
        host->system->startPolling();

        g_host = host.release(); // lives for the whole process

        rt.replaceFunction(kPadSetActDirect, &padSetActDirect);
        rt.replaceFunction(kPadSetActAlign, &padSetActAlign);
    }
}
