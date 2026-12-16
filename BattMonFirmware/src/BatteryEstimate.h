/** @file BatteryEstimate.h
 *  @brief Battery charge estimation, runtime calculation, and NVS checkpointing.
 */

#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <cstring>

/// Settings characteristic v1. ESP32-S3 and the Android codec both use little endian.
/// Profile 255 means unconfigured. A write with charge 0xffff preserves the estimate.
struct __attribute__((packed)) BatterySettings {
    uint8_t version;
    uint8_t profile;
    uint32_t capacityMah;
    uint16_t reservePercent100;
    uint16_t chargePercent100;
};
static_assert(sizeof(BatterySettings) == 10, "Battery settings wire format changed");

/** @brief Tracks estimated battery charge and runtime to the configured profile reserve. */
class BatteryEstimate {
public:
    /**
     * @brief Restores the last valid profile, capacity, and remaining charge from NVS.
     * @details A restored estimate is marked uncertain because current was unmeasured
     * while the firmware was stopped.
     */
    void restore() {
        Preferences preferences;
        if (!preferences.begin("battmon", true)) {
            return;
        }
        State saved{};
        if (preferences.isKey(key)) {
            if (preferences.getBytesLength(key) != sizeof(saved) ||
                preferences.getBytes(key, &saved, sizeof(saved)) != sizeof(saved)) {
                return;
            }
        } else {
            // Older firmware used the selected profile's default reserve.
            struct LegacyState { double capacity; double remaining; uint32_t profile; } legacy{};
            const char* oldKey = "battery-est-v1";
            if (preferences.getBytesLength(oldKey) != sizeof(legacy) ||
                preferences.getBytes(oldKey, &legacy, sizeof(legacy)) != sizeof(legacy) ||
                legacy.profile >= profileCount) {
                return;
            }
            saved = {legacy.capacity, legacy.remaining, legacy.profile, profiles[legacy.profile].reserve};
        }
        if (saved.profile < profileCount && isfinite(saved.capacity) && saved.capacity > 0.0 &&
            saved.reserve >= 0.0 && saved.reserve < 1.0 &&
            isfinite(saved.remaining) && saved.remaining >= 0.0 && saved.remaining <= saved.capacity) {
            state = saved;
            savedRemaining = saved.remaining;
            uncertain = true;
        }
    }

    /**
     * @brief Starts a new estimate and persists its initial state before applying it.
     * @param[in] name Profile name, either `flooded`, `agm`, or `lifepo4`.
     * @param[in] capacity Rated capacity in amp-hours, greater than zero.
     * @param[in] percent Known starting charge as a percentage from 0 to 100.
     * @param[in] now Monotonic time in microseconds when the estimate is set.
     * @return True if the inputs are valid and the initial state was saved to NVS.
     */
    bool initialize(const char* name, double capacity, double percent, int64_t now) {
        if (!isfinite(capacity) || capacity <= 0.0 ||
            !isfinite(percent) || percent < 0.0 || percent > 100.0) {
            return false;
        }
        for (uint32_t index = 0; index < profileCount; ++index) {
            if (strcmp(name, profiles[index].name) == 0) {
                const double reserve = available() && index == state.profile
                                           ? state.reserve : profiles[index].reserve;
                return commit({capacity, capacity * (percent / 100.0), index, reserve}, true, now);
            }
        }
        return false;
    }

    /// Return the live estimate. Never reset charge just because a phone opened the form.
    BatterySettings settings() const {
        if (!available()) {
            return {1, UINT8_MAX, 0, 0, UINT16_MAX};
        }
        return {1, static_cast<uint8_t>(state.profile), capacityMah(),
                static_cast<uint16_t>(lround(state.reserve * 10000.0)),
                static_cast<uint16_t>(lround(percent() * 100.0))};
    }

    /// A profile or capacity change needs a new known starting charge. Reserve-only
    /// edits keep the full precision of the live counter, its history and gap status.
    bool applySettings(const BatterySettings& request, int64_t now) {
        if (request.version != 1 || request.profile >= profileCount ||
            request.capacityMah == 0 || request.reservePercent100 >= 10000) {
            return false;
        }
        const double reserve = request.reservePercent100 / 10000.0;
        if (request.chargePercent100 == UINT16_MAX) {
            if (!available() || request.profile != state.profile || request.capacityMah != capacityMah()) {
                return false;
            }
            if (reserve == state.reserve) {
                return true;
            }
            State replacement = state;
            replacement.reserve = reserve;
            return commit(replacement, false, now);
        }
        if (request.chargePercent100 > 10000) {
            return false;
        }
        const double capacity = request.capacityMah / 1000.0;
        return commit({capacity, capacity * (request.chargePercent100 / 10000.0),
                       request.profile, reserve}, true, now);
    }

    /**
     * @brief Integrates a measured interval and periodically checkpoints remaining charge.
     * @param[in] previousCurrent Previous current in amps, or NaN when unavailable.
     * @param[in] current Latest current in amps, positive for charging or NaN when unavailable.
     * @param[in] elapsedUs Microseconds between samples, or zero for the initial sample.
     * @param[in] intervalValid Whether both current samples and the interval are usable.
     * @param[in] voltageValid Whether the latest battery voltage is usable for runtime.
     * @param[in] now Latest sample time in monotonic microseconds.
     * @details Integration averages the profile-adjusted currents in intervals that
     * begin at or after initialization.
     * Unmeasured time marks the estimate uncertain. Runtime requires a valid voltage
     * and discharge across the latest interval.
     */
    void update(float previousCurrent, float current, int64_t elapsedUs, bool intervalValid,
                bool voltageValid, int64_t now) {
        if (!available()) {
            return;
        }
        if (now - elapsedUs < initializedAt) {
            intervalValid = false;
            elapsedUs = 0;
        }
        if (intervalValid) {
            const double delta = (effectiveCurrent(previousCurrent) + effectiveCurrent(current)) *
                                 0.5 * elapsedUs / 3600000000.0;
            state.remaining = fmin(state.capacity, fmax(0.0, state.remaining + delta));
        } else if (elapsedUs > 0 || !isfinite(current)) {
            uncertain = true;
        }

        if (intervalValid && voltageValid && current < -0.05f && previousCurrent < -0.05f) {
            const double discharge = -(current + previousCurrent) * 0.5;
            averageDischarge = isfinite(averageDischarge)
                                   ? 0.75 * averageDischarge + 0.25 * discharge : discharge;
        } else {
            averageDischarge = NAN;
        }

        if (now >= nextCheckpoint && state.remaining != savedRemaining) {
            nextCheckpoint = now + checkpointIntervalUs;
            if (save(state)) {
                savedRemaining = state.remaining;
            } else {
                Serial.println("Charge estimate checkpoint failed");
            }
        }
    }

    /** @return Whether a charge estimate has been initialized or restored. */
    bool available() const { return state.capacity > 0.0; }

    /** @return Whether a restart or a missing sample has left an unmeasured gap. */
    bool hasGap() const { return uncertain; }

    /**
     * @return Estimated remaining battery charge in amp-hours.
     * @pre An estimate is available.
     */
    double remainingAh() const { return state.remaining; }

    /**
     * @return Estimated remaining charge as a percentage of rated capacity.
     * @pre An estimate is available.
     */
    double percent() const { return state.remaining / state.capacity * 100.0; }

    /** @return Whether an available estimate is at or below the profile reserve. */
    bool reserveReached() const { return available() && state.remaining <= reserveAh(); }

    /** @return Estimated hours until reserve, or NaN without a usable discharge average. */
    double hoursToReserve() const {
        if (!available() || !isfinite(averageDischarge)) {
            return NAN;
        }
        return fmax(0.0, state.remaining - reserveAh()) / -effectiveCurrent(-averageDischarge);
    }

private:
    /** @brief Profile-specific fractions and discharge correction. */
    struct Profile {
        const char* name;
        double reserve;
        double efficiency;
        double peukert;
    };
    /** @brief Capacity and remaining amp-hours stored under a versioned NVS key. */
    struct State {
        double capacity;
        double remaining;
        uint32_t profile;
        double reserve;
    };

    /** @brief NVS key with the estimate record's format version. */
    static constexpr char key[] = "battery-est-v2";

    /** @brief Minimum time in microseconds between periodic checkpoint attempts. */
    static constexpr int64_t checkpointIntervalUs = 5 * 60LL * 1000000;

    /**
     * @brief Default battery profiles for charge and runtime calculations.
     * @details Saved estimates refer to a profile by its index in this table.
     */
    static constexpr Profile profiles[] = {
        {"flooded", 0.50, 0.95, 1.25},
        {"agm", 0.50, 0.95, 1.25},
        {"lifepo4", 0.20, 0.98, 1.01},
    };
    /** @brief Bound used to validate stored profile indices. */
    static constexpr uint32_t profileCount = sizeof(profiles) / sizeof(profiles[0]);
    State state{};
    double savedRemaining = 0.0;
    double averageDischarge = NAN;
    int64_t nextCheckpoint = 0;
    int64_t initializedAt = 0;
    bool uncertain = false;

    uint32_t capacityMah() const {
        const double mah = round(state.capacity * 1000.0);
        return mah >= 1 && mah <= UINT32_MAX ? static_cast<uint32_t>(mah) : 0;
    }

    /// Save the complete record before changing live state or acknowledging a write.
    bool commit(const State& replacement, bool newBaseline, int64_t now) {
        if (!save(replacement)) {
            return false;
        }
        state = replacement;
        savedRemaining = state.remaining;
        nextCheckpoint = now + checkpointIntervalUs;
        if (newBaseline) {
            uncertain = false;
            averageDischarge = NAN;
            initializedAt = now;
        }
        return true;
    }

    /**
     * @brief Saves the entire estimate as one NVS record.
     * @param[in] value Estimate to commit.
     * @return True when the full record was written.
     */
    bool save(const State& value) {
        Preferences preferences;
        return preferences.begin("battmon", false) &&
               preferences.putBytes(key, &value, sizeof(value)) == sizeof(value);
    }

    /** @return The configured reserve in amp-hours. */
    double reserveAh() const { return state.capacity * state.reserve; }

    /**
     * @brief Adjusts signed current for charge efficiency or high-rate discharge.
     * @param[in] current Measured current in amps, positive for charging.
     * @return Signed current in amps for the charge and runtime estimates.
     * @details The discharge adjustment starts above the 20-hour discharge rate.
     */
    double effectiveCurrent(double current) const {
        const Profile& profile = profiles[state.profile];
        if (current >= 0.0) {
            return current * profile.efficiency;
        }
        const double rateRatio = -current / (state.capacity / 20.0);
        return current * pow(fmax(1.0, rateRatio), profile.peukert - 1.0);
    }
};
