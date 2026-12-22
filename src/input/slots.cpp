#include "input/slots.h"

namespace sr::input
{
    int SlotAssigner::slotOf(DeviceId id) const
    {
        if (id == kInvalidDevice)
            return -1;
        for (int i = 0; i < kMaxPlayers; ++i)
            if (m_slots[static_cast<size_t>(i)].device == id)
                return i;
        return -1;
    }

    int SlotAssigner::onDeviceAdded(DeviceId id, const std::string &identity)
    {
        if (id == kInvalidDevice)
            return -1;
        if (const int existing = slotOf(id); existing >= 0)
            return existing;
        if (identity.empty())
            return -1;
        for (int i = 0; i < kMaxPlayers; ++i)
        {
            Slot &s = m_slots[static_cast<size_t>(i)];
            if (!s.connected() && s.identity == identity)
            {
                s.device = id;
                return i;
            }
        }
        return -1;
    }

    int SlotAssigner::onDeviceRemoved(DeviceId id)
    {
        const int i = slotOf(id);
        if (i >= 0)
            m_slots[static_cast<size_t>(i)].device = kInvalidDevice; // keep identity: sticky
        return i;
    }

    int SlotAssigner::onDeviceActivity(DeviceId id, const std::string &identity)
    {
        if (id == kInvalidDevice)
            return -1;
        if (const int existing = slotOf(id); existing >= 0)
            return existing;
        // A reservation for exactly this device wins (e.g. it was added before reservations
        // were loaded).
        if (const int sticky = onDeviceAdded(id, identity); sticky >= 0)
            return sticky;
        for (int i = 0; i < kMaxPlayers; ++i)
        {
            Slot &s = m_slots[static_cast<size_t>(i)];
            if (s.identity.empty() && !s.connected())
            {
                s = Slot{identity, id};
                return i;
            }
        }
        for (int i = 0; i < kMaxPlayers; ++i)
        {
            Slot &s = m_slots[static_cast<size_t>(i)];
            if (!s.connected()) // evict a stale reservation
            {
                s = Slot{identity, id};
                return i;
            }
        }
        return -1;
    }

    bool SlotAssigner::assign(int slot, DeviceId id, const std::string &identity)
    {
        if (slot < 0 || slot >= kMaxPlayers || id == kInvalidDevice)
            return false;
        Slot &target = m_slots[static_cast<size_t>(slot)];
        const int previous = slotOf(id);
        if (previous == slot)
            return true;
        Slot occupant = target;
        target = Slot{identity, id};
        if (previous >= 0)
            m_slots[static_cast<size_t>(previous)] = occupant; // swap (may be a free/reserved slot)
        return true;
    }

    void SlotAssigner::release(int slot)
    {
        if (slot >= 0 && slot < kMaxPlayers)
            m_slots[static_cast<size_t>(slot)] = Slot{};
    }

    std::array<std::string, kMaxPlayers> SlotAssigner::reservations() const
    {
        std::array<std::string, kMaxPlayers> out;
        for (int i = 0; i < kMaxPlayers; ++i)
            out[static_cast<size_t>(i)] = m_slots[static_cast<size_t>(i)].identity;
        return out;
    }

    void SlotAssigner::setReservations(const std::array<std::string, kMaxPlayers> &identities)
    {
        for (int i = 0; i < kMaxPlayers; ++i)
        {
            Slot &s = m_slots[static_cast<size_t>(i)];
            if (!s.connected())
                s.identity = identities[static_cast<size_t>(i)];
        }
    }
}
