// Player slot assignment P1..P4 (pure logic, driven by device events).
//
// * A slot remembers the identity (GUID[/serial]) of the device that claimed it. When that
//   device disconnects the slot stays reserved; when a device with the same identity appears
//   it is re-attached to the same slot automatically (sticky assignment).
// * A new device does not get a slot until it presses something: the first press claims the
//   lowest free slot. If no slot is free, the lowest slot whose reserved device is gone is taken.
// * Reservations can be persisted (input.json) so P1..P4 survive restarts.
#pragma once

#include "input/device.h"
#include "input/pad_state.h"

#include <array>
#include <string>

namespace sr::input
{
    class SlotAssigner
    {
    public:
        struct Slot
        {
            std::string identity;            // empty = free
            DeviceId device = kInvalidDevice; // kInvalidDevice = reserved but disconnected (or free)
            bool connected() const { return device != kInvalidDevice; }
        };

        // Device appeared. Returns the slot it was re-attached to, or -1 (waits for a press).
        int onDeviceAdded(DeviceId id, const std::string &identity);
        // Device vanished. Returns the slot it occupied (now reserved), or -1.
        int onDeviceRemoved(DeviceId id);
        // Device pressed something. Returns its slot (claiming one if needed), or -1 if all
        // four slots hold connected devices.
        int onDeviceActivity(DeviceId id, const std::string &identity);

        // Manual assignment (settings UI). Moves the device out of any other slot; if the target
        // is occupied, the occupant swaps into the device's previous slot (or is unassigned).
        bool assign(int slot, DeviceId id, const std::string &identity);
        // Frees a slot completely (forgets the reservation).
        void release(int slot);

        int slotOf(DeviceId id) const;
        const Slot &slot(int index) const { return m_slots[static_cast<size_t>(index)]; }

        std::array<std::string, kMaxPlayers> reservations() const;
        // Restores persisted identities into slots that currently hold no connected device.
        void setReservations(const std::array<std::string, kMaxPlayers> &identities);

    private:
        std::array<Slot, kMaxPlayers> m_slots{};
    };
}
