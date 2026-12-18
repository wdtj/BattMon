import 'dart:typed_data';

/// Charge direction reported by the Feather using its idle-current threshold.
/// In wire order, unavailable marks invalid current, idle covers the deadband,
/// and charging and discharging indicate current into and out of the battery.
enum ChargeDirection { unavailable, idle, charging, discharging }

/// Enum names also identify alert types on the Android event channel.
enum BatteryWarning {
  lowCharge('Low battery charge'),
  lowVoltage('Low battery voltage'),
  highVoltage('High battery voltage');

  const BatteryWarning(this.label);
  final String label;
}

/// One BLE telemetry sample decoded into engineering units.
class BattMonReport {
  /// Creates a sample. A null measurement means the firmware marked it unavailable.
  ///
  /// [voltage], [current], and [power] use volts, amperes, and watts. [charge]
  /// is a percentage and [runtime] is hours to reserve. The Feather supplies
  /// [direction], [unmeasuredGap], and [reserveReached] alongside those values.
  const BattMonReport({
    required this.voltage,
    required this.current,
    required this.power,
    required this.charge,
    required this.runtime,
    this.minutesToFull,
    this.pollSeconds = 30,
    required this.direction,
    required this.unmeasuredGap,
    required this.reserveReached,
    this.voltageAlert,
    this.lowChargeWarning = false,
    this.voltageEstimate = false,
  });

  /// Battery terminal voltage in volts.
  final double? voltage;

  /// Signed battery current in amperes. Positive means charging.
  final double? current;

  /// Signed battery power in watts. Positive means charging.
  final double? power;

  /// Estimated charge remaining as a percentage from 0 to 100.
  final double? charge;

  /// True until the rested-voltage starting point is replaced or synchronized.
  final bool voltageEstimate;

  /// Estimated hours to the configured reserve during sustained discharge.
  final double? runtime;

  /// Round the reported hundredths of an hour to the nearest whole minute.
  int? get minutesToReserve {
    final hours = runtime;
    return hours == null ? null : (hours * 60).round();
  }

  /// Whole minutes to full during charging, or zero for a full battery.
  final int? minutesToFull;

  /// Normal reporting cadence. Older transmitters always poll every 30 s.
  final int pollSeconds;

  Duration get staleAfter => Duration(seconds: pollSeconds + 45);

  /// Direction classified by the firmware, including idle and unavailable states.
  final ChargeDirection direction;

  /// Whether the estimate or net charge counter spans an unmeasured interval.
  final bool unmeasuredGap;

  /// Whether a valid charge estimate is at or below the configured reserve.
  final bool reserveReached;
  final BatteryWarning? voltageAlert;
  String? get voltageWarning => voltageAlert?.label;
  final bool lowChargeWarning;

  /// Decodes an 18-byte version 1 report from the GATT readings characteristic.
  ///
  /// Multi-byte fields in [bytes] are little-endian. Validity flags distinguish
  /// unavailable readings from zero. Returns null for other sizes or versions.
  static BattMonReport? decode(Uint8List bytes) {
    if (bytes.length != 18 || bytes[0] != 1) return null;

    // View multi-byte fields without copying the notification payload.
    final data = ByteData.sublistView(bytes);
    // Bit mask for valid measurements, unmeasured gaps, and reserve status.
    final flags = bytes[1];
    // Version 6 settings add a source flag without changing the report length.
    final direction = bytes[2] & 0x7f;
    // Test the zero-based bit position in the report flags.
    bool has(int bit) => (flags & (1 << bit)) != 0;

    // A tagged time with the runtime flag clear distinguishes a full battery
    // from older firmware's unused, zero-filled field while charging.
    final time = data.getUint32(14, Endian.little);
    // Idle has neither discharge runtime nor time to full. Firmware can use
    // its unused time field to tell all phones about a longer interval.
    final idleSeconds = time & 0xffff;
    final extendedIdle =
        direction == ChargeDirection.idle.index &&
        !has(4) &&
        (time & 0xffff0000) == 0x40000000 &&
        idleSeconds > 30 &&
        idleSeconds <= 300;
    final hasTimeToFull =
        direction == ChargeDirection.charging.index &&
        has(0) &&
        has(1) &&
        has(3) &&
        !has(4) &&
        (time & 0x80000000) != 0;

    return BattMonReport(
      voltageEstimate: has(3) && (bytes[2] & 0x80) != 0,
      pollSeconds: extendedIdle ? idleSeconds : 30,
      voltage: has(0) ? data.getUint16(4, Endian.little) / 1000 : null,
      current: has(1) ? data.getInt16(6, Endian.little) / 100 : null,
      power: has(2) ? data.getInt32(8, Endian.little) / 1000 : null,
      charge: has(3) ? data.getUint16(12, Endian.little) / 100 : null,
      runtime: direction == ChargeDirection.discharging.index && has(4)
          ? time / 100
          : null,
      minutesToFull: hasTimeToFull ? time & 0x7fffffff : null,
      direction: direction < ChargeDirection.values.length
          ? ChargeDirection.values[direction]
          : ChargeDirection.unavailable,
      unmeasuredGap: has(5),
      reserveReached: has(6),
      lowChargeWarning: has(7),
      voltageAlert: switch (bytes[3]) {
        1 => BatteryWarning.lowVoltage,
        2 => BatteryWarning.highVoltage,
        _ => null,
      },
    );
  }
}
