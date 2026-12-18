#pragma once

#include <Arduino.h>
#include <cstdlib>

/// Keep the existing current-cal-v1 flash layout. Charging decreases A0 counts.
struct CurrentCalibration {
    float zeroCounts;
    float countsPerAmp;

    float amperes(float hallCounts) const {
        return (zeroCounts - hallCounts) / countsPerAmp;
    }

    // Nominal A0 is 12000 counts at zero with 30 counts/A. These broad
    // plausibility checks catch a wrong channel, direction or reference unit.
    bool valid() const {
        return zeroCounts >= 11000 && zeroCounts <= 13000 &&
               countsPerAmp >= 15 && countsPerAmp <= 45;
    }

    template<class Store>
    bool load(Store& store) {
        CurrentCalibration saved{};
        if (store.getBytesLength("current-cal-v1") != sizeof(saved) ||
            store.getBytes("current-cal-v1", &saved, sizeof(saved)) != sizeof(saved) ||
            !saved.valid()) return false;
        *this = saved;
        return true;
    }

    template<class Store>
    bool save(Store& store) const {
        return valid() && store.putBytes("current-cal-v1", this, sizeof(*this)) == sizeof(*this);
    }
};
static_assert(sizeof(CurrentCalibration) == 8, "Check current-cal-v1 storage layout");

/// Bench fit to A0 means 11925.5 at 0 A, 11955 at -1.000 A and 11895.5 at +1.001 A.
constexpr CurrentCalibration benchCalibration{11925.343f, 29.73517f};

/// Both ordinary polls and calibration captures must pass the same A2 and A0 checks.
inline bool validHallSample(float supplyVolts, float hallVolts) {
    return supplyVolts >= 4.75f && supplyVolts <= 5.25f &&
           hallVolts >= 1.0f && hallVolts <= 2.0f;
}

/// Parse a single decimal reference reading. Reject units, extra tokens and non-finite input.
inline float calibrationReference(const char* text) {
    const char* start = text;
    if (*text == '-' || *text == '+') ++text;
    bool point = false;
    for (; *text; ++text) {
        if (*text == '.' && !point) point = true;
        else if (*text < '0' || *text > '9') return NAN;
    }
    char* end;
    const float value = strtof(start, &end);
    return end != start && !*end && isfinite(value) ? value : NAN;
}

/// A trial stays in RAM until both points have been accepted and the user applies it.
class CalibrationSession {
public:
    bool active() const { return stage != Stage::Idle; }
    bool ready() const { return stage == Stage::Ready; }
    const CurrentCalibration& preview() const { return candidate; }
    void abort() { stage = Stage::Idle; }

    bool expire(int64_t nowUs) {
        if (!active() || nowUs < deadlineUs) return false;
        abort();
        return true;
    }

    bool captureZero(float (*readHall)(), int64_t nowUs) {
        abort();
        candidate = {meanCounts(readHall), benchCalibration.countsPerAmp};
        if (!candidate.valid()) return false;
        stage = Stage::Zero;
        deadlineUs = nowUs + timeoutUs;
        return true;
    }

    bool captureGain(float referenceAmps, float (*readHall)(), int64_t nowUs) {
        if (expire(nowUs) || !active()) return false;
        // A failed retry must never leave an earlier gain ready to commit.
        stage = Stage::Zero;
        if (!isfinite(referenceAmps) || fabsf(referenceAmps) < 1 || fabsf(referenceAmps) > 100)
            return false;
        candidate.countsPerAmp = (candidate.zeroCounts - meanCounts(readHall)) / referenceAmps;
        if (!candidate.valid()) return false;
        stage = Stage::Ready;
        deadlineUs = nowUs + timeoutUs;
        return true;
    }

    template<class Store>
    bool apply(Store& store, CurrentCalibration& current, int64_t nowUs) {
        if (expire(nowUs) || !ready() || !candidate.save(store)) return false;
        current = candidate;
        abort();
        return true;
    }

private:
    enum class Stage { Idle, Zero, Ready };
    Stage stage = Stage::Idle;
    CurrentCalibration candidate{};
    static constexpr int64_t timeoutUs = 5 * 60 * 1000000LL;
    int64_t deadlineUs = 0;

    static float meanCounts(float (*readHall)()) {
        // Six counts span about 0.20 A at nominal gain. Reject the complete
        // capture on any bad supply, failed conversion or unstable reading.
        float low = INFINITY, high = -INFINITY, sum = 0;
        constexpr unsigned samples = 16;
        for (unsigned i = 0; i < samples; ++i) {
            const float counts = readHall();
            if (!isfinite(counts)) return NAN;
            low = fminf(low, counts);
            high = fmaxf(high, counts);
            if (high - low > 6) return NAN;
            sum += counts;
        }
        return sum / samples;
    }
};
