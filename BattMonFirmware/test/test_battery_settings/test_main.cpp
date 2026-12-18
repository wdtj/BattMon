/// @file Battery settings, charge tracking, and checkpoint compatibility tests.
#include <Arduino.h>
#include <Preferences.h>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <unity.h>
#include "../../src/ChargeDirection.h"
#include "../../src/ChargeTime.h"
#include "../../src/MonitorTiming.h"

namespace fixture {
// Include the estimator in this namespace so its Preferences calls only access RAM.
// The production header's dependencies are already included at global scope.
// Serialized checkpoints indexed by NVS key. Each test starts with an empty store.
std::map<std::string, std::vector<uint8_t>> records;
bool failWrites = false;  // Simulate a flash write failure without changing stored data.
unsigned writes = 0;  // Successful writes since setUp, including the initial save.

class Preferences {
public:
    /// @param name Expected NVS namespace for the estimator.
    /// @param readOnly True when the caller only needs to restore state.
    bool begin(const char* name, bool readOnly) {
        writable = !readOnly;
        return strcmp(name, "battmon") == 0;
    }

    /// @param key Record name to look up in the simulated store.
    bool isKey(const char* key) const { return records.count(key) != 0; }

    /// @param key Name of the record whose size is requested in bytes.
    size_t getBytesLength(const char* key) const {
        return isKey(key) ? records.at(key).size() : 0;
    }

    /// @param key Name of the stored checkpoint.
    /// @param[out] value Destination for an entire record.
    /// @param capacity Maximum writable bytes at value.
    size_t getBytes(const char* key, void* value, size_t capacity) const {
        const size_t length = getBytesLength(key);  // Zero signals an absent or empty record.
        if (!length || length > capacity) return 0;
        memcpy(value, records.at(key).data(), length);
        return length;
    }

    /// @param key Destination record name.
    /// @param value Source checkpoint to copy into RAM.
    /// @param length Number of bytes in the checkpoint.
    size_t putBytes(const char* key, const void* value, size_t length) {
        if (!writable || failWrites) return 0;
        const auto* bytes = static_cast<const uint8_t*>(value);  // Start of the serialized record.
        records[key].assign(bytes, bytes + length);
        ++writes;
        return length;
    }

private:
    bool writable = false;  // Write permission granted by the last begin call.
};

#include "../../src/BatteryEstimate.h"

constexpr char BatteryEstimate::key[];  // Storage key definition for the test instance.
constexpr BatteryEstimate::Profile BatteryEstimate::profiles[];  // Profile table linked into the fixture.
}  // namespace fixture

using fixture::BatteryEstimate;
using fixture::BatterySettings;

void setUp() {
    fixture::records.clear();
    fixture::failWrites = false;
    fixture::writes = 0;
}

void tearDown() {}

static void test_settings_round_trip() {
    BatteryEstimate battery;  // Initially unconfigured estimator.
    // Expected packet before setup, with no profile or charge estimate.
    const BatterySettings empty{7, UINT8_MAX, 0, 0, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0};
    const auto initial = battery.settings();  // First read before any settings write.
    TEST_ASSERT_EQUAL_MEMORY(&empty, &initial, sizeof(empty));
    TEST_ASSERT_FALSE(battery.applySettings({5, 2, 125500, 2134, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, 0));

    // Non-default values exercise every field through storage and readback.
    const BatterySettings request{7, 2, 125500, 2134, 7589, 14250, 5020, 180, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 9800, 1010};
    TEST_ASSERT_TRUE(battery.applySettings(request, 0));
    TEST_ASSERT_TRUE(fabs(battery.remainingAh() - 125.5 * 0.7589) < 1e-9);
    TEST_ASSERT_FALSE(battery.hasGap());
    BatteryEstimate restarted;  // Fresh instance to simulate power cycling.
    restarted.restore();
    const auto restored = restarted.settings();  // Settings recovered after restart.
    TEST_ASSERT_EQUAL_MEMORY(&request, &restored, sizeof(request));
    TEST_ASSERT_TRUE(restarted.hasGap());
}

static void test_rejected_changes_leave_live_and_saved_estimates_intact() {
    BatteryEstimate battery;  // Live instance receiving the invalid writes.
    // Baseline settings that must survive every rejected update.
    const BatterySettings original{7, 1, 100000, 5000, 8000, 14400, 4000, 180, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 9500, 1250};
    TEST_ASSERT_TRUE(battery.applySettings(original, 0));
    // Packets with invalid fields or incompatible combinations.
    const BatterySettings invalid[] = {
        {9, 1, 100000, 5000, 6000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, {5, 3, 100000, 5000, 6000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        {5, 1, 0, 5000, 6000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},      {5, 1, 100000, 10000, 6000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        {5, 1, 100000, 5000, 10001, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        // A change of profile or capacity cannot keep the previous estimate.
        {5, 0, 100000, 5000, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        {5, 1, 100001, 5000, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        // The three detection fields must be valid together or all disabled.
        {5, 1, 100000, 5000, UINT16_MAX, 0, 4000, 180, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        {5, 1, 100000, 5000, UINT16_MAX, 14400, 0, 180, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        {5, 1, 100000, 5000, UINT16_MAX, 14400, 4000, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        {5, 1, 100000, 5000, UINT16_MAX, 18001, 4000, 180, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
        {5, 1, 100000, 5000, UINT16_MAX, 14400, 100001, 180, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0},
    };
    // Each request must fail before the estimator writes a new checkpoint.
    for (const auto& request : invalid) {
        TEST_ASSERT_FALSE(battery.applySettings(request, 1));
    }
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(battery.applySettings({5, 1, 100000, 3000, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, 2));
    TEST_ASSERT_FALSE(battery.applySettings({5, 2, 200000, 2000, 9000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, 3));
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
    const auto live = battery.settings();  // In-memory settings after all failed updates.
    TEST_ASSERT_EQUAL_MEMORY(&original, &live, sizeof(original));
    BatteryEstimate restarted;  // Separate instance to check the saved record.
    restarted.restore();
    const auto restored = restarted.settings();  // Persisted settings after the rejected updates.
    TEST_ASSERT_EQUAL_MEMORY(&original, &restored, sizeof(original));
}

static void test_reserve_edit_keeps_live_charge_and_discharge_history() {
    BatteryEstimate battery;  // Estimator with an established discharge history.
    TEST_ASSERT_TRUE(battery.applySettings({5, 0, 100000, 5000, 8000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, 0));
    constexpr int64_t interval = 30000000;  // One scheduled sample interval in microseconds.
    battery.update(-1, -1, interval, true, 12.5f, interval);
    const double remaining = 80.0 - 1.0 / 120.0;  // Expected Ah after 30 seconds at 1 A.
    TEST_ASSERT_TRUE(battery.applySettings({5, 0, 100000, 2500, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, interval + 1));
    TEST_ASSERT_TRUE(fabs(battery.remainingAh() - remaining) < 1e-9);
    TEST_ASSERT_TRUE(fabs(battery.hoursToReserve() - (remaining - 25.0)) < 1e-9);
    TEST_ASSERT_FALSE(battery.reserveReached());

    BatteryEstimate restarted;  // Checks that the edit persisted without rounding.
    restarted.restore();
    TEST_ASSERT_TRUE(fabs(restarted.remainingAh() - remaining) < 1e-9);
    TEST_ASSERT_TRUE(restarted.applySettings({5, 0, 100000, 8000, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, 1));
    TEST_ASSERT_TRUE(restarted.hasGap());
    TEST_ASSERT_TRUE(restarted.reserveReached());
    TEST_ASSERT_TRUE(restarted.applySettings({5, 2, 200000, 2000, 10000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, 2));
    TEST_ASSERT_FALSE(restarted.hasGap());
    TEST_ASSERT_FALSE(restarted.reserveReached());
    TEST_ASSERT_TRUE(isnan(restarted.hoursToReserve()));
    TEST_ASSERT_TRUE(restarted.remainingAh() == 200.0);
}

static void test_legacy_profile_default_gives_way_to_saved_reserve() {
    struct LegacyState {
        double capacity;   ///< Rated Ah in the original record.
        double remaining;  ///< Estimated Ah before restart.
        uint32_t profile;  ///< Index supplying the initial reserve.
    };
    const LegacyState old{100.0, 50.0, 2};  // Half-full LiFePO4 bank without a saved reserve.
    fixture::Preferences storage;  // Seeds the simulated version 1 checkpoint.
    TEST_ASSERT_TRUE(storage.begin("battmon", false));
    TEST_ASSERT_EQUAL(sizeof(old), storage.putBytes("battery-est-v1", &old, sizeof(old)));
    BatteryEstimate battery;  // First restore using the profile's reserve.
    battery.restore();
    TEST_ASSERT_EQUAL_UINT16(2000, battery.settings().reservePercent100);
    TEST_ASSERT_TRUE(battery.applySettings({5, 2, 100000, 5000, UINT16_MAX, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0}, 1));
    BatteryEstimate restarted;  // Second restore using the saved override.
    restarted.restore();
    TEST_ASSERT_EQUAL_UINT16(5000, restarted.settings().reservePercent100);
    TEST_ASSERT_TRUE(restarted.reserveReached());
}

// The sample times are seconds since boot. A missed poll or invalid current
// breaks the integration interval, just as it does in ChargeCounter::sample.
struct Samples {
    BatteryEstimate battery;  // Estimator driven by the simulated polls.
    int64_t previousUs = -1;  // Previous poll time in µs, or −1 before the first poll.
    float previousAmps = NAN;  // Last current in A, or NaN without a valid reading.

    /// @param seconds Simulated uptime at the poll.
    /// @param amps Signed current, defaulting to just below the test tail current.
    /// @param volts Terminal voltage, defaulting to the charged threshold.
    void at(int64_t seconds, float amps = 3.999f, float volts = 14.4f) {
        const int64_t now = seconds * 1000000;  // Estimator time in microseconds.
        const int64_t elapsed = previousUs < 0 ? 0 : now - previousUs;  // Time since the previous poll in µs.
        // Whether the two endpoints can be integrated without a measurement gap.
        const bool valid = elapsed > 0 && elapsed <= 45000000 &&
                           isfinite(amps) && isfinite(previousAmps);
        battery.update(previousAmps, amps, elapsed, valid, volts, now);
        previousUs = now;
        previousAmps = amps;
    }
};

// AGM fixture starting at 70%, with a 14.4 V minimum and a 4 A tail limit for 60 s.
constexpr BatterySettings detection{5, 1, 100000, 5000, 7000, 14400, 4000, 60, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0};

static void test_idle_is_symmetric_and_excludes_the_threshold() {
    TEST_ASSERT_TRUE(chargeDirection(NAN) == ChargeDirection::Unavailable);
    TEST_ASSERT_TRUE(chargeDirection(INFINITY) == ChargeDirection::Unavailable);
    // Signed test currents in amps, including observed module loads and both inner edges.
    for (float amps : {-0.199f, -0.19f, -0.12f, -0.10f, -0.06f, 0.0f, 0.06f, 0.10f, 0.19f, 0.199f}) {
        TEST_ASSERT_TRUE(chargeDirection(amps) == ChargeDirection::Idle);
    }
    TEST_ASSERT_TRUE(chargeDirection(-0.20f) == ChargeDirection::Discharging);
    TEST_ASSERT_TRUE(chargeDirection(0.20f) == ChargeDirection::Charging);
}

static void test_idle_load_still_counts_but_resets_runtime() {
    Samples run;  // Discharge, idle and resumed discharge on the same bank.
    TEST_ASSERT_TRUE(run.battery.initialize("lifepo4", 10, 80, 0));
    run.at(0, -0.20f);
    run.at(30, -0.20f);
    TEST_ASSERT_TRUE(isfinite(run.battery.hoursToReserve()));
    run.at(60, -0.19f);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToReserve()));
    const double before = run.battery.remainingAh();  // Ah immediately before a full idle interval.
    run.at(90, -0.19f);
    TEST_ASSERT_TRUE(fabs(before - run.battery.remainingAh() - 0.19 * 30 / 3600) < 1e-9);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToReserve()));
    TEST_ASSERT_FALSE(run.battery.hasGap());
    run.at(120, -1.1f);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToReserve()));
    run.at(150, -1.1f);
    TEST_ASSERT_TRUE(isfinite(run.battery.hoursToReserve()));
}

static void test_time_to_full_uses_profile_and_recent_charging_rate() {
    Samples run;
    run.at(0, 10);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    TEST_ASSERT_TRUE(run.battery.initialize("agm", 100, 20, 0));
    run.at(30, 10);
    TEST_ASSERT_TRUE(run.battery.reserveReached());
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToReserve()));
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToFull() - (80.0 / 9.5 - 30.0 / 3600)) < 1e-9);
    run.at(60, 6);
    const double missing = 100 - run.battery.remainingAh();
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToFull() - missing / (9.0 * 0.95)) < 1e-9);
    TEST_ASSERT_TRUE(run.battery.initialize("lifepo4", 100, 51, 60000000));
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    run.at(90, 5);
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToFull() -
                          (100 - run.battery.remainingAh()) / 4.9) < 1e-9);
}

static void test_time_to_full_resets_on_invalid_idle_and_discharge() {
    Samples run;
    TEST_ASSERT_TRUE(run.battery.initialize("flooded", 100, 50, 0));
    run.at(0, 10);
    TEST_ASSERT_TRUE(isfinite(run.battery.hoursToFull()));
    run.at(30, 0.19f);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    run.at(60, 0.20f);
    TEST_ASSERT_TRUE(isfinite(run.battery.hoursToFull()));
    run.at(90, 10, NAN);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    run.at(120, NAN);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    run.at(150, 10);
    run.at(210, 1);  // Missed poll. Start again at the new input rate.
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToFull() -
                          (100 - run.battery.remainingAh()) / 0.95) < 1e-9);
    run.at(240, -1);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    run.at(270, -1);
    TEST_ASSERT_TRUE(isfinite(run.battery.hoursToReserve()));
}

static void test_charge_time_format_and_wire_value() {
    char text[32];
    TEST_ASSERT_EQUAL_UINT32(0, chargeTime::encode(NAN));
    TEST_ASSERT_EQUAL_UINT32(0x80000000u, chargeTime::encode(0));
    TEST_ASSERT_EQUAL_UINT32(0x80000087u, chargeTime::encode(2.25));
    chargeTime::format(text, 2.25);
    TEST_ASSERT_EQUAL_STRING("02:15", text);
    chargeTime::format(text, 0.001);
    TEST_ASSERT_EQUAL_STRING("00:01", text);
    chargeTime::format(text, 0.999);
    TEST_ASSERT_EQUAL_STRING("01:00", text);
    chargeTime::format(text, 100.5);
    TEST_ASSERT_EQUAL_STRING("100:30", text);
    chargeTime::format(text, 0);
    TEST_ASSERT_EQUAL_STRING("Full", text);
    chargeTime::format(text, NAN);
    TEST_ASSERT_EQUAL_STRING("--", text);
}

static void test_runtime_format_matches_ble_precision() {
    char text[32];
    TEST_ASSERT_EQUAL_UINT32(489, chargeTime::runtimeHundredths(4.89));
    chargeTime::formatRuntime(text, 4.89);
    TEST_ASSERT_EQUAL_STRING("04:53", text);
    chargeTime::formatRuntime(text, 0.006);  // BLE rounds to 0.01 h first.
    TEST_ASSERT_EQUAL_STRING("00:01", text);
    chargeTime::formatRuntime(text, 0.99);
    TEST_ASSERT_EQUAL_STRING("00:59", text);
    chargeTime::formatRuntime(text, 0.999);
    TEST_ASSERT_EQUAL_STRING("01:00", text);
    chargeTime::formatRuntime(text, 123.75);
    TEST_ASSERT_EQUAL_STRING("123:45", text);
    chargeTime::formatRuntime(text, 0);
    TEST_ASSERT_EQUAL_STRING("00:00", text);
    chargeTime::formatRuntime(text, NAN);
    TEST_ASSERT_EQUAL_STRING("--", text);
}

static void test_full_requires_elapsed_time_and_commits_once() {
    Samples run;  // Uninterrupted qualifying readings through and beyond the deadline.
    TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
    run.at(0);
    run.at(30, 0.001f, 14.5f);
    run.at(59);
    TEST_ASSERT_TRUE(run.battery.percent() < 100.0);
    run.at(60);
    TEST_ASSERT_TRUE(run.battery.remainingAh() == 100.0);
    TEST_ASSERT_TRUE(run.battery.hoursToFull() == 0);
    TEST_ASSERT_EQUAL_UINT(2, fixture::writes);
    // Later poll times in seconds test that a sustained full charge causes no extra writes.
    for (int seconds = 90; seconds <= 180; seconds += 30) run.at(seconds);
    TEST_ASSERT_EQUAL_UINT(2, fixture::writes);
    BatteryEstimate restored;  // Verifies the saved 100% estimate after restart.
    restored.restore();
    TEST_ASSERT_EQUAL_UINT16(10000, restored.settings().chargePercent100);
}

static void test_nonqualifying_sample_restarts_full_detection() {
    const struct {
        float amps;   ///< Net current, including invalid or out-of-range samples.
        float volts;  ///< Terminal voltage, including missing and low readings.
    } interruptions[] = {  // Samples that must break the qualifying period.
        {4.0f, 14.4f}, {4.001f, 14.4f}, {0, 14.4f}, {-1, 14.4f},
        {1, 14.399f}, {1, NAN}, {NAN, 14.4f},
    };
    // One interruption per trial isolates each reason for resetting the timer.
    for (const auto& point : interruptions) {
        Samples run;  // Independent timer for the selected interruption.
        TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
        run.at(0);
        run.at(30);
        run.at(60, point.amps, point.volts);
        run.at(90);
        run.at(120);
        TEST_ASSERT_TRUE(run.battery.percent() < 100.0);
        run.at(150);
        TEST_ASSERT_TRUE(run.battery.percent() == 100.0);
        TEST_ASSERT_FALSE(run.battery.hasGap());
    }
}

static void test_missed_poll_and_failed_save_keep_gap_until_retry() {
    Samples run;  // Simulates a missed sample followed by a failed save.
    TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
    run.at(0);
    run.at(30);
    // No sample at 60. The valid reading at 90 starts a fresh window.
    run.at(90);
    run.at(120);
    TEST_ASSERT_TRUE(run.battery.percent() < 100.0);
    TEST_ASSERT_TRUE(run.battery.hasGap());
    fixture::failWrites = true;
    run.at(150);
    TEST_ASSERT_TRUE(run.battery.percent() < 100.0);
    TEST_ASSERT_TRUE(run.battery.hasGap());
    BatteryEstimate beforeRetry;  // Reads the last good checkpoint while writes fail.
    beforeRetry.restore();
    TEST_ASSERT_EQUAL_UINT16(7000, beforeRetry.settings().chargePercent100);
    fixture::failWrites = false;
    run.at(151);
    TEST_ASSERT_TRUE(run.battery.percent() == 100.0);
    TEST_ASSERT_FALSE(run.battery.hasGap());
    TEST_ASSERT_EQUAL_UINT(2, fixture::writes);
}

static void test_reboot_keeps_detection_settings_but_restarts_timer() {
    Samples first;  // First half of a qualifying period before reboot.
    TEST_ASSERT_TRUE(first.battery.applySettings(detection, 0));
    first.at(0);
    first.at(30);
    Samples next;  // Restored settings with no elapsed qualifying time.
    next.battery.restore();
    next.at(0);
    next.at(30);
    TEST_ASSERT_TRUE(next.battery.hasGap());
    TEST_ASSERT_TRUE(next.battery.percent() < 100.0);
    next.at(60);
    TEST_ASSERT_TRUE(next.battery.percent() == 100.0);
    TEST_ASSERT_FALSE(next.battery.hasGap());
}

static void test_criteria_change_starts_a_new_window() {
    Samples run;  // Active detection window interrupted by a settings edit.
    TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
    run.at(0);
    run.at(30);
    // Lower the voltage threshold while preserving the live charge estimate.
    const BatterySettings revised{5, 1, 100000, 5000, UINT16_MAX, 14200, 4000, 60, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0};
    TEST_ASSERT_TRUE(run.battery.applySettings(revised, 31000000));
    run.at(60);
    run.at(90);
    TEST_ASSERT_TRUE(run.battery.percent() < 100.0);
    run.at(120);
    TEST_ASSERT_TRUE(run.battery.percent() == 100.0);
}

static void test_v2_checkpoint_keeps_reserve_and_disables_detection() {
    struct LegacyState {
        double capacity;   ///< Rated Ah in the version 2 record.
        double remaining;  ///< Estimated Ah at the last save.
        uint32_t profile;  ///< Saved profile index.
        double reserve;    ///< User-selected fraction of capacity.
    };
    const LegacyState old{100.0, 70.0, 1, 0.35};  // AGM bank with a non-default 35% reserve.
    fixture::Preferences storage;  // Seeds the simulated version 2 checkpoint.
    TEST_ASSERT_TRUE(storage.begin("battmon", false));
    TEST_ASSERT_EQUAL(sizeof(old), storage.putBytes("battery-est-v2", &old, sizeof(old)));
    Samples run;  // Migrated estimate exposed to qualifying samples.
    run.battery.restore();
    // Expected settings after migration with all three detection limits disabled.
    const BatterySettings expected{7, 1, 100000, 3500, 7000, 0, 0, 0, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 9500, 1250};
    const auto restored = run.battery.settings();  // First settings packet after migration.
    TEST_ASSERT_EQUAL_MEMORY(&expected, &restored, sizeof(expected));
    // Poll times in seconds extend past the suggested 180 s detection period.
    for (int seconds = 0; seconds <= 210; seconds += 30) run.at(seconds);
    TEST_ASSERT_TRUE(run.battery.hasGap());
    TEST_ASSERT_TRUE(run.battery.percent() < 100.0);
    // Upper bounds of the three full-charge fields, preserving the live charge.
    const BatterySettings enabled{5, 1, 100000, 3500, UINT16_MAX, 18000, 100000, UINT16_MAX, fixture::defaultLimits, fixture::defaultChargeLimits, defaultTiming, 0, 0};
    TEST_ASSERT_TRUE(run.battery.applySettings(enabled, 211000000));
    BatteryEstimate restarted;  // Restore from the newly written version 3 record.
    restarted.restore();
    const auto updated = restarted.settings();  // Readback for checking the full field widths.
    TEST_ASSERT_EQUAL_UINT16(18000, updated.chargedMillivolts);
    TEST_ASSERT_EQUAL_UINT32(100000, updated.tailMilliamps);
    TEST_ASSERT_EQUAL_UINT16(UINT16_MAX, updated.detectionSeconds);
}

static void test_voltage_warning_without_estimate() {
    BatteryEstimate battery;
    battery.sampleVoltage(11.5f, false, 0);
    battery.sampleVoltage(NAN, true, 30000000);
    battery.sampleVoltage(11.5f, true, 60000000);
    battery.sampleVoltage(11.5f, false, 120000000);
    battery.sampleVoltage(11.5f, true, 150000000);
    TEST_ASSERT_EQUAL_UINT8(0, battery.voltageWarning());
    battery.sampleVoltage(11.5f, true, 180000000);
    battery.sampleVoltage(NAN, true, 210000000);
    battery.sampleVoltage(11.69f, true, 240000000);
    TEST_ASSERT_EQUAL_UINT8(1, battery.voltageWarning());
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
    BatteryEstimate restored;
    restored.restore();
    TEST_ASSERT_FALSE(restored.available());
    TEST_ASSERT_EQUAL_UINT8(1, restored.voltageWarning());
    restored.sampleVoltage(11.7f, false, 0);
    TEST_ASSERT_EQUAL_UINT8(0, restored.voltageWarning());
    restored.sampleVoltage(15.f, true, 30000000);
    restored.sampleVoltage(14.99f, true, 60000000);
    restored.sampleVoltage(15.f, true, 90000000);
    restored.sampleVoltage(15.f, true, 120000000);
    TEST_ASSERT_EQUAL_UINT8(0, restored.voltageWarning());
    fixture::failWrites = true;
    restored.sampleVoltage(15.f, true, 150000000);
    TEST_ASSERT_EQUAL_UINT8(2, restored.voltageWarning());
    fixture::failWrites = false;
    restored.sampleVoltage(14.81f, true, 180000000);
    BatteryEstimate retry;
    retry.restore();
    TEST_ASSERT_EQUAL_UINT8(2, retry.voltageWarning());
    retry.sampleVoltage(14.8f, false, 0);
    TEST_ASSERT_EQUAL_UINT8(0, retry.voltageWarning());
    retry.sampleVoltage(15.f, true, 30000000);
    retry.sampleVoltage(15.f, true, 60000000);
    retry.sampleVoltage(15.f, true, 90000000);
    TEST_ASSERT_EQUAL_UINT8(2, retry.voltageWarning());
}

static void test_voltage_settings() {
    BatteryEstimate battery;
    auto request = detection;
    request.limits = {12000, 14000, 1000, 30};
    TEST_ASSERT_FALSE(battery.applySettings(request, 0));
    request.limits.marginMv = 100;
    TEST_ASSERT_TRUE(battery.applySettings(request, 0));
    BatteryEstimate restored;
    restored.restore();
    TEST_ASSERT_TRUE(restored.settings().limits == request.limits);
    restored.sampleVoltage(12.f, false, 0);
    restored.sampleVoltage(12.f, true, 30000000);
    TEST_ASSERT_EQUAL_UINT8(1, restored.voltageWarning());
}

static void test_low_charge_latches_and_rearms() {
    BatteryEstimate battery;
    TEST_ASSERT_FALSE(battery.lowChargeWarning());
    auto request = detection;
    request.chargePercent100 = 3000;
    request.chargeLimits = {3000, 500};
    TEST_ASSERT_TRUE(battery.applySettings(request, 0));
    TEST_ASSERT_TRUE(battery.lowChargeWarning());
    request.chargePercent100 = 3500;
    TEST_ASSERT_TRUE(battery.applySettings(request, 1));
    BatteryEstimate restored;
    restored.restore();
    TEST_ASSERT_TRUE(restored.lowChargeWarning());
    TEST_ASSERT_TRUE(restored.settings().chargeLimits == request.chargeLimits);
    restored.update(NAN, NAN, 30000000, false, NAN, 30000001);
    TEST_ASSERT_TRUE(restored.lowChargeWarning());
    restored.update(1, 1, 30000000, true, 13, 60000001);
    TEST_ASSERT_FALSE(restored.lowChargeWarning());
    TEST_ASSERT_TRUE(restored.reserveReached());
    BatteryEstimate rearmed;
    rearmed.restore();
    TEST_ASSERT_FALSE(rearmed.lowChargeWarning());
    for (int poll = 1; poll <= 120; ++poll) {
        rearmed.update(-5, -5, 30000000, true, 12, poll * 30000000LL);
    }
    TEST_ASSERT_FALSE(rearmed.lowChargeWarning());
    fixture::failWrites = true;
    rearmed.update(-5, -5, 30000000, true, 12, 3630000000LL);
    TEST_ASSERT_TRUE(rearmed.lowChargeWarning());
    fixture::failWrites = false;
    rearmed.update(0, 0, 30000000, true, 12, 3660000000LL);
    BatteryEstimate retried;
    retried.restore();
    TEST_ASSERT_TRUE(retried.lowChargeWarning());
    const unsigned writes = fixture::writes;
    retried.update(0, 0, 30000000, true, 12, 30000000);
    TEST_ASSERT_EQUAL_UINT(writes, fixture::writes);
}

static void test_charge_limits_and_full_sync() {
    Samples run;
    TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
    auto request = detection;
    request.chargePercent100 = UINT16_MAX;
    request.chargeLimits = {9500, 500};
    TEST_ASSERT_FALSE(run.battery.applySettings(request, 0));
    request.chargeLimits = {7000, 0};
    TEST_ASSERT_FALSE(run.battery.applySettings(request, 0));
    request.chargeLimits = {7000, 500};
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 0));
    TEST_ASSERT_TRUE(run.battery.lowChargeWarning());
    for (int t : {0, 30, 60}) {
        run.battery.sampleVoltage(15, t != 0, t * 1000000LL);
        run.at(t, 1, 15);
    }
    TEST_ASSERT_FALSE(run.battery.lowChargeWarning());
    TEST_ASSERT_EQUAL_UINT8(2, run.battery.voltageWarning());
    BatteryEstimate restored;
    restored.restore();
    TEST_ASSERT_FALSE(restored.lowChargeWarning());
    TEST_ASSERT_EQUAL_UINT8(2, restored.voltageWarning());
}

static void test_schedule_requires_stable_idle_and_respects_maximum() {
    PollSchedule polls;
    TEST_ASSERT_TRUE(polls.due(0));
    TEST_ASSERT_EQUAL(30, polls.schedule(0, 0.11f, false, 100, false));
    TEST_ASSERT_FALSE(polls.due(29999999));
    TEST_ASSERT_TRUE(polls.due(30000000));
    TEST_ASSERT_EQUAL(30, polls.schedule(30000000, 0.13f, false, 100, false));
    TEST_ASSERT_EQUAL(60, polls.schedule(60000000, 0.12f, false, 100, false));
    TEST_ASSERT_FALSE(polls.due(90000000));
    TEST_ASSERT_FALSE(polls.missed(120000000));
    TEST_ASSERT_EQUAL(100, polls.schedule(120000000, 0.11f, false, 100, false));
    TEST_ASSERT_FALSE(polls.missed(235000000));
    TEST_ASSERT_TRUE(polls.missed(235000001));
    TEST_ASSERT_EQUAL(30, polls.schedule(235000001, 0.11f, false, 100, false));
    TEST_ASSERT_TRUE(polls.due(265000001));
}

static void test_schedule_recovers_fast_polling_and_handles_settings_edits() {
    for (float current : {0.20f, -0.20f, 1.0f, -2.0f, NAN, -0.1f}) {
        PollSchedule polls;
        polls.schedule(0, 0.1f, false, 300, false);
        polls.schedule(30000000, 0.1f, false, 300, false);
        TEST_ASSERT_EQUAL(60, polls.schedule(60000000, 0.1f, false, 300, false));
        TEST_ASSERT_EQUAL(30, polls.schedule(120000000, current, false, 300, false));
    }
    PollSchedule polls;
    for (int t : {0, 30, 60}) polls.schedule(t * 1000000LL, 0, false, 300, false);
    TEST_ASSERT_EQUAL(30, polls.schedule(65000000, 0, false, 30, true));
    TEST_ASSERT_TRUE(polls.due(95000000));
    polls.schedule(95000000, 0, false, 300, false);
    polls.schedule(110000000, 0, false, 300, true);
    TEST_ASSERT_TRUE(polls.due(125000000)); // A settings write cannot postpone a poll.
    for (int i = 0; i < 6; ++i) {
        TEST_ASSERT_EQUAL(30, polls.schedule(125000000 + i * 30000000, 0, true, 300, false));
    }
}

static void test_timing_migration_and_atomic_settings_save() {
    struct OldState {
        double capacity, remaining;
        uint32_t profile;
        double reserve;
        struct { uint16_t mv; uint32_t ma; uint16_t seconds; } criteria;
        fixture::VoltageLimits volts;
        uint8_t warning;
        fixture::ChargeLimits charge;
        uint8_t lowCharge;
    } old{100, 22, 1, 0.4, {14400, 4000, 180}, {11300, 14900, 150, 60}, 1, {2000, 500}, 1};
    fixture::Preferences storage;
    TEST_ASSERT_TRUE(storage.begin("battmon", false));
    TEST_ASSERT_EQUAL(sizeof(old), storage.putBytes("battery-est-v5", &old, sizeof(old)));
    BatteryEstimate bank;
    bank.restore();
    TEST_ASSERT_TRUE(bank.timing() == defaultTiming);
    TEST_ASSERT_TRUE(bank.lowChargeWarning());
    TEST_ASSERT_EQUAL(1, bank.voltageWarning());
    TEST_ASSERT_TRUE(bank.needsFastPoll());
    auto edit = bank.settings();
    TEST_ASSERT_EQUAL(2200, edit.chargePercent100);
    TEST_ASSERT_EQUAL(11300, edit.limits.lowMv);
    TEST_ASSERT_EQUAL(14400, edit.chargedMillivolts);
    edit.chargePercent100 = UINT16_MAX;
    edit.reservePercent100 = 3000;
    for (const auto bad : {MonitorTiming{29,60}, MonitorTiming{301,60},
                           MonitorTiming{30,4}, MonitorTiming{30,3601}}) {
        edit.timing = bad;
        TEST_ASSERT_FALSE(bank.applySettings(edit, 0));
    }
    edit.timing = {300, 5};
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(bank.applySettings(edit, 0));
    TEST_ASSERT_EQUAL(4000, bank.settings().reservePercent100);
    TEST_ASSERT_TRUE(bank.timing() == defaultTiming);
    fixture::failWrites = false;
    TEST_ASSERT_TRUE(bank.applySettings(edit, 0));
    BatteryEstimate restarted;
    restarted.restore();
    TEST_ASSERT_TRUE(restarted.timing() == edit.timing);
    TEST_ASSERT_EQUAL(3000, restarted.settings().reservePercent100);
    TEST_ASSERT_EQUAL(2200, restarted.settings().chargePercent100);
    TEST_ASSERT_TRUE(restarted.lowChargeWarning());
    TEST_ASSERT_EQUAL(1, restarted.voltageWarning());
    // Check millis() rollover during the timeout.
    TEST_ASSERT_FALSE(restarted.timing().displayExpired(3999, UINT32_MAX - 999));
    TEST_ASSERT_TRUE(restarted.timing().displayExpired(4000, UINT32_MAX - 999));
}

static void test_fast_poll_during_pending_detections() {
    Samples run;
    TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
    run.at(0, 0.1f, 14.5f);
    TEST_ASSERT_TRUE(run.battery.needsFastPoll());
    run.at(30, 0.1f, 13.0f);
    TEST_ASSERT_FALSE(run.battery.needsFastPoll());
    run.battery.sampleVoltage(11.0f, true, 30000000);
    TEST_ASSERT_TRUE(run.battery.needsFastPoll());
    run.battery.sampleVoltage(13.0f, true, 60000000);
    TEST_ASSERT_FALSE(run.battery.needsFastPoll());
}

#include "test_alert_journal.h"
#include "test_pairings.h"
#include "test_module_name.h"
#include "test_initialization.h"
#include "test_override.h"
#include "test_shared_settings.h"
#include "test_calibration.h"
#include "test_estimate_sleep.h"
#include "test_monitor_sleep.h"
#include "test_rested_voltage.h"
#include "../../src/AlertProtocol.h"

static void test_alert_protocol() {
    const uint32_t ids[3]{0x12345678, 0, 0xFEDCBA98};
    const uint8_t expected[]{1, 5, 0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0, 0x98, 0xBA, 0xDC, 0xFE};
    uint8_t bytes[alertProtocol::frameSize];
    alertProtocol::encode(bytes, alertProtocol::mask(true, 2), ids);
    TEST_ASSERT_EQUAL_MEMORY(expected, bytes, sizeof(expected));
    TEST_ASSERT_EQUAL_UINT8(2, alertProtocol::mask(false, 1));
    uint32_t received[3]{};
    TEST_ASSERT_TRUE(alertProtocol::decodeAck(bytes, sizeof(bytes), received));
    TEST_ASSERT_EQUAL_MEMORY(ids, received, sizeof(ids));
    TEST_ASSERT_FALSE(alertProtocol::decodeAck(bytes, sizeof(bytes) - 1, received));
    bytes[0] = 2;
    TEST_ASSERT_FALSE(alertProtocol::decodeAck(bytes, sizeof(bytes), received));
}

void setup() {
    // The native USB port disappears during upload. Wait for the test monitor
    // to reopen it so a slow Windows enumeration cannot lose the results.
    Serial.begin(115200);
    while (!Serial) delay(10);
    delay(250);
    UNITY_BEGIN();
    RUN_TEST(test_rested_voltage_lookup);
    runInitializationTests();
    runOverrideTests();
    RUN_TEST(test_shared_settings_wire_format_and_legacy_rejection);
    RUN_TEST(test_shared_settings_rejects_second_writer_until_reread);
    RUN_TEST(test_shared_settings_revision_tracks_commits_only);
    runCalibrationTests();
    runEstimateSleepTests();
    runMonitorSleepTests();
    RUN_TEST(test_schedule_requires_stable_idle_and_respects_maximum);
    RUN_TEST(test_schedule_recovers_fast_polling_and_handles_settings_edits);
    RUN_TEST(test_timing_migration_and_atomic_settings_save);
    RUN_TEST(test_fast_poll_during_pending_detections);
    RUN_TEST(test_time_to_full_uses_profile_and_recent_charging_rate);
    RUN_TEST(test_time_to_full_resets_on_invalid_idle_and_discharge);
    RUN_TEST(test_charge_time_format_and_wire_value);
    RUN_TEST(test_runtime_format_matches_ble_precision);
    runAlertJournalTests();
    runPairingTests();
    runModuleNameTests();
    RUN_TEST(test_alert_protocol);
    RUN_TEST(test_low_charge_latches_and_rearms);
    RUN_TEST(test_charge_limits_and_full_sync);
    RUN_TEST(test_voltage_warning_without_estimate);
    RUN_TEST(test_voltage_settings);
    RUN_TEST(test_settings_round_trip);
    RUN_TEST(test_rejected_changes_leave_live_and_saved_estimates_intact);
    RUN_TEST(test_reserve_edit_keeps_live_charge_and_discharge_history);
    RUN_TEST(test_legacy_profile_default_gives_way_to_saved_reserve);
    RUN_TEST(test_idle_is_symmetric_and_excludes_the_threshold);
    RUN_TEST(test_idle_load_still_counts_but_resets_runtime);
    RUN_TEST(test_full_requires_elapsed_time_and_commits_once);
    RUN_TEST(test_nonqualifying_sample_restarts_full_detection);
    RUN_TEST(test_missed_poll_and_failed_save_keep_gap_until_retry);
    RUN_TEST(test_reboot_keeps_detection_settings_but_restarts_timer);
    RUN_TEST(test_criteria_change_starts_a_new_window);
    RUN_TEST(test_v2_checkpoint_keeps_reserve_and_disables_detection);
    UNITY_END();
}

void loop() {}
