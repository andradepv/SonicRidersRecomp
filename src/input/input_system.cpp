#include "input/input_system.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_set>

namespace sr::input
{
    namespace
    {
        bool validPlayer(int p) { return p >= 0 && p < kMaxPlayers; }

        DeviceInfo keyboardInfo()
        {
            DeviceInfo d;
            d.id = kKeyboardDevice;
            d.name = "Keyboard";
            d.guid = kKeyboardIdentity;
            return d;
        }
    }

    InputSystem::InputSystem(IGamepadBackend *gamepads, IKeyboardSource *keyboard)
        : m_gamepads(gamepads), m_keyboard(keyboard)
    {
        m_now = []
        {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
        };
    }

    InputSystem::~InputSystem() { stopPolling(); }

    bool InputSystem::startPolling(std::chrono::milliseconds period)
    {
        if (m_threadRun.exchange(true))
            return false;
        if (period.count() < 1)
            period = std::chrono::milliseconds(1);
        m_thread = std::thread([this, period]
        {
            while (m_threadRun.load())
            {
                update();
                std::this_thread::sleep_for(period);
            }
        });
        return true;
    }

    void InputSystem::stopPolling()
    {
        m_threadRun = false;
        if (m_thread.joinable())
            m_thread.join();
    }

    void InputSystem::setClock(std::function<uint64_t()> nowMs)
    {
        std::lock_guard lock(m_mutex);
        if (nowMs)
            m_now = std::move(nowMs);
    }

    void InputSystem::setConfig(const InputConfig &cfg)
    {
        std::lock_guard lock(m_mutex);
        m_config = cfg;
        if (m_config.profiles.empty())
            m_config.profiles.push_back(defaultProfile());
        m_slots.setReservations(cfg.slotDevice);
        // Devices that were already attached may match the restored reservations.
        std::vector<DeviceId> ids;
        for (const auto &kv : m_devices)
            ids.push_back(kv.first);
        std::sort(ids.begin(), ids.end());
        for (DeviceId id : ids)
        {
            if (m_slots.slotOf(id) >= 0)
                continue;
            const int slot = m_slots.onDeviceAdded(id, m_devices[id].identity);
            if (slot >= 0)
                pushEvent(Event::Type::SlotReattached, id, slot);
        }
        computeStatesLocked();
        driveRumbleLocked(m_now());
    }

    InputConfig InputSystem::config() const
    {
        std::lock_guard lock(m_mutex);
        InputConfig cfg = m_config;
        cfg.slotDevice = m_slots.reservations();
        return cfg;
    }

    void InputSystem::update()
    {
        std::lock_guard lock(m_mutex);
        if (m_gamepads)
            m_gamepads->update();
        if (m_keyboard)
            m_keyboard->update();
        syncDevicesLocked();
        handleActivityLocked();
        computeStatesLocked();
        driveRumbleLocked(m_now());
    }

    void InputSystem::syncDevicesLocked()
    {
        std::vector<DeviceInfo> current;
        if (m_gamepads)
            current = m_gamepads->devices();
        if (m_keyboard && m_keyboard->available())
            current.push_back(keyboardInfo());

        std::unordered_set<DeviceId> present;
        for (const DeviceInfo &d : current)
            present.insert(d.id);

        // Removals first, so a fast unplug/replug (new instance id) can re-attach in the same update.
        std::vector<DeviceId> gone;
        for (const auto &kv : m_devices)
            if (!present.count(kv.first))
                gone.push_back(kv.first);
        std::sort(gone.begin(), gone.end());
        for (DeviceId id : gone)
        {
            pushEvent(Event::Type::DeviceRemoved, id, -1);
            const int slot = m_slots.onDeviceRemoved(id);
            if (slot >= 0)
            {
                pushEvent(Event::Type::SlotDisconnected, id, slot);
                m_rumble[static_cast<size_t>(slot)].sentTo = kInvalidDevice; // nothing left to stop
                m_rumble[static_cast<size_t>(slot)].sent = {};
            }
            m_devices.erase(id);
            m_raw.erase(id);
        }

        std::sort(current.begin(), current.end(), [](const DeviceInfo &a, const DeviceInfo &b) { return a.id < b.id; });
        for (const DeviceInfo &d : current)
        {
            auto it = m_devices.find(d.id);
            if (it != m_devices.end())
            {
                it->second.info = d; // names/serials can arrive late for some drivers
                continue;
            }
            Device dev;
            dev.info = d;
            dev.type = d.id == kKeyboardDevice ? ControllerType::Keyboard : classify(d);
            dev.identity = d.id == kKeyboardDevice ? std::string(kKeyboardIdentity) : deviceIdentity(d);
            m_devices.emplace(d.id, dev);
            pushEvent(Event::Type::DeviceAdded, d.id, -1);
            const int slot = m_slots.onDeviceAdded(d.id, dev.identity);
            if (slot >= 0)
                pushEvent(Event::Type::SlotReattached, d.id, slot);
        }

        if (m_gamepads)
        {
            for (const DeviceInfo &d : current)
            {
                if (d.id == kKeyboardDevice)
                    continue;
                RawGamepadState raw;
                if (!m_gamepads->read(d.id, raw))
                    raw = RawGamepadState{};
                m_raw[d.id] = raw;
            }
        }
    }

    int InputSystem::pendingClaimSlotLocked() const
    {
        for (int i = 0; i < kMaxPlayers; ++i)
            if (m_slots.slot(i).identity.empty() && !m_slots.slot(i).connected())
                return i;
        for (int i = 0; i < kMaxPlayers; ++i)
            if (!m_slots.slot(i).connected())
                return i;
        return -1;
    }

    void InputSystem::handleActivityLocked()
    {
        std::vector<DeviceId> ids;
        for (const auto &kv : m_devices)
            ids.push_back(kv.first);
        std::sort(ids.begin(), ids.end()); // deterministic: earlier-connected pads win ties
        for (DeviceId id : ids)
        {
            Device &dev = m_devices[id];
            const int own = m_slots.slotOf(id);
            const int profileSlot = own >= 0 ? own : std::max(pendingClaimSlotLocked(), 0);
            const Profile &profile = m_config.profileForSlot(profileSlot);
            bool active = false;
            if (id == kKeyboardDevice)
                active = m_keyboard && keyboardActivity(profile, m_keyboard->snapshot());
            else if (auto it = m_raw.find(id); it != m_raw.end())
                active = gamepadActivity(profile, it->second);

            if (active && !dev.wasActive && own < 0 && !m_menuOpen)
            {
                const int slot = m_slots.onDeviceActivity(id, dev.identity);
                if (slot >= 0)
                    pushEvent(Event::Type::SlotClaimed, id, slot);
            }
            dev.wasActive = active;
        }
    }

    void InputSystem::computeStatesLocked()
    {
        std::array<PadState, kMaxPlayers> states{};
        for (int i = 0; i < kMaxPlayers; ++i)
        {
            const DeviceId id = m_slots.slot(i).device;
            PadState state;
            if (id == kKeyboardDevice && m_keyboard && m_keyboard->available())
                state = translate(m_config.profileForSlot(i), nullptr, &m_keyboard->snapshot());
            else if (id != kInvalidDevice)
            {
                auto it = m_raw.find(id);
                const RawGamepadState idle{};
                state = translate(m_config.profileForSlot(i), it != m_raw.end() ? &it->second : &idle, nullptr);
            }
            states[static_cast<size_t>(i)] = state;
        }
        std::lock_guard publish(m_publishMutex);
        m_published = states;
    }

    void InputSystem::stopDeviceRumbleLocked(DeviceId id)
    {
        if (m_gamepads && id != kInvalidDevice && id != kKeyboardDevice && m_devices.count(id))
            m_gamepads->rumble(id, 0, 0, 0);
    }

    void InputSystem::driveRumbleLocked(uint64_t now)
    {
        std::array<RumbleRequest, kMaxPlayers> requests;
        {
            std::lock_guard req(m_requestMutex);
            requests = m_requests;
        }
        for (int i = 0; i < kMaxPlayers; ++i)
        {
            Rumble &r = m_rumble[static_cast<size_t>(i)];
            const DeviceId dev = m_slots.slot(i).device;
            if (r.sentTo != dev)
            {
                if (r.sent.active())
                    stopDeviceRumbleLocked(r.sentTo);
                r.sentTo = dev;
                r.sent = {};
                r.sentAtMs = 0;
                r.lastResult = RumbleResult::Ok;
            }
            if (dev == kInvalidDevice)
                continue;
            if (dev == kKeyboardDevice || !m_gamepads)
            {
                r.lastResult = RumbleResult::Unsupported;
                continue;
            }
            MotorCommand cmd = requests[static_cast<size_t>(i)].cmd;
            if (m_menuOpen)
                cmd = i == m_testPlayer && now < m_testUntilMs ? MotorCommand{true, 200} : MotorCommand{};
            const RumbleOutput want = translateRumble(cmd, m_config.rumble);
            if (r.lastResult == RumbleResult::Unsupported) // probed once for this device; don't retry
            {
                r.sent = want;
                continue;
            }
            const bool changed = want != r.sent;
            const bool refresh = want.active() && r.lastResult == RumbleResult::Ok && now - r.sentAtMs >= kRumbleRefreshMs;
            if (!changed && !refresh)
                continue;
            r.lastResult = m_gamepads->rumble(dev, want.low, want.high, want.active() ? kRumbleDurationMs : 0);
            r.sent = want;
            r.sentAtMs = now;
        }
        std::lock_guard publish(m_publishMutex);
        for (int i = 0; i < kMaxPlayers; ++i)
            m_publishedRumble[static_cast<size_t>(i)] = m_rumble[static_cast<size_t>(i)].lastResult;
    }

    PadState InputSystem::pollPad(int player) const
    {
        std::lock_guard lock(m_publishMutex);
        return validPlayer(player) ? m_published[static_cast<size_t>(player)] : PadState{};
    }

    void InputSystem::setMotors(int player, MotorCommand cmd)
    {
        if (!validPlayer(player))
            return;
        std::lock_guard lock(m_requestMutex);
        m_requests[static_cast<size_t>(player)].cmd = cmd;
    }

    void InputSystem::setActAlign(int player, const uint8_t align[6])
    {
        if (!validPlayer(player) || !align)
            return;
        std::lock_guard lock(m_requestMutex);
        std::copy(align, align + 6, m_requests[static_cast<size_t>(player)].align.begin());
    }

    void InputSystem::setActDirect(int player, const uint8_t act[6])
    {
        if (!validPlayer(player) || !act)
            return;
        std::lock_guard lock(m_requestMutex);
        RumbleRequest &r = m_requests[static_cast<size_t>(player)];
        r.cmd = decodeActDirect(act, r.align);
    }

    void InputSystem::stopAllRumble()
    {
        {
            std::lock_guard req(m_requestMutex);
            for (RumbleRequest &r : m_requests)
                r.cmd = {};
        }
        std::lock_guard lock(m_mutex);
        driveRumbleLocked(m_now());
    }

    RumbleResult InputSystem::lastRumbleResult(int player) const
    {
        std::lock_guard lock(m_publishMutex);
        return validPlayer(player) ? m_publishedRumble[static_cast<size_t>(player)] : RumbleResult::Unsupported;
    }

    InputSystem::SlotInfo InputSystem::slotInfo(int player) const
    {
        std::lock_guard lock(m_mutex);
        SlotInfo info;
        if (!validPlayer(player))
            return info;
        const SlotAssigner::Slot &s = m_slots.slot(player);
        info.reserved = !s.identity.empty();
        info.connected = s.connected();
        info.device = s.device;
        info.identity = s.identity;
        if (auto it = m_devices.find(s.device); it != m_devices.end())
        {
            info.name = it->second.info.name;
            info.type = it->second.type;
        }
        else if (s.identity == kKeyboardIdentity)
            info.type = ControllerType::Keyboard;
        info.glyph = m_config.glyphOverride != GlyphStyle::Auto ? m_config.glyphOverride : glyphStyleFor(info.type);
        return info;
    }

    std::vector<InputSystem::DeviceEntry> InputSystem::devices() const
    {
        std::lock_guard lock(m_mutex);
        std::vector<DeviceEntry> out;
        for (const auto &kv : m_devices)
            out.push_back({kv.second.info, kv.second.type, m_slots.slotOf(kv.first)});
        std::sort(out.begin(), out.end(), [](const DeviceEntry &a, const DeviceEntry &b) { return a.info.id < b.info.id; });
        return out;
    }

    bool InputSystem::assign(int player, DeviceId device)
    {
        std::lock_guard lock(m_mutex);
        auto it = m_devices.find(device);
        if (!validPlayer(player) || it == m_devices.end())
            return false;
        if (!m_slots.assign(player, device, it->second.identity))
            return false;
        pushEvent(Event::Type::SlotClaimed, device, player);
        computeStatesLocked();
        driveRumbleLocked(m_now());
        return true;
    }

    void InputSystem::release(int player)
    {
        if (!validPlayer(player))
            return;
        std::lock_guard lock(m_mutex);
        m_slots.release(player);
        computeStatesLocked();
        driveRumbleLocked(m_now());
    }

    void InputSystem::setMenuOpen(bool open)
    {
        std::lock_guard lock(m_mutex);
        m_menuOpen = open;
        m_testPlayer = -1;
        driveRumbleLocked(m_now());
    }

    void InputSystem::testRumble(int player)
    {
        std::lock_guard lock(m_mutex);
        m_testPlayer = player;
        m_testUntilMs = m_now() + 600;
    }

    RawGamepadState InputSystem::rawGamepad(int player) const
    {
        std::lock_guard lock(m_mutex);
        RawGamepadState all;
        for (const auto &[id, raw] : m_raw)
        {
            if (player >= 0 && (!validPlayer(player) || m_slots.slot(player).device != id))
                continue;
            all.buttons |= raw.buttons;
            for (size_t a = 0; a < all.axes.size(); ++a)
                if (std::abs(raw.axes[a]) > std::abs(all.axes[a]))
                    all.axes[a] = raw.axes[a];
        }
        return all;
    }

    KeyboardSnapshot InputSystem::rawKeyboard() const
    {
        std::lock_guard lock(m_mutex);
        return m_keyboard && m_keyboard->available() ? m_keyboard->snapshot() : KeyboardSnapshot{};
    }

    std::string InputSystem::deviceName(DeviceId id) const
    {
        auto it = m_devices.find(id);
        return it != m_devices.end() ? it->second.info.name : std::string();
    }

    void InputSystem::pushEvent(Event::Type type, DeviceId id, int slot)
    {
        if (m_events.size() >= 256) // nobody draining: keep the newest
            m_events.erase(m_events.begin());
        m_events.push_back({type, id, slot, deviceName(id)});
    }

    std::vector<InputSystem::Event> InputSystem::drainEvents()
    {
        std::lock_guard lock(m_mutex);
        std::vector<Event> out;
        out.swap(m_events);
        return out;
    }
}
