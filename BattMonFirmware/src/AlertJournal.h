#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <cstring>

/// One durable alert slot per bonded phone and warning type, owned by the
/// measurement loop. Indices 0, 1 and 2 mean low charge, low V and high V.
class AlertJournal {
public:
#ifdef CONFIG_BT_SMP_MAX_BONDS
    static constexpr size_t maxPeers = CONFIG_BT_SMP_MAX_BONDS;
#else
    static constexpr size_t maxPeers = 15;
#endif
    struct Address {
        uint8_t bytes[6];  ///< Stable Bluetooth bond identity, never a connection ID.
    };

    /// Open read/write because even the namespace can be absent on first boot.
    /// A malformed existing record must not be overwritten as an empty journal.
    bool restore() {
        if (loaded) return true;
        Preferences storage;
        if (!storage.begin("battmon", false)) return false;
        if (storage.isKey(key())) {
            Record saved{};
            if (storage.getBytesLength(key()) != sizeof(saved) ||
                storage.getBytes(key(), &saved, sizeof(saved)) != sizeof(saved) ||
                saved.count > maxPeers) return false;
            for (size_t i = 0; i < saved.count; ++i) {
                if (find(saved, saved.peers[i].address.bytes) != i) return false;
            }
            record = saved;
        }
        loaded = true;
        return true;
    }

    /// Reconcile a complete bond list, retaining pending IDs even when a phone
    /// disconnects. New bonds receive current warnings only, never old history.
    bool setPeers(const Address* addresses, size_t count) {
        if (count > maxPeers || (count && !addresses) || !restore()) return false;
        Record next = record;
        next.count = 0;
        bool changed = count != record.count;
        for (size_t i = 0; i < count; ++i) {
            if (find(next, addresses[i].bytes) != maxPeers) return false;
            const size_t old = find(record, addresses[i].bytes);
            Peer& peer = next.peers[next.count++];
            if (old != maxPeers) {
                peer = record.peers[old];
            } else {
                changed = true;
                peer.address = addresses[i];
                memcpy(peer.ids, record.active, sizeof(peer.ids));
            }
        }
        if (changed) {
            for (size_t i = count; i < record.count; ++i) next.peers[i] = {};
            record = next;
            dirty = true;
        }
        return flush();
    }

    uint8_t activeMask() const {
        uint8_t mask = 0;
        for (unsigned i = 0; i < 3; ++i) {
            if (record.active[i]) mask |= 1u << i;
        }
        return mask;
    }

    /// One event per rising edge. A recurrence replaces the pending ID, so
    /// an in-flight ACK for a previous occurrence cannot silence a new one.
    bool update(uint8_t mask) {
        if (mask > 7 || !restore()) return false;
        const uint8_t changed = mask ^ activeMask();
        for (unsigned i = 0; i < 3; ++i) {
            const uint8_t bit = 1u << i;
            if (!(changed & bit)) continue;
            dirty = true;
            if (!(mask & bit)) {
                record.active[i] = 0;  // Pending IDs outlive recovery.
                continue;
            }
            if (++record.sequence == 0) ++record.sequence;  // Zero means no alert.
            record.active[i] = record.sequence;
            for (size_t p = 0; p < record.count; ++p) {
                record.peers[p].ids[i] = record.sequence;
            }
        }
        return flush();
    }

    /// Never deliver a new event ID before it has been committed to flash.
    bool pending(const uint8_t* address, uint32_t (&ids)[3]) const {
        memset(ids, 0, sizeof(ids));
        if (!loaded || dirty || !address) return false;
        const size_t p = find(record, address);
        if (p == maxPeers) return false;
        memcpy(ids, record.peers[p].ids, sizeof(ids));
        return true;
    }

    /// Stale, duplicate and zero IDs are harmless. Only commit matching slots
    /// for the authenticated caller. On failure every pending ID stays live.
    bool acknowledge(const uint8_t* address, const uint32_t (&ids)[3]) {
        if (!address || !restore() || !flush()) return false;
        const size_t p = find(record, address);
        if (p == maxPeers) return false;
        Record next = record;
        bool changed = false;
        for (unsigned i = 0; i < 3; ++i) {
            if (ids[i] && ids[i] == next.peers[p].ids[i]) {
                next.peers[p].ids[i] = 0;
                changed = true;
            }
        }
        if (!changed) return true;
        if (!save(next)) return false;
        record = next;
        return true;
    }

private:
    struct Peer {
        Address address;
        uint32_t ids[3];
    };
    struct Record {
        uint32_t sequence;
        uint32_t active[3];
        uint8_t count;
        Peer peers[maxPeers];
    };

    static const char* key() { return "alerts-v1"; }

    static size_t find(const Record& value, const uint8_t* address) {
        for (size_t i = 0; i < value.count; ++i) {
            if (memcmp(value.peers[i].address.bytes, address, sizeof(Address)) == 0) return i;
        }
        return maxPeers;
    }

    static bool save(const Record& value) {
        Preferences storage;
        return storage.begin("battmon", false) &&
               storage.putBytes(key(), &value, sizeof(value)) == sizeof(value);
    }

    bool flush() {
        if (dirty) dirty = !save(record);
        return !dirty;
    }

    Record record{};
    bool loaded = false;
    bool dirty = false;
};
