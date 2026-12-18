#pragma once

#include "../../src/SharedSettings.h"

static bool applyShared(BatteryEstimate& bank, const SharedSettings& packet, int64_t nowUs) {
    BatterySettings edit{};
    return SharedSettings::decode(reinterpret_cast<const uint8_t*>(&packet), sizeof(packet), bank, edit) &&
           bank.applySettings(edit, nowUs);
}

static void test_shared_settings_wire_format_and_legacy_rejection() {
    BatteryEstimate bank;
    bank.restore(0x81234567u);
    auto packet = SharedSettings::read(bank);
    const auto* bytes = reinterpret_cast<const uint8_t*>(&packet);
    TEST_ASSERT_EQUAL_UINT8(8, bytes[0]);
    TEST_ASSERT_EQUAL_UINT8(UINT8_MAX, bytes[1]);
    const uint8_t revision[]{0x67, 0x45, 0x23, 0x81};
    TEST_ASSERT_EQUAL_MEMORY(revision, bytes + 38, sizeof(revision));
    BatterySettings edit{};
    TEST_ASSERT_FALSE(SharedSettings::decode(bytes, 41, bank, edit));
    TEST_ASSERT_FALSE(SharedSettings::decode(bytes, 43, bank, edit));
    packet.fields = detection;
    TEST_ASSERT_FALSE(SharedSettings::decode(bytes, 34, bank, edit));
    packet.fields.version = 7;
    TEST_ASSERT_FALSE(SharedSettings::decode(bytes, 38, bank, edit));
    TEST_ASSERT_FALSE(applyShared(bank, packet, 0));
    TEST_ASSERT_EQUAL_UINT(0, fixture::writes);
}

static void test_shared_settings_rejects_second_writer_until_reread() {
    BatteryEstimate bank;
    TEST_ASSERT_TRUE(bank.applySettings(detection, 0));
    auto first = SharedSettings::read(bank);
    first.fields.chargePercent100 = BatteryEstimate::keepCharge;
    auto second = first;
    first.fields.timing.displaySeconds = 90;
    second.fields.reservePercent100 = 2500;
    TEST_ASSERT_TRUE(applyShared(bank, first, 1));
    TEST_ASSERT_FALSE(applyShared(bank, second, 2));
    TEST_ASSERT_EQUAL_UINT(2, fixture::writes);
    second = SharedSettings::read(bank);
    TEST_ASSERT_EQUAL_UINT16(90, second.fields.timing.displaySeconds);
    TEST_ASSERT_EQUAL_UINT16(5000, second.fields.reservePercent100);
    second.fields.chargePercent100 = BatteryEstimate::keepCharge;
    second.fields.reservePercent100 = 2500;
    TEST_ASSERT_TRUE(applyShared(bank, second, 3));
    TEST_ASSERT_EQUAL_UINT16(2500, bank.settings().reservePercent100);
    TEST_ASSERT_EQUAL_UINT16(90, bank.timing().displaySeconds);
}

static void test_shared_settings_revision_tracks_commits_only() {
    Samples run;
    auto& bank = run.battery;
    TEST_ASSERT_TRUE(bank.applySettings(detection, 0));
    auto edit = SharedSettings::read(bank);
    edit.fields.chargePercent100 = BatteryEstimate::keepCharge;
    run.at(0, -2);
    run.at(30, -2);
    TEST_ASSERT_TRUE(bank.percent() < 70);
    TEST_ASSERT_TRUE(applyShared(bank, edit, 30000001));  // Unchanged settings.
    edit.fields.reservePercent100 = 10000;
    TEST_ASSERT_FALSE(applyShared(bank, edit, 30000002));
    edit.fields.reservePercent100 = 3000;
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(applyShared(bank, edit, 30000003));
    fixture::failWrites = false;
    TEST_ASSERT_EQUAL_UINT32(edit.revision, bank.settingsRevision());
    TEST_ASSERT_TRUE(applyShared(bank, edit, 30000004));
    TEST_ASSERT_FALSE(applyShared(bank, edit, 30000005));

    auto reset = SharedSettings::read(bank);
    TEST_ASSERT_TRUE(applyShared(bank, reset, 30000006));  // Explicit baseline, same displayed charge.
    TEST_ASSERT_FALSE(applyShared(bank, reset, 30000007));
    reset = SharedSettings::read(bank);
    TEST_ASSERT_TRUE(bank.initialize("agm", 100, 60, 30000008));  // USB set.
    TEST_ASSERT_FALSE(applyShared(bank, reset, 30000009));
    TEST_ASSERT_EQUAL_UINT16(6000, bank.settings().chargePercent100);
}
