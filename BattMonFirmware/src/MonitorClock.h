#pragma once

#include <stdint.h>

/// One monotonic timeline for measurement, settings and detection windows.
/// BLE transactions and button debouncing use clocks local to the current boot.
int64_t monitorTimeUs();

/// Anchor esp_timer (which resets on deep wake) to the S3's continuous RTC.
/// Use the calibration at sleep entry for this interval only. Recalibration on
/// boot must never rescale the entire history of the monitor.
struct SleepClock {
    int64_t entryUs;
    uint64_t entryTicks;
    uint32_t periodQ19;

    bool resume(uint64_t ticks, int64_t& nowUs) const {
        constexpr uint64_t mask = (1ULL << 48) - 1;
        const uint64_t delta = (ticks - entryTicks) & mask;
        if (!periodQ19 || !delta || delta > UINT64_MAX / periodQ19) return false;
        const uint64_t elapsed = (delta * periodQ19) >> 19;
        // Longest poll plus the normal late-poll grace period.
        if (!elapsed || elapsed > 315000000 || entryUs < 0 ||
            entryUs > INT64_MAX - static_cast<int64_t>(elapsed)) return false;
        nowUs = entryUs + static_cast<int64_t>(elapsed);
        return true;
    }
};
