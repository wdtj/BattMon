#pragma once

#include <math.h>
#include <stdint.h>

/// Values in BLE wire order.
enum class ChargeDirection : uint8_t {
    Unavailable,  ///< Current was missing or invalid.
    Idle,         ///< Small currents still count toward net amp-hours.
    Charging,     ///< Current into the battery meets the active threshold.
    Discharging   ///< Current out of the battery meets the active threshold.
};

/// Classify signed net battery current for the LCD, BLE report and runtime estimate.
/// @param current Net amperes, positive for charging. Non-finite readings have no direction.
inline ChargeDirection chargeDirection(float current) {
    constexpr float activeAmps = 0.20f;  // Minimum active current magnitude in amperes.
    if (!isfinite(current)) return ChargeDirection::Unavailable;
    if (current >= activeAmps) return ChargeDirection::Charging;
    if (current <= -activeAmps) return ChargeDirection::Discharging;
    return ChargeDirection::Idle;
}
