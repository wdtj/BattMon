/** @file BattMonAdc.h
 *  @brief Shared register access and voltage scaling for the carrier ADS1115.
 */

#pragma once

#include <Arduino.h>
#include <Wire.h>

/** @brief Shared ADS1115 acquisition and carrier scaling for BattMon. */
namespace battmon {
/** @brief The carrier ADC's 7-bit I2C address. */
constexpr uint8_t adcAddress = 0x48;

/** @brief Register containing the most recent signed conversion result. */
constexpr uint8_t conversionRegister = 0;

/** @brief Register for channel and gain selection and the conversion status bit. */
constexpr uint8_t configRegister = 1;

/** @brief Config bit that starts a conversion on a write and reports completion on a read. */
constexpr uint16_t startOrReady = 0x8000;

/** @brief Single-ended A0, +/-4.096 V, single shot, 128 samples/s, comparator disabled. */
constexpr uint16_t baseConfig = 0x4383;
/** @brief ADC input volts per signed count at the configured gain. */
constexpr float voltsPerCount = 0.000125f;
/** @brief Ratio of battery terminal voltage to ADC channel A1 voltage. */
constexpr float batteryDividerRatio = 16.0f;
/** @brief Bench calibration zero in counts, measured with no Hall sensor current. */
constexpr int16_t currentZeroCounts = 11926;
/** @brief Magnitude of the bench calibration slope, in counts per amp. */
constexpr float currentCountsPerAmp = 30.37f;
/** @brief Ratio of ADC channel A2 voltage to the Hall sensor supply voltage. */
constexpr float sensorSupplyDivider = 0.6f;

/**
 * @brief Reads a 16-bit ADS1115 register in device byte order.
 * @param[in] reg Register address.
 * @param[out] value Register value, updated on success.
 * @return True if the register address was accepted and both bytes were read.
 * @pre The caller has initialized the Wire bus.
 */
inline bool readRegister(uint8_t reg, uint16_t& value) {
    Wire.beginTransmission(adcAddress);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0 || Wire.requestFrom(adcAddress, uint8_t{2}) != 2) {
        return false;
    }
    value = static_cast<uint16_t>(Wire.read()) << 8;
    value |= Wire.read();
    return true;
}

/**
 * @brief Measures one single-ended ADS1115 channel using a fresh conversion.
 * @param[in] channel Analog input index from 0 to 3.
 * @param[out] code Signed conversion count, updated on success.
 * @return True if the requested configuration was confirmed and the result was read.
 * @pre The caller has initialized the Wire bus.
 * @details Polls the conversion-ready bit within a 25 ms polling window.
 */
inline bool readChannel(uint8_t channel, int16_t& code) {
    // Single-shot request with the chosen ADC input in the multiplexer bits.
    const uint16_t config = startOrReady | baseConfig | (uint16_t{channel} << 12);
    Wire.beginTransmission(adcAddress);
    Wire.write(configRegister);
    Wire.write(static_cast<uint8_t>(config >> 8));
    Wire.write(static_cast<uint8_t>(config));
    if (Wire.endTransmission() != 0) {
        return false;
    }

    const uint32_t startedAt = millis();  // Start of the conversion timeout in ms.
    while (millis() - startedAt < 25) {
        delay(1);
        uint16_t status;  // Configuration readback with the current conversion-ready bit.
        if (!readRegister(configRegister, status) || (status & 0x7fff) != (config & 0x7fff)) {
            return false;
        }
        if (status & startOrReady) {
            uint16_t raw;  // Conversion register bits before signed interpretation.
            if (!readRegister(conversionRegister, raw)) {
                return false;
            }
            code = static_cast<int16_t>(raw);
            return true;
        }
    }
    return false;
}

}  // namespace battmon
