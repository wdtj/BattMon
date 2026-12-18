#pragma once

#include <math.h>
#include <stdint.h>
#include <stdio.h>

namespace chargeTime {
// Leave the runtime presence flag clear while charging. Older receivers
// ignore the field and older transmitters leave it zero when unavailable.
constexpr uint32_t toFullTag = 0x80000000u;

inline uint32_t encode(double hours) {
    const double minutes = ceil(hours * 60.0);
    if (!isfinite(minutes) || hours < 0 || minutes >= toFullTag) return 0;
    return toFullTag | static_cast<uint32_t>(minutes);
}

/// Use the same discharge precision on the display and in the BLE report.
inline uint32_t runtimeHundredths(double hours) {
    return static_cast<uint32_t>(round(fmin(hours * 100.0, UINT32_MAX)));
}

/// Durations can exceed 24 hours. Pad short hours and retain all larger digits.
template <size_t N>
void formatMinutes(char (&text)[N], unsigned long minutes) {
    snprintf(text, N, "%02lu:%02lu", minutes / 60, minutes % 60);
}

/// Keep sub-minute estimates distinct from a full battery.
template <size_t N>
void format(char (&text)[N], double hours) {
    const uint32_t encoded = encode(hours);
    const unsigned long minutes = encoded & ~toFullTag;
    if (!encoded) {
        snprintf(text, N, "--");
    } else if (!minutes) {
        snprintf(text, N, "Full");
    } else {
        formatMinutes(text, minutes);
    }
}

template <size_t N>
void formatRuntime(char (&text)[N], double hours) {
    if (!isfinite(hours) || hours < 0) {
        snprintf(text, N, "--");
        return;
    }
    const double minutes = runtimeHundredths(hours) * 60.0 / 100.0;
    formatMinutes(text, static_cast<unsigned long>(round(minutes)));
}
}  // namespace chargeTime
