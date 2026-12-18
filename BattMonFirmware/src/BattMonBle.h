/** @file
 *  @brief Public interface for BattMon Bluetooth telemetry and pairing.
 */

#pragma once

#include <stdint.h>
#include "ChargeDirection.h"

class BatteryEstimate;

namespace battmonBle {

/**
 * @brief Battery measurements and estimate status for one BLE report.
 *
 * Use NaN for any measurement or estimate that is unavailable. Finite zero
 * values are transmitted as valid measurements.
 */
struct Report {
    float voltage;        ///< Battery terminal voltage in volts.
    float current;        ///< Net current in amperes, positive when charging.
    float power;          ///< Net power in watts, positive when charging.
    double chargePercent; ///< Estimated state of charge from 0 to 100.
    double runtimeHours;  ///< Estimated hours of discharge remaining to the reserve.
    double hoursToFull;   ///< Estimated charging hours remaining at the recent net rate.
    bool unmeasuredGap;   ///< Charge tracking contains an unmeasured interval.
    bool reserveReached;  ///< The estimate is at or below the configured reserve.
    bool lowChargeWarning;  ///< Charge warning remains active until recovery.
    uint8_t voltageWarning;  ///< Clear, low or high.
    uint16_t pollSeconds;     ///< Regular polling interval following this report.
    bool voltageEstimate;     ///< Charge was initialized from rested terminal voltage.
};

/**
 * @brief Initialize the BLE service from Arduino setup.
 *
 * Call once before publishing or servicing reports. Advertising starts after
 * GATT registration and the first successful report update.
 */
void begin(const BatteryEstimate& estimate);

/**
 * @brief Service queued report updates and connection timeouts.
 *
 * Call frequently on the Arduino loop task. Notifications are queued by the
 * Bluetooth task after the matching report is committed to the GATT database.
 */
void update();

/// Loop-only. Require a reconnect window after starting advertising or losing
/// the last link, no pairing or links, and no outstanding reports or alert saves.
bool canSleep();

/// Stop advertising and confirm there was no connection racing the stop.
/// A false result leaves monitoring enabled. On true, call cancelSleep() if
/// local input, a pending poll or a failed checkpoint prevents sleeping.
bool pauseForSleep();
void cancelSleep();

/// Last check before deep sleep. A false result cancels the pause. After true
/// the controller is off and the caller must enter deep sleep immediately.
bool shutdownForSleep();

/// Respond to protected settings, name and alert requests on the measurement loop.
/// @param[in,out] estimate Battery estimator that supplies reads and validates and saves writes.
/// @param measureRestedPercent Take a fresh sample only for a confirmed voltage initialization.
/// @return True when an accepted settings write needs a fresh report.
bool processRequests(BatteryEstimate& estimate, double (*measureRestedPercent)(uint8_t profile));

/**
 * @brief Queue the latest report for the read characteristic and notifications.
 * @param report Measurements and estimate status, using the units in Report.
 * @param direction Charge direction for these measurements.
 *
 * Call on the Arduino loop task. Reports awaiting submission are coalesced
 * into the most recent sample. Notifications require an authenticated
 * connection with an active subscription.
 */
void publish(const Report& report, ChargeDirection direction);

/** @brief Open a two-minute window for a new bond. */
void startPairing();

/** @brief Close the enrollment window without disconnecting an established subscriber. */
void stopPairing();

/// Only the local button confirmation can start a clear-all operation.
enum class ClearStatus { Idle, Clearing, Cleared, Failed };
bool clearPairings();
ClearStatus clearStatus();

/** @return Whole seconds remaining in the enrollment window, rounded up, or zero when closed. */
uint32_t pairingSeconds();

/** @return The factory identifier. The pointer remains valid for the lifetime of the firmware. */
const char* identifier();

/// Custom name when the built-in TFT font can display it. Empty otherwise.
const char* displayName();

/** @return The active enrollment code or noPasskey. Display only while the window is open. */
uint32_t passkey();

/** @brief Value outside the six-digit range used when no enrollment code is pending. */
constexpr uint32_t noPasskey = 1000000;

}  // namespace battmonBle
