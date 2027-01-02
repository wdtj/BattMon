/// @file
/// @brief Feather setup, measurement scheduling, and local controls.

#include <Arduino.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <Preferences.h>
#include <Wire.h>
#include <cstring>
#include <type_traits>
#include <driver/rtc_io.h>
#include <esp32-hal-tinyusb.h>
#include <esp_private/esp_clk.h>
#include <esp_random.h>
#include <esp_rom_crc.h>
#include <esp_sleep.h>
#include <esp_timer.h>
#include <soc/rtc.h>

#include "../../Common/BattMonAdc.h"
#include "BatteryEstimate.h"
#include "BattMonBle.h"
#include "Ota.h"
#include "Calibration.h"
#include "ChargeIntegrator.h"
#include "ChargeTime.h"
#include "MonitorClock.h"
#include "Pairings.h"
#include "RestedVoltage.h"

// C++11 requires storage for these constants declared in BatteryEstimate.h.
constexpr char BatteryEstimate::key[];                          // Versioned NVS key.
constexpr BatteryEstimate::Profile BatteryEstimate::profiles[];  // Battery profile table.

static int64_t bootOffsetUs = 0;

int64_t monitorTimeUs() {
    return bootOffsetUs + esp_timer_get_time();
}

namespace {
/// Minimum interval between net-charge checkpoint attempts in microseconds.
constexpr int64_t checkpointIntervalUs = 5 * 60LL * 1000000;
/// Milliseconds the debounced Pair button must stay pressed to open pairing.
constexpr uint32_t pairHoldMs = 3000;
/// ADS1115 input connected to the Hall current sensor output.
constexpr uint8_t hallChannel = 0;
/// ADS1115 input connected to the battery voltage divider.
constexpr uint8_t batteryChannel = 1;
/// ADS1115 input connected to the Hall sensor supply divider.
constexpr uint8_t supplyChannel = 2;

/// Physical TFT driver initialized in setup().
Adafruit_ST7789 tft(TFT_CS, TFT_DC, TFT_RST);
/// Full-screen drawing buffer copied to the TFT after rendering a page.
GFXcanvas16 screen(240, 135);
/// Whether I2C bus initialization succeeded. Individual ADC transfers can still fail.
bool busReady = false;

enum class Page { Home, Voltage, Current, Power, Charge, Runtime };
/// Selected page, retained while the TFT sleeps or shows the pairing prompt.
Page page = Page::Home;
/// Tracks whether the TFT is awake and its backlight is on.
bool displayAwake = true;
bool displayInitialized = false;
bool refreshOnWake = false;
/// Most recent display interaction or pairing update, in millis() units.
uint32_t lastActivityMs = 0;
/// Timestamp of the debounced Pair press, in millis() units.
uint32_t pairPressedMs = 0;
/// True while an awake-screen Pair press can still trigger a long hold.
bool pairHoldPending = false;
PairingControls recovery;
using Stage = PairingControls::Stage;

/// Debounces one digital input and emits one event per press.
struct Button {
    /// @param buttonPin GPIO number used by the feather board variant.
    /// @param activeLevel Digital input level that represents a held button.
    Button(uint8_t buttonPin, uint8_t activeLevel) : pin(buttonPin), pressedLevel(activeLevel) {}

    uint8_t pin;                ///< GPIO connected to the button.
    uint8_t pressedLevel;       ///< Logic level when the button is held.
    bool rawPressed = false;    ///< Last pin reading before debouncing.
    bool pressed = false;       ///< Stable state used for button actions.
    uint32_t lastChangeMs = 0;  ///< Uptime in ms at the last raw transition.

    bool down() const { return digitalRead(pin) == pressedLevel; }

    // A button held through boot must be released before it can act again.
    void consumeWake() {
        rawPressed = pressed = down();
        lastChangeMs = millis();
    }

    /// Updates the debounced button state.
    /// @param now Monotonic milliseconds from millis(), which may wrap.
    /// @return True once when the input settles into the pressed state.
    bool pressedNow(uint32_t now) {
        const bool raw = down();
        if (raw != rawPressed) {
            rawPressed = raw;
            lastChangeMs = now;
        }
        if (rawPressed != pressed && now - lastChangeMs >= 25) {
            pressed = rawPressed;
            return pressed;
        }
        return false;
    }
};

/// Active-low D0 input that selects the Home page.
Button homeButton{0, LOW};
/// Active-high D1 input that advances to the next page.
Button nextButton{1, HIGH};
/// Active-high D2 input used to open pairing with a long press.
Button pairButton{2, HIGH};

/// Calibration used for samples after setup loads or seeds NVS.
CurrentCalibration currentCalibration = benchCalibration;
CalibrationSession calibration;
// Allow USB replies to drain and a brief bus reset to finish before sleeping.
constexpr int64_t usbGraceUs = 5 * 1000000LL;
int64_t usbAwakeUntilUs = 0;
/// Serial diagnostic label indicating how the active calibration was obtained.
const char* calibrationSource = "bench fallback";

/// Loads the current calibration from NVS, saving the bench fallback if needed.
void loadCurrentCalibration() {
    Preferences preferences;  // Read/write access for loading or seeding calibration.
    if (!preferences.begin("battmon", false)) {
        return;
    }

    if (currentCalibration.load(preferences)) {
        calibrationSource = "loaded from NVS";
    } else if (!preferences.isKey("current-cal-v1") && benchCalibration.save(preferences)) {
        calibrationSource = "bench fit saved to NVS";
    }
    preferences.end();
}

/// Writes the active current calibration and its storage source to USB serial.
void printCalibration() {
    Serial.printf("Current calibration: %.3f counts zero, %.5f counts/A (%s)\n",
                  currentCalibration.zeroCounts, currentCalibration.countsPerAmp, calibrationSource);
}

/// Measurements from one acquisition. NaN marks an unavailable value.
struct Measurements {
    /// Battery terminal voltage in volts.
    float voltage = NAN;
    /// Signed amperes. Positive means charging.
    float current = NAN;
    /// Signed battery power in watts. Positive means charging.
    float power = NAN;
};
/// Most recent acquisition used by the TFT, serial output, and BLE report.
Measurements latest;
/// Profile-based estimate restored at startup and updated during sampling.
BatteryEstimate estimate;

/// Integrates measured net amp-hours and supplies valid intervals to the estimate.
struct ChargeCounter : ChargeIntegrator {
    double savedAmpHours = 0.0;     ///< Last stored Ah total, used to avoid redundant writes.
    int64_t nextCheckpointUs = 0;   ///< Earliest next write attempt in µs since boot.

    /// Restores the saved net total and flags the unmeasured time since saving.
    void restore() {
        Preferences preferences;  // Read-only handle for restoring the net total.
        if (preferences.begin("battmon", true)) {
            const double saved = preferences.getDouble("net-ah-v1", NAN);  // Saved net Ah or NaN if absent.
            if (isfinite(saved)) {
                netAmpHours = savedAmpHours = saved;
                gap = true;
            }
        }
    }

    /// Updates the counter and charge estimate, checkpointing changed totals to NVS.
    /// @param values Latest voltage and current readings. NaN current breaks integration.
    /// @param now Monotonic sample timestamp including time asleep.
    /// @param missed True if a scheduled poll was missed.
    void sample(const Measurements& values, int64_t now, bool missed) {
        integrate(estimate, values.current, values.voltage, now, missed);

        if (now >= nextCheckpointUs && !checkpoint(now)) {
            Serial.println("Net Ah checkpoint failed");
        }
    }

    bool checkpoint(int64_t now) {
        if (netAmpHours == savedAmpHours) return true;
        nextCheckpointUs = now + checkpointIntervalUs;
        Preferences preferences;
        if (!preferences.begin("battmon", false) ||
            preferences.putDouble("net-ah-v1", netAmpHours) != sizeof(netAmpHours)) return false;
        savedAmpHours = netAmpHours;
        return true;
    }
};
/// Net amp-hour counter shared by the sampling loop and display.
ChargeCounter charge;
PollSchedule polls;

// Keep a byte image in RTC memory. Constructors for live C++ objects run
// again on every wake and must not overwrite retained samples or deadlines.
struct SleepSnapshot {
    SleepClock clock;
    PollSchedule schedule;
    ChargeCounter counter;
    CurrentCalibration calibration;
    BatteryEstimate::SleepState battery;
    Page lastPage;
};
static_assert(std::is_trivially_copyable<SleepSnapshot>::value, "RTC snapshot must be copyable");
static_assert(RTC_CLK_CAL_FRACT == 19, "Check slow clock period units");
constexpr uint32_t sleepFormat = 0x424d0003;
RTC_DATA_ATTR uint8_t rtcImage[sizeof(SleepSnapshot)];
RTC_DATA_ATTR uint32_t rtcChecksum;

// USB may enumerate after the first sample. Report the wake once the host
// opens the port, without holding the monitor awake to wait for it.
const char* pendingWakeSource = nullptr;
int64_t wakeElapsedUs = -1;

const char* wakeSource(esp_sleep_wakeup_cause_t cause) {
    if (cause == ESP_SLEEP_WAKEUP_TIMER) return "timer";
    if (cause == ESP_SLEEP_WAKEUP_EXT0) return "D0";
    switch (esp_sleep_get_ext1_wakeup_status()) {
        case 1ULL << 1: return "D1";
        case 1ULL << 2: return "D2";
        case (1ULL << 1) | (1ULL << 2): return "D1+D2";
        default: return "EXT1";
    }
}

void reportWake() {
    if (!pendingWakeSource || !Serial) return;
    if (wakeElapsedUs >= 0) {
        Serial.printf("Wake: %s, RTC state restored %lld ms after sleep entry\n",
                      pendingWakeSource, static_cast<long long>(wakeElapsedUs / 1000));
    } else {
        Serial.printf("Wake: %s, RTC restore failed, using flash\n", pendingWakeSource);
    }
    pendingWakeSource = nullptr;
}

// Flash restoration always runs first. Only an intentional wake with a
// matching checkpoint can bridge an interval without introducing a gap.
bool resumeMonitor() {
    if (esp_rom_crc32_le(sleepFormat, rtcImage, sizeof(rtcImage)) != rtcChecksum) return false;
    SleepSnapshot saved;
    memcpy(&saved, rtcImage, sizeof(saved));
    int64_t now;
    const uint64_t ticks = rtc_time_get();
    const int64_t uptime = esp_timer_get_time();
    if (!saved.clock.resume(ticks, now) || saved.schedule.sampleMissed(now) ||
        saved.counter.previousSampleUs < 0 || saved.counter.previousSampleUs > saved.clock.entryUs ||
        saved.counter.netAmpHours != charge.savedAmpHours ||
        saved.calibration.zeroCounts != currentCalibration.zeroCounts ||
        saved.calibration.countsPerAmp != currentCalibration.countsPerAmp ||
        !estimate.resumeSleep(saved.battery, now)) return false;
    wakeElapsedUs = now - saved.clock.entryUs;
    bootOffsetUs = now - uptime;
    polls = saved.schedule;
    charge = saved.counter;
    page = saved.lastPage;
    return true;
}

float readBatteryVoltage() {
    int16_t code;
    if (!busReady || !battmon::readChannel(batteryChannel, code) ||
        code == INT16_MIN || code == INT16_MAX) return NAN;
    return max(0, static_cast<int>(code)) * battmon::voltsPerCount * battmon::batteryDividerRatio;
}

float readHallCounts() {
    int16_t hallCode, supplyCode;
    if (!busReady || !battmon::readChannel(hallChannel, hallCode) ||
        !battmon::readChannel(supplyChannel, supplyCode)) return NAN;
    const float supply = supplyCode * battmon::voltsPerCount / battmon::sensorSupplyDivider;
    return validHallSample(supply, hallCode * battmon::voltsPerCount) ? hallCode : NAN;
}

/// Independent channel failures propagate as NaN to the affected readings.
Measurements sampleMeasurements() {
    Measurements values;
    values.voltage = readBatteryVoltage();
    values.current = currentCalibration.amperes(readHallCounts());
    values.power = values.voltage * values.current;
    return values;
}

// The previous poll may be several minutes old. Check the battery at save time.
double measureRestedPercent(uint8_t profile) {
    const Measurements sample = sampleMeasurements();
    return restedVoltage::percent(profile, sample.voltage, sample.current);
}

/// Writes a labeled value with two decimals and a newline.
/// @param output Text destination, such as USB serial or the TFT canvas.
/// @param label Measurement name.
/// @param unit Engineering unit shown beside the value.
/// @param value Measurement to display. NaN is rendered as unavailable.
/// @param signedValue Whether to explicitly print a sign for finite values.
void printMeasurement(Print& output, const char* label, const char* unit,
                      float value, bool signedValue) {
    if (isnan(value)) {
        output.printf("%s: -- %s\n", label, unit);
    } else {
        output.printf(signedValue ? "%s: %+.2f %s\n" : "%s: %.2f %s\n", label, value, unit);
    }
}

/// Writes the voltage, current, and power from a single sample.
/// @param output Text destination.
/// @param values Sample to render. Each unavailable reading is shown separately.
void printMeasurements(Print& output, const Measurements& values) {
    printMeasurement(output, "VBAT", "V", values.voltage, false);
    printMeasurement(output, "Current", "A", values.current, true);
    printMeasurement(output, "Power", "W", values.power, true);
}

/// Writes the sample timestamp as elapsed time since boot.
/// @param output Text destination.
/// @param sampleTimeUs Sample time in monotonic microseconds since boot.
void printSampleTime(Print& output, int64_t sampleTimeUs) {
    // Whole seconds of uptime for the USB hours, minutes and seconds display.
    const auto seconds = static_cast<unsigned long long>(sampleTimeUs / 1000000);
    output.printf("Uptime: %02llu:%02llu:%02llu\n",
                  seconds / 3600, seconds / 60 % 60, seconds % 60);
}

/// Writes the net amp-hour total and any unmeasured gap.
/// @param output Text destination.
void printNetCharge(Print& output) {
    output.printf("Net: %+.3f Ah\n", charge.netAmpHours);
    if (charge.gap) {
        output.println("Unmeasured gap");
    }
}

/// Writes the estimated charge percentage and gap status, or the pending state.
/// @param output Text destination.
void printEstimate(Print& output) {
    if (estimate.available()) {
        output.printf("%s: %.1f%%%s\n", estimate.voltageEstimate() ? "Voltage estimate" : "Est",
                      estimate.percent(), estimate.hasGap() ? " (gap)" : "");
    } else {
        output.println("Estimate pending");
    }
}

/// Show time to full while charging, including when below the reserve.
/// @param output Text destination.
void printRuntime(Print& output) {
    char text[32];
    if (chargeDirection(latest.current) == ChargeDirection::Charging) {
        chargeTime::format(text, estimate.hoursToFull());
        output.printf("Est. time to full: %s\n", text);
    } else if (estimate.reserveReached()) {
        output.println("Reserve reached");
    } else {
        chargeTime::formatRuntime(text, estimate.hoursToReserve());
        output.printf("Est. runtime: %s\n", text);
    }
}

/// Print signed error for the divider without changing its fixed 16:1 ratio.
void verifyVoltage(float referenceVolts) {
    if (!(referenceVolts >= 0 && referenceVolts <= 18)) {
        Serial.println("Use verify <meter volts> from 0 to 18.");
        return;
    }
    const float measured = readBatteryVoltage();
    if (!isfinite(measured)) {
        Serial.println("A1 reading unavailable.");
        return;
    }
    Serial.printf("Battery %.3f V, meter %.3f V, difference %+.3f V\n",
                  measured, referenceVolts, measured - referenceVolts);
}

/// Called only after a complete line. A successful change requires an immediate poll.
bool runSerialCommand(const char* input) {
    if (strcmp(input, "firmware") == 0) {
        ota::printStatus();
        return false;
    }
    if (strcmp(input, "zero confirm") == 0) {
        if (calibration.captureZero(readHallCounts, monitorTimeUs())) {
            Serial.printf("Zero %.3f counts staged. Next: gain <signed reference A>\n",
                          calibration.preview().zeroCounts);
        } else {
            Serial.println("Zero rejected. Check A0, supply and stability at zero current.");
        }
    } else if (strcmp(input, "gain") == 0 || strncmp(input, "gain ", 5) == 0) {
        const float amps = input[4] ? calibrationReference(input + 5) : NAN;
        if (!calibration.active()) {
            Serial.println("First confirm zero current and enter zero confirm.");
        } else if (!calibration.captureGain(amps, readHallCounts, monitorTimeUs())) {
            Serial.println("Gain rejected. Check steady input, supply and reference (+charge, -load, 1 to 100 A).");
        } else {
            const CurrentCalibration& trial = calibration.preview();
            Serial.printf("Proposed zero %.3f counts, gain %.5f counts/A. Enter apply or abort.\n",
                          trial.zeroCounts, trial.countsPerAmp);
        }
    } else if (strcmp(input, "abort") == 0) {
        calibration.abort();
        Serial.println("Calibration discarded.");
    } else if (strcmp(input, "apply") == 0) {
        if (!calibration.ready()) {
            Serial.println("Capture zero and gain before applying calibration.");
            return false;
        }
        Preferences store;
        if (!store.begin("battmon", false) ||
            !calibration.apply(store, currentCalibration, monitorTimeUs())) {
            Serial.println("Calibration save failed. Active calibration unchanged.");
            return false;
        }
        store.end();
        calibrationSource = "saved to NVS";
        // Never integrate an interval whose endpoints use different gains.
        charge.previousSampleUs = -1;
        charge.previousCurrent = NAN;
        charge.gap = true;
        estimate.calibrationChanged(monitorTimeUs());
        printCalibration();
        return true;
    } else if (strncmp(input, "verify ", 7) == 0) {
        verifyVoltage(calibrationReference(input + 7));
    } else if (strncmp(input, "set ", 4) == 0) {
        char profile[8], capacityText[24], percentText[24], extra;
        if (sscanf(input + 4, "%7s %23s %23s %c", profile, capacityText, percentText, &extra) == 3) {
            char* capacityEnd;
            char* percentEnd;
            const float capacity = strtof(capacityText, &capacityEnd);
            const float percent = strtof(percentText, &percentEnd);
            if (capacityEnd != capacityText && *capacityEnd == '\0' &&
                percentEnd != percentText && *percentEnd == '\0' &&
                estimate.initialize(profile, capacity, percent, monitorTimeUs())) {
                Serial.println("Battery estimate saved");
                printEstimate(Serial);
                return true;
            }
        }
        Serial.println("Use: set <flooded|agm|lifepo4> <capacity Ah> <charge %>");
    } else if (strcmp(input, "c") != 0) {
        Serial.println("Confirm zero current independently before using zero confirm.");
        Serial.println("Commands: firmware, c, zero confirm, gain <signed A>, apply, abort, verify <meter V>, set <profile> <Ah> <%>");
    }
    return false;
}

/// Preserve the immediate single-character diagnostic. Require a full line for changes.
bool handleSerial() {
    static char input[80];
    static size_t length = 0;
    static bool overflow = false;
    if (calibration.expire(monitorTimeUs())) {
        usbAwakeUntilUs = monitorTimeUs() + usbGraceUs;
        Serial.println("Calibration expired. No changes saved.");
    }
    while (Serial.available()) {
        usbAwakeUntilUs = monitorTimeUs() + usbGraceUs;
        const char byte = Serial.read();
        if (byte == '\r' || byte == '\n') {
            const bool reject = overflow;
            input[length] = '\0';
            length = 0;
            overflow = false;
            if (reject) Serial.println("Invalid or overlong command.");
            else if (*input && runSerialCommand(input)) return true;
        } else if (!byte || length >= sizeof(input) - 1) {
            overflow = true;
        } else {
            if (!length && !overflow && byte == 'c') printCalibration();
            input[length++] = byte;
        }
    }
    return false;
}

/// @param current Signed battery current in amperes.
/// @return A static label for the current's charge direction or availability.
const char* directionLabel(float current) {
    switch (chargeDirection(current)) {
        case ChargeDirection::Charging: return "Charging";
        case ChargeDirection::Discharging: return "Discharging";
        case ChargeDirection::Idle: return "Idle";
        default: return "Current unavailable";
    }
}

/// Queues the latest measurements and estimate for publication by the BLE task.
void publishReport(uint16_t pollSeconds) {
    battmonBle::publish(
        {latest.voltage, latest.current, latest.power, estimate.available() ? estimate.percent() : NAN,
         estimate.hoursToReserve(), estimate.hoursToFull(), estimate.available() ? estimate.hasGap() : charge.gap,
         estimate.reserveReached(), estimate.lowChargeWarning(), estimate.voltageWarning(), pollSeconds,
         estimate.voltageEstimate()},
        chargeDirection(latest.current));
}

/// Width in pixels of one unscaled GFX character, including spacing.
constexpr int cellWidth = 6;
/// @brief Height in pixels of one unscaled GFX character.
constexpr int cellHeight = 8;
/// @brief Horizontal inset in pixels on each side of the LCD.
constexpr int margin = 3;

/// Draw one line centered vertically at y. Shrink long messages to fit the LCD.
/// @param text Single line to center horizontally.
/// @param y Vertical midpoint of the line in pixels.
/// @param size Preferred integer font scale before fitting.
/// @param color RGB565 foreground color.
void drawCentered(const char* text, int y, int size, uint16_t color = ST77XX_WHITE) {
    const int width = cellWidth * strlen(text);  // Unscaled width in pixels.
    while (size > 1 && width * size > screen.width() - 2 * margin) {
        --size;
    }
    screen.setTextSize(size);
    screen.setTextColor(color);
    screen.setCursor((screen.width() - width * size) / 2, y - cellHeight * size / 2);
    screen.print(text);
}

/// Keep the value large and right aligned. Reduce the label first for wide values.
/// @param y Vertical midpoint of this row in pixels.
/// @param label Left-aligned measurement name.
/// @param value Formatted reading to align against the right edge.
/// @param color RGB565 label color, including the gap warning color.
/// @param percent Optional charge level for the fixed-width track behind the value.
void drawHomeRow(int y, const char* label, const char* value, uint16_t color = ST77XX_CYAN,
                 double percent = NAN) {
    const int right = screen.width() - margin;  // Exclusive right edge in pixels.
    const int labelWidth = cellWidth * strlen(label);  // Label width at scale 1 in pixels.
    const int valueWidth = cellWidth * strlen(value);  // Reading width at scale 1 in pixels.
    int size = 3;  // Largest reading scale to try before fitting the label.
    while (!isfinite(percent) && size > 1 && labelWidth * 2 + valueWidth * size + 6 > right - margin) {
        --size;
    }
    // Reserve enough width for "100.0%" even when fewer digits are shown.
    const bool bar = isfinite(percent);
    const int width = bar ? 114 : valueWidth * size;
    const int x = right - width;
    int labelSize = 3;
    while (labelSize > 1 && margin + labelWidth * labelSize + 6 > x) --labelSize;
    screen.setTextSize(labelSize);
    screen.setTextColor(color);
    screen.setCursor(margin, y - cellHeight * labelSize / 2);
    screen.print(label);
    if (bar) {
        const int filled = lround(width * constrain(percent, 0.0, 100.0) / 100.0);
        screen.fillRoundRect(x, y - 12, width, 24, 3, 0x2124);  // Charcoal track.
        if (filled > 0) {
            const uint16_t fill = color == ST77XX_RED ? 0x9000 : 0x032A;  // Dark red or green.
            screen.fillRoundRect(x, y - 12, filled, 24, 3, fill);
        }
    }
    screen.setTextSize(size);
    screen.setTextColor(ST77XX_WHITE);
    screen.setCursor(x + (width - valueWidth * size) / 2, y - cellHeight * size / 2);
    screen.print(value);
}

/// Format numeric readings consistently on the summary and detail pages.
/// @param[out] text Destination buffer for the formatted reading.
/// @param value Measurement in display units, or NaN if unavailable.
/// @param signedValue Whether positive readings include a plus sign.
/// @param suffix Unit text to append, including any separating space.
void formatReading(char (&text)[32], double value, bool signedValue, const char* suffix = "") {
    if (isfinite(value)) {
        snprintf(text, sizeof(text), signedValue ? "%+.2f%s" : "%.2f%s", value, suffix);
    } else {
        snprintf(text, sizeof(text), "--%s", suffix);
    }
}

/// Five 27-pixel rows on the 240 by 135 pixel home screen.
void drawHome() {
    drawCentered(directionLabel(latest.current), 14, 3, ST77XX_CYAN);
    char text[32];  // Shared buffer for the charge percentage and each measurement.
    if (estimate.available()) {
        const double percent = estimate.percent();
        snprintf(text, sizeof(text), "%.1f%%", percent);
        const bool gap = estimate.hasGap();  // Selects the warning label and color.
        if (estimate.voltageEstimate()) {
            const bool low = estimate.lowChargeWarning();
            const uint16_t color = low ? ST77XX_RED : gap ? ST77XX_YELLOW : ST77XX_CYAN;
            drawHomeRow(41, "Voltage estimate", text, color, percent);
            if (low || gap) {
                screen.setTextSize(1);
                screen.setTextColor(color);
                screen.setCursor(margin, 47);
                screen.print(low ? (gap ? "LOW (gap)" : "LOW") : "Unmeasured gap");
            }
        } else if (estimate.lowChargeWarning()) {
            drawHomeRow(41, gap ? "LOW (gap)" : "LOW Est", text, ST77XX_RED, percent);
        } else {
            drawHomeRow(41, gap ? "Est (gap)" : "Est", text, gap ? ST77XX_YELLOW : ST77XX_CYAN, percent);
        }
    } else {
        drawCentered("Estimate pending", 41, 3);
    }
    formatReading(text, latest.voltage, false);
    if (estimate.voltageWarning()) {
        drawHomeRow(68, estimate.voltageWarning() == 1 ? "LOW V" : "HIGH V", text, ST77XX_RED);
    } else {
        drawHomeRow(68, "Volts", text);
    }
    formatReading(text, latest.current, true);
    drawHomeRow(95, "Amps", text);
    if (chargeDirection(latest.current) == ChargeDirection::Charging) {
        chargeTime::format(text, estimate.hoursToFull());
        drawHomeRow(122, "To full", text);
    } else {
        formatReading(text, latest.power, true);
        drawHomeRow(122, "Watts", text);
    }
}

/// Give the selected measurement most of the screen on the individual D1 pages.
/// @param label Measurement name above the value.
/// @param suffix Unit text following the reading.
/// @param value Reading in the displayed units, or NaN if unavailable.
/// @param signedValue Whether positive readings include a plus sign.
void drawDetail(const char* label, const char* suffix, double value, bool signedValue) {
    drawCentered(label, 24, 3, ST77XX_CYAN);
    char text[32];  // Reading with the unit suffix for the large detail view.
    formatReading(text, value, signedValue, suffix);
    drawCentered(text, 81, 5);
}

void drawPage() {
    char text[32];  // Formatted remaining charge and net Ah for the charge page.
    switch (page) {
        case Page::Home:
            drawHome();
            break;
        case Page::Voltage:
            drawDetail("Voltage", " V", latest.voltage, false);
            break;
        case Page::Current:
            drawDetail("Current", " A", latest.current, true);
            break;
        case Page::Power:
            drawDetail("Power", " W", latest.power, true);
            break;
        case Page::Charge:
            drawCentered(estimate.voltageEstimate() ? "Voltage estimate" : "Est. left", 15, 3, ST77XX_CYAN);
            if (estimate.available()) {
                snprintf(text, sizeof(text), "%.2f Ah", estimate.remainingAh());
                drawCentered(text, 51, 4);
            } else {
                drawCentered("Estimate pending", 51, 3);
            }
            snprintf(text, sizeof(text), "Net: %+.3f Ah", charge.netAmpHours);
            drawCentered(text, 89, 3);
            if (estimate.available() ? estimate.hasGap() : charge.gap) {
                drawCentered("Unmeasured gap", 118, 2, ST77XX_YELLOW);
            }
            break;
        case Page::Runtime:
            if (chargeDirection(latest.current) == ChargeDirection::Charging) {
                drawCentered("Est. to full", 24, 3, ST77XX_CYAN);
                chargeTime::format(text, estimate.hoursToFull());
                drawCentered(text, 76, 5);
                if (estimate.available() && estimate.hasGap()) {
                    drawCentered("Unmeasured gap", 118, 2, ST77XX_YELLOW);
                }
            } else if (estimate.reserveReached()) {
                drawCentered("Reserve", 44, 4, ST77XX_YELLOW);
                drawCentered("reached", 90, 4, ST77XX_YELLOW);
            } else {
                drawCentered("Est. runtime", 24, 3, ST77XX_CYAN);
                chargeTime::formatRuntime(text, estimate.hoursToReserve());
                drawCentered(text, 81, 5);
            }
            break;
    }
}

void drawRecovery() {
    char timer[24];
    snprintf(timer, sizeof(timer), "%u s", recovery.seconds(millis()));
    switch (recovery.stage) {
        case Stage::Holding:
            drawCentered("Clear pairings?", 20, 2, ST77XX_YELLOW);
            drawCentered("Hold D0 + D1", 55, 3);
            drawCentered(timer, 89, 3);
            drawCentered("Release to cancel", 121, 2);
            break;
        case Stage::Release:
        case Stage::Confirm:
            drawCentered("Remove all phones?", 15, 2, ST77XX_YELLOW);
            drawCentered("Battery data stays", 43, 2);
            if (recovery.stage == Stage::Release) {
                drawCentered("Release D0 + D1", 78, 2);
            } else {
                drawCentered("D2 Remove all", 71, 2, ST77XX_RED);
                drawCentered("D0 Cancel", 94, 2);
            }
            drawCentered(timer, 120, 2);
            break;
        case Stage::Working:
            drawCentered("Removing phones", 60, 2, ST77XX_YELLOW);
            break;
        case Stage::Cleared:
            drawCentered("Pairings cleared", 38, 2, ST77XX_GREEN);
            drawCentered("D0 Home", 83, 2);
            break;
        case Stage::Failed:
            drawCentered("Clear incomplete", 38, 2, ST77XX_RED);
            drawCentered("Try again", 83, 2);
            break;
        case Stage::Normal:
            break;
    }
}

/// Renders the active page, with local recovery ahead of pairing prompts.
void drawScreen() {
    screen.fillScreen(ST77XX_BLACK);
    const uint32_t pairingSeconds = battmonBle::pairingSeconds();  // Zero selects the regular page.
    if (recovery.stage != Stage::Normal) {
        drawRecovery();
    } else if (ota::progress() >= 0) {
        char text[12];
        snprintf(text, sizeof(text), "%d%%", ota::progress());
        drawCentered("Firmware update", 10, 2, ST77XX_CYAN);
        drawCentered(text, 47, 4);
        drawCentered("Keep power on", 106, 2);
    } else if (pairingSeconds > 0) {
        const char* name = battmonBle::displayName();
        drawCentered(*name ? name : "Pair with phone", 12, 2, ST77XX_CYAN);
        drawCentered(battmonBle::identifier(), 39, 3);
        char text[24];  // Scratch space for the six-digit code and countdown.
        const uint32_t passkey = battmonBle::passkey();  // Pairing code or noPasskey while waiting.
        if (passkey != battmonBle::noPasskey) {
            snprintf(text, sizeof(text), "%06lu", static_cast<unsigned long>(passkey));
            drawCentered(text, 79, 5, ST77XX_YELLOW);
        }
        snprintf(text, sizeof(text), "%lu s left", static_cast<unsigned long>(pairingSeconds));
        drawCentered(text, 119, 3);
    } else {
        drawPage();
    }
    tft.drawRGBBitmap(0, 0, screen.getBuffer(), screen.width(), screen.height());
}

// On timer wakes the panel stays dark and uninitialized until a local press.
void wakeDisplay() {
    if (!displayInitialized) {
        tft.init(135, 240);
        tft.setRotation(3);
        screen.setTextWrap(false);
        displayInitialized = true;
    } else {
        tft.sendCommand(ST77XX_SLPOUT);
        delay(120);
    }
    displayAwake = true;
    lastActivityMs = millis();
}

/// Handles button events, pairing display updates, and the TFT inactivity timer.
/// @param now Monotonic milliseconds from millis().
/// @param redraw Whether fresh readings or settings require a redraw when awake.
/// @note A press that wakes the TFT is consumed before applying button actions.
void updateDisplay(uint32_t now, bool redraw) {
    const bool homePressed = homeButton.pressedNow(now);  // New D0 press to select Home.
    const bool nextPressed = nextButton.pressedNow(now);  // New D1 press to advance one page.
    const bool pairPressed = pairButton.pressedNow(now);  // New D2 press to time a pairing hold.
    if (displayAwake) {
        const Stage before = recovery.stage;
        if (recovery.update(now, homeButton.pressed, nextButton.pressed, pairButton.pressed)) {
            if (!battmonBle::clearPairings()) recovery.finish(false, now);
        }
        if (recovery.stage == Stage::Working) {
            const auto status = battmonBle::clearStatus();
            if (status != battmonBle::ClearStatus::Clearing) {
                recovery.finish(status == battmonBle::ClearStatus::Cleared, now);
            }
        }
        if (before != Stage::Normal || recovery.stage != Stage::Normal) {
            if (before == Stage::Normal) battmonBle::stopPairing();
            pairHoldPending = false;
            lastActivityMs = now;
            static unsigned previousSeconds = 0;
            const unsigned seconds = recovery.seconds(now);
            if (before != recovery.stage || previousSeconds != seconds) drawScreen();
            previousSeconds = seconds;
            return;
        }
    }
    if (homePressed || nextPressed || pairPressed) {
        lastActivityMs = now;
        if (!displayAwake) {
            recovery.consumeWake();
            wakeDisplay();
            drawScreen();
            digitalWrite(TFT_BACKLITE, HIGH);
            return;
        }
        if (homePressed) {
            battmonBle::stopPairing();
            page = Page::Home;
            redraw = true;
        } else if (nextPressed) {
            page = page == Page::Runtime ? Page::Voltage
                                           : static_cast<Page>(static_cast<int>(page) + 1);
            redraw = true;
        }
        if (pairPressed) {
            pairPressedMs = now;
            pairHoldPending = true;
        }
    }

    if (!pairButton.pressed) {
        pairHoldPending = false;
    }
    if (pairHoldPending && now - pairPressedMs >= pairHoldMs) {
        battmonBle::startPairing();
        pairHoldPending = false;
        redraw = true;
    }

    /// Last pairing countdown seen by the display loop, in seconds.
    static uint32_t displayedSeconds = 0;
    /// Last pairing code seen by the display loop, including the no-code sentinel.
    static uint32_t displayedPasskey = battmonBle::noPasskey;
    const uint32_t secondsLeft = battmonBle::pairingSeconds();  // Current countdown, zero when closed.
    const uint32_t passkey = battmonBle::passkey();  // Current code or the noPasskey sentinel.
    if (displayedSeconds != secondsLeft || displayedPasskey != passkey) {
        displayedSeconds = secondsLeft;
        displayedPasskey = passkey;
        lastActivityMs = now;
        redraw = true;
    }
    static int lastProgress = -1;
    if (lastProgress != ota::progress()) {
        lastProgress = ota::progress();
        redraw = true;
    }
    if (displayAwake && estimate.timing().displayExpired(now, lastActivityMs)) {
        digitalWrite(TFT_BACKLITE, LOW);
        tft.sendCommand(ST77XX_SLPIN);
        displayAwake = false;
    } else if (displayAwake && redraw) {
        drawScreen();
        digitalWrite(TFT_BACKLITE, HIGH);
    }
}

bool buttonsIdle() {
    return !homeButton.pressed && !nextButton.pressed && !pairButton.pressed &&
           !homeButton.down() && !nextButton.down() && !pairButton.down();
}

// D0 is active low. D1 and D2 share the active-high EXT1 wake source.
// EXT0 keeps the RTC peripheral domain powered, including all three pulls.
bool armButtons() {
    // RTC pulls on the S3 are independent of pinMode(). Disable each
    // opposing pull so the idle level cannot look like a button press.
    return rtc_gpio_pulldown_dis(GPIO_NUM_0) == ESP_OK &&
           rtc_gpio_pullup_en(GPIO_NUM_0) == ESP_OK &&
           rtc_gpio_pullup_dis(GPIO_NUM_1) == ESP_OK &&
           rtc_gpio_pulldown_en(GPIO_NUM_1) == ESP_OK &&
           rtc_gpio_pullup_dis(GPIO_NUM_2) == ESP_OK &&
           rtc_gpio_pulldown_en(GPIO_NUM_2) == ESP_OK &&
           esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0) == ESP_OK &&
           esp_sleep_enable_ext1_wakeup((1ULL << 1) | (1ULL << 2), ESP_EXT1_WAKEUP_ANY_HIGH) == ESP_OK;
}

// A quiet timer check can return directly to sleep before starting BLE.
// Both paths retain the same checkpoint, USB, button and RTC safeguards.
void sleepBetweenPolls(bool radioStarted) {
    static int64_t retryAtUs = 0;
    const int64_t now = monitorTimeUs();
    // TinyUSB stays ready on a configured, active host even with COM closed.
    // Serial's bool only reports an open terminal. A power-only cable never
    // enumerates, and a suspended or unplugged host stops renewing the hold.
    if (tud_ready()) usbAwakeUntilUs = now + usbGraceUs;
    if (displayAwake || calibration.active() || !buttonsIdle()) return;
    // Avoid dismantling Bluetooth for a fraction of a second.
    constexpr int64_t minimumSleepUs = 1000000;
    if (now < usbAwakeUntilUs || now < retryAtUs ||
        polls.sampleRemainingUs(now) < minimumSleepUs ||
        (radioStarted && !battmonBle::canSleep())) return;
    retryAtUs = now + 5000000;
    SleepSnapshot saved{};
    saved.clock.periodQ19 = esp_clk_slowclk_cal_get();
    if (!saved.clock.periodQ19 || !armButtons() ||
        !estimate.prepareSleep(saved.battery, now) || !charge.checkpoint(now)) {
        Serial.println("Sleep preparation failed. Staying awake.");
        return;
    }
    if (radioStarted && !battmonBle::pauseForSleep()) return;
    const int64_t remaining = polls.sampleRemainingUs(monitorTimeUs());
    // A host can finish enumerating while we checkpoint and pause advertising.
    if (tud_ready() || !buttonsIdle() || remaining < minimumSleepUs ||
        esp_sleep_enable_timer_wakeup(remaining) != ESP_OK) {
        if (radioStarted) battmonBle::cancelSleep();
        return;
    }
    if (radioStarted && !battmonBle::shutdownForSleep()) return;

    // Radio is off. From here, the only exit is a timer or button wake.
    digitalWrite(TFT_I2C_POWER, LOW);
    saved.schedule = polls;
    saved.counter = charge;
    saved.calibration = currentCalibration;
    saved.lastPage = page;
    saved.clock.entryTicks = rtc_time_get();
    saved.clock.entryUs = monitorTimeUs();
    memcpy(rtcImage, &saved, sizeof(saved));
    rtcChecksum = esp_rom_crc32_le(sleepFormat, rtcImage, sizeof(rtcImage));
    // Deduct shutdown latency from the timer armed above.
    const int64_t left = polls.sampleRemainingUs(monitorTimeUs());
    esp_sleep_enable_timer_wakeup(left > 0 ? left : 1);
    esp_deep_sleep_start();
}

PollSchedule::ReportPlan measure(int64_t now, bool settingsChanged, bool buttonWake) {
    const bool scheduled = polls.sampleRemainingUs(now) == 0;
    latest = sampleMeasurements();
    charge.sample(latest, now, polls.sampleMissed(now));
    const auto plan = polls.afterSample(now, latest.current,
        !isfinite(latest.voltage) || estimate.needsFastPoll(),
        estimate.timing().maxPollSeconds, settingsChanged, buttonWake);
    if (scheduled) {
        printSampleTime(Serial, now);
        printMeasurements(Serial, latest);
        printNetCharge(Serial);
        printEstimate(Serial);
        printRuntime(Serial);
        Serial.printf("Poll interval: %u s, display timeout: %u s\n",
                      plan.seconds, estimate.timing().displaySeconds);
    }
    return plan;
}
}  // namespace

/// Save live counters before switching OTA slots.
bool checkpointForUpdate() {
    BatteryEstimate::SleepState snapshot{};
    const auto now = monitorTimeUs();
    return !calibration.active() && estimate.prepareSleep(snapshot, now) && charge.checkpoint(now);
}

/// Restores persisted state and initializes USB, the display, the ADC bus, and BLE.
void setup() {
    ota::startBootCheck();
    pinMode(TFT_BACKLITE, OUTPUT);
    digitalWrite(TFT_BACKLITE, LOW);
    digitalWrite(NEOPIXEL_POWER, LOW);
    const auto cause = esp_sleep_get_wakeup_cause();
    const bool buttonWake = cause == ESP_SLEEP_WAKEUP_EXT0 || cause == ESP_SLEEP_WAKEUP_EXT1;
    const bool deepWake = esp_reset_reason() == ESP_RST_DEEPSLEEP &&
                          (cause == ESP_SLEEP_WAKEUP_TIMER || buttonWake);
    if (deepWake) {
        pendingWakeSource = wakeSource(cause);
        rtc_gpio_deinit(GPIO_NUM_0);
        rtc_gpio_deinit(GPIO_NUM_1);
        rtc_gpio_deinit(GPIO_NUM_2);
    }
    pinMode(homeButton.pin, INPUT_PULLUP);
    pinMode(nextButton.pin, INPUT_PULLDOWN);
    pinMode(pairButton.pin, INPUT_PULLDOWN);
    if (deepWake) {
        recovery.consumeWake();
        homeButton.consumeWake();
        nextButton.consumeWake();
        pairButton.consumeWake();
    }
    displayAwake = !deepWake || buttonWake || !buttonsIdle();
    // Ignore DTR/RTS reset sequences from serial monitors. Keep the upload touch.
    Serial.enableReboot(false);
    // The USB callback passes the new serial line settings in data.
    Serial.onEvent(ARDUINO_USB_CDC_LINE_CODING_EVENT, [](void*, esp_event_base_t, int32_t, void* data) {
        // Typed event payload containing the host's requested baud rate.
        const auto* event = static_cast<arduino_usb_cdc_event_data_t*>(data);
        if (event->line_coding.bit_rate == 1200) {
            usb_persist_restart(RESTART_BOOTLOADER);
        }
    });
    Serial.begin(115200);
    loadCurrentCalibration();
    printCalibration();
    charge.restore();
    estimate.restore(esp_random());

    const bool restored = deepWake && resumeMonitor();
    rtcChecksum = 0;

    pinMode(TFT_I2C_POWER, OUTPUT);
    digitalWrite(TFT_I2C_POWER, HIGH);
    delay(10);

    if (displayAwake) wakeDisplay();

    busReady = Wire.begin(SDA, SCL, 100000);
    Wire.setTimeOut(20);
    const int64_t now = monitorTimeUs();
    const bool check = restored && !displayAwake && !polls.due(now) &&
                       polls.sampleRemainingUs(now) == 0;
    PollSchedule::ReportPlan plan{};
    if (check) {
        plan = measure(now, false, false);
        if (!plan.publish) sleepBetweenPolls(false);
    }
    battmonBle::begin(estimate);
    // Every BLE startup needs a first report, including when a quiet
    // check could not sleep. Reuse its sample instead of counting it twice.
    if (check) publishReport(plan.seconds);
    else refreshOnWake = restored;
    Serial.printf("Bluetooth: %s\n", battmonBle::identifier());
    lastActivityMs = millis();
}

/// Services BLE, serial commands, measurement scheduling, and display input.
void loop() {
    battmonBle::update();
    reportWake();
    // Take a fresh baseline after each settings or calibration change.
    const bool settingsChanged = handleSerial() || battmonBle::processRequests(estimate, measureRestedPercent);

    const int64_t now = monitorTimeUs();
    const bool sampleNow = !polls.sampleRemainingUs(now) || settingsChanged || refreshOnWake;
    if (sampleNow) {
        const auto plan = measure(now, settingsChanged, refreshOnWake);
        refreshOnWake = false;
        if (plan.publish) publishReport(plan.seconds);
    }
    updateDisplay(millis(), sampleNow);
    sleepBetweenPolls(true);
    delay(2);
}
