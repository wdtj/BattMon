import 'dart:typed_data';

import 'package:flutter/foundation.dart' show Listenable, listEquals;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

part 'battery_presets.dart';

/// Display names in the order used for firmware profile IDs.
const _profiles = ['Flooded', 'AGM', 'LiFePO4'];

/// Profile ID returned before the battery has been configured.
const _unconfigured = 0xff;

/// Charge sentinel for an unknown initial value or a write preserving charge.
const _keepCharge = 0xffff;

/// Settings v6 uses spare charge values without growing the packet.
const _waitForFull = 0xfffe;
const _restedVoltage = 0xfffd; // Write only. The Feather takes a fresh sample.
const _voltageFlag = 0x4000; // Read only. The low bits hold the running charge.

enum _Start { keep, known, wait, voltage }

/// Full charge requires at least `voltageMv` millivolts and positive current
/// below `tailMa` milliamps for the entire duration in `seconds`.
typedef _Criteria = ({int voltageMv, int tailMa, int seconds});

/// Version 2 encodes disabled detection with all three thresholds set to zero.
const _off = (voltageMv: 0, tailMa: 0, seconds: 0);

typedef _ChargeLimits = ({int low, int margin});

typedef _Timing = ({int maxPollSeconds, int displaySeconds});

/// Settings v7 stores efficiency in hundredths of a percent and the
/// dimensionless Peukert exponent in thousandths.
typedef _Factors = ({int efficiency, int peukert});

_Factors _profileFactors(int profile) => profile == 2
    ? (efficiency: 9800, peukert: 1010)
    : (efficiency: 9500, peukert: 1250);

bool _validFactors(_Factors factors) =>
    factors.efficiency >= 1 &&
    factors.efficiency <= 10000 &&
    factors.peukert >= 1000 &&
    factors.peukert <= 2000;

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
    this.version,
    this.profile,
    this.capacity,
    this.reserve,
    this.charge,
    this.criteria,
    this.alerts,
    this.chargeLimits,
    this.timing,
    this.factors, {
    this.revision,
  });

  final int version;

  /// Firmware battery profile index, or [_unconfigured] on first use.
  final int profile;

  /// Rated capacity in milliamp-hours, zero before configuration.
  final int capacity;

  /// Reserve threshold in hundredths of a percent of rated capacity.
  final int reserve;

  /// Starting or reported charge in hundredths of a percent, or a command.
  final int charge;

  bool get voltageEstimate =>
      charge >= _voltageFlag && charge <= _voltageFlag + 10000;

  /// Full-charge detection limits for the selected battery.
  /// Version 1 lacks this field. Version 2 uses three zeros when disabled.
  final _Criteria? criteria;
  final _Alerts? alerts;
  final _ChargeLimits? chargeLimits;
  final _Timing? timing;
  final _Factors? factors;

  /// Only a live v8 settings packet carries the monitor's revision.
  final int? revision;

  static const _lengths = [0, 10, 18, 26, 30, 34, 34, 38, 42];

  /// Validate [bytes] read from the settings characteristic.
  static _Settings? decode(Uint8List? bytes, {bool preset = false}) {
    if (bytes == null || bytes.isEmpty) return null;
    final version = bytes.first;
    if (version >= _lengths.length ||
        bytes.length != _lengths[version] ||
        (preset && version >= 8)) {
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
    _Factors? factors;
    if (version >= 7) {
      factors = (
        efficiency: data.getUint16(34, Endian.little),
        peukert: data.getUint16(36, Endian.little),
      );
      if (bytes[1] == _unconfigured
          ? factors != (efficiency: 0, peukert: 0)
          : !_validFactors(factors)) {
        return null;
      }
    }
    // Combined values to check for a valid profile or an empty configuration.
    final settings = _Settings(
      version,
      bytes[1],
      data.getUint32(2, Endian.little),
      data.getUint16(6, Endian.little),
      data.getUint16(8, Endian.little),
      criteria,
      alerts,
      chargeLimits,
      timing,
      factors,
      revision: version >= 8 ? data.getUint32(38, Endian.little) : null,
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
        settings.reserve >= 10000) {
      return null;
    } else if (preset) {
      if (settings.charge != _keepCharge) return null;
    } else if (settings.charge > 10000 &&
        !(version >= 6 &&
            ((settings.charge == _waitForFull && criteria != _off) ||
                (settings.voltageEstimate && settings.profile != 2)))) {
      return null;
    }
    return settings;
  }

  // The charge changes as the battery runs. Compare it separately when
  // verifying a requested starting method, never as an edit to the settings.
  bool sameConfiguration(_Settings other) =>
      version == other.version &&
      profile == other.profile &&
      capacity == other.capacity &&
      reserve == other.reserve &&
      criteria == other.criteria &&
      alerts == other.alerts &&
      chargeLimits == other.chargeLimits &&
      timing == other.timing &&
      factors == other.factors;

  // Older monitors expose the starting method but no revision. A change
  // in source is distinguishable from normal movement of the percentage.
  bool sameSnapshot(_Settings other) =>
      revision == other.revision &&
      sameConfiguration(other) &&
      (revision != null ||
          ((charge == _waitForFull) == (other.charge == _waitForFull) &&
              voltageEstimate == other.voltageEstimate));

  /// Allow charge to drift between write and readback, but verify a requested
  /// reset actually changed the estimate's source.
  bool confirmsCharge(int requested) => switch (requested) {
    _keepCharge => true,
    _waitForFull => charge == _waitForFull,
    _restedVoltage => voltageEstimate,
    _ => charge <= 10000,
  };

  Uint8List encode() {
    final limits = criteria;
    // Little-endian buffer sized to the selected settings version.
    final a = alerts;
    final c = chargeLimits;
    final t = timing;
    final f = factors;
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
    if (f != null) {
      data
        ..setUint16(34, f.efficiency, Endian.little)
        ..setUint16(36, f.peukert, Endian.little);
    }
    if (version >= 8) data.setUint32(38, revision!, Endian.little);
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
  const BatterySettingsScreen({
    super.key,
    this.refresh,
    this.timingOnly = false,
  });

  final bool timingOnly;

  /// Hints from the connected monitor or a return to the foreground.
  final Listenable? refresh;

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

  final _factorSection = GlobalKey();
  final _efficiency = TextEditingController();
  final _peukert = TextEditingController();

  /// Known starting charge in percent.
  final _charge = TextEditingController();
  final _startSection = GlobalKey();
  _Start _start = _Start.keep;
  bool _restConfirmed = false;
  String? _startError;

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
  bool _presetBusy = false;
  bool _reading = false;
  bool _refreshDue = false;
  bool _conflict = false;
  String? _refreshError;

  // Compare the raw draft so incomplete numbers and unsubmitted choices
  // survive a remote change, including edits made while a read is in flight.
  List<Object?> _baseline = const [];
  List<Object?> get _draft => [
    _profile,
    _capacity.text,
    _reserve.text,
    _efficiency.text,
    _peukert.text,
    _start,
    _charge.text,
    _restConfirmed,
    _automatic,
    _voltage.text,
    _tail.text,
    _duration.text,
    _low.text,
    _high.text,
    _margin.text,
    _persistence.text,
    _lowCharge.text,
    _chargeMargin.text,
    _maxPoll.text,
    _displayTimeout.text,
  ];

  bool get _canSave =>
      !_saving &&
      !_presetBusy &&
      !_reading &&
      !_conflict &&
      _refreshError == null;

  @override
  void initState() {
    super.initState();
    widget.refresh?.addListener(_refresh);
    _load();
  }

  @override
  void didUpdateWidget(BatterySettingsScreen oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.refresh != widget.refresh) {
      oldWidget.refresh?.removeListener(_refresh);
      widget.refresh?.addListener(_refresh);
    }
  }

  @override
  void dispose() {
    widget.refresh?.removeListener(_refresh);
    _capacity.dispose();
    _reserve.dispose();
    _efficiency.dispose();
    _peukert.dispose();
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

  bool get _sameBattery =>
      _profile == _saved!.profile && _capacityMah == _saved!.capacity;

  bool get _waiting =>
      _start == _Start.wait ||
      (_start == _Start.keep && _saved!.charge == _waitForFull);

  /// Initial charge and rest confirmation apply only to one battery.
  void _resetStart() {
    _start = _sameBattery ? _Start.keep : _Start.known;
    _charge.clear();
    _restConfirmed = false;
    _startError = null;
  }

  /// Initialization and model inputs are several screens above Save.
  void _showSection(GlobalKey key) {
    WidgetsBinding.instance.addPostFrameCallback((_) {
      final section = key.currentContext;
      if (section != null) Scrollable.ensureVisible(section);
    });
  }

  void _fillFactors(_Factors factors) {
    _efficiency.text = _decimal(factors.efficiency / 100);
    _peukert.text = _decimal(factors.peukert / 1000);
  }

  /// Never carry saved thresholds over to a different battery.
  void _resetCriteria() {
    if (_saved!.version >= 6) _resetStart();
    _fillCriteria(_sameBattery ? _saved!.criteria : null);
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

  /// Suggest the tail current at 4 A per 100 Ah and require a user-supplied
  /// charged voltage. Do not replace limits already entered for this bank.
  void _seedCriteria() {
    final capacity = _capacityMah;
    if (capacity == null ||
        _duration.text.isNotEmpty ||
        _tail.text.isNotEmpty ||
        _voltage.text.isNotEmpty) {
      return;
    }
    final suggestedMa = (capacity * 0.04).round();
    if (suggestedMa >= 1 && suggestedMa <= 100000) {
      _tail.text = _decimal(suggestedMa / 1000);
    }
    _duration.text = '180';
  }

  // Android permits a single outstanding settings operation. A new report
  // during a read can reflect a later save, so keep one follow-up read.
  void _refresh() {
    if (_conflict || _error != null || _needsReconnect) return;
    if (_reading || _saving) {
      _refreshDue = true;
      return;
    }
    _load(refresh: true);
  }

  Future<_Settings> _readSettings() async {
    final bytes = await _channel.invokeMethod<Uint8List>('readSettings');
    final settings = _Settings.decode(bytes);
    if (settings == null) {
      throw PlatformException(
        code: 'invalid_settings',
        message: 'BattMon returned invalid battery settings.',
      );
    }
    return settings;
  }

  Future<void> _load({bool refresh = false}) async {
    if (_reading || _saving) return;
    setState(() {
      _reading = true;
      _refreshDue = false;
      if (!refresh) {
        _error = _refreshError = null;
        _conflict = false;
        _saved = null;
      }
    });
    try {
      final saved = await _readSettings();
      if (!mounted) return;
      _refreshError = null;
      final previous = _saved;
      if (previous != null) {
        if (previous.sameSnapshot(saved)) return;
        if (!listEquals(_baseline, _draft)) {
          _conflict = true;
          return;
        }
      }
      _saved = saved;
      _presetName = null;
      _fill(saved);
      _baseline = _draft;
    } on PlatformException catch (error) {
      if (!mounted) return;
      if (refresh) {
        _refreshFailed(error);
      } else if (!_handleTimeout(error)) {
        _error = error.message ?? 'Could not read settings.';
      }
    } on MissingPluginException {
      if (refresh) {
        _refreshFailed();
      } else {
        _error = 'Battery settings are unavailable.';
      }
    } finally {
      if (mounted) {
        setState(() => _reading = false);
        if (_refreshDue) _refresh();
      }
    }
  }

  void _refreshFailed([PlatformException? error]) {
    _needsReconnect = error?.code == 'settings_timeout';
    _refreshError = _needsReconnect
        ? 'Settings timed out. Disconnect and reconnect to BattMon before saving.'
        : 'Could not check for changes. Retry before saving.';
  }

  // A preset supplies battery parameters only. Decide whether to keep the
  // estimate by comparing them with the connected module's actual settings.
  void _fill(_Settings saved) {
    _showErrors = false;
    final configured = saved.profile != _unconfigured;

    _profile = configured ? saved.profile : null;
    _capacity.text = configured ? _decimal(saved.capacity / 1000) : '';
    _reserve.text = configured ? _decimal(saved.reserve / 100) : '';
    if (configured && saved.factors != null) _fillFactors(saved.factors!);
    _resetStart();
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
    if (_waiting) _seedCriteria();
  }

  // A preset dialog can open after a native storage read. Keep it from
  // covering a save in progress or starting a second preset operation.
  Future<void> _usePreset(Future<void> Function() action) async {
    if (_saving || _presetBusy) return;
    setState(() => _presetBusy = true);
    try {
      await action();
    } finally {
      if (mounted) setState(() => _presetBusy = false);
    }
  }

  Future<void> _loadPreset() async {
    final selected = await _choosePreset(context);
    if (!mounted || selected == null) return;
    final (:name, :settings) = selected;
    final live = _saved!;
    if (settings.version > live.version) {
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
          live.version,
          settings.profile,
          settings.capacity,
          settings.reserve,
          _keepCharge,
          settings.criteria ?? (live.criteria == null ? null : _off),
          settings.alerts ?? live.alerts,
          settings.chargeLimits ?? live.chargeLimits,
          live.timing,
          // Older presets used fixed factors for their own profile.
          settings.factors ??
              (live.version >= 7 ? _profileFactors(settings.profile) : null),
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
    if (!_canSave) return;
    setState(() => _saving = true);
    // Older monitors have no atomic revision check. Detect changes made
    // since the form opened before sending them a legacy write.
    if (requested.version < 8) {
      try {
        final latest = await _readSettings();
        if (!mounted || ModalRoute.of(context)?.isCurrent != true) return;
        if (!_saved!.sameSnapshot(latest)) _conflict = true;
      } on PlatformException catch (error) {
        _refreshFailed(error);
      } on MissingPluginException {
        _refreshFailed();
      }
      if (!mounted) return;
      if (_conflict || _refreshError != null) {
        setState(() => _saving = false);
        return;
      }
    }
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
          applied.sameConfiguration(requested) &&
          applied.confirmsCharge(requested.charge)) {
        Navigator.pop(context, true);
        return;
      }
    } on PlatformException catch (error) {
      // A timeout error requires reconnection before the next settings request.
      if (_handleTimeout(error)) return;
      if (error.code == 'settings_stale' && mounted) {
        setState(() {
          _saving = false;
          _conflict = true;
        });
        return;
      }
      if (error.code == 'initialization_rejected' && mounted) {
        setState(() {
          _saving = false;
          _restConfirmed = false;
          _startError = error.message ?? 'Starting charge rejected.';
        });
        _showSection(_startSection);
        if (_refreshDue) _refresh();
        return;
      }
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
      appBar: AppBar(
        title: Text(
          widget.timingOnly ? 'Polling and display' : 'Battery settings',
        ),
      ),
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
            : LayoutBuilder(
                builder: (context, bounds) => Column(
                  children: [
                    if (_conflict || _refreshError != null)
                      ConstrainedBox(
                        constraints: BoxConstraints(
                          maxHeight: bounds.maxHeight * 0.6,
                        ),
                        child: SingleChildScrollView(
                          child: _changeNotice(theme),
                        ),
                      ),
                    Expanded(
                      child: widget.timingOnly
                          ? _timingForm(saved)
                          : _form(saved, theme),
                    ),
                  ],
                ),
              ),
      ),
    );
  }

  // Keep the warning and recovery action visible even at the end of the form.
  Widget _changeNotice(ThemeData theme) {
    return Material(
      color: theme.colorScheme.errorContainer,
      child: Padding(
        padding: const EdgeInsets.fromLTRB(20, 12, 20, 4),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Text(
              _refreshError ?? 'Settings changed on BattMon. Your edits are still here. Reload before saving.',
              style: TextStyle(color: theme.colorScheme.onErrorContainer),
            ),
            if (!_needsReconnect)
              TextButton(
                onPressed: _reading || _presetBusy
                    ? null
                    : _conflict
                    ? _load
                    : _refresh,
                child: Text(_conflict ? 'Discard edits and reload' : 'Retry'),
              ),
          ],
        ),
      ),
    );
  }

  Widget _timingForm(_Settings saved) {
    if (saved.timing == null || saved.profile == _unconfigured) {
      return ListView(
        padding: const EdgeInsets.all(20),
        children: [
          Text(
            saved.timing == null
                ? 'Update the Feather firmware to change polling and display settings.'
                : 'Configure the battery in Battery settings before changing polling and display.',
          ),
        ],
      );
    }
    // Poll interval and display timeout in whole seconds.
    final timing = (
      maxPollSeconds: _parse(_maxPoll.text, 0, 30, 300) ?? 0,
      displaySeconds: _parse(_displayTimeout.text, 0, 5, 3600) ?? 0,
    );

    Future<void> submit() async {
      FocusScope.of(context).unfocus();
      if (!_validTiming(timing)) {
        setState(() => _showErrors = true);
        return;
      }
      // The Feather accepts one revisioned snapshot for both pages.
      await _save(
        _Settings(
          saved.version,
          saved.profile,
          saved.capacity,
          saved.reserve,
          _keepCharge,
          saved.criteria,
          saved.alerts,
          saved.chargeLimits,
          timing,
          saved.factors,
          revision: saved.revision,
        ),
      );
    }

    return SingleChildScrollView(
      padding: const EdgeInsets.all(20),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          _field(
            _maxPoll,
            'Maximum poll interval',
            'seconds',
            helper: 'During idle periods, longer intervals save power but can delay reconnection. The Feather still measures every 30 seconds.',
            error: timing.maxPollSeconds == 0
                ? 'Enter 30 to 300 whole seconds.'
                : null,
          ),
          _field(
            _displayTimeout,
            'Feather display timeout',
            'seconds',
            helper: 'The screen sleeps after this much inactivity. Press any Feather button to wake it.',
            error: timing.displaySeconds == 0
                ? 'Enter 5 to 3600 whole seconds.'
                : null,
          ),

          const SizedBox(height: 24),
          FilledButton(
            onPressed: _canSave ? submit : null,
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

  /// Compare edits with [saved] settings and use [theme] for headings and errors.
  Widget _form(_Settings saved, ThemeData theme) {
    // Selected profile index, absent during first-time setup.
    final profile = _profile;
    // Rated capacity converted from Ah to integer mAh.
    final capacity = _capacityMah;
    // Reserve in hundredths of a percent, strictly below full charge.
    final reserve = _parse(_reserve.text, 2, 0, 9999);
    final factors = saved.version < 7 || profile == null
        ? null
        : (
            efficiency: _parse(_efficiency.text, 2, 1, 10000) ?? 0,
            peukert: _parse(_peukert.text, 3, 1000, 2000) ?? 0,
          );
    final invalidFactors = factors != null && !_validFactors(factors);
    // Older firmware treats a blank field as keep only for the same bank.
    final legacy = saved.version < 6;
    final knownCharge = _parse(_charge.text, 2, 0, 10000);
    final charge = legacy
        ? (_sameBattery && _charge.text.trim().isEmpty
              ? _keepCharge
              : knownCharge)
        : switch (_start) {
            _Start.keep => _sameBattery ? _keepCharge : null,
            _Start.known => knownCharge,
            _Start.wait => _waitForFull,
            _Start.voltage =>
              _restConfirmed && profile != 2 ? _restedVoltage : null,
          };
    final automatic = _automatic || _waiting;
    // Minimum voltage in mV, zero when disabled and null for invalid input.
    final voltage = automatic ? _parse(_voltage.text, 3, 1, 18000) : 0;
    // Exclusive current limit in mA, zero when disabled and null if invalid.
    final tail = automatic ? _parse(_tail.text, 3, 1, 100000) : 0;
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
    final seconds = automatic ? _parse(_duration.text, 0, 1, 65535) : 0;

    Future<void> submit({required bool preset}) async {
      FocusScope.of(context).unfocus();
      if (invalidChargeLimits ||
          invalidAlerts ||
          invalidFactors ||
          profile == null ||
          capacity == null ||
          reserve == null ||
          (!preset && charge == null) ||
          voltage == null ||
          tail == null ||
          seconds == null) {
        setState(() => _showErrors = true);
        if (invalidFactors) {
          _showSection(_factorSection);
        } else if (!legacy &&
            ((!preset && charge == null) ||
                (_waiting &&
                    (voltage == null || tail == null || seconds == null)))) {
          _showSection(_startSection);
        }
        return;
      }
      // A preset carries no starting charge. When the factors match the
      // profile defaults, v5 can represent the entire preset.
      final portablePreset =
          preset &&
          saved.version >= 6 &&
          (factors == null || factors == _profileFactors(profile));
      // Presets never carry a monitor's revision. Custom factors need v7.
      final settings = _Settings(
        portablePreset
            ? 5
            : preset && saved.version >= 7
            ? 7
            : saved.version,
        profile,
        capacity,
        reserve,
        preset ? _keepCharge : charge!,
        saved.criteria == null
            ? null
            : (voltageMv: voltage, tailMa: tail, seconds: seconds),
        alerts,
        chargeLimits,
        saved.timing,
        portablePreset ? null : factors,
        revision: preset ? null : saved.revision,
      );
      if (!preset) return _save(settings);
      await _usePreset(() async {
        final name = await _savePreset(context, settings, _presetName);
        if (mounted && name != null) {
          if (_saved == saved) setState(() => _presetName = name);
          _presetMessage(context, 'Saved “$name” on this phone.');
        }
      });
    }

    return SingleChildScrollView(
      padding: const EdgeInsets.all(20),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          OutlinedButton.icon(
            onPressed: _saving || _presetBusy
                ? null
                : () => _usePreset(_loadPreset),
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
                            final original = saved.factors;
                            if (original != null) {
                              _fillFactors(
                                i == saved.profile
                                    ? original
                                    : _profileFactors(i),
                              );
                            }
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
            helper: switch (profile) {
              null => null,
              2 =>
                'Use the manufacturer’s rated capacity for the LiFePO4 bank.',
              _ => 'Use the bank’s 20-hour capacity rating (C20).',
            },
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
          if (profile != null && factors != null) ...[
            const SizedBox(height: 16),
            Text(
              'Charge and discharge factors',
              key: _factorSection,
              style: theme.textTheme.titleLarge,
            ),
            const Text(
              'Use the profile defaults unless your battery manufacturer specifies other values.',
            ),
            _field(
              _efficiency,
              'Charge efficiency',
              '%',
              helper: 'Percentage of incoming amp-hours added to the estimate.',
              error: factors.efficiency == 0
                  ? 'Enter 0.01 to 100%, up to 2 decimal places.'
                  : null,
            ),
            _field(
              _peukert,
              'Peukert exponent',
              '',
              helper: 'A higher exponent reduces estimated runtime under heavy loads.',
              error: factors.peukert == 0
                  ? 'Enter 1 to 2, up to 3 decimal places.'
                  : null,
            ),
            Align(
              alignment: Alignment.centerLeft,
              child: TextButton(
                onPressed: _saving
                    ? null
                    : () => setState(
                        () => _fillFactors(_profileFactors(profile)),
                      ),
                child: const Text('Reset factors to profile defaults'),
              ),
            ),
          ],
          if (!legacy && profile != null && capacity != null)
            _startChoices(saved, profile, theme),
          if (legacy ||
              (_start == _Start.known && profile != null && capacity != null))
            _field(
              _charge,
              legacy ? 'Starting charge' : 'Known charge',
              '%',
              helper: legacy && _sameBattery
                  ? 'Leave blank to keep the estimate (${_decimal(saved.charge / 100)}% when opened). Enter a value to reset it.'
                  : 'Enter the current charge for this battery.',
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
              subtitle: Text(
                _waiting ? 'Required while waiting for full charge.' : 'Set the estimate to 100% when BattMon detects a full battery.',
              ),
              value: automatic,
              onChanged:
                  _saving || _waiting || profile == null || capacity == null
                  ? null
                  : (enabled) => setState(() {
                      _automatic = enabled;
                      if (enabled) _seedCriteria();
                    }),
            ),
            if (automatic) ...[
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
            else if (!_sameBattery)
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
          const SizedBox(height: 24),
          OutlinedButton.icon(
            onPressed: _saving || _presetBusy
                ? null
                : () => submit(preset: true),
            icon: const Icon(Icons.bookmark_add_outlined),
            label: const Text('Save as preset'),
          ),
          const SizedBox(height: 8),
          FilledButton(
            onPressed: _canSave ? () => submit(preset: false) : null,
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

  Widget _startChoices(_Settings saved, int profile, ThemeData theme) {
    Widget choice(_Start mode, String label) => ChoiceChip(
      label: Text(label),
      selected: _start == mode,
      onSelected: _saving
          ? null
          : (selected) {
              if (!selected) return;
              setState(() {
                _start = mode;
                _restConfirmed = false;
                _startError = null;
                if (_waiting) _seedCriteria();
              });
            },
    );

    final voltageRange = profile == 0 ? '11.51–12.73 V' : '11.64–12.84 V';
    return Column(
      key: _startSection,
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        const SizedBox(height: 16),
        Text('Starting charge', style: theme.textTheme.titleLarge),
        if (_startError != null)
          Text(_startError!, style: TextStyle(color: theme.colorScheme.error)),
        if (_sameBattery) ...[
          const SizedBox(height: 4),
          Text(
            saved.charge == _waitForFull
                ? 'Estimate pending'
                : saved.voltageEstimate
                ? 'Voltage estimate · ${_decimal((saved.charge - _voltageFlag) / 100)}% when opened'
                : 'Estimate · ${_decimal(saved.charge / 100)}% when opened',
          ),
        ],
        const SizedBox(height: 8),
        Wrap(
          spacing: 8,
          runSpacing: 4,
          children: [
            if (_sameBattery) choice(_Start.keep, 'Keep current'),
            choice(_Start.known, 'Enter percentage'),
            choice(_Start.wait, 'Wait for full charge'),
            if (profile != 2) choice(_Start.voltage, 'Use rested voltage'),
          ],
        ),
        if (_start == _Start.keep)
          const Text(
            'Replacing the battery? Choose a new starting charge even if the profile and capacity match.',
          ),
        if (_start == _Start.wait)
          const Text(
            'Saving clears the previous estimate. Voltage and current remain available until full charge sets the estimate to 100%.',
          ),
        if (_start == _Start.voltage) ...[
          Text(
            'BattMon will measure voltage when you save. A rough estimate requires idle current and a reading within $voltageRange.',
          ),
          CheckboxListTile(
            contentPadding: EdgeInsets.zero,
            value: _restConfirmed,
            onChanged: _saving
                ? null
                : (checked) => setState(() {
                    _restConfirmed = checked == true;
                    _startError = null;
                  }),
            title: Text(
              'The Trojan 12 V ${_profiles[profile]} table applies to my battery. It has rested without charging or discharging for at least 6 hours.',
            ),
            subtitle: const Text(
              'Trojan recommends 24 hours of rest for best results (User’s Guide, Table 7).',
            ),
          ),
          if (_showErrors && !_restConfirmed)
            Text(
              'Confirm the table and rest period or choose another method.',
              style: TextStyle(color: theme.colorScheme.error),
            ),
        ],
      ],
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
                (widget.timingOnly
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
          suffixText: unit.isEmpty ? null : unit,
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
