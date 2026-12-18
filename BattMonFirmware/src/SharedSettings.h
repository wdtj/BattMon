#pragma once

#include "BatteryEstimate.h"

/// The v8 characteristic appends a little-endian revision to the v7 fields.
/// Keep the concurrency check separate from estimator and NVS formats.
struct __attribute__((packed)) SharedSettings {
    BatterySettings fields;
    uint32_t revision;

    static SharedSettings read(const BatteryEstimate& estimate) {
        SharedSettings packet{estimate.settings(), estimate.settingsRevision()};
        packet.fields.version = 8;
        return packet;
    }

    /// Called on the measurement loop immediately before applying a write.
    /// Two phones can enqueue the same revision before either request runs.
    static bool decode(const uint8_t* bytes, size_t length, const BatteryEstimate& estimate,
                       BatterySettings& edit) {
        if (length != sizeof(SharedSettings) || bytes[0] != 8) return false;
        SharedSettings packet;
        memcpy(&packet, bytes, sizeof(packet));
        if (packet.revision != estimate.settingsRevision()) return false;
        edit = packet.fields;
        edit.version = 7;
        return true;
    }
};
static_assert(sizeof(SharedSettings) == 42, "Shared settings wire format changed");
