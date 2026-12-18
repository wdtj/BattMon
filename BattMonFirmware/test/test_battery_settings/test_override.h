#pragma once

static BatterySettings customRates() {
    auto request = detection;
    request.version = 7;
    request.chargeEfficiencyHundredths = 8000;
    request.peukertThousandths = 1500;
    return request;
}

static void test_override_wire_format_and_atomic_validation() {
    for (uint8_t version : {4, 5, 6, 7, 8}) {
        TEST_ASSERT_EQUAL(version == 5 || version == 6, BatterySettings::validPacketSize(version, 34));
        TEST_ASSERT_EQUAL(version == 7, BatterySettings::validPacketSize(version, 38));
        TEST_ASSERT_FALSE(BatterySettings::validPacketSize(version, 36));
        TEST_ASSERT_FALSE(BatterySettings::validPacketSize(version, 39));
    }
    BatteryEstimate bank;
    const auto original = customRates();
    TEST_ASSERT_TRUE(bank.applySettings(original, 0));
    const auto echo = bank.settings();
    const uint8_t suffix[]{0x40, 0x1f, 0xdc, 0x05};  // 8000, 1500 little endian
    TEST_ASSERT_EQUAL_MEMORY(suffix, reinterpret_cast<const uint8_t*>(&echo) + 34, sizeof(suffix));
    auto edit = original;
    edit.chargePercent100 = BatteryEstimate::keepCharge;
    edit.reservePercent100 = 3500;
    for (const auto bad : {0, 10001, 65535}) {
        edit.chargeEfficiencyHundredths = bad;
        TEST_ASSERT_FALSE(bank.applySettings(edit, 1));
    }
    edit.chargeEfficiencyHundredths = 10000;
    for (const auto bad : {0, 999, 2001, 65535}) {
        edit.peukertThousandths = bad;
        TEST_ASSERT_FALSE(bank.applySettings(edit, 1));
    }
    edit.peukertThousandths = 2000;
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(bank.applySettings(edit, 2));
    fixture::failWrites = false;
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
    const auto unchanged = bank.settings();
    TEST_ASSERT_EQUAL_MEMORY(&original, &unchanged, sizeof(original));
    TEST_ASSERT_TRUE(bank.applySettings(edit, 3));
    edit.chargeEfficiencyHundredths = 1;
    edit.peukertThousandths = 1000;
    TEST_ASSERT_TRUE(bank.applySettings(edit, 4));
}

static void test_rate_edits_split_measured_intervals_and_update_projections() {
    Samples run;
    auto request = customRates();
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 0));
    run.at(0, 10);
    run.at(30, 10);
    const double at30 = 70.0 + 8.0 / 120;
    TEST_ASSERT_TRUE(fabs(run.battery.remainingAh() - at30) < 1e-9);
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToFull() - (100 - at30) / 8) < 1e-9);
    request.chargePercent100 = BatteryEstimate::keepCharge;
    request.chargeEfficiencyHundredths = 5000;
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 45000000));
    TEST_ASSERT_TRUE(fabs(run.battery.remainingAh() - at30) < 1e-9);
    run.at(60, 10);
    const double at60 = at30 + (8.0 + 5.0) / 240;  // 15 s each at 80% and 50%.
    TEST_ASSERT_TRUE(fabs(run.battery.remainingAh() - at60) < 1e-9);
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToFull() - (100 - at60) / 5) < 1e-9);

    run.at(90, -20);
    const double at90 = run.battery.remainingAh();
    run.at(120, -20);
    const double at120 = at90 - 40.0 / 120;  // 20 A at four times C/20, exponent 1.5.
    TEST_ASSERT_TRUE(fabs(run.battery.remainingAh() - at120) < 1e-9);
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToReserve() - (at120 - 50) / 40) < 1e-9);
    request.peukertThousandths = 1000;
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 135000000));
    run.at(150, -20);
    const double at150 = at120 - (40.0 + 20.0) / 240;
    TEST_ASSERT_TRUE(fabs(run.battery.remainingAh() - at150) < 1e-9);
    TEST_ASSERT_TRUE(fabs(run.battery.hoursToReserve() - (at150 - 50) / 20) < 1e-9);
    TEST_ASSERT_FALSE(run.battery.hasGap());
}

static void test_legacy_settings_preserve_overrides_until_profile_change() {
    BatteryEstimate bank;
    TEST_ASSERT_TRUE(bank.applySettings(customRates(), 0));
    for (uint8_t version : {5, 6}) {
        auto legacy = detection;
        legacy.version = version;
        legacy.chargePercent100 = BatteryEstimate::keepCharge;
        TEST_ASSERT_TRUE(bank.applySettings(legacy, 1));
        TEST_ASSERT_EQUAL_UINT(1, fixture::writes);  // Matching legacy write is a no-op.
        TEST_ASSERT_EQUAL_UINT16(8000, bank.settings().chargeEfficiencyHundredths);
        TEST_ASSERT_EQUAL_UINT16(1500, bank.settings().peukertThousandths);
    }
    TEST_ASSERT_TRUE(bank.initialize("agm", 150, 60, 2));
    TEST_ASSERT_EQUAL_UINT16(8000, bank.settings().chargeEfficiencyHundredths);
    auto change = detection;
    change.profile = 2;
    TEST_ASSERT_TRUE(bank.applySettings(change, 3));
    TEST_ASSERT_EQUAL_UINT16(9800, bank.settings().chargeEfficiencyHundredths);
    TEST_ASSERT_EQUAL_UINT16(1010, bank.settings().peukertThousandths);
    TEST_ASSERT_TRUE(bank.initialize("flooded", 100, 20, 4));
    TEST_ASSERT_EQUAL_UINT16(9500, bank.settings().chargeEfficiencyHundredths);
    TEST_ASSERT_EQUAL_UINT16(1250, bank.settings().peukertThousandths);
}

static void test_v7_checkpoint_migrates_and_sleep_requires_matching_rates() {
    struct PreviousState {
        double capacity, remaining;
        uint32_t profile;
        double reserve;
        struct { uint16_t mv; uint32_t ma; uint16_t seconds; } criteria;
        fixture::VoltageLimits volts;
        uint8_t warning;
        fixture::ChargeLimits charge;
        uint8_t lowCharge;
        MonitorTiming timing;
        uint8_t source;
    } old{100, 22.1234, 1, 0.4, {14400, 4000, 180}, {11300, 14900, 150, 60}, 1,
          {2000, 500}, 1, {240, 120}, 2};
    fixture::Preferences storage;
    TEST_ASSERT_TRUE(storage.begin("battmon", false));
    auto waiting = old;
    waiting.source = 1;
    waiting.profile = 2;
    waiting.remaining = 0;
    waiting.lowCharge = 0;
    TEST_ASSERT_EQUAL(sizeof(waiting), storage.putBytes("battery-est-v7", &waiting, sizeof(waiting)));
    BatteryEstimate pending;
    pending.restore();
    TEST_ASSERT_TRUE(pending.pending());
    TEST_ASSERT_EQUAL_UINT16(9800, pending.settings().chargeEfficiencyHundredths);
    TEST_ASSERT_EQUAL_UINT16(1010, pending.settings().peukertThousandths);
    TEST_ASSERT_EQUAL(sizeof(old), storage.putBytes("battery-est-v7", &old, sizeof(old)));
    BatteryEstimate bank;
    bank.restore();
    TEST_ASSERT_TRUE(bank.voltageEstimate());
    TEST_ASSERT_TRUE(bank.lowChargeWarning());
    TEST_ASSERT_TRUE(bank.remainingAh() == old.remaining);
    TEST_ASSERT_EQUAL_UINT16(9500, bank.settings().chargeEfficiencyHundredths);
    TEST_ASSERT_EQUAL_UINT16(1250, bank.settings().peukertThousandths);
    BatteryEstimate::SleepState before{}, after{};
    TEST_ASSERT_TRUE(bank.prepareSleep(before, 1));
    auto edit = bank.settings();
    edit.chargePercent100 = BatteryEstimate::keepCharge;
    edit.peukertThousandths = 1175;
    edit.chargeEfficiencyHundredths = 9142;
    TEST_ASSERT_TRUE(bank.applySettings(edit, 2));
    TEST_ASSERT_TRUE(storage.isKey("battery-est-v8"));
    TEST_ASSERT_TRUE(bank.prepareSleep(after, 3));
    BatteryEstimate wake;
    wake.restore();
    TEST_ASSERT_FALSE(wake.resumeSleep(before, 4));
    TEST_ASSERT_TRUE(wake.resumeSleep(after, 4));
    TEST_ASSERT_TRUE(wake.remainingAh() == old.remaining);
    TEST_ASSERT_TRUE(wake.voltageEstimate());
    TEST_ASSERT_TRUE(wake.lowChargeWarning());
    TEST_ASSERT_TRUE(wake.timing() == old.timing);
    TEST_ASSERT_EQUAL_UINT8(1, wake.voltageWarning());
    TEST_ASSERT_EQUAL_UINT16(9142, wake.settings().chargeEfficiencyHundredths);
    TEST_ASSERT_EQUAL_UINT16(1175, wake.settings().peukertThousandths);
}

static void test_pending_bank_keeps_factors_through_sync_and_rested_setup() {
    auto edit = customRates();
    edit.chargePercent100 = BatteryEstimate::waitForFull;
    BatteryEstimate bank;
    TEST_ASSERT_TRUE(bank.applySettings(edit, 0));
    edit.chargePercent100 = BatteryEstimate::keepCharge;
    edit.chargeEfficiencyHundredths = 9375;
    TEST_ASSERT_TRUE(bank.applySettings(edit, 1));
    Samples run;
    run.battery.restore();
    TEST_ASSERT_TRUE(run.battery.pending());
    run.at(0);
    run.at(30);
    run.at(60);
    TEST_ASSERT_TRUE(run.battery.percent() == 100);
    TEST_ASSERT_EQUAL_UINT16(9375, run.battery.settings().chargeEfficiencyHundredths);
    edit.chargePercent100 = BatteryEstimate::restedCharge;
    TEST_ASSERT_FALSE(run.battery.applySettings(edit, 61000000));
    TEST_ASSERT_TRUE(run.battery.applySettings(edit, 62000000, 42.25));
    BatteryEstimate reboot;
    reboot.restore();
    TEST_ASSERT_TRUE(reboot.voltageEstimate());
    TEST_ASSERT_EQUAL_UINT16(BatteryEstimate::voltageFlag | 4225, reboot.settings().chargePercent100);
    TEST_ASSERT_EQUAL_UINT16(9375, reboot.settings().chargeEfficiencyHundredths);
    TEST_ASSERT_EQUAL_UINT16(1500, reboot.settings().peukertThousandths);
}

static void test_calibration_starts_fresh_measurement_and_detection_windows() {
    Samples run;
    TEST_ASSERT_TRUE(run.battery.applySettings(customRates(), 0));
    run.at(0, 1);
    run.at(30, 1);
    run.battery.sampleVoltage(15, false, 0);
    run.battery.sampleVoltage(15, true, 30000000);
    const double before = run.battery.remainingAh();
    run.battery.calibrationChanged(31000000);
    TEST_ASSERT_TRUE(run.battery.hasGap());
    TEST_ASSERT_FALSE(run.battery.needsFastPoll());
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    run.at(60, 1);
    TEST_ASSERT_TRUE(run.battery.remainingAh() == before);
    run.battery.sampleVoltage(15, true, 60000000);
    TEST_ASSERT_EQUAL_UINT8(0, run.battery.voltageWarning());
    run.at(90, 1);
    TEST_ASSERT_TRUE(run.battery.percent() < 100);
    run.at(120, 1);
    run.battery.sampleVoltage(15, true, 120000000);
    TEST_ASSERT_TRUE(run.battery.percent() == 100);
    TEST_ASSERT_FALSE(run.battery.hasGap());
    run.battery.calibrationChanged(121000000);
    TEST_ASSERT_EQUAL_UINT8(2, run.battery.voltageWarning());
}

static void runOverrideTests() {
    RUN_TEST(test_override_wire_format_and_atomic_validation);
    RUN_TEST(test_rate_edits_split_measured_intervals_and_update_projections);
    RUN_TEST(test_legacy_settings_preserve_overrides_until_profile_change);
    RUN_TEST(test_v7_checkpoint_migrates_and_sleep_requires_matching_rates);
    RUN_TEST(test_pending_bank_keeps_factors_through_sync_and_rested_setup);
    RUN_TEST(test_calibration_starts_fresh_measurement_and_detection_windows);
}
