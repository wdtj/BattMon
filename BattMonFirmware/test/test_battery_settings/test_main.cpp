/// @file Battery settings, charge tracking, and checkpoint compatibility tests.
#include <Arduino.h>
#include <Preferences.h>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <unity.h>

namespace fixture {
// Include the estimator in this namespace so its Preferences calls only access RAM.
// The production header's dependencies are already included at global scope.
std::map<std::string, std::vector<uint8_t>> records;
bool failWrites = false;

class Preferences {
public:
    bool begin(const char* name, bool readOnly) {
        writable = !readOnly;
        return strcmp(name, "battmon") == 0;
    }

    bool isKey(const char* key) const { return records.count(key) != 0; }

    size_t getBytesLength(const char* key) const {
        return isKey(key) ? records.at(key).size() : 0;
    }

    size_t getBytes(const char* key, void* value, size_t capacity) const {
        const size_t length = getBytesLength(key);
        if (!length || length > capacity) return 0;
        memcpy(value, records.at(key).data(), length);
        return length;
    }

    size_t putBytes(const char* key, const void* value, size_t length) {
        if (!writable || failWrites) return 0;
        const auto* bytes = static_cast<const uint8_t*>(value);
        records[key].assign(bytes, bytes + length);
        return length;
    }

private:
    bool writable = false;
};

#include "../../src/BatteryEstimate.h"

constexpr char BatteryEstimate::key[];
constexpr BatteryEstimate::Profile BatteryEstimate::profiles[];
}  // namespace fixture

using fixture::BatteryEstimate;
using fixture::BatterySettings;

void setUp() {
    fixture::records.clear();
    fixture::failWrites = false;
}

void tearDown() {}

static void test_settings_round_trip() {
    BatteryEstimate battery;
    const BatterySettings empty{1, UINT8_MAX, 0, 0, UINT16_MAX};
    const auto initial = battery.settings();
    TEST_ASSERT_EQUAL_MEMORY(&empty, &initial, sizeof(empty));
    TEST_ASSERT_FALSE(battery.applySettings({1, 2, 125500, 2134, UINT16_MAX}, 0));

    const BatterySettings request{1, 2, 125500, 2134, 7589};
    TEST_ASSERT_TRUE(battery.applySettings(request, 0));
    TEST_ASSERT_TRUE(fabs(battery.remainingAh() - 125.5 * 0.7589) < 1e-9);
    TEST_ASSERT_FALSE(battery.hasGap());
    BatteryEstimate restarted;
    restarted.restore();
    const auto restored = restarted.settings();
    TEST_ASSERT_EQUAL_MEMORY(&request, &restored, sizeof(request));
    TEST_ASSERT_TRUE(restarted.hasGap());
}

static void test_rejected_changes_leave_live_and_saved_estimates_intact() {
    BatteryEstimate battery;
    const BatterySettings original{1, 1, 100000, 5000, 8000};
    TEST_ASSERT_TRUE(battery.applySettings(original, 0));
    const BatterySettings invalid[] = {
        {2, 1, 100000, 5000, 6000}, {1, 3, 100000, 5000, 6000},
        {1, 1, 0, 5000, 6000},      {1, 1, 100000, 10000, 6000},
        {1, 1, 100000, 5000, 10001},
        // A change of profile or capacity requires a starting charge.
        {1, 0, 100000, 5000, UINT16_MAX}, {1, 1, 100001, 5000, UINT16_MAX},
    };
    for (const auto& request : invalid) {
        TEST_ASSERT_FALSE(battery.applySettings(request, 1));
    }
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(battery.applySettings({1, 1, 100000, 3000, UINT16_MAX}, 2));
    TEST_ASSERT_FALSE(battery.applySettings({1, 2, 200000, 2000, 9000}, 3));
    const auto live = battery.settings();
    TEST_ASSERT_EQUAL_MEMORY(&original, &live, sizeof(original));
    BatteryEstimate restarted;
    restarted.restore();
    const auto restored = restarted.settings();
    TEST_ASSERT_EQUAL_MEMORY(&original, &restored, sizeof(original));
}

static void test_reserve_edit_keeps_live_charge_and_discharge_history() {
    BatteryEstimate battery;
    TEST_ASSERT_TRUE(battery.applySettings({1, 0, 100000, 5000, 8000}, 0));
    constexpr int64_t interval = 30000000;
    battery.update(-1, -1, interval, true, true, interval);
    const double remaining = 80.0 - 1.0 / 120.0;
    TEST_ASSERT_TRUE(battery.applySettings({1, 0, 100000, 2500, UINT16_MAX}, interval + 1));
    TEST_ASSERT_TRUE(fabs(battery.remainingAh() - remaining) < 1e-9);
    TEST_ASSERT_TRUE(fabs(battery.hoursToReserve() - (remaining - 25.0)) < 1e-9);
    TEST_ASSERT_FALSE(battery.reserveReached());

    BatteryEstimate restarted;
    restarted.restore();
    TEST_ASSERT_TRUE(fabs(restarted.remainingAh() - remaining) < 1e-9);
    TEST_ASSERT_TRUE(restarted.applySettings({1, 0, 100000, 8000, UINT16_MAX}, 1));
    TEST_ASSERT_TRUE(restarted.hasGap());
    TEST_ASSERT_TRUE(restarted.reserveReached());
    TEST_ASSERT_TRUE(restarted.applySettings({1, 2, 200000, 2000, 10000}, 2));
    TEST_ASSERT_FALSE(restarted.hasGap());
    TEST_ASSERT_FALSE(restarted.reserveReached());
    TEST_ASSERT_TRUE(isnan(restarted.hoursToReserve()));
    TEST_ASSERT_TRUE(restarted.remainingAh() == 200.0);
}

static void test_legacy_profile_default_gives_way_to_saved_reserve() {
    struct LegacyState { double capacity; double remaining; uint32_t profile; };
    const LegacyState old{100.0, 50.0, 2};
    fixture::Preferences storage;
    TEST_ASSERT_TRUE(storage.begin("battmon", false));
    TEST_ASSERT_EQUAL(sizeof(old), storage.putBytes("battery-est-v1", &old, sizeof(old)));
    BatteryEstimate battery;
    battery.restore();
    TEST_ASSERT_EQUAL_UINT16(2000, battery.settings().reservePercent100);
    TEST_ASSERT_TRUE(battery.applySettings({1, 2, 100000, 5000, UINT16_MAX}, 1));
    BatteryEstimate restarted;
    restarted.restore();
    TEST_ASSERT_EQUAL_UINT16(5000, restarted.settings().reservePercent100);
    TEST_ASSERT_TRUE(restarted.reserveReached());
}

void setup() {
    // The native USB port disappears during upload. Wait for the test monitor
    // to reopen it so a slow Windows enumeration cannot lose the results.
    Serial.begin(115200);
    while (!Serial) delay(10);
    delay(250);
    UNITY_BEGIN();
    RUN_TEST(test_settings_round_trip);
    RUN_TEST(test_rejected_changes_leave_live_and_saved_estimates_intact);
    RUN_TEST(test_reserve_edit_keeps_live_charge_and_discharge_history);
    RUN_TEST(test_legacy_profile_default_gives_way_to_saved_reserve);
    UNITY_END();
}

void loop() {}
