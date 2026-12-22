#include "input/sdl_gamepad_backend.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace sr::input
{
    static_assert(static_cast<int>(GamepadButton::Count) == SDL_GAMEPAD_BUTTON_COUNT,
                  "GamepadButton must mirror SDL_GamepadButton");
    static_assert(static_cast<int>(GamepadButton::DpadRight) == SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    static_assert(static_cast<int>(GamepadButton::Touchpad) == SDL_GAMEPAD_BUTTON_TOUCHPAD);
    static_assert(static_cast<int>(GamepadAxis::Count) == SDL_GAMEPAD_AXIS_COUNT,
                  "GamepadAxis must mirror SDL_GamepadAxis");
    static_assert(static_cast<int>(GamepadAxis::RightTrigger) == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    static_assert(static_cast<int>(GamepadButton::Count) <= 32, "RawGamepadState::buttons is 32 bits");
    static_assert(sizeof(SDL_JoystickID) == sizeof(DeviceId));

    namespace
    {
        ReportedType toReported(SDL_GamepadType t)
        {
            switch (t)
            {
            case SDL_GAMEPAD_TYPE_STANDARD: return ReportedType::Standard;
            case SDL_GAMEPAD_TYPE_XBOX360: return ReportedType::Xbox360;
            case SDL_GAMEPAD_TYPE_XBOXONE: return ReportedType::XboxOne;
            case SDL_GAMEPAD_TYPE_PS3: return ReportedType::PS3;
            case SDL_GAMEPAD_TYPE_PS4: return ReportedType::PS4;
            case SDL_GAMEPAD_TYPE_PS5: return ReportedType::PS5;
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: return ReportedType::SwitchPro;
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: return ReportedType::JoyConLeft;
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: return ReportedType::JoyConRight;
            case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return ReportedType::JoyConPair;
            case SDL_GAMEPAD_TYPE_GAMECUBE: return ReportedType::GameCube;
            case SDL_GAMEPAD_TYPE_STEAM: return ReportedType::Steam;
            default: return ReportedType::Unknown;
            }
        }

        std::string guidString(SDL_GUID guid)
        {
            char buf[33] = {};
            SDL_GUIDToString(guid, buf, sizeof(buf));
            return buf;
        }
    }

    struct SdlGamepadBackend::Impl
    {
        struct Pad
        {
            SDL_Gamepad *gamepad = nullptr;
            SDL_Haptic *haptic = nullptr; // fallback for pads without SDL rumble support
            bool hapticProbed = false;
            DeviceInfo info;
        };

        InitReport report;
        bool hapticInitialised = false;
        std::unordered_map<SDL_JoystickID, Pad> pads;
        std::vector<DeviceInfo> list;

        void close(Pad &p)
        {
            if (p.haptic)
                SDL_CloseHaptic(p.haptic);
            if (p.gamepad)
                SDL_CloseGamepad(p.gamepad);
            p = Pad{};
        }

        bool open(SDL_JoystickID id)
        {
            SDL_Gamepad *g = SDL_OpenGamepad(id);
            if (!g)
                return false;
            Pad p;
            p.gamepad = g;
            p.info.id = id;
            const char *name = SDL_GetGamepadName(g);
            p.info.name = name ? name : "Unknown gamepad";
            p.info.guid = guidString(SDL_GetGamepadGUIDForID(id));
            const char *serial = SDL_GetGamepadSerial(g);
            p.info.serial = serial ? serial : "";
            p.info.vendor = SDL_GetGamepadVendor(g);
            p.info.product = SDL_GetGamepadProduct(g);
            p.info.reported = toReported(SDL_GetGamepadType(g));
            p.info.hasRumble = SDL_GetBooleanProperty(SDL_GetGamepadProperties(g), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
            pads.emplace(id, std::move(p));
            return true;
        }
    };

    SdlGamepadBackend::SdlGamepadBackend(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

    std::unique_ptr<SdlGamepadBackend> SdlGamepadBackend::create(const Options &options, std::string *error)
    {
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, options.allowBackgroundEvents ? "1" : "0");
        // Windows: raw input / device notifications on SDL's own thread (no hot-plug stalls on ours).
        SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
        // Leave SIGINT/SIGTERM to the host (SDL would turn them into an SDL_EVENT_QUIT nobody reads).
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");

        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        {
            if (error)
                *error = std::string("SDL_InitSubSystem(SDL_INIT_GAMEPAD) failed: ") + SDL_GetError();
            return nullptr;
        }
        auto impl = std::make_unique<Impl>();
        if (SDL_InitSubSystem(SDL_INIT_HAPTIC))
            impl->hapticInitialised = true;
        else
            impl->report.warnings.push_back(std::string("haptic subsystem unavailable: ") + SDL_GetError());

        // We poll; no SDL event queue is involved (see header).
        SDL_SetGamepadEventsEnabled(false);
        SDL_SetJoystickEventsEnabled(false);

        const int v = SDL_GetVersion();
        impl->report.sdlVersion = std::to_string(SDL_VERSIONNUM_MAJOR(v)) + "." + std::to_string(SDL_VERSIONNUM_MINOR(v)) +
                                  "." + std::to_string(SDL_VERSIONNUM_MICRO(v));
        const std::string revision = SDL_GetRevision();
        if (!revision.empty() && revision.find("NOTFOUND") == std::string::npos) // shallow clones carry no hash
            impl->report.sdlVersion += " (" + revision + ")";

        for (const std::filesystem::path &file : options.mappingFiles)
        {
            std::error_code ec;
            if (file.empty() || !std::filesystem::is_regular_file(file, ec))
                continue;
            const std::u8string utf8 = file.u8string();
            const int added = SDL_AddGamepadMappingsFromFile(reinterpret_cast<const char *>(utf8.c_str()));
            if (added < 0)
                impl->report.warnings.push_back("cannot load " + file.string() + ": " + SDL_GetError());
            else
            {
                impl->report.mappingsAdded += added;
                impl->report.mappingFilesLoaded.push_back(file.string());
            }
        }

        std::unique_ptr<SdlGamepadBackend> backend(new SdlGamepadBackend(std::move(impl)));
        backend->update();
        return backend;
    }

    SdlGamepadBackend::~SdlGamepadBackend()
    {
        for (auto &kv : m_impl->pads)
        {
            if (kv.second.gamepad)
                SDL_RumbleGamepad(kv.second.gamepad, 0, 0, 0);
            m_impl->close(kv.second);
        }
        m_impl->pads.clear();
        if (m_impl->hapticInitialised)
            SDL_QuitSubSystem(SDL_INIT_HAPTIC);
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    }

    const SdlGamepadBackend::InitReport &SdlGamepadBackend::report() const { return m_impl->report; }

    std::vector<std::string> SdlGamepadBackend::unmappedJoysticks() const
    {
        std::vector<std::string> out;
        int count = 0;
        SDL_JoystickID *ids = SDL_GetJoysticks(&count);
        for (int i = 0; ids && i < count; ++i)
        {
            if (SDL_IsGamepad(ids[i]))
                continue;
            const char *name = SDL_GetJoystickNameForID(ids[i]);
            out.push_back(std::string(name ? name : "Unknown joystick") + " [" + guidString(SDL_GetJoystickGUIDForID(ids[i])) + "]");
        }
        SDL_free(ids);
        return out;
    }

    void SdlGamepadBackend::update()
    {
        SDL_UpdateGamepads(); // detects hot-plug and refreshes state (events are disabled)

        int count = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&count);
        std::unordered_set<SDL_JoystickID> present;
        for (int i = 0; ids && i < count; ++i)
            present.insert(ids[i]);
        SDL_free(ids);

        for (auto it = m_impl->pads.begin(); it != m_impl->pads.end();)
        {
            if (!present.count(it->first) || !SDL_GamepadConnected(it->second.gamepad))
            {
                m_impl->close(it->second);
                it = m_impl->pads.erase(it);
            }
            else
                ++it;
        }
        for (SDL_JoystickID id : present)
            if (!m_impl->pads.count(id))
                m_impl->open(id); // failure: retried next update

        m_impl->list.clear();
        for (const auto &kv : m_impl->pads)
            m_impl->list.push_back(kv.second.info);
        std::sort(m_impl->list.begin(), m_impl->list.end(), [](const DeviceInfo &a, const DeviceInfo &b) { return a.id < b.id; });
    }

    const std::vector<DeviceInfo> &SdlGamepadBackend::devices() const { return m_impl->list; }

    bool SdlGamepadBackend::read(DeviceId id, RawGamepadState &out)
    {
        auto it = m_impl->pads.find(id);
        if (it == m_impl->pads.end())
            return false;
        SDL_Gamepad *g = it->second.gamepad;
        out = RawGamepadState{};
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b)
            if (SDL_GetGamepadButton(g, static_cast<SDL_GamepadButton>(b)))
                out.buttons |= 1u << b;
        for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
        {
            const Sint16 raw = SDL_GetGamepadAxis(g, static_cast<SDL_GamepadAxis>(a));
            const bool trigger = a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
            out.axes[static_cast<size_t>(a)] = trigger ? normalizeTriggerAxis(raw) : normalizeStickAxis(raw);
        }
        return true;
    }

    RumbleResult SdlGamepadBackend::rumble(DeviceId id, uint16_t low, uint16_t high, uint32_t durationMs)
    {
        auto it = m_impl->pads.find(id);
        if (it == m_impl->pads.end())
            return RumbleResult::Failed;
        Impl::Pad &p = it->second;
        if (p.info.hasRumble)
            return SDL_RumbleGamepad(p.gamepad, low, high, durationMs) ? RumbleResult::Ok : RumbleResult::Failed;

        // Fallback: DirectInput-style force feedback through SDL_Haptic (single-strength rumble).
        if (!p.hapticProbed && m_impl->hapticInitialised)
        {
            p.hapticProbed = true;
            SDL_Joystick *joy = SDL_GetGamepadJoystick(p.gamepad);
            if (joy && SDL_IsJoystickHaptic(joy))
            {
                SDL_Haptic *h = SDL_OpenHapticFromJoystick(joy);
                if (h && SDL_HapticRumbleSupported(h) && SDL_InitHapticRumble(h))
                    p.haptic = h;
                else if (h)
                    SDL_CloseHaptic(h);
            }
        }
        if (!p.haptic)
            return RumbleResult::Unsupported;
        if (low == 0 && high == 0)
            return SDL_StopHapticRumble(p.haptic) ? RumbleResult::Ok : RumbleResult::Failed;
        const float strength = static_cast<float>(std::max(low, high)) / 65535.0f;
        return SDL_PlayHapticRumble(p.haptic, strength, durationMs ? durationMs : SDL_HAPTIC_INFINITY) ? RumbleResult::Ok
                                                                                                     : RumbleResult::Failed;
    }
}
