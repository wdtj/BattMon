import 'dart:typed_data';

/// Charge direction reported by the Feather using its idle-current threshold.
/// In wire order, unavailable marks invalid current, idle covers the deadband,
/// and charging and discharging indicate current into and out of the battery.
enum ChargeDirection { unavailable, idle, charging, discharging }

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
    required this.direction,
    required this.unmeasuredGap,
    required this.reserveReached,
  });

  /// Battery terminal voltage in volts.
  final double? voltage;

  /// Signed battery current in amperes. Positive means charging.
  final double? current;

  /// Signed battery power in watts. Positive means charging.
  final double? power;

  /// Estimated charge remaining as a percentage from 0 to 100.
  final double? charge;

  /// Estimated hours to the configured reserve during sustained discharge.
  final double? runtime;

  /// Direction classified by the firmware, including idle and unavailable states.
  final ChargeDirection direction;

  /// Whether the estimate or net charge counter spans an unmeasured interval.
  final bool unmeasuredGap;

  /// Whether a valid charge estimate is at or below the configured reserve.
  final bool reserveReached;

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
    // Wire index into ChargeDirection, checked before looking up the label.
    final direction = bytes[2];
    // Test the zero-based bit position in the report flags.
    bool has(int bit) => (flags & (1 << bit)) != 0;

    return BattMonReport(
      voltage: has(0) ? data.getUint16(4, Endian.little) / 1000 : null,
      current: has(1) ? data.getInt16(6, Endian.little) / 100 : null,
      power: has(2) ? data.getInt32(8, Endian.little) / 1000 : null,
      charge: has(3) ? data.getUint16(12, Endian.little) / 100 : null,
      runtime: has(4) ? data.getUint32(14, Endian.little) / 100 : null,
      direction: direction < ChargeDirection.values.length
          ? ChargeDirection.values[direction]
          : ChargeDirection.unavailable,
      unmeasuredGap: has(5),
      reserveReached: has(6),
    );
  }
}
