#pragma once

#include "../../src/MonitorClock.h"

static void test_clock_bridges_elapsed_rtc_ticks_and_rejects_bad_wakes() {
    const uint64_t wrap = 1ULL << 48;
    const int64_t start = 82000000000LL;
    // Synthetic calibrated period of 6.25 us. Include boot latency and a wrap.
    SleepClock sleep{start, wrap - 1000, 25u << 17};
    int64_t now = 0;
    TEST_ASSERT_TRUE(sleep.resume(4040000 - 1000, now));
    TEST_ASSERT_TRUE(now == start + 25250000);
    TEST_ASSERT_FALSE(sleep.resume(sleep.entryTicks, now));
    TEST_ASSERT_FALSE(sleep.resume(sleep.entryTicks - 1, now));
    TEST_ASSERT_FALSE(sleep.resume(51000000 - 1000, now));
    sleep.periodQ19 = 0;
    TEST_ASSERT_FALSE(sleep.resume(1000, now));
}

static void test_timer_uses_remaining_time_and_preserves_adaptive_history() {
    PollSchedule polls;
    int64_t now = 0;
    for (int seconds : {30, 30, 60, 120, 240, 300, 300}) {
        TEST_ASSERT_EQUAL(seconds, polls.schedule(now, 0, false, 300, false));
        // Awake for five seconds, then shut down. Copy across the boot boundary.
        SleepClock sleep{now + 5000000, 100, 8u << 19};
        const int64_t duration = polls.remainingUs(sleep.entryUs);
        TEST_ASSERT_TRUE(duration == (seconds - 5) * 1000000LL);
        PollSchedule restored;
        memcpy(&restored, &polls, sizeof(restored));
        TEST_ASSERT_TRUE(sleep.resume(100 + duration / 8 + 25000, now));
        TEST_ASSERT_TRUE(restored.due(now));
        TEST_ASSERT_FALSE(restored.missed(now));
        TEST_ASSERT_TRUE(restored.remainingUs(now) == 0);
        polls = restored;
    }
    TEST_ASSERT_EQUAL(300, polls.schedule(now, 0, false, 300, false));
    TEST_ASSERT_TRUE(polls.missed(now + 315000001));
}

static void test_active_current_after_long_sleep_restarts_idle_qualification() {
    for (float sign : {-1.0f, 1.0f}) {
        // Crossing the active threshold matters even within the 0.05 A stability band.
        const float idle = sign * 0.18f;
        const float active = sign * 0.20f;
        PollSchedule polls;
        int64_t now = 0;
        for (int seconds : {30, 30, 60, 120, 240, 300}) {
            TEST_ASSERT_EQUAL(seconds, polls.schedule(now, idle, false, 300, false));
            now += seconds * 1000000LL;
        }
        PollSchedule restored;
        memcpy(&restored, &polls, sizeof(restored));
        TEST_ASSERT_TRUE(restored.due(now));
        TEST_ASSERT_FALSE(restored.missed(now));
        for (int i = 0; i < 2; ++i) {
            TEST_ASSERT_EQUAL(30, restored.schedule(now, active, false, 300, false));
            TEST_ASSERT_TRUE(restored.remainingUs(now) == 30000000);
            now += 30000000;
        }
        for (int seconds : {30, 30, 60}) {
            TEST_ASSERT_EQUAL(seconds, restored.schedule(now, idle, false, 300, false));
            now += seconds * 1000000LL;
        }
    }
}

static void test_idle_drift_across_wakes_resets_the_stable_run() {
    PollSchedule polls;
    polls.schedule(0, 0.00f, false, 300, false);
    polls.schedule(30000000, 0.04f, false, 300, false);
    PollSchedule restored;
    memcpy(&restored, &polls, sizeof(restored));
    // Each step is small, but the whole run spans 0.08 A.
    TEST_ASSERT_EQUAL(30, restored.schedule(60000000, 0.08f, false, 300, false));
    TEST_ASSERT_EQUAL(30, restored.schedule(90000000, 0.08f, false, 300, false));
    TEST_ASSERT_EQUAL(60, restored.schedule(120000000, 0.08f, false, 300, false));
}

static void test_early_button_refresh_cannot_extend_or_postpone_poll() {
    PollSchedule polls;
    polls.schedule(0, 0, false, 300, false);
    for (int t : {5, 10, 20, 30}) {
        TEST_ASSERT_EQUAL(30, polls.schedule(t * 1000000LL, 0, false, 300, false));
    }
    TEST_ASSERT_TRUE(polls.due(60000000));
    TEST_ASSERT_EQUAL(60, polls.schedule(60000000, 0, false, 300, false));
    TEST_ASSERT_EQUAL(60, polls.schedule(68000000, 0, false, 300, false));
    TEST_ASSERT_TRUE(polls.remainingUs(68000000) == 52000000);
    // A load on button wake must bring the next sample forward.
    TEST_ASSERT_EQUAL(30, polls.schedule(69000000, -2, false, 300, false));
    TEST_ASSERT_TRUE(polls.due(99000000));
}

static void runMonitorSleepTests() {
    RUN_TEST(test_clock_bridges_elapsed_rtc_ticks_and_rejects_bad_wakes);
    RUN_TEST(test_timer_uses_remaining_time_and_preserves_adaptive_history);
    RUN_TEST(test_active_current_after_long_sleep_restarts_idle_qualification);
    RUN_TEST(test_idle_drift_across_wakes_resets_the_stable_run);
    RUN_TEST(test_early_button_refresh_cannot_extend_or_postpone_poll);
}
