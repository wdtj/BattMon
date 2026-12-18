#pragma once

static void test_pending_configuration_survives_restart_and_failed_full_save() {
    Samples run;
    auto request = detection;
    request.version = 6;
    request.profile = 2;
    request.chargePercent100 = 0xfffe;
    request.timing = {180, 90};
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 0));
    run.at(0, -1);
    run.at(30, -1);
    TEST_ASSERT_TRUE(run.battery.pending());
    TEST_ASSERT_FALSE(run.battery.available());
    TEST_ASSERT_FALSE(run.battery.lowChargeWarning());
    TEST_ASSERT_FALSE(run.battery.reserveReached());
    TEST_ASSERT_TRUE(isnan(run.battery.percent()));
    TEST_ASSERT_TRUE(isnan(run.battery.remainingAh()));
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToReserve()));
    run.at(60, NAN);
    run.at(90);
    run.at(120);
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    TEST_ASSERT_TRUE(run.battery.needsFastPoll());
    TEST_ASSERT_FALSE(run.battery.hasGap());

    Samples reboot;
    reboot.battery.restore();
    const auto restored = reboot.battery.settings();
    // A legacy v6 request selects the LiFePO4 defaults on first setup.
    request.version = 7;
    request.chargeEfficiencyHundredths = 9800;
    request.peukertThousandths = 1010;
    TEST_ASSERT_EQUAL_MEMORY(&request, &restored, sizeof(request));
    TEST_ASSERT_TRUE(reboot.battery.pending());
    TEST_ASSERT_FALSE(reboot.battery.hasGap());
    reboot.at(0);
    reboot.at(30);
    TEST_ASSERT_TRUE(reboot.battery.pending());
    // A missed poll breaks the window, even before an estimate exists.
    reboot.at(90);
    reboot.at(120);
    TEST_ASSERT_TRUE(reboot.battery.pending());
    fixture::failWrites = true;
    reboot.at(150);
    TEST_ASSERT_TRUE(reboot.battery.pending());
    fixture::failWrites = false;
    reboot.at(180);
    TEST_ASSERT_TRUE(reboot.battery.available());
    TEST_ASSERT_FALSE(reboot.battery.pending());
    TEST_ASSERT_TRUE(reboot.battery.percent() == 100);
    TEST_ASSERT_TRUE(reboot.battery.hoursToFull() == 0);
    BatteryEstimate saved;
    saved.restore();
    TEST_ASSERT_EQUAL_UINT16(10000, saved.settings().chargePercent100);
    TEST_ASSERT_FALSE(saved.voltageEstimate());
}

static void test_replacing_identical_bank_discards_charge_and_detection_history() {
    Samples run;
    auto request = detection;
    request.version = 6;
    request.chargePercent100 = 1000;
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 0));
    run.at(0);
    run.at(30);
    TEST_ASSERT_TRUE(run.battery.lowChargeWarning());
    request.chargePercent100 = 0xfffe;
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 31000000));
    TEST_ASSERT_FALSE(run.battery.lowChargeWarning());
    TEST_ASSERT_TRUE(isnan(run.battery.hoursToFull()));
    run.at(60);
    TEST_ASSERT_TRUE(run.battery.pending());
    // An unrelated edit keeps the new detection window intact.
    request.chargePercent100 = 0xffff;
    request.reservePercent100 = 4000;
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 61000000));
    run.battery.sampleVoltage(15, false, 60000000);
    run.at(90);
    TEST_ASSERT_TRUE(run.battery.pending());
    run.battery.sampleVoltage(15, true, 120000000);
    TEST_ASSERT_EQUAL_UINT8(2, run.battery.voltageWarning());
    BatteryEstimate restored;
    restored.restore();
    TEST_ASSERT_TRUE(restored.pending());
    TEST_ASSERT_EQUAL_UINT8(2, restored.voltageWarning());
    TEST_ASSERT_EQUAL_UINT16(4000, restored.settings().reservePercent100);
    run.at(120);
    TEST_ASSERT_TRUE(run.battery.percent() == 100);
    TEST_ASSERT_EQUAL_UINT8(2, run.battery.voltageWarning());
}

static void test_voltage_baseline_tracks_current_and_retains_source_until_sync() {
    Samples run;
    auto request = detection;
    request.version = 6;
    request.chargePercent100 = 0xfffd;
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 0, 62.5));
    TEST_ASSERT_EQUAL_UINT16(0x4000 | 6250, run.battery.settings().chargePercent100);
    run.at(0, -1, 12.4f);
    run.at(30, -1, 12.4f);
    const double tracked = 62.5 - 1.0 / 120;
    TEST_ASSERT_TRUE(fabs(run.battery.remainingAh() - tracked) < 1e-9);
    request.chargePercent100 = 0xffff;
    request.reservePercent100 = 4200;
    TEST_ASSERT_TRUE(run.battery.applySettings(request, 31000000));
    Samples reboot;
    reboot.battery.restore();
    TEST_ASSERT_TRUE(reboot.battery.voltageEstimate());
    TEST_ASSERT_TRUE(reboot.battery.hasGap());
    TEST_ASSERT_TRUE(fabs(reboot.battery.remainingAh() - tracked) < 1e-9);
    TEST_ASSERT_EQUAL_UINT16(0x4000 | 6249, reboot.battery.settings().chargePercent100);
    reboot.at(0);
    reboot.at(30);
    TEST_ASSERT_TRUE(reboot.battery.voltageEstimate());
    reboot.at(60);
    TEST_ASSERT_FALSE(reboot.battery.voltageEstimate());
    TEST_ASSERT_FALSE(reboot.battery.hasGap());
    TEST_ASSERT_EQUAL_UINT16(10000, reboot.battery.settings().chargePercent100);

    request.profile = 0;
    request.chargePercent100 = 0xfffd;
    TEST_ASSERT_TRUE(reboot.battery.applySettings(request, 61000000, 10));
    TEST_ASSERT_TRUE(reboot.battery.voltageEstimate());
    TEST_ASSERT_TRUE(reboot.battery.lowChargeWarning());
    request.chargePercent100 = 5000;
    TEST_ASSERT_TRUE(reboot.battery.applySettings(request, 62000000));
    TEST_ASSERT_FALSE(reboot.battery.voltageEstimate());
    TEST_ASSERT_EQUAL_UINT16(5000, reboot.battery.settings().chargePercent100);
}

static void test_invalid_start_methods_leave_previous_checkpoint_intact() {
    BatteryEstimate bank;
    auto request = detection;
    TEST_ASSERT_TRUE(bank.applySettings(request, 0));  // Legacy v5 known charge.
    request.chargePercent100 = 0xfffe;
    TEST_ASSERT_FALSE(bank.applySettings(request, 1));
    request.chargePercent100 = 0xfffd;
    TEST_ASSERT_FALSE(bank.applySettings(request, 1, 50));
    request.version = 6;
    TEST_ASSERT_FALSE(bank.applySettings(request, 1));
    TEST_ASSERT_FALSE(bank.applySettings(request, 1, INFINITY));
    TEST_ASSERT_FALSE(bank.applySettings(request, 1, -1));
    TEST_ASSERT_FALSE(bank.applySettings(request, 1, 101));
    request.profile = 2;
    TEST_ASSERT_FALSE(bank.applySettings(request, 1, 50));
    request.profile = 1;
    request.chargePercent100 = 0x4000 | 5000;  // Read-only voltage flag.
    TEST_ASSERT_FALSE(bank.applySettings(request, 1));
    fixture::failWrites = true;
    request.chargePercent100 = 0xfffd;
    TEST_ASSERT_FALSE(bank.applySettings(request, 1, 50));
    request.chargePercent100 = 0xfffe;
    TEST_ASSERT_FALSE(bank.applySettings(request, 1));
    fixture::failWrites = false;
    TEST_ASSERT_EQUAL_UINT16(7000, bank.settings().chargePercent100);
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);

    TEST_ASSERT_TRUE(bank.applySettings(request, 2));
    request.chargedMillivolts = request.tailMilliamps = request.detectionSeconds = 0;
    TEST_ASSERT_FALSE(bank.applySettings(request, 3));
    request.chargePercent100 = 0xffff;
    TEST_ASSERT_FALSE(bank.applySettings(request, 3));
    BatteryEstimate reboot;
    reboot.restore();
    TEST_ASSERT_TRUE(reboot.pending());
    TEST_ASSERT_EQUAL_UINT16(60, reboot.settings().detectionSeconds);
}

static void test_v6_checkpoint_restores_tracked_charge_and_timing() {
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
    } old{100, 22, 1, 0.4, {14400, 4000, 180}, {11300, 14900, 150, 60}, 1,
          {2000, 500}, 1, {240, 120}};
    fixture::Preferences storage;
    TEST_ASSERT_TRUE(storage.begin("battmon", false));
    TEST_ASSERT_EQUAL(sizeof(old), storage.putBytes("battery-est-v6", &old, sizeof(old)));
    BatteryEstimate bank;
    bank.restore();
    TEST_ASSERT_TRUE(bank.available());
    TEST_ASSERT_FALSE(bank.voltageEstimate());
    TEST_ASSERT_TRUE(bank.hasGap());
    TEST_ASSERT_EQUAL_UINT16(2200, bank.settings().chargePercent100);
    TEST_ASSERT_TRUE(bank.timing() == old.timing);
    TEST_ASSERT_TRUE(bank.lowChargeWarning());
    TEST_ASSERT_EQUAL_UINT8(1, bank.voltageWarning());
    auto replacement = bank.settings();
    replacement.chargePercent100 = 0xfffe;
    TEST_ASSERT_TRUE(bank.applySettings(replacement, 1));
    BatteryEstimate reboot;
    reboot.restore();
    TEST_ASSERT_TRUE(reboot.pending());
    TEST_ASSERT_FALSE(reboot.lowChargeWarning());
    TEST_ASSERT_EQUAL_UINT8(1, reboot.voltageWarning());
}

static void runInitializationTests() {
    RUN_TEST(test_pending_configuration_survives_restart_and_failed_full_save);
    RUN_TEST(test_replacing_identical_bank_discards_charge_and_detection_history);
    RUN_TEST(test_voltage_baseline_tracks_current_and_retains_source_until_sync);
    RUN_TEST(test_invalid_start_methods_leave_previous_checkpoint_intact);
    RUN_TEST(test_v6_checkpoint_restores_tracked_charge_and_timing);
}
