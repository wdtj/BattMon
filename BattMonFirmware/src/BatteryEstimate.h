/** @file BatteryEstimate.h
 *  @brief Battery charge estimation, runtime calculation, and NVS checkpointing.
 */

#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <cstring>
#include "ChargeDirection.h"

/// Settings characteristic v2. ESP32-S3 and the Android codec both use little endian.
/// Profile 255 means unconfigured. A write with charge 0xffff preserves the estimate.
struct __attribute__((packed)) BatterySettings {
    uint8_t version;             ///< Settings format version. Version 2 includes full-charge detection.
    uint8_t profile;             ///< Index in profiles, or 255 before battery setup.
    uint32_t capacityMah;        ///< Rated capacity in mAh, or zero before setup.
    uint16_t reservePercent100;  ///< Runtime reserve in hundredths of a percent.
    uint16_t chargePercent100;   ///< Charge in hundredths of a percent. Write 0xffff to keep it.
    uint16_t chargedMillivolts;  ///< Minimum terminal voltage in mV for full-charge detection.
    uint32_t tailMilliamps;      ///< Exclusive upper limit on positive charging current in mA.
    uint16_t detectionSeconds;   ///< Required duration in seconds. Three zero limits disable detection.
};
static_assert(sizeof(BatterySettings) == 18, "Battery settings wire format changed");

/** @brief Tracks estimated battery charge and runtime to the configured profile reserve. */
class BatteryEstimate {
public:
    /**
     * @brief Restores the last valid profile, capacity, and remaining charge from NVS.
     * @details A restored estimate is marked uncertain because current was unmeasured
     * while the firmware was stopped.
     */
    void restore() {
        Preferences preferences;  // Read-only access to saved and legacy estimates.
        if (!preferences.begin("battmon", true)) {
            return;
        }
        State saved{};  // Candidate record, validated before it replaces the live state.
        if (preferences.isKey(key)) {
            if (preferences.getBytesLength(key) != sizeof(saved) ||
                preferences.getBytes(key, &saved, sizeof(saved)) != sizeof(saved)) {
                return;
            }
        } else if (preferences.isKey("battery-est-v2")) {
            struct PreviousState {
                double capacity;   ///< Rated amp-hours.
                double remaining;  ///< Estimated amp-hours at the last checkpoint.
                uint32_t profile;  ///< Saved index in the battery profile table.
                double reserve;    ///< Fraction of capacity reserved by the user.
            } old{};  // Version 2 record, before full-charge settings were stored.
            if (preferences.getBytesLength("battery-est-v2") != sizeof(old) ||
                preferences.getBytes("battery-est-v2", &old, sizeof(old)) != sizeof(old)) {
                return;
            }
            saved = {old.capacity, old.remaining, old.profile, old.reserve, {}};
        } else {
            // Older firmware used the selected profile's default reserve.
            struct LegacyState {
                double capacity;   ///< Rated amp-hours.
                double remaining;  ///< Estimated amp-hours at the last checkpoint.
                uint32_t profile;  ///< Profile index used to recover the default reserve.
            } legacy{};  // Version 1 record, before the reserve was configurable.
            const char* oldKey = "battery-est-v1";  // Original NVS key for the three-field record.
            if (preferences.getBytesLength(oldKey) != sizeof(legacy) ||
                preferences.getBytes(oldKey, &legacy, sizeof(legacy)) != sizeof(legacy) ||
                legacy.profile >= profileCount) {
                return;
            }
            saved = {legacy.capacity, legacy.remaining, legacy.profile, profiles[legacy.profile].reserve, {}};
        }
        if (saved.profile < profileCount && isfinite(saved.capacity) && saved.capacity > 0.0 &&
            saved.reserve >= 0.0 && saved.reserve < 1.0 && saved.criteria.valid() &&
            isfinite(saved.remaining) && saved.remaining >= 0.0 && saved.remaining <= saved.capacity) {
            state = saved;
            savedRemaining = saved.remaining;
            uncertain = true;
            resetDetection();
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
        // The matching profile index is also its identifier in storage and on BLE.
        for (uint32_t index = 0; index < profileCount; ++index) {
            if (strcmp(name, profiles[index].name) == 0) {
                // Reuse the reserve fraction for the same profile, otherwise take its default.
                const double reserve = available() && index == state.profile
                                           ? state.reserve : profiles[index].reserve;
                // Only a matching profile and capacity can reuse the saved full-charge limits.
                const bool sameBattery = index == state.profile && capacity == state.capacity;
                return commit({capacity, capacity * (percent / 100.0), index, reserve,
                               sameBattery ? state.criteria : Criteria{}}, true, now);
            }
        }
        return false;
    }

    /// Return the live estimate. Never reset charge just because a phone opened the form.
    BatterySettings settings() const {
        if (!available()) {
            return {2, UINT8_MAX, 0, 0, UINT16_MAX, 0, 0, 0};
        }
        return {2, static_cast<uint8_t>(state.profile), capacityMah(),
                static_cast<uint16_t>(lround(state.reserve * 10000.0)),
                static_cast<uint16_t>(lround(percent() * 100.0)),
                state.criteria.millivolts, state.criteria.milliamps, state.criteria.seconds};
    }

    /// A profile or capacity change needs a new known starting charge. Reserve-only
    /// edits keep the full precision of the live counter, its history and gap status.
    /// @param request Settings packet received from the paired phone.
    /// @param now Monotonic time of the request in microseconds.
    bool applySettings(const BatterySettings& request, int64_t now) {
        // Full-charge limits decoded together so partial settings can be rejected.
        const Criteria criteria{request.chargedMillivolts, request.tailMilliamps, request.detectionSeconds};
        if (request.version != 2 || !criteria.valid() || request.profile >= profileCount ||
            request.capacityMah == 0 || request.reservePercent100 >= 10000) {
            return false;
        }
        const double reserve = request.reservePercent100 / 10000.0;  // Reserve as a fraction of capacity.
        if (request.chargePercent100 == UINT16_MAX) {
            if (!available() || request.profile != state.profile || request.capacityMah != capacityMah()) {
                return false;
            }
            if (reserve == state.reserve && criteria == state.criteria) {
                return true;
            }
            State replacement = state;  // Copy the live charge without rounding it to BLE precision.
            replacement.reserve = reserve;
            replacement.criteria = criteria;
            return commit(replacement, false, now);
        }
        if (request.chargePercent100 > 10000) {
            return false;
        }
        const double capacity = request.capacityMah / 1000.0;  // Convert the requested rating to Ah.
        return commit({capacity, capacity * (request.chargePercent100 / 10000.0),
                       request.profile, reserve, criteria}, true, now);
    }

    /**
     * @brief Integrates a measured interval and periodically checkpoints remaining charge.
     * @param[in] previousCurrent Previous current in amps, or NaN when unavailable.
     * @param[in] current Latest current in amps, positive for charging or NaN when unavailable.
     * @param[in] elapsedUs Microseconds between samples, or zero for the initial sample.
     * @param[in] intervalValid Whether both current samples and the interval are usable.
     * @param[in] voltage Measured battery voltage, or NaN if unavailable.
     * @param[in] now Latest sample time in monotonic microseconds.
     * @details Integration averages the profile-adjusted currents in intervals that
     * begin at or after initialization.
     * Unmeasured time marks the estimate uncertain. Runtime requires a valid voltage
     * and discharge across the latest interval.
     */
    void update(float previousCurrent, float current, int64_t elapsedUs, bool intervalValid,
                float voltage, int64_t now) {
        if (!available()) {
            return;
        }
        if (now - elapsedUs < initializedAt) {
            intervalValid = false;
            elapsedUs = 0;
        }
        if (intervalValid) {
            // Signed change in remaining Ah from trapezoidal integration over this interval.
            const double delta = (effectiveCurrent(previousCurrent) + effectiveCurrent(current)) *
                                 0.5 * elapsedUs / 3600000000.0;
            state.remaining = fmin(state.capacity, fmax(0.0, state.remaining + delta));
        } else if (elapsedUs > 0 || !isfinite(current)) {
            uncertain = true;
        }

        if (intervalValid && isfinite(voltage) &&
            chargeDirection(current) == ChargeDirection::Discharging &&
            chargeDirection(previousCurrent) == ChargeDirection::Discharging) {
            const double discharge = -(current + previousCurrent) * 0.5;  // Positive mean discharge in amperes.
            averageDischarge = isfinite(averageDischarge)
                                   ? 0.75 * averageDischarge + 0.25 * discharge : discharge;
        } else {
            averageDischarge = NAN;
        }

        detectFullCharge(voltage, current, intervalValid, now);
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
    /// Three zeros disable detection. Never infer a charged voltage from chemistry alone.
    struct Criteria {
        uint16_t millivolts;  ///< Inclusive voltage threshold in mV.
        uint32_t milliamps;   ///< Exclusive tail-current threshold in mA.
        uint16_t seconds;     ///< Time the readings must qualify, in seconds.

        bool valid() const {
            return (millivolts == 0 && milliamps == 0 && seconds == 0) ||
                   (millivolts > 0 && millivolts <= 18000 && milliamps > 0 &&
                    milliamps <= 100000 && seconds > 0);
        }

        /// @param other Candidate limits to compare before retaining the running timer.
        bool operator==(const Criteria& other) const {
            return millivolts == other.millivolts && milliamps == other.milliamps &&
                   seconds == other.seconds;
        }
    };

    /** @brief Profile-specific fractions and discharge correction. */
    struct Profile {
        const char* name;   ///< Profile token accepted by the USB set command.
        double reserve;     ///< Default reserve as a fraction of rated capacity.
        double efficiency;  ///< Fraction of incoming charge credited to the battery.
        double peukert;     ///< Peukert exponent for discharge above the 20-hour rate.
    };
    /** @brief Capacity and remaining amp-hours stored under a versioned NVS key. */
    struct State {
        double capacity;     ///< Rated amp-hours. Zero marks an unconfigured battery.
        double remaining;    ///< Estimated usable and reserved amp-hours combined.
        uint32_t profile;    ///< Index in the persistent profile table.
        double reserve;      ///< Fraction of rated capacity excluded from runtime.
        Criteria criteria;   ///< User settings for detecting a full charge.
    };

    /** @brief NVS key with the estimate record's format version. */
    static constexpr char key[] = "battery-est-v3";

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
    State state{};                    ///< Live estimate and settings for this battery.
    double savedRemaining = 0.0;      ///< Last saved Ah, used to skip redundant flash writes.
    double averageDischarge = NAN;    ///< Smoothed discharge in A, or NaN without sustained discharge.
    int64_t nextCheckpoint = 0;       ///< Earliest next periodic save, in microseconds since boot.
    int64_t initializedAt = 0;        ///< Time of the new charge baseline in microseconds since boot.
    bool uncertain = false;           ///< Whether the estimate spans a gap in measured current.
    int64_t qualifyingSinceUs = -1;   ///< First qualifying sample time in microseconds, or −1 if inactive.
    bool synchronized = false;        ///< Prevents duplicate saves during one continuous full charge.

    void resetDetection() {
        qualifyingSinceUs = -1;
        synchronized = false;
    }

    /// Only measured, consecutive samples count. A valid reading after a gap can
    /// start a new window, but cannot finish the interrupted one.
    /// @param voltage Terminal voltage in volts, or NaN when unavailable.
    /// @param current Measured net amps, including positive readings labeled Idle.
    /// @param continuous Whether the interval since the previous sample was valid.
    /// @param now Sample time in microseconds since boot.
    void detectFullCharge(float voltage, float current, bool continuous, int64_t now) {
        const auto& limits = state.criteria;  // Full-charge thresholds for the active battery.
        // Whether this sample meets both limits with detection enabled.
        const bool qualifies = limits.seconds != 0 && isfinite(voltage) && isfinite(current) &&
                               voltage >= limits.millivolts / 1000.0f &&
                               current > 0 && current < limits.milliamps / 1000.0f;
        if (!continuous || !qualifies) {
            resetDetection();
        }
        if (!qualifies || synchronized) {
            return;
        }
        if (qualifyingSinceUs < 0) {
            qualifyingSinceUs = now;
            return;
        }
        if (now - qualifyingSinceUs < limits.seconds * 1000000LL) {
            return;
        }
        State full = state;  // Candidate checkpoint at 100% with the same settings.
        full.remaining = full.capacity;
        // Keep the gap flag on a write failure and retry only while still qualifying.
        if (commit(full, true, now)) {
            synchronized = true;
            Serial.println("Full charge detected. Estimate synchronized to 100%.");
        } else {
            Serial.println("Full-charge checkpoint failed");
        }
    }

    uint32_t capacityMah() const {
        const double mah = round(state.capacity * 1000.0);  // Rounded rating before range checks.
        return mah >= 1 && mah <= UINT32_MAX ? static_cast<uint32_t>(mah) : 0;
    }

    /// Save the complete record before changing live state or acknowledging a write.
    /// @param replacement Complete candidate estimate and settings to persist.
    /// @param newBaseline True when charge is known and previous gaps and averages can be cleared.
    /// @param now Monotonic time of the change in microseconds.
    bool commit(const State& replacement, bool newBaseline, int64_t now) {
        if (!save(replacement)) {
            return false;
        }
        if (newBaseline || !(replacement.criteria == state.criteria)) {
            resetDetection();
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
        Preferences preferences;  // Writable handle for the single estimate record.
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
        const Profile& profile = profiles[state.profile];  // Charge and discharge corrections for this bank.
        if (current >= 0.0) {
            return current * profile.efficiency;
        }
        const double rateRatio = -current / (state.capacity / 20.0);  // Load relative to the 20-hour discharge rate.
        return current * pow(fmax(1.0, rateRatio), profile.peukert - 1.0);
    }
};
