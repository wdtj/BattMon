#pragma once

static void test_sleep_checkpoints_changed_charge_and_keeps_runtime_history() {
    Samples run;
    TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
    run.at(0, -1);
    run.at(30, -1);
    const double beforeSleep = run.battery.remainingAh();
    BatteryEstimate::SleepState rtc{};
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(run.battery.prepareSleep(rtc, 31000000));
    fixture::failWrites = false;
    TEST_ASSERT_TRUE(run.battery.prepareSleep(rtc, 32000000));
    TEST_ASSERT_TRUE(run.battery.prepareSleep(rtc, 33000000));
    TEST_ASSERT_EQUAL_UINT(2, fixture::writes);  // Initial setup, then one changed checkpoint.

    BatteryEstimate wake;
    wake.restore();
    TEST_ASSERT_TRUE(wake.remainingAh() == beforeSleep);
    TEST_ASSERT_TRUE(wake.hasGap());  // A normal reboot has no RTC continuity.
    TEST_ASSERT_TRUE(isnan(wake.hoursToReserve()));
    TEST_ASSERT_TRUE(wake.resumeSleep(rtc, 60000000));
    TEST_ASSERT_FALSE(wake.hasGap());
    TEST_ASSERT_TRUE(wake.hoursToReserve() == run.battery.hoursToReserve());
    wake.update(-1, -3, 30000000, true, 12, 60000000);
    run.at(60, -3, 12);  // Same interval with no sleep.
    TEST_ASSERT_TRUE(wake.remainingAh() == run.battery.remainingAh());
    TEST_ASSERT_TRUE(wake.hoursToReserve() == run.battery.hoursToReserve());
    TEST_ASSERT_EQUAL_UINT(2, fixture::writes);
}

static void test_sleep_preserves_estimate_source_averaging_and_prior_gaps() {
    Samples run;
    auto start = detection;
    start.version = 6;
    start.chargePercent100 = BatteryEstimate::restedCharge;
    TEST_ASSERT_TRUE(run.battery.applySettings(start, 0, 50));
    run.at(0, NAN);
    run.at(30, 8);
    run.at(60, 6);
    BatteryEstimate::SleepState rtc{};
    TEST_ASSERT_TRUE(run.battery.prepareSleep(rtc, 61000000));
    BatteryEstimate wake;
    wake.restore();
    TEST_ASSERT_TRUE(wake.resumeSleep(rtc, 90000000));
    TEST_ASSERT_TRUE(wake.voltageEstimate());
    TEST_ASSERT_TRUE(wake.hasGap());
    TEST_ASSERT_TRUE(wake.hoursToFull() == run.battery.hoursToFull());
    wake.update(6, 5, 30000000, true, 14, 90000000);
    run.at(90, 5, 14);
    TEST_ASSERT_TRUE(wake.hoursToFull() == run.battery.hoursToFull());
}

static void test_pending_full_detection_spans_sleep_and_syncs_only_once() {
    BatteryEstimate bank;
    auto start = detection;
    start.version = 6;
    start.chargePercent100 = BatteryEstimate::waitForFull;
    TEST_ASSERT_TRUE(bank.applySettings(start, 0));
    bank.update(NAN, 1, 0, false, 14.5f, 0);
    for (int64_t now = 30000000; now <= 180000000; now += 30000000) {
        BatteryEstimate::SleepState rtc{};
        TEST_ASSERT_TRUE(bank.prepareSleep(rtc, now - 25000000));
        BatteryEstimate wake;
        wake.restore();
        TEST_ASSERT_TRUE(wake.resumeSleep(rtc, now));
        wake.update(1, 1, 30000000, true, 14.5f, now);
        if (now < 60000000) {
            TEST_ASSERT_TRUE(wake.pending());
            TEST_ASSERT_TRUE(wake.needsFastPoll());
            TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
        } else {
            TEST_ASSERT_TRUE(wake.percent() == 100);
            TEST_ASSERT_FALSE(wake.hasGap());
            TEST_ASSERT_FALSE(wake.needsFastPoll());
            TEST_ASSERT_EQUAL_UINT(2, fixture::writes);
        }
        bank = wake;
    }
}

static void test_sleep_preserves_voltage_detection_and_retries_dirty_warnings() {
    BatteryEstimate bank;
    bank.sampleVoltage(11, false, 0);
    bank.sampleVoltage(11, true, 30000000);
    BatteryEstimate::SleepState rtc{};
    TEST_ASSERT_TRUE(bank.prepareSleep(rtc, 31000000));
    TEST_ASSERT_EQUAL_UINT(0, fixture::writes);  // Still unconfigured.
    BatteryEstimate wake;
    wake.restore();
    TEST_ASSERT_TRUE(wake.resumeSleep(rtc, 60000000));
    fixture::failWrites = true;
    wake.sampleVoltage(11, true, 60000000);
    TEST_ASSERT_EQUAL_UINT8(1, wake.voltageWarning());
    TEST_ASSERT_FALSE(wake.prepareSleep(rtc, 61000000));
    fixture::failWrites = false;
    TEST_ASSERT_TRUE(wake.prepareSleep(rtc, 62000000));
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
    BatteryEstimate next;
    next.restore();
    TEST_ASSERT_TRUE(next.resumeSleep(rtc, 90000000));
    TEST_ASSERT_EQUAL_UINT8(1, next.voltageWarning());
    next.sampleVoltage(12, true, 90000000);
    TEST_ASSERT_EQUAL_UINT8(0, next.voltageWarning());
}

static void test_sleep_requires_matching_flash_record_and_clock() {
    Samples run;
    TEST_ASSERT_TRUE(run.battery.applySettings(detection, 0));
    run.at(0);
    run.at(30);
    BatteryEstimate::SleepState rtc{};
    TEST_ASSERT_TRUE(run.battery.prepareSleep(rtc, 31000000));
    BatteryEstimate restart;
    restart.restore();
    TEST_ASSERT_FALSE(restart.resumeSleep(rtc, 1000));
    TEST_ASSERT_TRUE(restart.hasGap());
    TEST_ASSERT_FALSE(restart.needsFastPoll());

    auto changed = detection;
    changed.chargePercent100 = BatteryEstimate::keepCharge;
    changed.detectionSeconds = 30;
    TEST_ASSERT_TRUE(run.battery.applySettings(changed, 32000000));
    BatteryEstimate stale;
    stale.restore();
    TEST_ASSERT_FALSE(stale.resumeSleep(rtc, 60000000));
    TEST_ASSERT_TRUE(stale.hasGap());
    TEST_ASSERT_FALSE(stale.needsFastPoll());
    TEST_ASSERT_EQUAL_UINT16(30, stale.settings().detectionSeconds);

    fixture::records.clear();
    BatteryEstimate erased;
    erased.restore();
    TEST_ASSERT_FALSE(erased.resumeSleep(rtc, 60000000));
    TEST_ASSERT_FALSE(erased.configured());
}

static void runEstimateSleepTests() {
    RUN_TEST(test_sleep_checkpoints_changed_charge_and_keeps_runtime_history);
    RUN_TEST(test_sleep_preserves_estimate_source_averaging_and_prior_gaps);
    RUN_TEST(test_pending_full_detection_spans_sleep_and_syncs_only_once);
    RUN_TEST(test_sleep_preserves_voltage_detection_and_retries_dirty_warnings);
    RUN_TEST(test_sleep_requires_matching_flash_record_and_clock);
}
