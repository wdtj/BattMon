#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include "ChargeDirection.h"

namespace restedVoltage {

// Values are equally spaced in percent, not necessarily in millivolts.
// Reject both ends outside the published range, including flooded below 10%.
template <size_t N>
inline double interpolate(const uint16_t (&table)[N], int firstPercent, int mv) {
    if (mv < table[0]) return NAN;
    const double step = (100.0 - firstPercent) / (N - 1);
    for (size_t i = 1; i < N; ++i) {
        if (mv <= table[i]) {
            const double fraction = double(mv - table[i - 1]) / (table[i] - table[i - 1]);
            return firstPercent + (i - 1 + fraction) * step;
        }
    }
    return NAN;
}

// Trojan Battery User's Guide, Table 7 (12 V columns), and section 9.4.
// The owner confirms the table and rest history on the phone. A single
// idle reading cannot establish the rest period.
inline double percent(uint8_t profile, float volts, float amps) {
    if (!isfinite(volts) || volts < 0 || volts > 18 ||
        chargeDirection(amps) != ChargeDirection::Idle) return NAN;

    static constexpr uint16_t flooded[] = {
        11510, 11660, 11810, 11960, 12100, 12240, 12370, 12500, 12620, 12730
    };
    static constexpr uint16_t agm[] = {11640, 11940, 12240, 12540, 12840};
    const int mv = lroundf(volts * 1000);
    if (profile == 0) return interpolate(flooded, 10, mv);
    if (profile == 1) return interpolate(agm, 0, mv);
    return NAN;
}

}  // namespace restedVoltage
