#pragma once

#include "../../src/Calibration.h"

namespace calibrationTest {
// Alternate between adjacent counts to model the half-count means in the bench data.
static unsigned samples;
static float zero() { return 11925 + (samples++ & 1); }
static float discharge() { return 11955; }
static float charging() { return 11895 + (samples++ & 1); }
static float badSupply() { return ++samples == 16 ? NAN : 11925; }
static float unstable() { return ++samples == 12 ? 11932 : 11925; }
static float wrongChannel() { return 8600; }

static void test_two_point_calibration_stays_local_until_saved() {
    fixture::Preferences store;
    TEST_ASSERT_TRUE(store.begin("battmon", false));
    CurrentCalibration active = benchCalibration;
    CalibrationSession session;
    TEST_ASSERT_FALSE(session.captureGain(-1, discharge, 0));
    samples = 0;
    TEST_ASSERT_TRUE(session.captureZero(zero, 1));
    TEST_ASSERT_EQUAL_UINT(16, samples);
    TEST_ASSERT_FALSE(session.apply(store, active, 2));
    TEST_ASSERT_TRUE(session.captureGain(-1, discharge, 3));
    TEST_ASSERT_TRUE(session.ready());
    TEST_ASSERT_EQUAL_FLOAT(11925.5f, session.preview().zeroCounts);
    TEST_ASSERT_EQUAL_FLOAT(29.5f, session.preview().countsPerAmp);
    TEST_ASSERT_EQUAL_MEMORY(&benchCalibration, &active, sizeof(active));
    TEST_ASSERT_EQUAL_UINT(0, fixture::writes);
    TEST_ASSERT_TRUE(session.apply(store, active, 4));
    TEST_ASSERT_FALSE(session.active());
    TEST_ASSERT_FALSE(session.apply(store, active, 5));
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
    CurrentCalibration restored{};
    TEST_ASSERT_TRUE(restored.load(store));
    TEST_ASSERT_EQUAL_MEMORY(&active, &restored, sizeof(active));
    TEST_ASSERT_EQUAL_FLOAT(-1, restored.amperes(11955));
    TEST_ASSERT_EQUAL_FLOAT(0, restored.amperes(11925.5f));
    TEST_ASSERT_EQUAL_FLOAT(1, restored.amperes(11896));
    TEST_ASSERT_TRUE(isnan(restored.amperes(NAN)));
}

static void test_invalid_or_unstable_captures_discard_stale_trials() {
    CalibrationSession session;
    samples = 0;
    TEST_ASSERT_FALSE(session.captureZero(badSupply, 0));
    samples = 0;
    TEST_ASSERT_FALSE(session.captureZero(unstable, 1));
    TEST_ASSERT_FALSE(session.captureZero(wrongChannel, 2));
    TEST_ASSERT_TRUE(session.captureZero(zero, 3));
    TEST_ASSERT_TRUE(session.captureGain(1.001f, charging, 4));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 29.970f, session.preview().countsPerAmp);
    TEST_ASSERT_FALSE(session.captureGain(1, discharge, 5)); // Wrong sign.
    TEST_ASSERT_FALSE(session.ready());
    for (float reference : {NAN, INFINITY, 0.0f, -0.99f, 100.1f, -10.0f}) {
        TEST_ASSERT_FALSE(session.captureGain(reference, discharge, 6));
    }
    samples = 0;
    TEST_ASSERT_FALSE(session.captureGain(-1, badSupply, 7));
    TEST_ASSERT_TRUE(session.captureGain(-1, discharge, 8));
    TEST_ASSERT_FALSE(session.captureZero(wrongChannel, 9));
    TEST_ASSERT_FALSE(session.active());
    TEST_ASSERT_EQUAL_UINT(0, fixture::writes);
}

static void test_expiry_abort_and_failed_save_preserve_flash_and_live_values() {
    fixture::Preferences store;
    TEST_ASSERT_TRUE(store.begin("battmon", false));
    CurrentCalibration active = benchCalibration;
    TEST_ASSERT_TRUE(active.save(store));
    CalibrationSession session;
    TEST_ASSERT_TRUE(session.captureZero(zero, 0));
    TEST_ASSERT_FALSE(session.captureGain(-1, discharge, 300000000));
    TEST_ASSERT_FALSE(session.active());
    TEST_ASSERT_TRUE(session.captureZero(zero, 400000000));
    TEST_ASSERT_TRUE(session.captureGain(-1, discharge, 400000001));
    TEST_ASSERT_FALSE(session.apply(store, active, 700000001));
    TEST_ASSERT_TRUE(session.captureZero(zero, 800000000));
    TEST_ASSERT_TRUE(session.captureGain(-1, discharge, 800000001));
    session.abort();
    TEST_ASSERT_FALSE(session.apply(store, active, 800000002));
    TEST_ASSERT_TRUE(session.captureZero(zero, 900000000));
    TEST_ASSERT_TRUE(session.captureGain(-1, discharge, 900000001));
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(session.apply(store, active, 900000002));
    CurrentCalibration reboot{};
    TEST_ASSERT_TRUE(reboot.load(store));
    TEST_ASSERT_EQUAL_MEMORY(&benchCalibration, &reboot, sizeof(reboot));
    TEST_ASSERT_EQUAL_MEMORY(&benchCalibration, &active, sizeof(active));
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
    fixture::failWrites = false;
    TEST_ASSERT_TRUE(session.apply(store, active, 900000003));
    TEST_ASSERT_EQUAL_FLOAT(29.5f, active.countsPerAmp);
}

static void test_malformed_calibration_cannot_replace_bench_fit() {
    fixture::Preferences store;
    TEST_ASSERT_TRUE(store.begin("battmon", false));
    CurrentCalibration bad{11925, NAN}, active = benchCalibration;
    TEST_ASSERT_FALSE(bad.save(store));
    store.putBytes("current-cal-v1", &bad, sizeof(bad));
    TEST_ASSERT_FALSE(active.load(store));
    store.putBytes("current-cal-v1", &benchCalibration, sizeof(float));
    TEST_ASSERT_FALSE(active.load(store));
    TEST_ASSERT_EQUAL_MEMORY(&benchCalibration, &active, sizeof(active));
}

static void test_reference_input_and_hall_validity() {
    TEST_ASSERT_TRUE(validHallSample(4.75f, 1));
    TEST_ASSERT_TRUE(validHallSample(5.25f, 2));
    TEST_ASSERT_FALSE(validHallSample(4.749f, 1.5f));
    TEST_ASSERT_FALSE(validHallSample(5.251f, 1.5f));
    TEST_ASSERT_FALSE(validHallSample(5, NAN));
    TEST_ASSERT_FALSE(validHallSample(5, 0.99f));
    TEST_ASSERT_FALSE(validHallSample(5, 2.01f));
    for (const char* text : {"", "-", ".", "NaN", "inf", "1.2.3", "1 A", "3 extra", "0x10", "1e9"}) {
        TEST_ASSERT_TRUE(isnan(calibrationReference(text)));
    }
    TEST_ASSERT_EQUAL_FLOAT(-1.0f, calibrationReference("-1.000"));
    TEST_ASSERT_EQUAL_FLOAT(1.001f, calibrationReference("+1.001"));
    TEST_ASSERT_EQUAL_FLOAT(12.8f, calibrationReference("12.80"));
}
}  // namespace calibrationTest

static void runCalibrationTests() {
    using namespace calibrationTest;
    RUN_TEST(test_two_point_calibration_stays_local_until_saved);
    RUN_TEST(test_invalid_or_unstable_captures_discard_stale_trials);
    RUN_TEST(test_expiry_abort_and_failed_save_preserve_flash_and_live_values);
    RUN_TEST(test_malformed_calibration_cannot_replace_bench_fit);
    RUN_TEST(test_reference_input_and_hall_validity);
}
