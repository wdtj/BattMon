import 'dart:typed_data';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

/// Display names in the order used for firmware profile IDs.
const _profiles = ['Flooded', 'AGM', 'LiFePO4'];

/// Profile ID returned before the battery has been configured.
const _unconfigured = 0xff;

/// Charge sentinel for an unknown initial value or a write preserving charge.
const _keepCharge = 0xffff;

/// Full charge requires at least `voltageMv` millivolts and positive current
/// below `tailMa` milliamps for the entire duration in `seconds`.
typedef _Criteria = ({int voltageMv, int tailMa, int seconds});

/// Version 2 encodes disabled detection with all three thresholds set to zero.
const _off = (voltageMv: 0, tailMa: 0, seconds: 0);

/// The wire format uses integer mAh and hundredths of a percent.
class _Settings {
  /// Keep [profile], [capacity], [reserve], [charge], and [criteria] in the
  /// same units and order used in the settings characteristic.
  const _Settings(
    this.profile,
    this.capacity,
    this.reserve,
    this.charge,
    this.criteria,
  );

  /// Firmware battery profile index, or [_unconfigured] on first use.
  final int profile;

  /// Rated capacity in milliamp-hours, zero before configuration.
  final int capacity;

  /// Reserve threshold in hundredths of a percent of rated capacity.
  final int reserve;

  /// Starting or reported charge in hundredths of a percent, or [_keepCharge].
  final int charge;

  /// Full-charge detection limits for the selected battery.
  /// Version 1 lacks this field. Version 2 uses three zeros when disabled.
  final _Criteria? criteria;

  /// Validate [bytes] read from the settings characteristic.
  static _Settings? decode(Uint8List? bytes) {
    if (bytes == null) return null;
    // A ten-byte version 1 frame has no detection thresholds.
    final legacy = bytes.length == 10 && bytes[0] == 1;
    if (!legacy && (bytes.length != 18 || bytes[0] != 2)) return null;
    // View the little-endian fields directly in the received packet.
    final data = ByteData.sublistView(bytes);
    // Decoded detection thresholds, absent on version 1 firmware.
    _Criteria? criteria;
    if (!legacy) {
      criteria = (
        voltageMv: data.getUint16(10, Endian.little),
        tailMa: data.getUint32(12, Endian.little),
        seconds: data.getUint16(16, Endian.little),
      );
      if (criteria != _off &&
          (bytes[1] == _unconfigured ||
              criteria.voltageMv == 0 ||
              criteria.voltageMv > 18000 ||
              criteria.tailMa == 0 ||
              criteria.tailMa > 100000 ||
              criteria.seconds == 0)) {
        return null;
      }
    }
    // Combined values to check for a valid profile or an empty configuration.
    final settings = _Settings(
      bytes[1],
      data.getUint32(2, Endian.little),
      data.getUint16(6, Endian.little),
      data.getUint16(8, Endian.little),
      criteria,
    );
    if (settings.profile == _unconfigured) {
      if (settings.capacity != 0 ||
          settings.reserve != 0 ||
          settings.charge != _keepCharge) {
        return null;
      }
    } else if (settings.profile >= _profiles.length ||
        settings.capacity == 0 ||
        settings.reserve >= 10000 ||
        settings.charge > 10000) {
      return null;
    }
    return settings;
  }

  Uint8List encode() {
    // The presence of limits determines which protocol version to write.
    final limits = criteria;
    // Little-endian buffer sized to the selected settings version.
    final data = ByteData(limits == null ? 10 : 18)
      ..setUint8(0, limits == null ? 1 : 2)
      ..setUint8(1, profile)
      ..setUint32(2, capacity, Endian.little)
      ..setUint16(6, reserve, Endian.little)
      ..setUint16(8, charge, Endian.little);
    if (limits != null) {
      data
        ..setUint16(10, limits.voltageMv, Endian.little)
        ..setUint32(12, limits.tailMa, Endian.little)
        ..setUint16(16, limits.seconds, Endian.little);
    }
    return data.buffer.asUint8List();
  }
}

/// Parse decimal text directly into wire units without silently rounding it.
/// [text] may have up to [places] fractional digits. The integer result must
/// lie between [minimum] and [maximum], inclusive.
int? _parse(String text, int places, int minimum, int maximum) {
  // Trimmed user input, still in display units.
  final value = text.trim();
  if (value.isEmpty) return null;
  // Capture whole and fractional digits separately to avoid floating-point drift.
  final parts = RegExp(r'^(\d*)(?:\.(\d+))?$').firstMatch(value);
  if (parts == null) return null;
  // Digits after the decimal point, empty for a whole number.
  final fraction = parts[2] ?? '';
  if (fraction.length > places) return null;
  // Scaled integer in wire units, or null when the digits cannot be parsed.
  final result = int.tryParse('${parts[1]}${fraction.padRight(places, '0')}');
  return result != null && result >= minimum && result <= maximum
      ? result
      : null;
}

/// Format [value] for editing without a trailing decimal on whole numbers.
String _decimal(double value) =>
    value.toString().replaceFirst(RegExp(r'\.0$'), '');

/// Edits the battery settings stored on the connected BattMon.
class BatterySettingsScreen extends StatefulWidget {
  /// The optional [key] identifies this form and its editing state.
  const BatterySettingsScreen({super.key});

  @override
  State<BatterySettingsScreen> createState() => _BatterySettingsScreenState();
}

class _BatterySettingsScreenState extends State<BatterySettingsScreen> {
  /// Android bridge for settings reads and confirmed writes.
  static const _channel = MethodChannel('battmon/bluetooth');

  /// Rated bank capacity in amp-hours.
  final _capacity = TextEditingController();

  /// Charge percentage at which estimated runtime ends.
  final _reserve = TextEditingController();

  /// Starting charge in percent, blank to retain the current estimate.
  final _charge = TextEditingController();

  /// Minimum voltage in volts for full-charge detection.
  final _voltage = TextEditingController();

  /// Exclusive upper bound on charging current in amperes.
  final _tail = TextEditingController();

  /// Whole seconds for which the voltage and current must qualify.
  final _duration = TextEditingController();

  /// Whether the form enables automatic full-charge detection.
  bool _automatic = false;

  /// Validated settings read from BattMon, absent while loading or after failure.
  _Settings? _saved;

  /// Selected firmware profile index, null until a profile is chosen.
  int? _profile;

  /// Latest settings read, write, or confirmation error for the user.
  String? _error;

  /// A timeout blocks further requests on the current connection.
  bool _needsReconnect = false;

  /// Reveal validation messages after a save attempt with invalid fields.
  bool _showErrors = false;

  /// Locks editing while the write and confirmation read are in progress.
  bool _saving = false;

  @override
  void initState() {
    super.initState();
    _load();
  }

  @override
  void dispose() {
    _capacity.dispose();
    _reserve.dispose();
    _charge.dispose();
    _voltage.dispose();
    _tail.dispose();
    _duration.dispose();
    super.dispose();
  }

  /// Capacity in integer milliamp-hours, null for invalid input.
  int? get _capacityMah => _parse(_capacity.text, 3, 1, 0xffffffff);

  /// Never carry saved thresholds over to a different battery.
  void _resetCriteria() {
    // Configuration read before editing the profile or capacity.
    final saved = _saved!;
    // Retain detection limits only when editing the same battery.
    final limits = _profile == saved.profile && _capacityMah == saved.capacity
        ? saved.criteria
        : null;
    if (limits == null || limits == _off) {
      _automatic = false;
      _voltage.clear();
      _tail.clear();
      _duration.clear();
      return;
    }
    _automatic = true;
    _voltage.text = _decimal(limits.voltageMv / 1000);
    _tail.text = _decimal(limits.tailMa / 1000);
    _duration.text = limits.seconds.toString();
  }

  /// Apply the [enabled] switch state and seed an empty form on first use.
  void _toggleAutomatic(bool enabled) {
    // Valid rated capacity in mAh for the suggested tail current.
    final capacity = _capacityMah;
    if (capacity == null) return;
    setState(() {
      _automatic = enabled;
      if (enabled &&
          _duration.text.isEmpty &&
          _tail.text.isEmpty &&
          _voltage.text.isEmpty) {
        // Suggested tail current in mA at 4 A per 100 Ah of capacity.
        final suggestedMa = (capacity * 0.04).round();
        if (suggestedMa >= 1 && suggestedMa <= 100000) {
          _tail.text = _decimal(suggestedMa / 1000);
        }
        _duration.text = '180';
      }
    });
  }

  Future<void> _load() async {
    setState(() {
      _error = null;
      _saved = null;
      _showErrors = false;
    });
    try {
      // Raw settings characteristic returned by the Android bridge.
      final bytes = await _channel.invokeMethod<Uint8List>('readSettings');
      if (!mounted) return;
      // Validated settings, or null for malformed or unsupported data.
      final saved = _Settings.decode(bytes);
      if (saved == null) {
        setState(() => _error = 'BattMon returned invalid battery settings.');
        return;
      }
      // Only an existing configuration can prefill the battery fields.
      final configured = saved.profile != _unconfigured;
      setState(() {
        _saved = saved;
        _profile = configured ? saved.profile : null;
        _capacity.text = configured ? _decimal(saved.capacity / 1000) : '';
        _reserve.text = configured ? _decimal(saved.reserve / 100) : '';
        _charge.clear();
        _resetCriteria();
      });
    } on PlatformException catch (error) {
      // The platform error distinguishes a timeout from a retryable read error.
      if (_handleTimeout(error)) return;
      if (mounted) {
        setState(() => _error = error.message ?? 'Could not read settings.');
      }
    } on MissingPluginException {
      if (mounted) setState(() => _error = 'Battery settings are unavailable.');
    }
  }

  /// Check [error] for a timeout that requires a new Bluetooth connection.
  /// Android blocks further settings requests on this connection after a timeout.
  bool _handleTimeout(PlatformException error) {
    if (error.code != 'settings_timeout') return false;
    if (mounted) {
      setState(() {
        _saving = false;
        _needsReconnect = true;
        _error = 'Settings timed out. Disconnect and reconnect to BattMon, then check the saved values.';
      });
    }
    return true;
  }

  /// Write [requested] settings and confirm them against the module’s reply.
  Future<void> _save(_Settings requested) async {
    if (_saving) return;
    setState(() => _saving = true);
    try {
      // Bytes read back from the module after Android completes the write.
      final bytes = await _channel.invokeMethod<Uint8List>(
        'writeSettings',
        requested.encode(),
      );
      if (!mounted || ModalRoute.of(context)?.isCurrent != true) return;
      // The module’s applied settings, null if the reply is malformed.
      final applied = _Settings.decode(bytes);
      // Charge can drift between the write and the confirmation read.
      if (applied != null &&
          applied.profile == requested.profile &&
          applied.capacity == requested.capacity &&
          applied.reserve == requested.reserve &&
          applied.criteria == requested.criteria) {
        Navigator.pop(context, true);
        return;
      }
    } on PlatformException catch (error) {
      // A timeout error requires reconnection before the next settings request.
      if (_handleTimeout(error)) return;
      // A failed readback can follow a successful write. Never replay it.
    } on MissingPluginException {
      // The platform lost its connection to the app.
    }
    if (!mounted) return;
    setState(() {
      _saving = false;
      _error =
          'Save unconfirmed. Reload the settings to see what BattMon stored.';
    });
  }

  /// Render the loading, error, or editing state in [context].
  @override
  Widget build(BuildContext context) {
    // Colors and typography inherited by the form and error messages.
    final theme = Theme.of(context);
    // Snapshot of the validated settings for this build.
    final saved = _saved;
    return Scaffold(
      appBar: AppBar(title: const Text('Battery settings')),
      body: SafeArea(
        child: _error != null
            ? ListView(
                padding: const EdgeInsets.all(20),
                children: [
                  Text(
                    _error!,
                    style: theme.textTheme.titleMedium?.copyWith(
                      color: theme.colorScheme.error,
                    ),
                  ),
                  const SizedBox(height: 16),
                  if (_needsReconnect)
                    OutlinedButton(
                      onPressed: () => Navigator.pop(context),
                      child: const Text('Back to Settings'),
                    )
                  else
                    OutlinedButton(
                      onPressed: _load,
                      child: const Text('Reload settings'),
                    ),
                ],
              )
            : saved == null
            ? const Center(child: CircularProgressIndicator())
            : _form(saved, theme),
      ),
    );
  }

  /// Compare edits with [saved] settings and use [theme] for headings and errors.
  Widget _form(_Settings saved, ThemeData theme) {
    // Selected profile index, absent during first-time setup.
    final profile = _profile;
    // Rated capacity converted from Ah to integer mAh.
    final capacity = _capacityMah;
    // Reserve in hundredths of a percent, strictly below full charge.
    final reserve = _parse(_reserve.text, 2, 0, 9999);
    // Changing profile or capacity requires a fresh charge estimate.
    final needsCharge = profile != saved.profile || capacity != saved.capacity;
    // Starting charge in hundredths of a percent, or the keep-charge sentinel.
    final charge = !needsCharge && _charge.text.trim().isEmpty
        ? _keepCharge
        : _parse(_charge.text, 2, 0, 10000);
    // Minimum voltage in mV, zero when disabled and null for invalid input.
    final voltage = _automatic ? _parse(_voltage.text, 3, 1, 18000) : 0;
    // Exclusive current limit in mA, zero when disabled and null if invalid.
    final tail = _automatic ? _parse(_tail.text, 3, 1, 100000) : 0;
    // Required whole seconds, zero when disabled and null if invalid.
    final seconds = _automatic ? _parse(_duration.text, 0, 1, 65535) : 0;

    return SingleChildScrollView(
      padding: const EdgeInsets.all(20),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Text('Battery profile', style: theme.textTheme.titleLarge),
          const SizedBox(height: 8),
          Wrap(
            spacing: 8,
            runSpacing: 4,
            children: [
              // The chip index i doubles as the firmware profile ID.
              for (var i = 0; i < _profiles.length; i++)
                ChoiceChip(
                  label: Text(_profiles[i]),
                  labelStyle: const TextStyle(fontSize: 18),
                  selected: profile == i,
                  onSelected: _saving
                      ? null
                      : (selected) {
                          // Ignore attempts to deselect the active profile.
                          if (!selected) return;
                          setState(() {
                            _profile = i;
                            _reserve.text = i == saved.profile
                                ? _decimal(saved.reserve / 100)
                                : i == 2
                                ? '20'
                                : '50';
                            _resetCriteria();
                          });
                        },
                ),
            ],
          ),
          if (_showErrors && profile == null)
            Text(
              'Choose a profile.',
              style: TextStyle(color: theme.colorScheme.error),
            ),
          _field(
            _capacity,
            'Rated capacity',
            'Ah',
            onEdit: () {
              if (capacity != _capacityMah) _resetCriteria();
            },
            error: capacity == null
                ? 'Enter 0.001 to 4294967.295 Ah, up to 3 decimal places.'
                : null,
          ),
          _field(
            _reserve,
            'Reserve',
            '%',
            helper: 'Estimated runtime ends at this charge level.',
            error: reserve == null
                ? 'Enter 0 to 99.99%, up to 2 decimal places.'
                : null,
          ),
          _field(
            _charge,
            'Starting charge',
            '%',
            helper: needsCharge
                ? 'Enter the current charge for this battery.'
                : 'Leave blank to keep the estimate (${_decimal(saved.charge / 100)}% when opened). Enter a value to reset it.',
            error: charge == null
                ? 'Enter 0 to 100%, up to 2 decimal places.'
                : null,
          ),
          if (saved.criteria != null) ...[
            const SizedBox(height: 16),
            const Divider(),
            SwitchListTile(
              contentPadding: EdgeInsets.zero,
              title: Text(
                'Automatic full charge',
                style: theme.textTheme.titleLarge,
              ),
              subtitle: const Text(
                'Set the estimate to 100% when BattMon detects a full battery.',
              ),
              value: _automatic,
              onChanged: _saving || profile == null || capacity == null
                  ? null
                  : _toggleAutomatic,
            ),
            if (_automatic) ...[
              Text(
                'Voltage must stay at or above the threshold and current must stay positive but below the tail current for the full duration. This clears any gap in the estimate.',
                style: theme.textTheme.bodyLarge,
              ),
              _field(
                _voltage,
                'Charged voltage',
                'V',
                helper: 'Use your battery and charger specifications.',
                error: voltage == null
                    ? 'Enter 0.001 to 18 V, up to 3 decimal places.'
                    : null,
              ),
              _field(
                _tail,
                'Tail current',
                'A',
                helper: 'The suggested starting value is 4 A per 100 Ah.',
                error: tail == null
                    ? 'Enter 0.001 to 100 A, up to 3 decimal places.'
                    : null,
              ),
              _field(
                _duration,
                'Duration',
                'seconds',
                error: seconds == null
                    ? 'Enter 1 to 65535 whole seconds.'
                    : null,
              ),
            ] else if (profile == null || capacity == null)
              Text(
                'Choose a profile and enter the rated capacity first.',
                style: theme.textTheme.bodyLarge,
              )
            else if (needsCharge)
              Text(
                'Set new thresholds to enable this for the new battery.',
                style: theme.textTheme.bodyLarge,
              ),
          ],
          const SizedBox(height: 24),
          FilledButton(
            onPressed: _saving
                ? null
                : () {
                    FocusScope.of(context).unfocus();
                    if (profile == null ||
                        capacity == null ||
                        reserve == null ||
                        charge == null ||
                        voltage == null ||
                        tail == null ||
                        seconds == null) {
                      setState(() => _showErrors = true);
                      return;
                    }
                    // Omit legacy criteria. Encode zeros when disabled.
                    final criteria = saved.criteria == null
                        ? null
                        : (voltageMv: voltage, tailMa: tail, seconds: seconds);
                    _save(
                      _Settings(profile, capacity, reserve, charge, criteria),
                    );
                  },
            child: Padding(
              padding: const EdgeInsets.symmetric(vertical: 12),
              child: Text(
                _saving ? 'Saving…' : 'Save to BattMon',
                style: const TextStyle(fontSize: 18),
              ),
            ),
          ),
        ],
      ),
    );
  }

  /// Bind [controller] to a field with [label] and [unit]. Show [helper]
  /// while editing and [error] after validation. Run [onEdit] on text changes.
  Widget _field(
    TextEditingController controller,
    String label,
    String unit, {
    String? helper,
    String? error,
    VoidCallback? onEdit,
  }) {
    return Padding(
      padding: const EdgeInsets.only(top: 22),
      child: TextField(
        controller: controller,
        enabled: !_saving,
        // The controller holds the new text, so the callback value is unused.
        onChanged: (_) => setState(() => onEdit?.call()),
        keyboardType: TextInputType.numberWithOptions(
          decimal: controller != _duration,
        ),
        textInputAction: controller == (_automatic ? _duration : _charge)
            ? TextInputAction.done
            : TextInputAction.next,
        style: const TextStyle(fontSize: 24),
        decoration: InputDecoration(
          border: const OutlineInputBorder(),
          labelText: label,
          labelStyle: const TextStyle(fontSize: 20),
          floatingLabelBehavior: FloatingLabelBehavior.always,
          suffixText: unit,
          helperText: helper,
          helperStyle: const TextStyle(fontSize: 16),
          helperMaxLines: 5,
          errorText: _showErrors ? error : null,
          errorMaxLines: 5,
        ),
      ),
    );
  }
}
