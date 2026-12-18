/** @file BatteryEstimate.h
 *  @brief Battery charge estimation, runtime calculation, and NVS checkpointing.
 */

#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <cstring>
#include "ChargeDirection.h"
#include "MonitorTiming.h"

struct VoltageLimits {
    uint16_t lowMv, highMv, marginMv, seconds;

    bool valid() const {
        return lowMv > 0 && highMv <= 18000 && marginMv > 0 && seconds > 0 &&
               lowMv + 2 * marginMv < highMv;
    }
    bool operator==(const VoltageLimits& other) const {
        return lowMv == other.lowMv && highMv == other.highMv &&
               marginMv == other.marginMv && seconds == other.seconds;
    }
};

constexpr VoltageLimits defaultLimits{11500, 15000, 200, 60};

// Both fields are in hundredths of a percentage point.
struct ChargeLimits {
    uint16_t low, margin;

    bool valid() const { return margin > 0 && low + margin < 10000; }
    bool operator==(const ChargeLimits& other) const {
        return low == other.low && margin == other.margin;
    }
};
constexpr ChargeLimits defaultChargeLimits{2000, 500};

/// Settings characteristic v7. The first 34 bytes match the v5/v6 layout.
/// All fields are little endian. Unconfigured reads return zero for both factors.
struct __attribute__((packed)) BatterySettings {
    uint8_t version;             ///< Settings format version.
    uint8_t profile;             ///< Index in profiles, or 255 before battery setup.
    uint32_t capacityMah;        ///< Rated capacity in mAh, or zero before setup.
    uint16_t reservePercent100;  ///< Runtime reserve in hundredths of a percent.
    uint16_t chargePercent100;   ///< Charge in hundredths of a percent or a BatteryEstimate code.
    uint16_t chargedMillivolts;  ///< Minimum terminal voltage in mV for full-charge detection.
    uint32_t tailMilliamps;      ///< Exclusive upper limit on positive charging current in mA.
    uint16_t detectionSeconds;   ///< Required duration in seconds. Three zero limits disable detection.
    VoltageLimits limits;
    ChargeLimits chargeLimits;
    MonitorTiming timing;
    uint16_t chargeEfficiencyHundredths;  ///< Charge efficiency in hundredths of one percent.
    uint16_t peukertThousandths;          ///< Peukert exponent in thousandths.

    static bool validPacketSize(uint8_t version, size_t length) {
        return ((version == 5 || version == 6) && length == 34) ||
               (version == 7 && length == sizeof(BatterySettings));
    }
};
static_assert(sizeof(BatterySettings) == 38, "Battery settings wire format changed");

/** @brief Tracks estimated battery charge and runtime to the configured profile reserve. */
class BatteryEstimate {
public:
    static constexpr uint16_t keepCharge = 0xffff;     ///< Write to preserve the current baseline.
    static constexpr uint16_t waitForFull = 0xfffe;    ///< Wait for a qualifying full charge.
    static constexpr uint16_t restedCharge = 0xfffd;   ///< Write to initialize from rested voltage.
    static constexpr uint16_t voltageFlag = 0x4000;    ///< Read-only flag on a voltage-based percent.

    /**
     * @brief Restores the last valid profile, capacity, and remaining charge from NVS.
     * @details A restored estimate is marked uncertain because current was unmeasured
     * while the firmware was stopped.
     */
    void restore(uint32_t revisionSeed = 0) {
        // Reboot closes every settings page. Use a fresh token without
        // changing the NVS layout or writing flash just to open a session.
        revision = revisionSeed;
        Preferences preferences;  // Read-only access to saved and legacy estimates.
        if (!preferences.begin("battmon", true)) {
            return;
        }
        State saved{};  // Candidate record, validated before it replaces the live state.
        const bool legacyRecord = !preferences.isKey(key);
        if (!legacyRecord) {
            if (preferences.getBytesLength(key) != sizeof(saved) ||
                preferences.getBytes(key, &saved, sizeof(saved)) != sizeof(saved)) {
                return;
            }
        } else if (preferences.isKey("battery-est-v7")) {
            // The previous layout may contain trailing padding where the new
            // factors now live. Decode it separately and use profile defaults.
            struct PreviousSourceState {
                double capacity, remaining;
                uint32_t profile;
                double reserve;
                Criteria criteria;
                VoltageLimits limits;
                uint8_t warning;
                ChargeLimits chargeLimits;
                uint8_t lowCharge;
                MonitorTiming timing;
                Source source;
            } old{};
            if (preferences.getBytesLength("battery-est-v7") != sizeof(old) ||
                preferences.getBytes("battery-est-v7", &old, sizeof(old)) != sizeof(old)) return;
            saved = {old.capacity, old.remaining, old.profile, old.reserve, old.criteria,
                     old.limits, old.warning, old.chargeLimits, old.lowCharge, old.timing, old.source, {}};
        } else if (preferences.isKey("battery-est-v6")) {
            // Before the source field, a configured bank always had an estimate.
            struct PreviousTimingState {
                double capacity, remaining;
                uint32_t profile;
                double reserve;
                Criteria criteria;
                VoltageLimits limits;
                uint8_t warning;
                ChargeLimits chargeLimits;
                uint8_t lowCharge;
                MonitorTiming timing;
            } old{};
            if (preferences.getBytesLength("battery-est-v6") != sizeof(old) ||
                preferences.getBytes("battery-est-v6", &old, sizeof(old)) != sizeof(old)) return;
            saved = {old.capacity, old.remaining, old.profile, old.reserve, old.criteria,
                     old.limits, old.warning, old.chargeLimits, old.lowCharge, old.timing, Source::Tracked, {}};
        } else if (preferences.isKey("battery-est-v5")) {
            // Read the exact old layout, including compiler padding, before
            // attaching defaults for the two new timing fields.
            struct PreviousAlertState {
                double capacity, remaining;
                uint32_t profile;
                double reserve;
                Criteria criteria;
                VoltageLimits limits;
                uint8_t warning;
                ChargeLimits chargeLimits;
                uint8_t lowCharge;
            } old{};
            if (preferences.getBytesLength("battery-est-v5") != sizeof(old) ||
                preferences.getBytes("battery-est-v5", &old, sizeof(old)) != sizeof(old)) return;
            saved = {old.capacity, old.remaining, old.profile, old.reserve, old.criteria,
                     old.limits, old.warning, old.chargeLimits, old.lowCharge, defaultTiming, Source::Tracked, {}};
        } else if (preferences.isKey("battery-est-v4")) {
            VoltageState old{};
            if (preferences.getBytesLength("battery-est-v4") != sizeof(old) ||
                preferences.getBytes("battery-est-v4", &old, sizeof(old)) != sizeof(old)) return;
            saved = {old.capacity, old.remaining, old.profile, old.reserve, old.criteria,
                     old.limits, old.warning, defaultChargeLimits, 0, defaultTiming, Source::Tracked, {}};
        } else if (preferences.isKey("battery-est-v3")) {
            PreviousEstimate old{};
            if (preferences.getBytesLength("battery-est-v3") != sizeof(old) ||
                preferences.getBytes("battery-est-v3", &old, sizeof(old)) != sizeof(old)) return;
            saved = {old.capacity, old.remaining, old.profile, old.reserve, old.criteria,
                     defaultLimits, 0, defaultChargeLimits, 0, defaultTiming, Source::Tracked, {}};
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
            saved = {old.capacity, old.remaining, old.profile, old.reserve, {},
                     defaultLimits, 0, defaultChargeLimits, 0, defaultTiming, Source::Tracked, {}};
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
            saved = {legacy.capacity, legacy.remaining, legacy.profile, profiles[legacy.profile].reserve,
                     {}, defaultLimits, 0, defaultChargeLimits, 0, defaultTiming, Source::Tracked, {}};
        }
        if (!saved.timing.valid() || !saved.limits.valid() || saved.warning > 2 ||
            !saved.chargeLimits.valid() || saved.lowCharge > 1) return;
        if (saved.capacity == 0 && saved.profile == UINT8_MAX && saved.source == Source::Tracked &&
            saved.rates == Rates{}) {
            state = saved;
            return;
        }
        if (saved.profile >= profileCount) return;
        if (legacyRecord) saved.rates = profiles[saved.profile].rates;
        if (!saved.rates.valid()) return;
        if (saved.source == Source::Pending) {
            if (!saved.criteria.seconds || saved.remaining != 0 || saved.lowCharge) return;
        } else if (saved.source == Source::Voltage) {
            if (saved.profile > 1) return;
        } else if (saved.source != Source::Tracked) {
            return;
        }
        if (isfinite(saved.capacity) && saved.capacity > 0.0 &&
            saved.reserve >= 0.0 && saved.reserve < 1.0 && saved.criteria.valid() &&
            isfinite(saved.remaining) && saved.remaining >= 0.0 && saved.remaining <= saved.capacity) {
            state = saved;
            refreshLowCharge(state);
            warningDirty = saved.lowCharge != state.lowCharge;
            savedRemaining = saved.remaining;
            uncertain = available();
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
                const double reserve = configured() && index == state.profile
                                           ? state.reserve : profiles[index].reserve;
                // Only a matching profile and capacity can reuse the saved full-charge limits.
                const bool sameBattery = index == state.profile && capacity == state.capacity;
                return commitSettings({capacity, capacity * (percent / 100.0), index, reserve,
                                       sameBattery ? state.criteria : Criteria{}, state.limits, state.warning,
                                       state.chargeLimits, 0, state.timing, Source::Tracked,
                                       ratesForProfile(index)}, true, now);
            }
        }
        return false;
    }

    uint32_t settingsRevision() const { return revision; }

    /// Return the live estimate. Never reset charge just because a phone opened the form.
    BatterySettings settings() const {
        if (!configured()) {
            return {7, UINT8_MAX, 0, 0, keepCharge, 0, 0, 0, state.limits, state.chargeLimits, state.timing, 0, 0};
        }
        uint16_t charge = pending() ? waitForFull : static_cast<uint16_t>(lround(percent() * 100.0));
        if (voltageEstimate()) charge |= voltageFlag;
        return {7, static_cast<uint8_t>(state.profile), capacityMah(),
                static_cast<uint16_t>(lround(state.reserve * 10000.0)), charge,
                state.criteria.millivolts, state.criteria.milliamps, state.criteria.seconds,
                state.limits, state.chargeLimits, state.timing, state.rates.efficiency, state.rates.peukert};
    }

    /// A profile or capacity change needs an explicit starting method. Other
    /// edits can keep the live counter, its source, history and gap status.
    /// @param request Settings packet received from the paired phone.
    /// @param now Monotonic time of the request in microseconds.
    /// @param restedPercent Percentage derived from a fresh, confirmed rested reading.
    bool applySettings(const BatterySettings& request, int64_t now, double restedPercent = NAN) {
        // Full-charge limits decoded together so partial settings can be rejected.
        const Criteria criteria{request.chargedMillivolts, request.tailMilliamps, request.detectionSeconds};
        if (request.version < 5 || request.version > 7 ||
            !request.timing.valid() || !request.chargeLimits.valid() ||
            !request.limits.valid() || !criteria.valid() || request.profile >= profileCount ||
            request.capacityMah == 0 || request.reservePercent100 >= 10000) {
            return false;
        }
        const Rates rates = request.version == 7
                                ? Rates{request.chargeEfficiencyHundredths, request.peukertThousandths}
                                : ratesForProfile(request.profile);
        if (!rates.valid()) return false;
        const double reserve = request.reservePercent100 / 10000.0;  // Reserve as a fraction of capacity.
        if (request.chargePercent100 == keepCharge) {
            if (!configured() || request.profile != state.profile || request.capacityMah != capacityMah() ||
                (pending() && !criteria.seconds)) {
                return false;
            }
            if (reserve == state.reserve && criteria == state.criteria && request.limits == state.limits &&
                request.chargeLimits == state.chargeLimits && request.timing == state.timing &&
                rates == state.rates) {
                return true;
            }
            State replacement = state;  // Copy the live charge without rounding it to BLE precision.
            replacement.reserve = reserve;
            replacement.criteria = criteria;
            replacement.limits = request.limits;
            replacement.chargeLimits = request.chargeLimits;
            replacement.timing = request.timing;
            replacement.rates = rates;
            return commitSettings(replacement, false, now);
        }
        Source source = Source::Tracked;
        double fraction = request.chargePercent100 / 10000.0;
        if (request.version >= 6 && request.chargePercent100 == waitForFull) {
            if (!criteria.seconds) return false;
            source = Source::Pending;
            fraction = 0;
        } else if (request.version >= 6 && request.chargePercent100 == restedCharge) {
            if (request.profile > 1 || !isfinite(restedPercent) ||
                restedPercent < 0 || restedPercent > 100) return false;
            source = Source::Voltage;
            fraction = restedPercent / 100.0;
        } else if (request.chargePercent100 > 10000) {
            return false;
        }
        const double capacity = request.capacityMah / 1000.0;  // Convert the requested rating to Ah.
        return commitSettings({capacity, capacity * fraction, request.profile, reserve, criteria, request.limits,
                               state.warning, request.chargeLimits, 0, request.timing, source, rates}, true, now);
    }

    /// The first measurement with a new calibration establishes a baseline.
    /// Keep active warnings but never carry partial detection windows into it.
    void calibrationChanged(int64_t nowUs) {
        initializedAt = nowUs;
        uncertain = available();
        averageCharge = averageDischarge = NAN;
        rateChangeUs = -1;
        pendingWarning = 0;
        resetDetection();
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
        if (!configured()) {
            return;
        }
        if (now - elapsedUs < initializedAt) {
            intervalValid = false;
            elapsedUs = 0;
        }
        // Waiting for full charge has no baseline to integrate or mark uncertain.
        if (available() && intervalValid) {
            // A settings write triggers an immediate poll. Split that interval
            // at the edit so the new factors apply only from that point on.
            const int64_t start = now - elapsedUs;
            double delta;
            if (rateChangeUs > start && rateChangeUs <= now) {
                const int64_t beforeUs = rateChangeUs - start;
                const double atEdit = previousCurrent + (double(current) - previousCurrent) * beforeUs / elapsedUs;
                delta = integratedAh(previousCurrent, atEdit, beforeUs, priorRates) +
                        integratedAh(atEdit, current, elapsedUs - beforeUs, state.rates);
            } else {
                delta = integratedAh(previousCurrent, current, elapsedUs, state.rates);
            }
            state.remaining = fmin(state.capacity, fmax(0.0, state.remaining + delta));
        } else if (available() && (elapsedUs > 0 || !isfinite(current))) {
            uncertain = true;
        }
        rateChangeUs = -1;

        if (available() && intervalValid && isfinite(voltage) &&
            chargeDirection(current) == ChargeDirection::Discharging &&
            chargeDirection(previousCurrent) == ChargeDirection::Discharging) {
            const double discharge = -(current + previousCurrent) * 0.5;  // Positive mean discharge in amperes.
            averageDischarge = isfinite(averageDischarge)
                                   ? 0.75 * averageDischarge + 0.25 * discharge : discharge;
        } else {
            averageDischarge = NAN;
        }

        detectFullCharge(voltage, current, intervalValid, now);
        if (pending()) return;
        // Start immediately at the measured net current. Never carry a charging
        // rate across a gap, a new battery, an idle period or a discharge.
        if (isfinite(voltage) && chargeDirection(current) == ChargeDirection::Charging) {
            averageCharge = intervalValid && isfinite(averageCharge)
                                ? 0.75 * averageCharge + 0.25 * current : current;
        } else {
            averageCharge = NAN;
        }
        const bool wasLow = state.lowCharge;
        if (intervalValid) refreshLowCharge(state);
        if (wasLow != state.lowCharge || warningDirty ||
            (now >= nextCheckpoint && state.remaining != savedRemaining)) {
            if (!checkpoint(now)) Serial.println("Charge estimate checkpoint failed");
        }
    }

    MonitorTiming timing() const { return state.timing; }

    /// Keep watching the recovery or detection window at the normal cadence.
    bool needsFastPoll() const {
        return pendingWarning || state.warning || state.lowCharge || warningDirty ||
               (qualifyingSinceUs >= 0 && !synchronized);
    }

    // 0 = clear, 1 = low, 2 = high. Active warnings survive invalid samples.
    uint8_t voltageWarning() const { return state.warning; }

    bool lowChargeWarning() const { return available() && state.lowCharge; }

    void sampleVoltage(float volts, bool continuous, int64_t now) {
        const auto& limits = state.limits;
        const uint8_t before = state.warning;
        uint8_t candidate = 0;
        if (isfinite(volts)) {
            if ((before == 1 && volts >= (limits.lowMv + limits.marginMv) / 1000.f) ||
                (before == 2 && volts <= (limits.highMv - limits.marginMv) / 1000.f)) {
                state.warning = 0;
            }
            if (!state.warning) {
                if (volts <= limits.lowMv / 1000.f) candidate = 1;
                if (volts >= limits.highMv / 1000.f) candidate = 2;
            }
        }
        if (!continuous || candidate != pendingWarning) {
            pendingWarning = candidate;
            pendingSince = now;
        } else if (candidate && now - pendingSince >= limits.seconds * 1000000LL) {
            state.warning = candidate;
            pendingWarning = 0;
        }
        if (before != state.warning || (!available() && warningDirty)) {
            if (!checkpoint(now)) Serial.println("Voltage warning checkpoint failed");
        }
    }

    /// A configured bank can still be waiting for its first full charge.
    bool configured() const { return state.capacity > 0.0; }
    bool pending() const { return state.source == Source::Pending; }
    bool voltageEstimate() const { return state.source == Source::Voltage; }
    bool available() const { return configured() && !pending(); }

    /** @return Whether a restart or a missing sample has left an unmeasured gap. */
    bool hasGap() const { return uncertain; }

    /// Estimated remaining battery charge in amp-hours, or NaN without a baseline.
    double remainingAh() const { return available() ? state.remaining : NAN; }

    /// Estimated percentage of rated capacity, or NaN without a baseline.
    double percent() const { return available() ? state.remaining / state.capacity * 100.0 : NAN; }

    /** @return Whether an available estimate is at or below the profile reserve. */
    bool reserveReached() const { return available() && state.remaining <= reserveAh(); }

    /// Project the missing Ah at the recent net input rate, adjusted for
    /// charge efficiency. Future charger taper and load changes are unknown.
    double hoursToFull() const {
        if (!available() || !isfinite(averageCharge) || averageCharge <= 0) return NAN;
        return (state.capacity - state.remaining) / effectiveCurrent(averageCharge, state.rates);
    }

    /** @return Estimated hours until reserve, or NaN without a usable discharge average. */
    double hoursToReserve() const {
        if (!available() || !isfinite(averageDischarge)) {
            return NAN;
        }
        return fmax(0.0, state.remaining - reserveAh()) / -effectiveCurrent(-averageDischarge, state.rates);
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

    /// Stored at the same precision as the settings packet.
    struct Rates {
        uint16_t efficiency, peukert;
        bool valid() const {
            return efficiency > 0 && efficiency <= 10000 && peukert >= 1000 && peukert <= 2000;
        }
        bool operator==(const Rates& other) const {
            return efficiency == other.efficiency && peukert == other.peukert;
        }
    };

    /** @brief Default reserve and charge corrections for each battery profile. */
    struct Profile {
        const char* name;   ///< Profile token accepted by the USB set command.
        double reserve;     ///< Default reserve as a fraction of rated capacity.
        Rates rates;
    };
    /** @brief Capacity and remaining amp-hours stored under a versioned NVS key. */
    struct PreviousEstimate {
        double capacity;     ///< Rated amp-hours. Zero marks an unconfigured battery.
        double remaining;    ///< Estimated usable and reserved amp-hours combined.
        uint32_t profile;    ///< Index in the persistent profile table.
        double reserve;      ///< Fraction of rated capacity excluded from runtime.
        Criteria criteria;   ///< User settings for detecting a full charge.
    };

    struct VoltageState {
        double capacity, remaining;
        uint32_t profile;
        double reserve;
        Criteria criteria;
        VoltageLimits limits;
        uint8_t warning;
    };
    // Stored in the checkpoint. Keep these values stable across firmware updates.
    enum class Source : uint8_t { Tracked = 0, Pending = 1, Voltage = 2 };
    struct State {
        double capacity, remaining;
        uint32_t profile;
        double reserve;
        Criteria criteria;
        VoltageLimits limits;
        uint8_t warning;
        ChargeLimits chargeLimits;
        uint8_t lowCharge;
        MonitorTiming timing;
        Source source;
        Rates rates;

        // Compare the actual saved values, including sub-percent charge and
        // warning latches. Compiler padding is not part of the comparison.
        bool operator==(const State& other) const {
            return capacity == other.capacity && remaining == other.remaining &&
                   profile == other.profile && reserve == other.reserve &&
                   criteria == other.criteria && limits == other.limits &&
                   warning == other.warning && chargeLimits == other.chargeLimits &&
                   lowCharge == other.lowCharge && timing == other.timing && source == other.source &&
                   rates == other.rates;
        }
    };

public:
    /// Retained in the caller's checksummed RTC record only for intentional sleep.
    /// Flash remains authoritative for the estimate, configuration and warnings.
    struct SleepState {
        State checkpoint;
        double averageDischarge, averageCharge;
        int64_t savedAtUs, initializedAt, qualifyingSinceUs, pendingSince;
        int64_t rateChangeUs;
        Rates priorRates;
        uint8_t pendingWarning;
        bool uncertain, synchronized;
    };

    /// A failed checkpoint must keep the monitor awake. An unchanged estimate
    /// or bank still waiting for full charge does not need another flash write.
    bool prepareSleep(SleepState& out, int64_t nowUs) {
        if ((warningDirty || state.remaining != savedRemaining) && !checkpoint(nowUs)) {
            return false;
        }
        out = {state, averageDischarge, averageCharge, nowUs, initializedAt,
               qualifyingSinceUs, pendingSince, rateChangeUs, priorRates, pendingWarning, uncertain, synchronized};
        return true;
    }

    /// Call after restore(), using the same monotonic clock as update(). Leave
    /// cold-start gap handling intact if RTC time or the NVS checkpoint disagrees.
    bool resumeSleep(const SleepState& saved, int64_t nowUs) {
        if (saved.savedAtUs > nowUs || warningDirty || !(saved.checkpoint == state)) return false;
        averageDischarge = saved.averageDischarge;
        averageCharge = saved.averageCharge;
        initializedAt = saved.initializedAt;
        qualifyingSinceUs = saved.qualifyingSinceUs;
        pendingSince = saved.pendingSince;
        rateChangeUs = saved.rateChangeUs;
        priorRates = saved.priorRates;
        pendingWarning = saved.pendingWarning;
        uncertain = saved.uncertain;
        synchronized = saved.synchronized;
        nextCheckpoint = saved.savedAtUs + checkpointIntervalUs;
        return true;
    }

private:
    /** @brief NVS key with the estimate record's format version. */
    static constexpr char key[] = "battery-est-v8";

    /** @brief Minimum time in microseconds between periodic checkpoint attempts. */
    static constexpr int64_t checkpointIntervalUs = 5 * 60LL * 1000000;

    /**
     * @brief Default battery profiles for charge and runtime calculations.
     * @details Saved estimates refer to a profile by its index in this table.
     */
    static constexpr Profile profiles[] = {
        {"flooded", 0.50, {9500, 1250}},
        {"agm", 0.50, {9500, 1250}},
        {"lifepo4", 0.20, {9800, 1010}},
    };
    /** @brief Bound used to validate stored profile indices. */
    static constexpr uint32_t profileCount = sizeof(profiles) / sizeof(profiles[0]);
    State state{0, 0, UINT8_MAX, 0, {}, defaultLimits, 0, defaultChargeLimits, 0,
                defaultTiming, Source::Tracked, {}};
    uint32_t revision = 0;
    Rates priorRates{};              ///< Previous factors until the first sample after an edit.
    int64_t rateChangeUs = -1;       ///< Time of the edit or -1 when no split is needed.
    double savedRemaining = 0.0;      ///< Last saved Ah, used to skip redundant flash writes.
    double averageDischarge = NAN;    ///< Smoothed discharge in A, or NaN without sustained discharge.
    double averageCharge = NAN;       ///< Smoothed net input in A while charging.
    int64_t nextCheckpoint = 0;       ///< Earliest next periodic save, in monotonic microseconds.
    int64_t initializedAt = 0;        ///< Time of the new charge baseline in monotonic microseconds.
    bool uncertain = false;           ///< Whether the estimate spans a gap in measured current.
    int64_t qualifyingSinceUs = -1;   ///< First qualifying sample time in microseconds, or −1 if inactive.
    static void refreshLowCharge(State& value) {
        const auto limits = value.chargeLimits;
        const int threshold = limits.low + (value.lowCharge ? limits.margin : 0);
        value.lowCharge = value.source != Source::Pending &&
                          value.remaining <= value.capacity * (threshold / 10000.0);
    }

    uint8_t pendingWarning = 0;
    int64_t pendingSince = 0;
    bool warningDirty = false;
    bool synchronized = false;        ///< Prevents duplicate saves during one continuous full charge.

    /// USB and older phones cannot specify these factors. Only a change
    /// of profile requests a new set of defaults.
    Rates ratesForProfile(uint32_t index) const {
        return index == state.profile ? state.rates : profiles[index].rates;
    }

    void resetDetection() {
        qualifyingSinceUs = -1;
        synchronized = false;
    }

    /// Only measured, consecutive samples count. A valid reading after a gap can
    /// start a new window, but cannot finish the interrupted one.
    /// @param voltage Terminal voltage in volts, or NaN when unavailable.
    /// @param current Measured net amps, including positive readings labeled Idle.
    /// @param continuous Whether the interval since the previous sample was valid.
    /// @param now Sample time in monotonic microseconds, including sleep.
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
        full.source = Source::Tracked;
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

    /// Count successful USB and BLE edits, including explicit charge resets.
    /// Automatic full detection and normal charge checkpoints bypass this path.
    bool commitSettings(const State& replacement, bool newBaseline, int64_t now) {
        if (!commit(replacement, newBaseline, now)) return false;
        ++revision;
        return true;
    }

    /// Save the complete record before changing live state or acknowledging a write.
    /// @param replacement Complete candidate estimate and settings to persist.
    /// @param newBaseline True when the previous estimate and its history must be discarded.
    /// @param now Monotonic time of the change in microseconds.
    bool commit(State replacement, bool newBaseline, int64_t now) {
        if (replacement.profile != state.profile || replacement.capacity != state.capacity ||
            !(replacement.chargeLimits == state.chargeLimits)) {
            replacement.lowCharge = 0;
        } else {
            replacement.lowCharge = state.lowCharge;
        }
        refreshLowCharge(replacement);
        if (!save(replacement)) {
            return false;
        }
        if (newBaseline || !(replacement.criteria == state.criteria)) {
            resetDetection();
        }
        if (!(replacement.limits == state.limits)) pendingWarning = 0;
        if (newBaseline) {
            rateChangeUs = -1;
        } else if (available() && !(replacement.rates == state.rates)) {
            priorRates = state.rates;
            rateChangeUs = now;
        }
        warningDirty = false;
        state = replacement;
        savedRemaining = state.remaining;
        nextCheckpoint = now + checkpointIntervalUs;
        if (newBaseline) {
            uncertain = false;
            averageDischarge = NAN;
            averageCharge = NAN;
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

    /// Persist live changes and retry on the next poll if the write failed.
    bool checkpoint(int64_t nowUs) {
        warningDirty = !save(state);
        if (warningDirty) return false;
        savedRemaining = state.remaining;
        nextCheckpoint = nowUs + checkpointIntervalUs;
        return true;
    }

    /** @return The configured reserve in amp-hours. */
    double reserveAh() const { return state.capacity * state.reserve; }

    /// Trapezoidal integration of corrected current over a single set of factors.
    double integratedAh(double first, double last, int64_t elapsedUs, Rates rates) const {
        return (effectiveCurrent(first, rates) + effectiveCurrent(last, rates)) *
               0.5 * elapsedUs / 3600000000.0;
    }

    /// Charge efficiency applies to positive current. Discharge correction
    /// begins above the bank's 20-hour rate.
    double effectiveCurrent(double current, Rates rates) const {
        if (current >= 0.0) return current * (rates.efficiency / 10000.0);
        const double rateRatio = -current / (state.capacity / 20.0);  // Load relative to the 20-hour discharge rate.
        return current * pow(fmax(1.0, rateRatio), rates.peukert / 1000.0 - 1.0);
    }
};
