#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

// No bond keys or Bluetooth addresses leave the Feather. Codes identify rows,
// not permissions. A removal must match the current authenticated directory.
template<class Address, size_t Capacity>
class PhoneDirectory {
public:
    static constexpr size_t maxBytes = 7 + 3 * Capacity;
    static constexpr size_t commandBytes = 8;
    enum class Result { Ok, Invalid, Stale, Denied };

    void update(const Address* entries, size_t n, uint32_t seed, bool reenrolled) {
        if (!revision || reenrolled || count != n || memcmp(entries, phones, n * sizeof(Address))) {
            revision = seed && seed != revision ? seed : (revision == UINT32_MAX ? 1 : revision + 1);
        }
        count = n;
        unique = true;
        for (size_t i = 0; i < n; ++i) {
            phones[i] = entries[i];
            // Stable six-digit hex label even when a private address rotates.
            uint32_t hash = 2166136261u;
            for (uint8_t b : entries[i].bytes) hash = (hash ^ b) * 16777619u;
            codes[i] = hash & 0xffffff;
            for (size_t j = 0; j < i; ++j) {
                if (codes[j] == codes[i]) unique = false;
            }
        }
    }

    size_t encode(const uint8_t* caller, uint8_t* out) const {
        const auto self = index(caller);
        if (!unique || self == count) return 0;
        out[0] = 1;
        out[1] = count;
        memcpy(out + 2, &revision, 4);  // ESP32-S3 is little endian.
        out[6] = self;
        for (size_t i = 0; i < count; ++i) memcpy(out + 7 + i * 3, &codes[i], 3);
        return 7 + count * 3;
    }

    Result select(const uint8_t* caller, const uint8_t* bytes, size_t len, Address& target) const {
        if (len != commandBytes || bytes[0] != 1) return Result::Invalid;
        const auto self = index(caller);
        if (!unique || self == count) return Result::Denied;
        if (memcmp(bytes + 1, &revision, 4)) return Result::Stale;
        for (size_t i = 0; i < count; ++i) {
            if (memcmp(bytes + 5, &codes[i], 3)) continue;
            if (i == self) return Result::Denied;
            target = phones[i];
            return Result::Ok;
        }
        return Result::Stale;
    }

private:
    size_t index(const uint8_t* caller) const {
        if (caller) {
            for (size_t i = 0; i < count; ++i) {
                if (!memcmp(phones[i].bytes, caller, sizeof(phones[i].bytes))) return i;
            }
        }
        return count;
    }
    Address phones[Capacity]{};
    uint32_t codes[Capacity]{};
    uint32_t revision = 0;
    size_t count = 0;
    bool unique = false;
};

// All buttons must be released after wake and again after the hold.
// Only a subsequent, solitary D2 press can start a local reset.
class PairingControls {
public:
    enum class Stage { Normal, Holding, Release, Confirm, Working, Cleared, Failed };
    Stage stage = Stage::Normal;

    void consumeWake() { blocked = true; }
    void finish(bool ok, uint32_t now) {
        stage = ok ? Stage::Cleared : Stage::Failed;
        since = now;
    }
    unsigned seconds(uint32_t now) const {
        const uint32_t limit = stage == Stage::Holding ? 5000 : 15000;
        return now - since >= limit ? 0 : (limit - (now - since) + 999) / 1000;
    }

    // Return true exactly once when the user confirms.
    bool update(uint32_t now, bool home, bool next, bool pair) {
        const bool up = !home && !next && !pair;
        if (blocked) {
            if (up) blocked = false;
            return false;
        }
        const bool hold = home && next && !pair;
        switch (stage) {
            case Stage::Normal:
                if (hold) {
                    stage = Stage::Holding;
                    since = now;
                }
                break;
            case Stage::Holding:
                if (!hold) cancel();
                else if (!seconds(now)) {
                    stage = Stage::Release;
                    since = now;
                }
                break;
            case Stage::Release:
                if (!seconds(now) || pair) cancel();
                else if (up) stage = Stage::Confirm;
                break;
            case Stage::Confirm:
                if (!seconds(now) || home || next) cancel();
                else if (pair) {
                    stage = Stage::Working;
                    return true;
                }
                break;
            case Stage::Working:
                break;
            case Stage::Cleared:
            case Stage::Failed:
                if (home || now - since >= 5000) cancel();
                break;
        }
        return false;
    }

private:
    void cancel() {
        stage = Stage::Normal;
        blocked = true;
    }
    bool blocked = false;
    uint32_t since = 0;
};
