import 'dart:async';

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'battmon_report.dart';

/// Starts the BattMon Flutter app.
void main() => runApp(const MyApp());

/// Hosts the monitor screen and the app's light and dark themes.
class MyApp extends StatelessWidget {
  const MyApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'BattMon',
      theme: ThemeData(colorSchemeSeed: const Color(0xFF21624E)),
      darkTheme: ThemeData(
        colorSchemeSeed: const Color(0xFF76CEAB),
        brightness: Brightness.dark,
      ),
      home: const MonitorScreen(),
    );
  }
}

/// Discovers a Feather, manages its connection, and displays its latest sample.
class MonitorScreen extends StatefulWidget {
  const MonitorScreen({super.key});

  @override
  State<MonitorScreen> createState() => _MonitorScreenState();
}

/// Bridges the Android Bluetooth channels to the monitor screen's state.
class _MonitorScreenState extends State<MonitorScreen> {
  /// Shared channel for Android scan, connect, and disconnect requests.
  static const _methods = MethodChannel('battmon/bluetooth');

  /// Shared event channel for discovery, connection, report, and error events.
  static const _events = EventChannel('battmon/bluetooth/events');

  /// Time after the last valid report before connected readings are marked stale.
  static const _staleAfter = Duration(seconds: 75);

  final _devices = <String, String>{};
  StreamSubscription<dynamic>? _subscription;
  Timer? _expiry;
  BattMonReport? _report;
  String _status = 'idle';
  String? _selectedAddress;
  String? _error;
  bool _stale = false;

  /// Listens for Bluetooth events while the screen is mounted on Android.
  @override
  void initState() {
    super.initState();
    if (defaultTargetPlatform == TargetPlatform.android) {
      _subscription = _events.receiveBroadcastStream().listen(
        _handleEvent,
        onError: (Object error) {
          if (mounted) setState(() => _error = 'Bluetooth is unavailable.');
        },
      );
    }
  }

  /// Stops the staleness timer and releases the native event subscription.
  @override
  void dispose() {
    _expiry?.cancel();
    _subscription?.cancel();
    super.dispose();
  }

  /// Applies a native status, device, report, or error [event] to the screen.
  ///
  /// Only a successfully decoded report resets the staleness timer.
  void _handleEvent(dynamic event) {
    if (!mounted || event is! Map) return;
    switch (event['type']) {
      case 'status':
        setState(() => _status = event['value'] as String);
      case 'device':
        final address = event['address'] as String;
        final name = event['name'] as String;
        if (_devices[address] != name) {
          setState(() => _devices[address] = name);
        }
      case 'report':
        final bytes = event['value'];
        final reading = bytes is Uint8List ? BattMonReport.decode(bytes) : null;
        if (reading == null) {
          setState(() => _error = 'BattMon sent an unsupported reading.');
          return;
        }
        _expiry?.cancel();
        setState(() {
          _report = reading;
          _stale = false;
          _error = null;
        });
        _expiry = Timer(_staleAfter, () {
          if (mounted) setState(() => _stale = true);
        });
      case 'error':
        setState(() => _error = event['value'] as String);
    }
  }

  /// Starts a native [command] with optional [parameters].
  ///
  /// Results such as discovered devices or connection status arrive separately
  /// on the event channel. Channel failures are shown in the screen's error area.
  Future<void> _invoke(
    String command, [
    Map<String, String>? parameters,
  ]) async {
    try {
      await _methods.invokeMethod<void>(command, parameters);
    } on PlatformException catch (error) {
      if (mounted) setState(() => _error = error.message ?? 'Bluetooth error.');
    } on MissingPluginException {
      if (mounted) {
        setState(() => _error = 'Bluetooth is available on Android.');
      }
    }
  }

  /// Clears the previous discovery results and asks Android to scan again.
  void _scan() {
    setState(() {
      _devices.clear();
      _error = null;
    });
    _invoke('scan');
  }

  /// Starts connecting to a discovered Bluetooth [address].
  ///
  /// Clears the prior sample so it cannot be mistaken for the new device's data.
  void _connect(String address) {
    _expiry?.cancel();
    setState(() {
      _selectedAddress = address;
      _report = null;
      _error = null;
    });
    _invoke('connect', {'address': address});
  }

  /// Formats [value] with [unit] and [places] decimal places.
  ///
  /// With [signed] enabled, positive values receive a leading plus sign.
  /// A null value is rendered as an em dash.
  String _value(
    double? value,
    String unit, {
    int places = 2,
    bool signed = false,
  }) {
    if (value == null) return '—';
    final sign = signed && value > 0 ? '+' : '';
    return '$sign${value.toStringAsFixed(places)} $unit';
  }

  @override
  Widget build(BuildContext context) {
    final text = Theme.of(context).textTheme;
    final messageStyle = text.bodyLarge?.copyWith(fontSize: 18);
    final buttonStyle = ButtonStyle(
      textStyle: WidgetStatePropertyAll(
        text.titleMedium?.copyWith(fontSize: 18),
      ),
    );
    final reading = _report;
    final connected = _status == 'connected';
    final linking = _status == 'connecting' || _status == 'pairing';
    final scanning = _status == 'scanning';
    final name = _devices[_selectedAddress];
    final statusText = switch (_status) {
      'connected' => 'Connected',
      'connecting' => 'Connecting…',
      'pairing' => 'Enter the code shown on the Feather.',
      'scanning' => 'Scanning for BattMon…',
      _ => 'Disconnected',
    };
    final direction = switch (reading?.direction) {
      ChargeDirection.idle => 'Idle',
      ChargeDirection.charging => 'Charging',
      ChargeDirection.discharging => 'Discharging',
      _ => '—',
    };

    return Scaffold(
      appBar: AppBar(title: Text('BattMon', style: text.headlineSmall)),
      body: SafeArea(
        child: ListView(
          padding: const EdgeInsets.all(20),
          children: [
            Text(name ?? 'Battery monitor', style: text.headlineMedium),
            const SizedBox(height: 4),
            Text(statusText, style: text.titleLarge),
            if (_error != null) ...[
              const SizedBox(height: 8),
              Text(
                _error!,
                style: messageStyle?.copyWith(
                  color: Theme.of(context).colorScheme.error,
                ),
              ),
            ],
            const SizedBox(height: 16),
            if (connected || linking)
              OutlinedButton.icon(
                style: buttonStyle,
                onPressed: () => _invoke('disconnect'),
                icon: const Icon(Icons.bluetooth_disabled),
                label: const Text('Disconnect'),
              )
            else ...[
              if (reading == null)
                Text(
                  'For first-time pairing, hold D2 on the Feather for 3 seconds.',
                  style: messageStyle,
                ),
              const SizedBox(height: 8),
              FilledButton.icon(
                style: buttonStyle,
                onPressed: scanning ? null : _scan,
                icon: const Icon(Icons.bluetooth_searching),
                label: const Text('Find BattMon'),
              ),
              for (final device in _devices.entries)
                ListTile(
                  contentPadding: EdgeInsets.zero,
                  leading: const Icon(Icons.bluetooth),
                  title: Text(device.value, style: text.titleLarge),
                  trailing: const Icon(Icons.chevron_right),
                  onTap: () => _connect(device.key),
                ),
            ],
            if (connected || reading != null) ...[
              const SizedBox(height: 24),
              if (reading != null && (!connected || _stale))
                Text('Readings are stale.', style: messageStyle),
              if (reading?.unmeasuredGap == true)
                Text(
                  'Charge estimate has an unmeasured gap.',
                  style: messageStyle,
                ),
              Card(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    _ReadingRow(
                      'Battery voltage',
                      _value(reading?.voltage, 'V'),
                    ),
                    _ReadingRow(
                      'Current',
                      _value(reading?.current, 'A', signed: true),
                    ),
                    _ReadingRow(
                      'Power',
                      _value(reading?.power, 'W', signed: true),
                    ),
                    _ReadingRow('Charge direction', direction),
                    _ReadingRow(
                      'Estimated charge',
                      reading?.charge == null
                          ? 'Pending'
                          : _value(reading?.charge, '%', places: 1),
                    ),
                    _ReadingRow(
                      'Estimated runtime',
                      reading?.reserveReached == true
                          ? 'Reserve reached'
                          : _value(reading?.runtime, 'h'),
                    ),
                  ],
                ),
              ),
            ],
          ],
        ),
      ),
    );
  }
}

/// Keeps the full value readable when larger system fonts need a second line.
class _ReadingRow extends StatelessWidget {
  const _ReadingRow(this.label, this.value);

  final String label;
  final String value;

  @override
  Widget build(BuildContext context) {
    return MergeSemantics(
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
        child: Wrap(
          alignment: WrapAlignment.spaceBetween,
          crossAxisAlignment: WrapCrossAlignment.center,
          spacing: 10,
          children: [
            Text(label, style: const TextStyle(fontSize: 20)),
            Text(
              value,
              style: const TextStyle(fontSize: 26, fontWeight: FontWeight.w600),
            ),
          ],
        ),
      ),
    );
  }
}
