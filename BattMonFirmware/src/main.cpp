/// @file
/// @brief Feather setup, measurement scheduling, and local controls.

#include <Arduino.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <Preferences.h>
#include <Wire.h>
#include <cstring>
#include <esp32-hal-tinyusb.h>
#include <esp_timer.h>

#include "../../Common/BattMonAdc.h"
#include "BatteryEstimate.h"
#include "BattMonBle.h"
#include "ChargeTime.h"

// C++11 requires storage for these constants declared in BatteryEstimate.h.
constexpr char BatteryEstimate::key[];                          // Versioned NVS key.
constexpr BatteryEstimate::Profile BatteryEstimate::profiles[];  // Battery profile table.

namespace {
/// Minimum interval between net-charge checkpoint attempts in microseconds.
constexpr int64_t checkpointIntervalUs = 5 * 60LL * 1000000;
/// Divisor for converting integrated ampere-microseconds to amp-hours.
constexpr double microsecondsPerHour = 3600.0 * 1000000.0;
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
/// Most recent display interaction or pairing update, in millis() units.
uint32_t lastActivityMs = 0;
/// Timestamp of the debounced Pair press, in millis() units.
uint32_t pairPressedMs = 0;
/// True while an awake-screen Pair press can still trigger a long hold.
bool pairHoldPending = false;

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

    /// Updates the debounced button state.
    /// @param now Monotonic milliseconds from millis(), which may wrap.
    /// @return True once when the input settles into the pressed state.
    bool pressedNow(uint32_t now) {
        const bool raw = digitalRead(pin) == pressedLevel;  // Instantaneous press before debounce.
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

/// Converts the Hall ADC count to signed battery current.
struct CurrentCalibration {
    /// ADC counts measured at zero net current.
    float zeroCounts;
    /// Positive gain in ADC counts per ampere. Counts decrease during charge.
    float countsPerAmp;
};

/// Bench fallback fit to mean A0 counts of 11925.5 at 0 A, 11955 at -1.000 A,
/// and 11895.5 at +1.001 A on this carrier.
constexpr CurrentCalibration benchCalibration{11925.343f, 29.73517f};
/// Calibration used for samples after setup loads or seeds NVS.
CurrentCalibration currentCalibration = benchCalibration;
/// Serial diagnostic label indicating how the active calibration was obtained.
const char* calibrationSource = "bench fallback";

/// Loads the current calibration from NVS, saving the bench fallback if needed.
void loadCurrentCalibration() {
    Preferences preferences;  // Read/write access for loading or seeding calibration.
    if (!preferences.begin("battmon", false)) {
        return;
    }

    constexpr char key[] = "current-cal-v1";  // Versioned calibration key in NVS.
    CurrentCalibration saved{};  // Candidate zero and gain, validated together.
    if (preferences.getBytesLength(key) == sizeof(saved) &&
        preferences.getBytes(key, &saved, sizeof(saved)) == sizeof(saved) &&
        isfinite(saved.zeroCounts) && saved.zeroCounts >= 0.0f && saved.zeroCounts <= INT16_MAX &&
        isfinite(saved.countsPerAmp) && saved.countsPerAmp > 0.0f) {
        currentCalibration = saved;
        calibrationSource = "loaded from NVS";
    } else if (preferences.putBytes(key, &benchCalibration, sizeof(benchCalibration)) ==
               sizeof(benchCalibration)) {
        calibrationSource = "saved to NVS";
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
struct ChargeCounter {
    double netAmpHours = 0.0;       ///< Signed Ah integrated without profile corrections.
    double savedAmpHours = 0.0;     ///< Last stored Ah total, used to avoid redundant writes.
    bool gap = false;               ///< Whether the net total spans unmeasured time.
    int64_t previousSampleUs = -1;  ///< Uptime in µs at the last poll, or −1 before the first.
    float previousCurrent = NAN;    ///< Amps at the previous poll, or NaN when unavailable.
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
    /// @param now Sample timestamp in microseconds since boot from esp_timer_get_time().
    /// @param missed True if a scheduled poll was missed.
    void sample(const Measurements& values, int64_t now, bool missed) {
        const float current = values.current;  // Signed amps at the end of this interval.
        // Microseconds between polls, zero until a previous sample exists.
        const int64_t elapsedUs = previousSampleUs >= 0 ? now - previousSampleUs : 0;
        // Both endpoints must be valid and close enough in time to integrate.
        const bool continuous = elapsedUs > 0 && !missed;
        const bool intervalValid = continuous && isfinite(current) && isfinite(previousCurrent);
        if (intervalValid) {
            netAmpHours += (previousCurrent + current) * 0.5 * elapsedUs / microsecondsPerHour;
        } else if (elapsedUs > 0 || !isfinite(current)) {
            gap = true;
        }
        estimate.sampleVoltage(values.voltage, continuous, now);
        estimate.update(previousCurrent, current, elapsedUs, intervalValid, values.voltage, now);
        previousSampleUs = now;
        previousCurrent = current;

        if (now >= nextCheckpointUs && netAmpHours != savedAmpHours) {
            nextCheckpointUs = now + checkpointIntervalUs;
            Preferences preferences;  // Writable handle for this net Ah checkpoint.
            if (preferences.begin("battmon", false) &&
                preferences.putDouble("net-ah-v1", netAmpHours) == sizeof(netAmpHours)) {
                savedAmpHours = netAmpHours;
            } else {
                Serial.println("Net Ah checkpoint failed");
            }
        }
    }
};
/// Net amp-hour counter shared by the sampling loop and display.
ChargeCounter charge;

/// Samples battery voltage, Hall current, and Hall supply using the ADS1115.
/// @return Readings in engineering units. Current requires a valid Hall supply,
/// and power requires both valid voltage and current.
Measurements sampleMeasurements() {
    Measurements values;  // Readings stay NaN until each measurement succeeds.
    if (!busReady) {
        return values;
    }

    int16_t batteryCode;  // Raw A1 count from the battery divider.
    if (battmon::readChannel(batteryChannel, batteryCode)) {
        values.voltage = max(0, static_cast<int>(batteryCode)) *
                         battmon::voltsPerCount * battmon::batteryDividerRatio;
    }

    int16_t hallCode;  // Raw A0 count from the Hall output divider.
    int16_t supplyCode;  // Raw A2 count from the sensor supply divider.
    if (battmon::readChannel(hallChannel, hallCode) &&
        battmon::readChannel(supplyChannel, supplyCode)) {
        // Sensor supply in volts before the A2 divider.
        const float supply = supplyCode * battmon::voltsPerCount / battmon::sensorSupplyDivider;
        const float hallVoltage = hallCode * battmon::voltsPerCount;  // Volts at the ADC input.
        if (supply >= 4.75f && supply <= 5.25f && hallVoltage >= 1.0f && hallVoltage <= 2.0f) {
            values.current = (currentCalibration.zeroCounts - hallCode) /
                             currentCalibration.countsPerAmp;
            values.power = values.voltage * values.current;
        }
    }
    return values;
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
        output.printf("Est: %.1f%%%s\n", estimate.percent(), estimate.hasGap() ? " (gap)" : "");
    } else {
        output.println("Estimate pending");
    }
}

/// Show time to full while charging, including when below the reserve.
/// @param output Text destination.
void printRuntime(Print& output) {
    if (chargeDirection(latest.current) == ChargeDirection::Charging) {
        char text[32];
        chargeTime::format(text, estimate.hoursToFull());
        output.printf("Est. time to full: %s\n", text);
    } else if (estimate.reserveReached()) {
        output.println("Reserve reached");
    } else {
        printMeasurement(output, "Est. runtime", "h", estimate.hoursToReserve(), false);
    }
}

/// Consumes available USB serial input and retains any incomplete setup command.
/// @details A single `c` at the start of a line prints calibration. A newline
/// terminates `set <profile> <capacity Ah> <charge %>` and commits a valid setting.
/// @return True if a new estimate was saved and needs a fresh measurement baseline.
bool handleSerial() {
    /// Holds setup command bytes across loop calls until a line ending arrives.
    static char input[80];
    /// Number of command bytes stored, excluding the terminating NUL.
    static size_t length = 0;
    /// Marks an overlong command for rejection at the next line ending.
    static bool overflow = false;
    bool changed = false;  // Any command in this batch set a new charge baseline.
    while (Serial.available()) {
        const char byte = Serial.read();  // Next USB command character.
        if (byte == 'c' && length == 0 && !overflow) {
            printCalibration();
        } else if (byte == '\r' || byte == '\n') {
            if (length > 0 || overflow) {
                input[length] = '\0';
                char profile[8],        // Battery chemistry token for the set command.
                     capacityText[24],  // Rated amp-hours before numeric validation.
                     percentText[24],   // Known starting percentage as entered.
                     extra;             // A fourth token makes the command invalid.
                bool saved = false;  // Success flag for this command only.
                if (!overflow && strncmp(input, "set ", 4) == 0 &&
                    sscanf(input + 4, "%7s %23s %23s %c", profile, capacityText, percentText, &extra) == 3) {
                    char* capacityEnd;  // First unparsed character of the Ah field.
                    char* percentEnd;  // First unparsed character of the % field.
                    // Rated bank capacity parsed in Ah.
                    const float capacity = strtof(capacityText, &capacityEnd);
                    // Known starting state of charge in percent.
                    const float percent = strtof(percentText, &percentEnd);
                    if (capacityEnd != capacityText && *capacityEnd == '\0' &&
                        percentEnd != percentText && *percentEnd == '\0' &&
                        estimate.initialize(profile, capacity, percent, esp_timer_get_time())) {
                        Serial.println("Battery estimate saved");
                        printEstimate(Serial);
                        saved = true;
                        changed = true;
                    }
                }
                if (!saved) {
                    Serial.println("Use: set <flooded|agm|lifepo4> <capacity Ah> <charge %>");
                }
            }
            length = 0;
            overflow = false;
        } else if (length < sizeof(input) - 1) {
            input[length++] = byte;
        } else {
            overflow = true;
        }
    }
    return changed;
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
         estimate.reserveReached(), estimate.lowChargeWarning(), estimate.voltageWarning(), pollSeconds},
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
    while (size > 1 && labelWidth * 2 + valueWidth * size + 6 > right - margin) {
        --size;
    }
    // Reserve enough width for "100.0%" even when fewer digits are shown.
    const bool bar = isfinite(percent);
    const int width = bar ? 114 : valueWidth * size;
    const int x = right - width;
    const int labelSize = margin + labelWidth * 3 + 6 <= x ? 3 : 2;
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
        if (estimate.lowChargeWarning()) {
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
            drawCentered("Est. left", 15, 3, ST77XX_CYAN);
            if (estimate.available()) {
                snprintf(text, sizeof(text), "%.2f Ah", estimate.remainingAh());
                drawCentered(text, 51, 4);
            } else {
                drawCentered("Pending", 51, 3);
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
                drawDetail("Est. runtime", " h", estimate.hoursToReserve(), false);
            }
            break;
    }
}

/// Renders the active page, with the pairing prompt taking precedence while open.
void drawScreen() {
    screen.fillScreen(ST77XX_BLACK);
    const uint32_t pairingSeconds = battmonBle::pairingSeconds();  // Zero selects the regular page.
    if (pairingSeconds > 0) {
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

/// Handles button events, pairing display updates, and the TFT inactivity timer.
/// @param now Monotonic milliseconds from millis().
/// @param redraw Whether fresh readings or settings require a redraw when awake.
/// @note A press that wakes the TFT is consumed before applying button actions.
void updateDisplay(uint32_t now, bool redraw) {
    const bool homePressed = homeButton.pressedNow(now);  // New D0 press to select Home.
    const bool nextPressed = nextButton.pressedNow(now);  // New D1 press to advance one page.
    const bool pairPressed = pairButton.pressedNow(now);  // New D2 press to time a pairing hold.
    if (homePressed || nextPressed || pairPressed) {
        lastActivityMs = now;
        if (!displayAwake) {
            tft.sendCommand(ST77XX_SLPOUT);
            delay(120);
            drawScreen();
            digitalWrite(TFT_BACKLITE, HIGH);
            displayAwake = true;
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
    if (displayAwake && estimate.timing().displayExpired(now, lastActivityMs)) {
        digitalWrite(TFT_BACKLITE, LOW);
        tft.sendCommand(ST77XX_SLPIN);
        displayAwake = false;
    } else if (displayAwake && redraw) {
        drawScreen();
    }
}
}  // namespace

/// Restores persisted state and initializes USB, the display, the ADC bus, and BLE.
void setup() {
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
    estimate.restore();

    pinMode(homeButton.pin, INPUT_PULLUP);
    pinMode(nextButton.pin, INPUT_PULLDOWN);
    pinMode(pairButton.pin, INPUT_PULLDOWN);

    pinMode(TFT_I2C_POWER, OUTPUT);
    digitalWrite(TFT_I2C_POWER, HIGH);
    delay(10);

    pinMode(TFT_BACKLITE, OUTPUT);
    digitalWrite(TFT_BACKLITE, HIGH);
    tft.init(135, 240);
    tft.setRotation(3);
    screen.setTextWrap(false);

    busReady = Wire.begin(SDA, SCL, 100000);
    Wire.setTimeOut(20);
    battmonBle::begin(estimate);
    Serial.printf("Bluetooth: %s\n", battmonBle::identifier());
    lastActivityMs = millis();
}

/// Services BLE, serial commands, measurement scheduling, and display input.
void loop() {
    battmonBle::update();
    const bool serialChanged = handleSerial();  // A USB command saved a new estimate.
    // A successful BLE or USB change requests an immediate sample.
    const bool settingsChanged = battmonBle::processRequests(estimate) || serialChanged;

    static PollSchedule polls;
    const int64_t now = esp_timer_get_time();  // Monotonic poll time in µs since boot.
    const bool sampleDue = polls.due(now);
    if (sampleDue || settingsChanged) {
        // A new estimate needs a current baseline before the next regular poll.
        latest = sampleMeasurements();
        charge.sample(latest, now, polls.missed(now));
        const uint16_t pollSeconds = polls.schedule(now, latest.current,
            !isfinite(latest.voltage) || estimate.needsFastPoll(),
            estimate.timing().maxPollSeconds, settingsChanged);
        if (sampleDue) {
            printSampleTime(Serial, now);
            printMeasurements(Serial, latest);
            printNetCharge(Serial);
            printEstimate(Serial);
            printRuntime(Serial);
            Serial.printf("Poll interval: %u s, display timeout: %u s\n",
                          pollSeconds, estimate.timing().displaySeconds);
        }
        publishReport(pollSeconds);
    }
    updateDisplay(millis(), sampleDue || settingsChanged);
    delay(2);
}
