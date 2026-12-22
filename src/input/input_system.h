// Input core: devices -> player slots -> PS2 pad states, plus rumble. Platform-free; it talks to
// hardware only through IGamepadBackend / IKeyboardSource (SDL3 + Win32 in production, fakes in
// tests). All public methods are thread-safe.
//
// Threading: update() does all hardware work (SDL polling, hot-plug, rumble output). Run it from
// the host frame loop or from the built-in polling thread (startPolling). pollPad() and the rumble
// setters never touch hardware and never wait for update(): they use separate small locks, so the
// emulated EE thread cannot be stalled by a slow device open during hot-plug.
#pragma once

#include "input/config.h"
#include "input/device.h"
#include "input/pad_state.h"
#include "input/rumble.h"
#include "input/slots.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>

namespace sr::input
{
    class InputSystem
    {
    public:
        // Both pointers are non-owning and may be null (no gamepads / no keyboard).
        InputSystem(IGamepadBackend *gamepads, IKeyboardSource *keyboard);
        ~InputSystem(); // stops the polling thread
        InputSystem(const InputSystem &) = delete;
        InputSystem &operator=(const InputSystem &) = delete;

        void setConfig(const InputConfig &cfg);
        // Current config, with slotDevice reflecting live sticky assignments (save this).
        InputConfig config() const;

        // Polls devices, handles hot-plug and slot claims, recomputes P1..P4, drives rumble.
        void update();

        // Calls update() every `period` on an internal thread until stopPolling()/destruction.
        // Returns false if it is already running.
        bool startPolling(std::chrono::milliseconds period = std::chrono::milliseconds(4));
        void stopPolling();

        // Latest PS2 state for player 0..3. Disconnected/unassigned players read as a neutral
        // pad with connected = false.
        PadState pollPad(int player) const;

        // ---- rumble (player 0..3) ----
        // The setters only record the command; the next update() sends it to the device.
        void setMotors(int player, MotorCommand cmd);
        void setActAlign(int player, const uint8_t align[6]);
        void setActDirect(int player, const uint8_t act[6]); // decoded with the player's align
        // Clears all commands and stops the motors immediately (use at shutdown/pause).
        void stopAllRumble();
        // Result of the last rumble output for the player's device, as of the last update()
        // (Unsupported = device has no motors, e.g. the keyboard).
        RumbleResult lastRumbleResult(int player) const;

        // ---- slots / devices ----
        struct SlotInfo
        {
            bool reserved = false;  // slot has an owner identity
            bool connected = false; // owner currently attached
            DeviceId device = kInvalidDevice;
            std::string identity;
            std::string name;
            ControllerType type = ControllerType::Generic;
            GlyphStyle glyph = GlyphStyle::PS2Classic; // resolved (override or detected)
        };
        SlotInfo slotInfo(int player) const;
        GlyphStyle glyphStyle(int player) const { return slotInfo(player).glyph; }

        struct DeviceEntry
        {
            DeviceInfo info;
            ControllerType type = ControllerType::Generic;
            int slot = -1; // -1 = waiting for a button press
        };
        std::vector<DeviceEntry> devices() const; // gamepads + keyboard (if available)

        bool assign(int player, DeviceId device);
        void release(int player);

        // ---- settings screen ----
        // While it is open the game is stopped: no device takes a slot by being pressed, and the game's rumble is held.
        void setMenuOpen(bool open);
        // Runs both motors for a moment (menu only).
        void testRumble(int player);
        // Untranslated input: every gamepad together (player < 0), or the player's own.
        RawGamepadState rawGamepad(int player) const;
        KeyboardSnapshot rawKeyboard() const;

        struct Event
        {
            enum class Type { DeviceAdded, DeviceRemoved, SlotClaimed, SlotReattached, SlotDisconnected };
            Type type;
            DeviceId device = kInvalidDevice;
            int slot = -1;
            std::string name;
        };
        // Events since the last call (connect/disconnect notifications for an overlay).
        std::vector<Event> drainEvents();

        // Monotonic milliseconds; tests inject a fake clock.
        void setClock(std::function<uint64_t()> nowMs);

        static constexpr uint32_t kRumbleDurationMs = 500; // watchdog: motors stop if updates stop
        static constexpr uint32_t kRumbleRefreshMs = 200;

    private:
        struct Device
        {
            DeviceInfo info;
            ControllerType type = ControllerType::Generic;
            std::string identity;
            bool wasActive = false; // for rising-edge claim detection
        };
        struct RumbleRequest
        {
            ActuatorAlign align = kDefaultActAlign;
            MotorCommand cmd;
        };
        struct Rumble
        {
            DeviceId sentTo = kInvalidDevice;
            RumbleOutput sent;
            uint64_t sentAtMs = 0;
            RumbleResult lastResult = RumbleResult::Ok;
        };

        void syncDevicesLocked();
        void handleActivityLocked();
        void computeStatesLocked();
        void driveRumbleLocked(uint64_t now);
        void stopDeviceRumbleLocked(DeviceId id);
        void pushEvent(Event::Type type, DeviceId id, int slot);
        std::string deviceName(DeviceId id) const;
        int pendingClaimSlotLocked() const;

        IGamepadBackend *m_gamepads;
        IKeyboardSource *m_keyboard;
        mutable std::mutex m_mutex; // everything below except the published/request blocks
        InputConfig m_config;
        SlotAssigner m_slots;
        std::unordered_map<DeviceId, Device> m_devices; // gamepads + keyboard
        std::unordered_map<DeviceId, RawGamepadState> m_raw;
        std::array<Rumble, kMaxPlayers> m_rumble{};
        std::vector<Event> m_events;
        bool m_menuOpen = false;
        int m_testPlayer = -1;
        uint64_t m_testUntilMs = 0;
        std::function<uint64_t()> m_now;

        mutable std::mutex m_publishMutex; // results of the last update(), read by pollPad()
        std::array<PadState, kMaxPlayers> m_published{};
        std::array<RumbleResult, kMaxPlayers> m_publishedRumble{};

        std::mutex m_requestMutex; // rumble commands from the game thread
        std::array<RumbleRequest, kMaxPlayers> m_requests{};

        std::thread m_thread;
        std::atomic<bool> m_threadRun{false};
    };
}
