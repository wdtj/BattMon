#pragma once

#include "../../src/MonitorClock.h"
#include "../../src/ChargeIntegrator.h"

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

// Start at the beginning of a five-minute report interval after stable idle.
static PollSchedule idleReports(int64_t& now) {
    PollSchedule polls;
    now = 0;
    for (int i = 0; i < 6; ++i) {
        polls.schedule(now, 0, false, 300, false);
        if (i < 5) now += polls.remainingUs(now);
    }
    return polls;
}

static void test_idle_checks_preserve_radio_deadline_across_timer_wakes() {
    int64_t now;
    auto polls = idleReports(now);
    const int64_t deadline = now + 300000000;
    for (int i = 1; i <= 10; ++i) {
        // Include startup time at each intermediate wake. The final timer
        // uses the remaining time, so startup delays don't drift the report.
        const int64_t wait = polls.sampleRemainingUs(now);
        TEST_ASSERT_TRUE(wait > 0 && wait <= 30000000);
        now += wait + 250000;
        PollSchedule restored;
        memcpy(&restored, &polls, sizeof(restored));
        const auto plan = restored.afterSample(now, 0, false, 300, false, false);
        TEST_ASSERT_EQUAL(i == 10, plan.publish);
        TEST_ASSERT_EQUAL(300, plan.seconds);
        if (i < 10) TEST_ASSERT_TRUE(restored.remainingUs(now) == deadline - now);
        polls = restored;
    }
    TEST_ASSERT_TRUE(now == deadline + 250000);
}

static void test_default_and_partial_intervals_do_not_duplicate_samples() {
    PollSchedule fixed;
    for (int64_t now = 0; now <= 300000000; now += 30000000) {
        TEST_ASSERT_TRUE(fixed.afterSample(now, 0, false, 30, false, false).publish);
        TEST_ASSERT_TRUE(fixed.sampleRemainingUs(now) == 30000000);
    }

    PollSchedule partial;
    for (int64_t now : {0, 30000000, 60000000}) {
        partial.afterSample(now, 0, false, 45, false, false);
    }
    TEST_ASSERT_FALSE(partial.afterSample(90000000, 0, false, 45, false, false).publish);
    TEST_ASSERT_TRUE(partial.sampleRemainingUs(90000000) == 15000000);
    TEST_ASSERT_TRUE(partial.afterSample(105000000, 0, false, 45, false, false).publish);
}

static void test_intermediate_checks_promote_activity_faults_and_user_actions() {
    int64_t start;
    const auto idle = idleReports(start);
    const int64_t check = start + 30000000;
    for (float amps : {0.20f, -0.20f, NAN}) {
        auto polls = idle;
        const auto plan = polls.afterSample(check, amps, false, 300, false, false);
        TEST_ASSERT_TRUE(plan.publish);
        TEST_ASSERT_EQUAL(30, plan.seconds);
        TEST_ASSERT_TRUE(polls.due(check + 30000000));
    }
    auto polls = idle;
    TEST_ASSERT_TRUE(polls.afterSample(check, 0, true, 300, false, false).publish);
    TEST_ASSERT_TRUE(polls.due(check + 30000000));
    polls = idle;
    TEST_ASSERT_TRUE(polls.afterSample(start + 1000000, 0, false, 300, false, true).publish);
    TEST_ASSERT_TRUE(polls.due(start + 300000000));
    TEST_ASSERT_TRUE(polls.afterSample(check, 0, false, 30, true, false).publish);
    TEST_ASSERT_TRUE(polls.due(check + 30000000));
}

static void test_missed_intermediate_check_does_not_bridge_the_gap() {
    int64_t start;
    auto polls = idleReports(start);
    BatteryEstimate bank;
    TEST_ASSERT_TRUE(bank.applySettings(detection, 0));
    ChargeIntegrator counter;
    counter.integrate(bank, 0, 13, start, false);
    const int64_t late = start + 45000001;
    TEST_ASSERT_FALSE(polls.sampleMissed(late - 1));
    TEST_ASSERT_TRUE(polls.sampleMissed(late));
    counter.integrate(bank, -1, 13, late, polls.sampleMissed(late));
    TEST_ASSERT_TRUE(counter.gap && bank.hasGap());
    TEST_ASSERT_TRUE(counter.netAmpHours == 0);
    TEST_ASSERT_TRUE(polls.afterSample(late, 0, false, 300, false, false).publish);
    TEST_ASSERT_TRUE(polls.due(late + 30000000));
}

static void test_bench_pulses_count_in_both_estimate_and_raw_counter() {
    // Replay the 1 A bench load wholly between reports, then switch on
    // just before or just after the measurement at t = 240 seconds.
    for (int firstLoaded : {90, 240, 270}) {
        int64_t start;
        auto polls = idleReports(start);
        BatteryEstimate bank;
        auto settings = detection;
        settings.version = 7;
        settings.peukertThousandths = 1000;
        settings.chargeEfficiencyHundredths = 10000;
        settings.timing.maxPollSeconds = 300;
        TEST_ASSERT_TRUE(bank.applySettings(settings, 0));
        ChargeIntegrator counter;
        counter.integrate(bank, 0, 13, start, false);
        const double initial = bank.remainingAh();
        int64_t now = start;
        for (int step = 1; step <= 10; ++step) {
            now += polls.sampleRemainingUs(now);
            TEST_ASSERT_TRUE(now == start + step * 30000000LL);
            const int t = step * 30;
            const float amps = t >= firstLoaded && t < firstLoaded + 120 ? -1 : 0;
            counter.integrate(bank, amps, 13, now, polls.sampleMissed(now));
            const auto plan = polls.afterSample(now, amps, bank.needsFastPoll(), 300, false, false);
            if (t == firstLoaded) TEST_ASSERT_TRUE(plan.publish && plan.seconds == 30);
        }
        // The unresolved rising edge contributes half of a 30 s interval.
        const double expected = (firstLoaded == 90 ? 120.0 : 300 - firstLoaded + 15) / 3600;
        TEST_ASSERT_TRUE(fabs(counter.netAmpHours + expected) < 1e-8);
        TEST_ASSERT_TRUE(fabs(initial - bank.remainingAh() - expected) < 1e-8);
        TEST_ASSERT_FALSE(counter.gap || bank.hasGap());
    }
}

static void runMonitorSleepTests() {
    RUN_TEST(test_idle_checks_preserve_radio_deadline_across_timer_wakes);
    RUN_TEST(test_default_and_partial_intervals_do_not_duplicate_samples);
    RUN_TEST(test_intermediate_checks_promote_activity_faults_and_user_actions);
    RUN_TEST(test_missed_intermediate_check_does_not_bridge_the_gap);
    RUN_TEST(test_bench_pulses_count_in_both_estimate_and_raw_counter);
    RUN_TEST(test_clock_bridges_elapsed_rtc_ticks_and_rejects_bad_wakes);
    RUN_TEST(test_timer_uses_remaining_time_and_preserves_adaptive_history);
    RUN_TEST(test_active_current_after_long_sleep_restarts_idle_qualification);
    RUN_TEST(test_idle_drift_across_wakes_resets_the_stable_run);
    RUN_TEST(test_early_button_refresh_cannot_extend_or_postpone_poll);
}
