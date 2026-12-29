#pragma once

#include "BatteryEstimate.h"

/// The raw counter and profile-corrected estimate use the same endpoints,
/// whether a reading is published or taken during an idle interval.
struct ChargeIntegrator {
    double netAmpHours = 0.0;
    bool gap = false;
    int64_t previousSampleUs = -1;
    float previousCurrent = NAN;

    void integrate(BatteryEstimate& estimate, float current, float voltage,
                   int64_t now, bool missed) {
        const int64_t elapsedUs = previousSampleUs >= 0 ? now - previousSampleUs : 0;
        const bool continuous = elapsedUs > 0 && !missed;
        const bool valid = continuous && isfinite(current) && isfinite(previousCurrent);
        if (valid) {
            netAmpHours += (previousCurrent + current) * 0.5 * elapsedUs / 3600000000.0;
        } else if (elapsedUs > 0 || !isfinite(current)) {
            gap = true;
        }
        estimate.sampleVoltage(voltage, continuous, now);
        estimate.update(previousCurrent, current, elapsedUs, valid, voltage, now);
        previousSampleUs = now;
        previousCurrent = current;
    }
};
