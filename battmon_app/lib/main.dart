import 'dart:async';

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'battmon_report.dart';
import 'battery_settings.dart';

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
class _MonitorScreenState extends State<MonitorScreen>
    with WidgetsBindingObserver {
  /// Shared channel for Android scan, connect, and disconnect requests.
  static const _methods = MethodChannel('battmon/bluetooth');

  /// Shared event channel for discovery, connection, report, and error events.
  static const _events = EventChannel('battmon/bluetooth/events');

  /// Time after the last valid report before connected readings are marked stale.
  static const _staleAfter = Duration(seconds: 75);

  final _devices = <String, String>{};
  Map<String, String> _paired = {};
  bool _launchPending = defaultTargetPlatform == TargetPlatform.android;
  bool _showSettings = false;
  StreamSubscription<dynamic>? _subscription;
  Timer? _expiry;
  BattMonReport? _report;
  String _status = 'idle';
  String? _selectedAddress;
  String? _error;
  bool _stale = false;
  MaterialPageRoute<bool>? _settingsRoute;

  /// Listens for Bluetooth events while the screen is mounted on Android.
  @override
  void initState() {
    super.initState();
    if (defaultTargetPlatform == TargetPlatform.android) {
      WidgetsBinding.instance.addObserver(this);
      _subscription = _events.receiveBroadcastStream().listen(
        _handleEvent,
        onError: (Object error) {
          if (mounted) setState(() => _error = 'Bluetooth is unavailable.');
        },
      );
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) _invoke('refreshPaired');
  }

  /// Stops the staleness timer and releases the native event subscription.
  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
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
      case 'paired':
        final devices = Map<String, String>.from(event['devices'] as Map);
        final last = event['lastAddress'] as String?;
        final launch = _launchPending;
        _launchPending = false;
        setState(() {
          _paired = devices;
          if (launch && last != null && devices.containsKey(last)) {
            _selectedAddress = last;
          }
        });
        // Resuming, refreshing bonds or deliberately disconnecting must not
        // start another connection. Only the initial bond snapshot can do so.
        if (launch &&
            _status == 'idle' &&
            event['bluetoothOn'] == true &&
            last != null &&
            devices.containsKey(last)) {
          _connect(last);
        }
      case 'status':
        setState(() {
          _status = event['value'] as String;
          if (_status == 'connected') _showSettings = false;
        });
        final route = _settingsRoute;
        if (_status != 'connected' && route != null && route.isActive) {
          // A settings form belongs only to the connection it was opened on.
          Navigator.of(context).removeRoute(route);
        }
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
    _launchPending = false;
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
    _launchPending = false;
    _expiry?.cancel();
    setState(() {
      _selectedAddress = address;
      _report = null;
      _error = null;
    });
    _invoke('connect', {'address': address});
  }

  Future<void> _openBatterySettings() async {
    if (_settingsRoute != null || _status != 'connected') return;
    final route = MaterialPageRoute<bool>(
      builder: (_) => const BatterySettingsScreen(),
    );
    _settingsRoute = route;
    final saved = await Navigator.of(context).push(route);
    _settingsRoute = null;
    if (mounted && saved == true) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(content: Text('Battery settings saved on BattMon.')),
      );
    }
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

  /// Used on first launch and in Settings once Android has a saved bond.
  List<Widget> _connectionControls(BuildContext context) {
    final text = Theme.of(context).textTheme;
    final messageStyle = text.bodyLarge?.copyWith(fontSize: 18);
    final buttonStyle = ButtonStyle(
      textStyle: WidgetStatePropertyAll(
        text.titleMedium?.copyWith(fontSize: 18),
      ),
    );
    final connected = _status == 'connected';
    final linking = _status == 'connecting' || _status == 'pairing';
    final scanning = _status == 'scanning';
    final name =
        _paired[_selectedAddress] ??
        _devices[_selectedAddress] ??
        (_paired.length == 1 ? _paired.values.single : null);
    final statusText = switch (_status) {
      'connected' => 'Connected',
      'connecting' => 'Connecting…',
      'pairing' => 'Enter the code shown on the Feather.',
      'scanning' => 'Scanning for BattMon…',
      _ => 'Disconnected',
    };
    return [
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
          label: Text(connected ? 'Disconnect' : 'Cancel'),
        )
      else ...[
        for (final device in _paired.entries)
          FilledButton.icon(
            style: buttonStyle,
            onPressed: () => _connect(device.key),
            icon: const Icon(Icons.bluetooth_connected),
            label: Text(
              _paired.length == 1 ? 'Connect' : 'Connect to ${device.value}',
            ),
          ),
        if (_paired.isNotEmpty) ...[
          const SizedBox(height: 24),
          Text('Pair another monitor', style: text.titleLarge),
          const SizedBox(height: 8),
        ],
        Text(
          'For first-time pairing, hold D2 on the Feather for 3 seconds.',
          style: messageStyle,
        ),
        const SizedBox(height: 8),
        FilledButton.tonalIcon(
          style: buttonStyle,
          onPressed: scanning ? null : _scan,
          icon: const Icon(Icons.bluetooth_searching),
          label: const Text('Find BattMon'),
        ),
        for (final device in _devices.entries)
          if (!_paired.containsKey(device.key))
            ListTile(
              contentPadding: EdgeInsets.zero,
              leading: const Icon(Icons.bluetooth),
              title: Text(device.value, style: text.titleLarge),
              trailing: const Icon(Icons.chevron_right),
              onTap: () => _connect(device.key),
            ),
      ],
    ];
  }

  void _closeSettings() => setState(() => _showSettings = false);

  Widget _settingsMenu(BuildContext context) {
    final connected = _status == 'connected';
    return PopScope(
      canPop: false,
      onPopInvokedWithResult: (didPop, _) {
        if (!didPop) _closeSettings();
      },
      child: Scaffold(
        appBar: AppBar(
          leading: BackButton(onPressed: _closeSettings),
          title: const Text('Settings'),
        ),
        body: SafeArea(
          child: ListView(
            padding: const EdgeInsets.all(20),
            children: [
              ListTile(
                contentPadding: EdgeInsets.zero,
                enabled: connected,
                leading: const Icon(Icons.battery_full),
                title: const Text(
                  'Battery settings',
                  style: TextStyle(fontSize: 20),
                ),
                subtitle: Text(
                  connected
                      ? 'Profile, capacity, starting charge and reserve'
                      : 'Connect to edit battery settings.',
                ),
                trailing: const Icon(Icons.chevron_right),
                onTap: connected ? _openBatterySettings : null,
              ),
              const Divider(height: 40),
              ..._connectionControls(context),
            ],
          ),
        ),
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    if (_showSettings) return _settingsMenu(context);
    final text = Theme.of(context).textTheme;
    final messageStyle = text.bodyLarge?.copyWith(fontSize: 18);
    final reading = _report;
    final connected = _status == 'connected';
    final paired = connected || _paired.isNotEmpty;
    final direction = switch (reading?.direction) {
      ChargeDirection.idle => 'Idle',
      ChargeDirection.charging => 'Charging',
      ChargeDirection.discharging => 'Discharging',
      _ => '—',
    };

    return Scaffold(
      appBar: AppBar(
        title: Text('BattMon', style: text.headlineSmall),
        actions: [
          if (paired)
            IconButton(
              tooltip: 'Settings',
              onPressed: () => setState(() => _showSettings = true),
              icon: const Icon(Icons.settings_outlined),
            ),
        ],
      ),
      body: SafeArea(
        child: ListView(
          padding: const EdgeInsets.all(20),
          children: [
            if (_launchPending && _status == 'idle' && _error == null)
              const Center(child: CircularProgressIndicator())
            else if (!paired)
              ..._connectionControls(context)
            else if (!connected)
              Text(
                _status == 'connecting' || _status == 'pairing'
                    ? 'Connecting…'
                    : 'Disconnected. Open Settings to connect.',
                style: messageStyle,
              )
            else if (_error != null)
              Text(
                _error!,
                style: messageStyle?.copyWith(
                  color: Theme.of(context).colorScheme.error,
                ),
              ),
            if (connected || reading != null) ...[
              if (!connected) const SizedBox(height: 16),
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
