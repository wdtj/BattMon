/**
 * @file
 * @brief Feather bench diagnostics for its display, buttons, and carrier ADC.
 * @details Reports raw ADC readings and calculated electrical values over serial
 * and on the TFT. Counts debounced presses of D0, D1, and D2.
 */

#include <Arduino.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <Wire.h>

#include "../../Common/BattMonAdc.h"

namespace {
using namespace battmon;
/** @brief Time in milliseconds between ADC diagnostics. */
constexpr uint32_t sampleIntervalMs = 1000;
#ifdef BATTMON_A0_ONLY
constexpr bool hallOnly = true;  // Gather consecutive A0 readings without switching inputs.
#else
constexpr bool hallOnly = false;  // Sample A0, A1 and A2 for the normal bench report.
#endif
constexpr int samplesPerReport = 100;  // A0 conversions per averaged Hall report.

/** @brief Driver bound to the Feather's built-in TFT control pins. */
Adafruit_ST7789 tft(TFT_CS, TFT_DC, TFT_RST);

/** @brief Off-screen RGB565 buffer in the TFT's landscape orientation. */
GFXcanvas16 screen(240, 135);

/** @brief GPIO polarity and press count with debounce timing in milliseconds. */
struct Button {
    uint8_t pin;           ///< GPIO number, also used as the D-button label.
    uint8_t pressedLevel;  ///< Logic level produced by a held button.
    bool rawPressed;       ///< Most recent physical reading before debounce.
    bool pressed;          ///< Press state after the debounce interval.
    uint32_t changedAt;    ///< Uptime in ms at the last raw transition.
    unsigned count;        ///< Debounced presses since startup.
};

/** @brief D0 is active low. D1 and D2 are active high. */
Button buttons[] = {{0, LOW, false, false, 0, 0},
                    {1, HIGH, false, false, 0, 0},
                    {2, HIGH, false, false, 0, 0}};

/** @brief Distinguishes no address response from a failed or complete sample. */
enum class AdcStatus { Missing, Error, Ok };

/** @brief Result of the most recent ADC sampling attempt. */
AdcStatus adcStatus = AdcStatus::Missing;

/** @brief Signed counts for the standard three-channel bench test. */
int16_t codes[3] = {};

struct HallBatch {
    float mean;           ///< Average A0 count across the batch.
    int16_t low;          ///< Minimum A0 count in the batch.
    int16_t high;         ///< Maximum A0 count in the batch.
    uint32_t elapsedMs;   ///< Time to acquire the batch in milliseconds.
};
HallBatch hall = {};  // Most recent complete A0 batch.

/// @param now Current uptime in milliseconds for debouncing.
bool updateButtons(uint32_t now);

/** @brief Publish only complete batches of consecutive A0 conversions. */
AdcStatus sampleHall() {
    const uint32_t start = millis();  // Uptime at the start of this batch, in ms.
    int32_t sum = 0;  // Sum of signed A0 counts before averaging.
    int16_t low = INT16_MAX;  // Running minimum, seeded above normal readings.
    int16_t high = INT16_MIN;  // Running maximum, seeded below normal readings.
    // The sample index counts conversions completed in this batch.
    for (int i = 0; i < samplesPerReport; ++i) {
        int16_t code;  // Signed count from the next A0 conversion.
        if (!readChannel(0, code)) {
            return AdcStatus::Error;
        }
        sum += code;
        if (code < low) low = code;
        if (code > high) high = code;
        updateButtons(millis());
    }
    hall = {static_cast<float>(sum) / samplesPerReport, low, high, millis() - start};
    return AdcStatus::Ok;
}

/** @brief Whether the I2C bus initialized successfully in setup. */
bool busReady = false;

/**
 * @brief Probes the ADC and collects either an A0 batch or the standard A0/A1/A2 readings.
 */
AdcStatus sampleAdc() {
    if (!busReady) {
        return AdcStatus::Error;
    }
    Wire.beginTransmission(adcAddress);
    const uint8_t probe = Wire.endTransmission();  // I2C result, with 2 indicating address NACK.
    if (probe != 0) {
        return probe == 2 ? AdcStatus::Missing : AdcStatus::Error;
    }
    if (hallOnly) {
        return sampleHall();
    }
    // The channel number also indexes the destination for each signed count.
    for (uint8_t channel = 0; channel < 3; ++channel) {
        if (!readChannel(channel, codes[channel])) {
            return AdcStatus::Error;
        }
    }
    return AdcStatus::Ok;
}

/** @return The display label for the most recent ADC status. */
const char* adcMessage() {
    switch (adcStatus) {
        case AdcStatus::Missing: return "No ADC at 0x48";
        case AdcStatus::Ok: return "ADS1115 at 0x48";
        default: return "ADC / I2C error";
    }
}

/**
 * @brief Prints signed current in amps using the bench calibration.
 * @param[out] output Serial port or TFT canvas for the diagnostic text.
 * @details Positive current means charging. The A0-only test cannot validate the supply.
 */
void printCurrent(Print& output) {
    const float hallCode = hallOnly ? hall.mean : codes[0];  // Mean or single A0 count.
    const float hallVoltage = hallCode * voltsPerCount;  // Voltage at the divided Hall output in V.
    bool valid = adcStatus == AdcStatus::Ok;  // ADC success, subject to the optional supply check.
    if (!hallOnly) {
        // Hall supply in volts before the A2 divider.
        const float sensorSupply = codes[2] * voltsPerCount / sensorSupplyDivider;
        valid = valid && sensorSupply >= 4.75f && sensorSupply <= 5.25f;
    }
    // The ±100 A sensor stays near 1.5 V after the carrier divider.
    // Leave margin around its nominal 1.125–1.875 V output span.
    if (!valid || hallVoltage < 1.0f || hallVoltage > 2.0f) {
        output.println("Current: -- A");
        return;
    }

    // Signed amperes from the zero offset and bench calibration slope.
    const float current = (currentZeroCounts - hallCode) / currentCountsPerAmp;
    output.printf("Current: %+.2f A\n", current);
}

/**
 * @brief Prints battery terminal voltage after applying the A1 divider ratio.
 * @param[out] output Serial port or TFT canvas for the diagnostic text.
 * @details An unsuccessful ADC sample displays voltage as unavailable.
 */
void printBatteryVoltage(Print& output) {
    if (adcStatus != AdcStatus::Ok) {
        output.println("VBAT: -- V");
        return;
    }

    // Battery terminal voltage in volts before the divider.
    const float batteryVoltage = codes[1] * voltsPerCount * batteryDividerRatio;
    output.printf("VBAT: %.2f V\n", batteryVoltage);
}

/** @brief Draws the latest ADC diagnostics and button counts on the TFT. */
void drawScreen() {
    screen.fillScreen(ST77XX_BLACK);
    screen.setCursor(6, 2);
    screen.setTextColor(ST77XX_CYAN);
    screen.println(hallOnly ? "BattMon A0 only" : "BattMon bench");
    screen.setTextColor(adcStatus == AdcStatus::Ok ? ST77XX_GREEN : ST77XX_YELLOW);
    screen.println(adcMessage());
    screen.setTextColor(ST77XX_WHITE);
    if (hallOnly && adcStatus == AdcStatus::Ok) {
        screen.printf("Mean %d: %.2f\n", samplesPerReport, hall.mean);
        screen.printf("Range %d..%d\n", hall.low, hall.high);
        screen.printf("A0 %.6f V\n", hall.mean * voltsPerCount);
    } else if (adcStatus == AdcStatus::Ok) {
        // Analog input index for each voltage row on the TFT.
        for (uint8_t channel = 0; channel < 3; ++channel) {
            screen.printf("A%u %+.4f V\n", channel, codes[channel] * voltsPerCount);
        }
    }
    printCurrent(screen);
    if (hallOnly) {
        screen.println("Supply unchecked");
    } else {
        printBatteryVoltage(screen);
    }
    screen.setCursor(6, 118);
    screen.printf("D0:%u D1:%u D2:%u", buttons[0].count, buttons[1].count, buttons[2].count);
    tft.drawRGBBitmap(0, 0, screen.getBuffer(), screen.width(), screen.height());
}

/**
 * @brief Debounces GPIO transitions and logs each newly confirmed press.
 * @param[in] now Arduino uptime in milliseconds.
 * @return True when one or more counters changed and the display needs a redraw.
 */
bool updateButtons(uint32_t now) {
    bool changed = false;  // Whether a new press requires a redraw.
    // Update the stored debounce state and press count for each physical button.
    for (auto& button : buttons) {
        const bool rawPressed = digitalRead(button.pin) == button.pressedLevel;  // Pin state before debounce.
        if (rawPressed != button.rawPressed) {
            button.rawPressed = rawPressed;
            button.changedAt = now;
        }
        if (button.rawPressed != button.pressed && now - button.changedAt >= 25) {
            button.pressed = button.rawPressed;
            if (button.pressed) {
                Serial.printf("D%u press #%u\n", button.pin, ++button.count);
                changed = true;
            }
        }
    }
    return changed;
}
}  // namespace

/** @brief Initializes serial diagnostics, the button GPIOs, the TFT, and the I2C bus. */
void setup() {
    Serial.begin(115200);
    // Each button's active level selects the opposite pull resistor.
    for (const auto& button : buttons) {
        pinMode(button.pin, button.pressedLevel == LOW ? INPUT_PULLUP : INPUT_PULLDOWN);
    }
    pinMode(TFT_I2C_POWER, OUTPUT);
    digitalWrite(TFT_I2C_POWER, HIGH);
    delay(10);

    pinMode(TFT_BACKLITE, OUTPUT);
    digitalWrite(TFT_BACKLITE, HIGH);
    tft.init(135, 240);
    tft.setRotation(3);
    screen.setTextSize(2);
    screen.setTextWrap(false);

    busReady = Wire.begin(SDA, SCL, 100000);
    Wire.setTimeOut(20);
}

/** @brief Start each report at least a second apart, allowing longer for slow batches. */
void loop() {
    // Backdate the initial poll so the first loop takes a sample immediately.
    static uint32_t lastSample = millis() - sampleIntervalMs;
    const uint32_t now = millis();  // Uptime in ms shared by the buttons and ADC scheduler.
    bool redraw = updateButtons(now);  // Buttons and fresh measurements can both request a redraw.
    if (now - lastSample >= sampleIntervalMs) {
        lastSample = now;
        adcStatus = sampleAdc();
        Serial.println(adcMessage());
        if (hallOnly && adcStatus == AdcStatus::Ok) {
            Serial.printf("A0: n=%d mean=%.2f min=%d max=%d volts=%.6f ms=%lu (supply unchecked)\n",
                          samplesPerReport, hall.mean, hall.low, hall.high,
                          hall.mean * voltsPerCount, static_cast<unsigned long>(hall.elapsedMs));
        } else if (adcStatus == AdcStatus::Ok) {
            // Analog input index for each line in the serial report.
            for (uint8_t channel = 0; channel < 3; ++channel) {
                Serial.printf("A%u: %d counts, %+.4f V\n", channel, codes[channel],
                              codes[channel] * voltsPerCount);
            }
        }
        printCurrent(Serial);
        if (!hallOnly) {
            printBatteryVoltage(Serial);
        }
        redraw = true;
    }
    if (redraw) {
        drawScreen();
    }
    delay(2);
}
