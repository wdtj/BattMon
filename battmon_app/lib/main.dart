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
  /// The optional [key] identifies the root widget when Flutter rebuilds it.
  const MyApp({super.key});

  /// Installs the app themes and home screen at the root [context].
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
  /// The optional [key] identifies this monitor among its siblings.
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

  /// Most recent scan results keyed by Bluetooth address.
  final _devices = <String, String>{};

  /// Android bonds keyed by address, each with its display name.
  Map<String, String> _paired = {};

  /// Allows one automatic reconnect when the first Android bond list arrives.
  bool _launchPending = defaultTargetPlatform == TargetPlatform.android;

  /// Switches the monitor view to the connection and settings menu.
  bool _showSettings = false;

  /// Listener for native events, absent on platforms without the Android bridge.
  StreamSubscription<dynamic>? _subscription;

  /// Timer for the latest report, canceled on reconnect or disposal.
  Timer? _expiry;

  /// Last decoded sample, kept after disconnect so it can be marked stale.
  BattMonReport? _report;

  /// Connection or scan phase from the native Bluetooth bridge.
  String _status = 'idle';

  /// Address chosen manually or restored from the last successful connection.
  String? _selectedAddress;

  /// Message for the current connection problem, null when clear.
  String? _error;

  /// Whether the latest sample expired while the phone was connected.
  bool _stale = false;

  /// Active battery form, retained so a disconnect can immediately close it.
  MaterialPageRoute<bool>? _settingsRoute;

  /// Listens for Bluetooth events while the screen is mounted on Android.
  @override
  void initState() {
    super.initState();
    if (defaultTargetPlatform == TargetPlatform.android) {
      WidgetsBinding.instance.addObserver(this);
      _subscription = _events.receiveBroadcastStream().listen(
        _handleEvent,
        // Any stream error maps to the same Bluetooth availability message.
        onError: (Object error) {
          if (mounted) setState(() => _error = 'Bluetooth is unavailable.');
        },
      );
    }
  }

  /// Refresh Android bonds when the app returns to the resumed [state].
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
        // The devices map pairs each bonded address with its display name.
        final devices = Map<String, String>.from(event['devices'] as Map);
        // Last connected address, absent until the first successful connection.
        final last = event['lastAddress'] as String?;
        // Capture launch eligibility before consuming the initial snapshot.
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
        // Capture the active form route before a disconnect can close it.
        final route = _settingsRoute;
        if (_status != 'connected' && route != null && route.isActive) {
          // A settings form belongs only to the connection it was opened on.
          Navigator.of(context).removeRoute(route);
        }
      case 'device':
        // The address identifies this scan result even if its name changes.
        final address = event['address'] as String;
        // Advertised name for the device picker.
        final name = event['name'] as String;
        if (_devices[address] != name) {
          setState(() => _devices[address] = name);
        }
      case 'report':
        // Unverified report payload supplied by the event channel.
        final bytes = event['value'];
        // Decoded sample, or null for an unsupported payload or protocol.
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
      // The native error may include a message intended for the phone user.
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
    // A single route ties the settings form to this connection.
    final route = MaterialPageRoute<bool>(
      // The form obtains its own context, so the builder context is unused.
      builder: (_) => const BatterySettingsScreen(),
    );
    _settingsRoute = route;
    // Only a confirmed write returns true. Dismissing the form returns null.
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
    // Positive signed readings get an explicit plus, even within the idle range.
    final sign = signed && value > 0 ? '+' : '';
    return '$sign${value.toStringAsFixed(places)} $unit';
  }

  /// Used on first launch and in Settings once Android has a saved bond.
  /// Use [context] for typography and error colors.
  List<Widget> _connectionControls(BuildContext context) {
    // Typography inherited by the connection panel.
    final text = Theme.of(context).textTheme;
    // Larger body text for instructions and errors.
    final messageStyle = text.bodyLarge?.copyWith(fontSize: 18);
    // Shared label size for scan, connect, and disconnect actions.
    final buttonStyle = ButtonStyle(
      textStyle: WidgetStatePropertyAll(
        text.titleMedium?.copyWith(fontSize: 18),
      ),
    );
    // An established connection can be disconnected.
    final connected = _status == 'connected';
    // A pending connection or pairing attempt can be canceled.
    final linking = _status == 'connecting' || _status == 'pairing';
    // Disable repeat scan requests while discovery is running.
    final scanning = _status == 'scanning';
    // Prefer the selected name, falling back to a single saved monitor.
    final name =
        _paired[_selectedAddress] ??
        _devices[_selectedAddress] ??
        (_paired.length == 1 ? _paired.values.single : null);
    // User-facing message for the current Bluetooth phase.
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
        // Each bonded device provides the address and button label.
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
        // Each scan result supplies an address and name for a new pairing.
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

  /// Build the settings menu in [context] alongside the connection controls.
  Widget _settingsMenu(BuildContext context) {
    // Battery settings require a live link to read and write the module.
    final connected = _status == 'connected';
    return PopScope(
      canPop: false,
      // If didPop is false, handle Back locally and ignore the route result.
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

  /// Present the current readings or connection menu in [context].
  @override
  Widget build(BuildContext context) {
    if (_showSettings) return _settingsMenu(context);
    // Typography for the monitor title and status messages.
    final text = Theme.of(context).textTheme;
    // Readable status text shared by warnings and connection prompts.
    final messageStyle = text.bodyLarge?.copyWith(fontSize: 18);
    // Snapshot of the last report for all rows in this build.
    final reading = _report;
    // A live link permits fresh readings and connection errors.
    final connected = _status == 'connected';
    // A live or saved monitor moves connection controls into Settings.
    final paired = connected || _paired.isNotEmpty;
    // Display label for the reported direction, with a dash if unavailable.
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
  /// Pair a measurement [label] with its formatted [value].
  const _ReadingRow(this.label, this.value);

  /// Name of the measurement shown on this row.
  final String label;

  /// Formatted reading with units, or a status when unavailable.
  final String value;

  /// Lay out both texts within the available width at [context].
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
