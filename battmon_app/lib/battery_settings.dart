import 'dart:typed_data';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

const _profiles = ['Flooded', 'AGM', 'LiFePO4'];
const _unconfigured = 0xff;
const _keepCharge = 0xffff;

/// The wire format uses integer mAh and hundredths of a percent.
class _Settings {
  const _Settings(this.profile, this.capacity, this.reserve, this.charge);

  final int profile;
  final int capacity;
  final int reserve;
  final int charge;

  static _Settings? decode(Uint8List? bytes) {
    if (bytes == null || bytes.length != 10 || bytes[0] != 1) return null;
    final data = ByteData.sublistView(bytes);
    final settings = _Settings(
      bytes[1],
      data.getUint32(2, Endian.little),
      data.getUint16(6, Endian.little),
      data.getUint16(8, Endian.little),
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
    final data = ByteData(10)
      ..setUint8(0, 1)
      ..setUint8(1, profile)
      ..setUint32(2, capacity, Endian.little)
      ..setUint16(6, reserve, Endian.little)
      ..setUint16(8, charge, Endian.little);
    return data.buffer.asUint8List();
  }
}

/// Parse decimal text directly into wire units without silently rounding it.
int? _parse(String text, int places, int minimum, int maximum) {
  final value = text.trim();
  if (value.isEmpty) return null;
  final parts = RegExp(r'^(\d*)(?:\.(\d+))?$').firstMatch(value);
  if (parts == null) return null;
  final fraction = parts[2] ?? '';
  if (fraction.length > places) return null;
  final result = int.tryParse('${parts[1]}${fraction.padRight(places, '0')}');
  return result != null && result >= minimum && result <= maximum
      ? result
      : null;
}

String _decimal(double value) =>
    value.toString().replaceFirst(RegExp(r'\.0$'), '');

/// Edits the battery settings stored on the connected BattMon.
class BatterySettingsScreen extends StatefulWidget {
  const BatterySettingsScreen({super.key});

  @override
  State<BatterySettingsScreen> createState() => _BatterySettingsScreenState();
}

class _BatterySettingsScreenState extends State<BatterySettingsScreen> {
  static const _channel = MethodChannel('battmon/bluetooth');
  final _capacity = TextEditingController();
  final _reserve = TextEditingController();
  final _charge = TextEditingController();
  _Settings? _saved;
  int? _profile;
  String? _error;
  bool _showErrors = false;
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
    super.dispose();
  }

  Future<void> _load() async {
    setState(() {
      _error = null;
      _saved = null;
      _showErrors = false;
    });
    try {
      final bytes = await _channel.invokeMethod<Uint8List>('readSettings');
      if (!mounted) return;
      final saved = _Settings.decode(bytes);
      if (saved == null) {
        setState(() => _error = 'BattMon returned invalid battery settings.');
        return;
      }
      final configured = saved.profile != _unconfigured;
      setState(() {
        _saved = saved;
        _profile = configured ? saved.profile : null;
        _capacity.text = configured ? _decimal(saved.capacity / 1000) : '';
        _reserve.text = configured ? _decimal(saved.reserve / 100) : '';
        _charge.clear();
      });
    } on PlatformException catch (error) {
      if (mounted) {
        setState(() => _error = error.message ?? 'Could not read settings.');
      }
    } on MissingPluginException {
      if (mounted) setState(() => _error = 'Battery settings are unavailable.');
    }
  }

  Future<void> _save(_Settings requested) async {
    if (_saving) return;
    setState(() => _saving = true);
    try {
      final bytes = await _channel.invokeMethod<Uint8List>(
        'writeSettings',
        requested.encode(),
      );
      if (!mounted || ModalRoute.of(context)?.isCurrent != true) return;
      final applied = _Settings.decode(bytes);
      // Charge can drift between the write and the confirmation read.
      if (applied != null &&
          applied.profile == requested.profile &&
          applied.capacity == requested.capacity &&
          applied.reserve == requested.reserve) {
        Navigator.pop(context, true);
        return;
      }
    } on PlatformException {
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

  @override
  Widget build(BuildContext context) {
    final theme = Theme.of(context);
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

  Widget _form(_Settings saved, ThemeData theme) {
    final profile = _profile;
    final capacity = _parse(_capacity.text, 3, 1, 0xffffffff);
    final reserve = _parse(_reserve.text, 2, 0, 9999);
    final needsCharge = profile != saved.profile || capacity != saved.capacity;
    final charge = !needsCharge && _charge.text.trim().isEmpty
        ? _keepCharge
        : _parse(_charge.text, 2, 0, 10000);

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
              for (var i = 0; i < _profiles.length; i++)
                ChoiceChip(
                  label: Text(_profiles[i]),
                  labelStyle: const TextStyle(fontSize: 18),
                  selected: profile == i,
                  onSelected: _saving
                      ? null
                      : (selected) {
                          if (!selected) return;
                          setState(() {
                            _profile = i;
                            _reserve.text = i == saved.profile
                                ? _decimal(saved.reserve / 100)
                                : i == 2
                                ? '20'
                                : '50';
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
          const SizedBox(height: 24),
          FilledButton(
            onPressed: _saving
                ? null
                : () {
                    FocusScope.of(context).unfocus();
                    if (profile == null ||
                        capacity == null ||
                        reserve == null ||
                        charge == null) {
                      setState(() => _showErrors = true);
                      return;
                    }
                    _save(_Settings(profile, capacity, reserve, charge));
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

  Widget _field(
    TextEditingController controller,
    String label,
    String unit, {
    String? helper,
    String? error,
  }) {
    return Padding(
      padding: const EdgeInsets.only(top: 22),
      child: TextField(
        controller: controller,
        enabled: !_saving,
        onChanged: (_) => setState(() {}),
        keyboardType: const TextInputType.numberWithOptions(decimal: true),
        textInputAction: controller == _charge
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
