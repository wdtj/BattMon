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

/// Keep sub-minute estimates distinct from a full battery.
template <size_t N>
void format(char (&text)[N], double hours) {
    const uint32_t encoded = encode(hours);
    const unsigned long minutes = encoded & ~toFullTag;
    if (!encoded) {
        snprintf(text, N, "--");
    } else if (!minutes) {
        snprintf(text, N, "Full");
    } else if (minutes < 60) {
        snprintf(text, N, "%lum", minutes);
    } else {
        snprintf(text, N, "%luh %02lum", minutes / 60, minutes % 60);
    }
}
}  // namespace chargeTime
