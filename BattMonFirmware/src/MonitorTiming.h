#pragma once

#include "ChargeDirection.h"

/// Settings v5 stores both durations in whole seconds.
struct MonitorTiming {
    uint16_t maxPollSeconds;
    uint16_t displaySeconds;

    bool valid() const {
        return maxPollSeconds >= 30 && maxPollSeconds <= 300 &&
               displaySeconds >= 5 && displaySeconds <= 3600;
    }

    bool operator==(const MonitorTiming& other) const {
        return maxPollSeconds == other.maxPollSeconds && displaySeconds == other.displaySeconds;
    }

    bool displayExpired(uint32_t nowMs, uint32_t lastActivityMs) const {
        return nowMs - lastActivityMs >= displaySeconds * 1000UL;
    }
};

constexpr MonitorTiming defaultTiming{30, 60};

/// Full reports can back off while idle. Charge integration and warning
/// checks still need an endpoint at least every 30 seconds, plus wake latency.
class PollSchedule {
public:
    struct ReportPlan {
        uint16_t seconds;
        bool publish;
    };

    bool due(int64_t nowUs) const { return nowUs >= deadlineUs; }

    int64_t remainingUs(int64_t nowUs) const {
        return due(nowUs) ? 0 : deadlineUs - nowUs;
    }

    // Compare with the deadline set by the *previous* sample. Even a long
    // planned interval is valid, but a late wake gets only 15 seconds of grace.
    bool missed(int64_t nowUs) const {
        return deadlineUs != 0 && nowUs > deadlineUs + 15000000LL;
    }

    int64_t sampleRemainingUs(int64_t nowUs) const {
        return nowUs >= sampleUs ? 0 : sampleUs - nowUs;
    }

    bool sampleMissed(int64_t nowUs) const {
        return sampleUs != 0 && nowUs > sampleUs + 15000000LL;
    }

    /// An idle check must not advance the regular poll or count as another
    /// qualification reading. Publish early on activity, invalid input, a
    /// warning, a missed sample or an explicit user action.
    ReportPlan afterSample(int64_t nowUs, float current, bool fastRequired,
                           uint16_t maximum, bool settingsChanged, bool buttonWake) {
        fastRequired = fastRequired || sampleMissed(nowUs);
        if (!due(nowUs) && !buttonWake && !settingsChanged && !fastRequired &&
            chargeDirection(current) == ChargeDirection::Idle) {
            scheduleSample(nowUs);
            return {interval, false};
        }
        return {schedule(nowUs, current, fastRequired, maximum, settingsChanged), true};
    }

    uint16_t schedule(int64_t nowUs, float current, bool fastRequired,
                      uint16_t maximum, bool settingsChanged) {
        const bool regular = due(nowUs);
        if (settingsChanged || fastRequired || missed(nowUs) ||
            chargeDirection(current) != ChargeDirection::Idle) {
            stableSamples = 0;
            interval = minimum;
        } else {
            // Bound the spread across a run, not just the last two readings.
            if (!stableSamples || current < highest - 0.05f || current > lowest + 0.05f) {
                lowest = highest = current;
                stableSamples = regular ? 1 : 0;
                interval = minimum;
            } else {
                lowest = fminf(lowest, current);
                highest = fmaxf(highest, current);
                // An early button wake refreshes the reading. Only scheduled
                // polls count toward lengthening the next interval.
                if (regular) {
                    if (stableSamples < 3) ++stableSamples;
                    if (stableSamples == 3) interval = interval * 2 < maximum ? interval * 2 : maximum;
                }
            }
        }
        const int64_t next = nowUs + interval * 1000000LL;
        if (regular || next < deadlineUs) deadlineUs = next;
        scheduleSample(nowUs);
        return interval;
    }

private:
    static constexpr uint16_t minimum = 30;
    uint16_t interval = minimum;
    int64_t deadlineUs = 0;
    int64_t sampleUs = 0;
    void scheduleSample(int64_t nowUs) {
        const int64_t check = nowUs + minimum * 1000000LL;
        sampleUs = check < deadlineUs ? check : deadlineUs;
    }
    float lowest = 0, highest = 0;
    uint8_t stableSamples = 0;
};
