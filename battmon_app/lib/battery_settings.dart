import 'dart:typed_data';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

part 'battery_presets.dart';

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

typedef _ChargeLimits = ({int low, int margin});

typedef _Timing = ({int maxPollSeconds, int displaySeconds});

bool _validTiming(_Timing t) =>
    t.maxPollSeconds >= 30 &&
    t.maxPollSeconds <= 300 &&
    t.displaySeconds >= 5 &&
    t.displaySeconds <= 3600;

bool _validChargeLimits(_ChargeLimits c) =>
    c.low >= 0 && c.margin > 0 && c.low + c.margin < 10000;

typedef _Alerts = ({int low, int high, int margin, int seconds});

bool _validAlerts(_Alerts a) =>
    a.low > 0 &&
    a.high <= 18000 &&
    a.margin > 0 &&
    a.seconds > 0 &&
    a.low + 2 * a.margin < a.high;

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
    this.alerts,
    this.chargeLimits,
    this.timing,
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
  final _Alerts? alerts;
  final _ChargeLimits? chargeLimits;
  final _Timing? timing;

  static const _lengths = [0, 10, 18, 26, 30, 34];

  /// Validate [bytes] read from the settings characteristic.
  static _Settings? decode(Uint8List? bytes, {bool preset = false}) {
    if (bytes == null || bytes.isEmpty) return null;
    final version = bytes.first;
    if (version >= _lengths.length || bytes.length != _lengths[version]) {
      return null;
    }
    // View the little-endian fields directly in the received packet.
    final data = ByteData.sublistView(bytes);
    // Decoded detection thresholds, absent on version 1 firmware.
    _Criteria? criteria;
    if (version >= 2) {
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
    _Alerts? alerts;
    if (version >= 3) {
      alerts = (
        low: data.getUint16(18, Endian.little),
        high: data.getUint16(20, Endian.little),
        margin: data.getUint16(22, Endian.little),
        seconds: data.getUint16(24, Endian.little),
      );
      if (!_validAlerts(alerts)) return null;
    }
    _ChargeLimits? chargeLimits;
    if (version >= 4) {
      chargeLimits = (
        low: data.getUint16(26, Endian.little),
        margin: data.getUint16(28, Endian.little),
      );
      if (!_validChargeLimits(chargeLimits)) return null;
    }
    _Timing? timing;
    if (version >= 5) {
      timing = (
        maxPollSeconds: data.getUint16(30, Endian.little),
        displaySeconds: data.getUint16(32, Endian.little),
      );
      if (!_validTiming(timing)) return null;
    }
    // Combined values to check for a valid profile or an empty configuration.
    final settings = _Settings(
      bytes[1],
      data.getUint32(2, Endian.little),
      data.getUint16(6, Endian.little),
      data.getUint16(8, Endian.little),
      criteria,
      alerts,
      chargeLimits,
      timing,
    );
    if (settings.profile == _unconfigured) {
      if (preset ||
          settings.capacity != 0 ||
          settings.reserve != 0 ||
          settings.charge != _keepCharge) {
        return null;
      }
    } else if (settings.profile >= _profiles.length ||
        settings.capacity == 0 ||
        settings.reserve >= 10000 ||
        (preset ? settings.charge != _keepCharge : settings.charge > 10000)) {
      return null;
    }
    return settings;
  }

  Uint8List encode() {
    // The presence of limits determines which protocol version to write.
    final limits = criteria;
    // Little-endian buffer sized to the selected settings version.
    final a = alerts;
    final c = chargeLimits;
    final t = timing;
    final version = t != null
        ? 5
        : c != null
        ? 4
        : a != null
        ? 3
        : limits != null
        ? 2
        : 1;
    final data = ByteData(_lengths[version])
      ..setUint8(0, version)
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
    if (a != null) {
      data
        ..setUint16(18, a.low, Endian.little)
        ..setUint16(20, a.high, Endian.little)
        ..setUint16(22, a.margin, Endian.little)
        ..setUint16(24, a.seconds, Endian.little);
    }
    if (c != null) {
      data
        ..setUint16(26, c.low, Endian.little)
        ..setUint16(28, c.margin, Endian.little);
    }
    if (t != null) {
      data
        ..setUint16(30, t.maxPollSeconds, Endian.little)
        ..setUint16(32, t.displaySeconds, Endian.little);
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
  final _low = TextEditingController();
  final _high = TextEditingController();
  final _lowCharge = TextEditingController();
  final _chargeMargin = TextEditingController();
  final _margin = TextEditingController();
  final _persistence = TextEditingController();
  final _duration = TextEditingController();
  final _maxPoll = TextEditingController();
  final _displayTimeout = TextEditingController();

  /// Whether the form enables automatic full-charge detection.
  bool _automatic = false;

  /// Validated settings read from BattMon, absent while loading or after failure.
  _Settings? _saved;

  /// Selected firmware profile index, null until a profile is chosen.
  int? _profile;
  String? _presetName;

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
    _maxPoll.dispose();
    _displayTimeout.dispose();
    _low.dispose();
    _high.dispose();
    _lowCharge.dispose();
    _chargeMargin.dispose();
    _margin.dispose();
    _persistence.dispose();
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
    _fillCriteria(limits);
  }

  void _fillCriteria(_Criteria? limits) {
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
      setState(() {
        _saved = saved;
        _presetName = null;
        _fill(saved);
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

  // The live _saved snapshot remains the basis for deciding whether a
  // starting charge is required, even after loading a different preset.
  void _fill(_Settings saved) {
    _showErrors = false;
    final configured = saved.profile != _unconfigured;

    _profile = configured ? saved.profile : null;
    _capacity.text = configured ? _decimal(saved.capacity / 1000) : '';
    _reserve.text = configured ? _decimal(saved.reserve / 100) : '';
    _charge.clear();
    final timing = saved.timing;
    if (timing != null) {
      _maxPoll.text = timing.maxPollSeconds.toString();
      _displayTimeout.text = timing.displaySeconds.toString();
    }
    final c = saved.chargeLimits;
    if (c != null) {
      _lowCharge.text = _decimal(c.low / 100);
      _chargeMargin.text = _decimal(c.margin / 100);
    }
    final a = saved.alerts;
    if (a != null) {
      _low.text = _decimal(a.low / 1000);
      _high.text = _decimal(a.high / 1000);
      _margin.text = _decimal(a.margin / 1000);
      _persistence.text = a.seconds.toString();
    }
    _fillCriteria(saved.criteria);
  }

  Future<void> _loadPreset() async {
    final selected = await _choosePreset(context);
    if (!mounted || selected == null) return;
    final (:name, :settings) = selected;
    final live = _saved!;
    if (settings.encode().first > live.encode().first) {
      _presetMessage(
        context,
        'Update this monitor to use all settings in this preset.',
      );
      return;
    }
    setState(() {
      _presetName = name;
      _fill(
        _Settings(
          settings.profile,
          settings.capacity,
          settings.reserve,
          _keepCharge,
          settings.criteria ?? (live.criteria == null ? null : _off),
          settings.alerts ?? live.alerts,
          settings.chargeLimits ?? live.chargeLimits,
          settings.timing ?? live.timing,
        ),
      );
    });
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
          applied.criteria == requested.criteria &&
          applied.alerts == requested.alerts &&
          applied.chargeLimits == requested.chargeLimits &&
          applied.timing == requested.timing) {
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
    final timing = saved.timing == null
        ? null
        : (
            maxPollSeconds: _parse(_maxPoll.text, 0, 30, 300) ?? 0,
            displaySeconds: _parse(_displayTimeout.text, 0, 5, 3600) ?? 0,
          );
    final chargeLimits = saved.chargeLimits == null
        ? null
        : (
            low: _parse(_lowCharge.text, 2, 0, 9998) ?? -1,
            margin: _parse(_chargeMargin.text, 2, 1, 9999) ?? 0,
          );
    final invalidChargeLimits =
        chargeLimits != null && !_validChargeLimits(chargeLimits);
    final alerts = saved.alerts == null
        ? null
        : (
            low: _parse(_low.text, 3, 1, 18000) ?? 0,
            high: _parse(_high.text, 3, 1, 18000) ?? 0,
            margin: _parse(_margin.text, 3, 1, 18000) ?? 0,
            seconds: _parse(_persistence.text, 0, 1, 65535) ?? 0,
          );
    final invalidAlerts = alerts != null && !_validAlerts(alerts);
    final seconds = _automatic ? _parse(_duration.text, 0, 1, 65535) : 0;

    Future<void> submit({required bool preset}) async {
      FocusScope.of(context).unfocus();
      if ((timing != null && !_validTiming(timing)) ||
          invalidChargeLimits ||
          invalidAlerts ||
          profile == null ||
          capacity == null ||
          reserve == null ||
          (!preset && charge == null) ||
          voltage == null ||
          tail == null ||
          seconds == null) {
        setState(() => _showErrors = true);
        return;
      }
      final settings = _Settings(
        profile,
        capacity,
        reserve,
        preset ? _keepCharge : charge!,
        saved.criteria == null
            ? null
            : (voltageMv: voltage, tailMa: tail, seconds: seconds),
        alerts,
        chargeLimits,
        timing,
      );
      if (!preset) return _save(settings);
      final name = await _savePreset(context, settings, _presetName);
      if (mounted && name != null) {
        setState(() => _presetName = name);
        _presetMessage(context, 'Saved “$name” on this phone.');
      }
    }

    return SingleChildScrollView(
      padding: const EdgeInsets.all(20),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          OutlinedButton.icon(
            onPressed: _saving ? null : _loadPreset,
            icon: const Icon(Icons.folder_open),
            label: const Text('Load preset'),
          ),
          if (_presetName != null) Text('Editing from $_presetName'),
          const SizedBox(height: 16),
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
          if (alerts != null) ...[
            const Divider(height: 32),
            Text('Voltage alerts', style: theme.textTheme.titleLarge),
            const Text(
              'Choose limits for your battery. A warning clears when voltage returns inside the limit by the recovery margin.',
            ),
            _field(
              _low,
              'Low voltage',
              'V',
              error: alerts.low == 0 ? 'Enter 0.001 to 18 V.' : null,
            ),
            _field(
              _high,
              'High voltage',
              'V',
              error: alerts.high == 0 ? 'Enter 0.001 to 18 V.' : null,
            ),
            _field(
              _margin,
              'Recovery margin',
              'V',
              error:
                  alerts.margin == 0 ||
                      alerts.low + 2 * alerts.margin >= alerts.high
                  ? 'The high limit must exceed the low limit by more than twice the positive margin.'
                  : null,
            ),
            _field(
              _persistence,
              'Alert duration',
              'seconds',
              helper:
                  'Readings must stay at or beyond the limit for this long.',
              error: alerts.seconds == 0
                  ? 'Enter 1 to 65535 whole seconds.'
                  : null,
            ),
          ],
          if (chargeLimits != null) ...[
            const Divider(height: 32),
            Text('Low charge alert', style: theme.textTheme.titleLarge),
            const Text(
              'The recovery margin is in percentage points (pp). These settings leave the runtime reserve unchanged.',
            ),
            _field(
              _lowCharge,
              'Low charge threshold',
              '%',
              error: chargeLimits.low < 0
                  ? 'Enter 0 to 99.98%, up to 2 decimal places.'
                  : null,
            ),
            _field(
              _chargeMargin,
              'Charge recovery margin',
              'pp',
              helper: invalidChargeLimits
                  ? null
                  : 'The warning clears above ${_decimal((chargeLimits.low + chargeLimits.margin) / 100)}% charge.',
              error: invalidChargeLimits
                  ? 'Use a positive margin. The threshold plus margin must be below 100%.'
                  : null,
            ),
          ],
          if (timing != null) ...[
            const Divider(height: 32),
            Text('Polling and display', style: theme.textTheme.titleLarge),
            _field(
              _maxPoll,
              'Maximum poll interval',
              'seconds',
              helper: 'The minimum is 30 seconds. After steady idle, longer intervals can delay alerts and miss short events.',
              error: timing.maxPollSeconds == 0
                  ? 'Enter 30 to 300 whole seconds.'
                  : null,
            ),
            _field(
              _displayTimeout,
              'Feather display timeout',
              'seconds',
              helper: 'The screen sleeps after this much inactivity. Bluetooth activity does not wake it.',
              error: timing.displaySeconds == 0
                  ? 'Enter 5 to 3600 whole seconds.'
                  : null,
            ),
          ],
          const SizedBox(height: 24),
          OutlinedButton.icon(
            onPressed: _saving ? null : () => submit(preset: true),
            icon: const Icon(Icons.bookmark_add_outlined),
            label: const Text('Save as preset'),
          ),
          const SizedBox(height: 8),
          FilledButton(
            onPressed: _saving ? null : () => submit(preset: false),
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
          decimal: unit != 'seconds',
        ),
        textInputAction:
            controller ==
                (_saved?.timing != null
                    ? _displayTimeout
                    : _saved?.chargeLimits != null
                    ? _chargeMargin
                    : _saved?.alerts != null
                    ? _persistence
                    : _automatic
                    ? _duration
                    : _charge)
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
