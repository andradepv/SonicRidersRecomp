// SDL3 gamepad backend (the only file that includes SDL).
//
// SDL is initialised with SDL_INIT_GAMEPAD (+ SDL_INIT_HAPTIC for the rumble fallback) only;
// no SDL window or video subsystem is needed, so it coexists with PS2Recomp's raylib window.
// Gamepad/joystick events are disabled and devices are polled from update(), so this never
// competes for (or fills) an SDL event queue.
#pragma once

#include "input/device.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace sr::input
{
    class SdlGamepadBackend final : public IGamepadBackend
    {
    public:
        struct Options
        {
            // gamecontrollerdb.txt style files; missing ones are skipped, unreadable ones become warnings.
            std::vector<std::filesystem::path> mappingFiles;
            bool allowBackgroundEvents = true; // SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS
        };

        struct InitReport
        {
            std::string sdlVersion;  // "3.4.22", plus the git revision when SDL was built from a full clone
            int mappingsAdded = 0;   // from mappingFiles
            std::vector<std::string> mappingFilesLoaded;
            std::vector<std::string> warnings;
        };

        // nullptr + error message if SDL's gamepad subsystem cannot start.
        static std::unique_ptr<SdlGamepadBackend> create(const Options &options, std::string *error);
        ~SdlGamepadBackend() override;
        SdlGamepadBackend(const SdlGamepadBackend &) = delete;
        SdlGamepadBackend &operator=(const SdlGamepadBackend &) = delete;

        const InitReport &report() const;
        // Joysticks without a gamepad mapping ("name [GUID]"): add them to gamecontrollerdb.txt.
        std::vector<std::string> unmappedJoysticks() const;

        void update() override;
        const std::vector<DeviceInfo> &devices() const override;
        bool read(DeviceId id, RawGamepadState &out) override;
        RumbleResult rumble(DeviceId id, uint16_t low, uint16_t high, uint32_t durationMs) override;

    private:
        struct Impl;
        explicit SdlGamepadBackend(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_impl;
    };
}
