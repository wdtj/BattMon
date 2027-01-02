import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'battmon_report.dart';
import 'battery_settings.dart';
import 'firmware_update.dart';
import 'paired_phones.dart';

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

  /// Most recent scan results keyed by Bluetooth address.
  final _devices = <String, String>{};

  /// Factory identifiers and cached shared names keyed by Bluetooth address.
  Map<String, String> _paired = {};
  Map<String, String> _nicknames = {};
  bool? _nameSupported;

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

  /// Reports refresh the active set. Alert reads can arrive just after a report.
  final _activeWarnings = <BatteryWarning>{};

  /// Keep at most one receipt per monitor and kind. Remember dismissed IDs
  /// through reconnects so a repeated delivery cannot restore a dismissed item.
  final _receipts = <(String, BatteryWarning), ({int id, bool missed})>{};
  bool? _alertSupport;
  bool? _notificationsEnabled;

  /// Connection or scan phase from the native Bluetooth bridge.
  String _status = 'idle';

  /// Address chosen manually or restored from the last successful connection.
  String? _selectedAddress;

  /// Message for the current connection problem, null when clear.
  String? _error;

  /// Whether the latest sample expired while the phone was connected.
  bool _stale = false;

  /// Active monitor settings page, closed when its connection ends.
  MaterialPageRoute<bool>? _settingsRoute;
  bool _firmwarePage = false;
  final _settingsRefresh = ValueNotifier<int>(0);

  // A successful settings change prompts a report on every connected phone.
  // Only an open battery form needs another settings read.
  void _refreshOpenSettings() {
    if (_status == 'connected' && _settingsRoute?.isActive == true) {
      _settingsRefresh.value++;
    }
  }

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
    if (state == AppLifecycleState.resumed) {
      _invoke('refreshPaired');
      _refreshOpenSettings();
    }
  }

  /// Stops the staleness timer and releases the native event subscription.
  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _expiry?.cancel();
    _subscription?.cancel();
    _settingsRefresh.dispose();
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
          _nicknames = Map<String, String>.from(
            event['nicknames'] as Map? ?? {},
          );
          if (launch &&
              _status == 'idle' &&
              last != null &&
              devices.containsKey(last)) {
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
        final previousAddress = _selectedAddress;
        setState(() {
          _status = event['value'] as String;
          if (_status == 'connected') {
            // An Android background connection can outlive this Flutter view.
            if (event['address'] case final String address) {
              if (_selectedAddress != address) _selectMonitor(address);
            }
            _showSettings = false;
          } else if (_status == 'idle') {
            _alertSupport = null;
            _nameSupported = null;
          }
        });
        // Never carry a settings form or removal confirmation to another monitor.
        final route = _settingsRoute;
        final reconnecting = _firmwarePage && _status == 'connecting';
        if (((_status != 'connected' && !reconnecting) ||
                previousAddress != _selectedAddress) &&
            route != null &&
            route.isActive) {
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
        // Replaying a background sample must not restart its freshness timer.
        final age = event['ageMs'];
        final elapsed = Duration(milliseconds: age is int && age > 0 ? age : 0);
        _expiry?.cancel();
        setState(() {
          _report = reading;
          _activeWarnings.clear();
          if (reading.lowChargeWarning) {
            _activeWarnings.add(BatteryWarning.lowCharge);
          }
          if (reading.voltageAlert case final voltage?) {
            _activeWarnings.add(voltage);
          }
          _stale = elapsed >= reading.staleAfter;
          _error = null;
        });
        if (!_stale) {
          _refreshOpenSettings();
          _expiry = Timer(reading.staleAfter - elapsed, () {
            if (mounted) setState(() => _stale = true);
          });
        }
      case 'alert':
        _receiveAlert(event);
      case 'notifications':
        setState(() => _notificationsEnabled = event['enabled'] as bool);
      case 'alertSupport':
        setState(() => _alertSupport = event['enabled'] as bool);
      case 'nameSupport':
        setState(() => _nameSupported = event['enabled'] == true);
      case 'error':
        setState(() => _error = event['value'] as String);
    }
  }

  void _receiveAlert(Map event) {
    final address = _selectedAddress;
    final kind = BatteryWarning.values.asNameMap()[event['kind']];
    final id = event['id'];
    if (_status != 'connected' ||
        address == null ||
        address != event['address'] ||
        kind == null ||
        id is! int ||
        id <= 0 ||
        event['active'] is! bool ||
        event['missed'] is! bool) {
      return;
    }
    final key = (address, kind);
    if (_receipts[key]?.id == id) return;
    final active = event['active'] as bool;
    setState(() {
      _receipts[key] = (id: id, missed: event['missed'] == true || !active);
      if (active) {
        _activeWarnings.add(kind);
      } else {
        _activeWarnings.remove(kind);
      }
    });
    // The settings form can cover the dashboard even with the app in front.
    if (_showSettings || _settingsRoute != null) {
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(
          content: Text(active ? kind.label : '${kind.label} · Cleared'),
        ),
      );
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
    setState(() {
      _selectMonitor(address);
      _nameSupported = null;
      _error = null;
    });
    _invoke('connect', {'address': address});
  }

  void _selectMonitor(String address) {
    _expiry?.cancel();
    _selectedAddress = address;
    _report = null;
    _activeWarnings.clear();
    _alertSupport = null;
    _stale = false;
  }

  Future<void> _openSettingsPage(
    Widget page, {
    String section = 'Battery settings',
  }) async {
    if (_settingsRoute != null || _status != 'connected') return;
    final route = MaterialPageRoute<bool>(builder: (_) => page);
    _settingsRoute = route;
    _firmwarePage = page is FirmwareUpdateScreen;
    final saved = await Navigator.of(context).push(route);
    _firmwarePage = false;
    _settingsRoute = null;
    if (mounted && saved == true) {
      ScaffoldMessenger.of(context)
          .showSnackBar(SnackBar(content: Text('$section saved on BattMon.')));
    }
  }

  /// Display elapsed hours without wrapping at midnight.
  String _duration(int? minutes) {
    if (minutes == null) return '—';
    final hours = (minutes ~/ 60).toString().padLeft(2, '0');
    final remainder = (minutes % 60).toString().padLeft(2, '0');
    return '$hours:$remainder';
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

  /// Keep the factory identifier visible even when two monitors share a name.
  Widget _monitorLabel(String address, TextStyle? style) {
    final factory = _paired[address] ?? _devices[address] ?? 'Battery monitor';
    final name = _nicknames[address];
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(name ?? factory, style: style),
        if (name != null)
          Text(factory, style: Theme.of(context).textTheme.bodyMedium),
      ],
    );
  }

  void _renameMonitor(String address) {
    final factory = _paired[address];
    if (factory == null || _nameSupported != true || _status != 'connected') {
      return;
    }
    showDialog<void>(
      context: context,
      builder: (_) => _RenameMonitorDialog(
        factory: factory,
        name: _nicknames[address] ?? '',
        save: (name) async {
          if (!mounted ||
              _selectedAddress != address ||
              _status != 'connected' ||
              _nameSupported != true ||
              !_paired.containsKey(address)) {
            throw PlatformException(
              code: 'disconnected',
              message: 'Reconnect to $factory to rename it.',
            );
          }
          await _methods.invokeMethod<void>('renameMonitor', {
            'address': address,
            'name': name,
          });
          if (!mounted || !_paired.containsKey(address)) return;
          setState(() {
            if (name.isEmpty) {
              _nicknames.remove(address);
            } else {
              _nicknames[address] = name;
            }
          });
        },
      ),
    );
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
    final address = connected || linking
        ? _selectedAddress
        : _paired.length == 1
        ? _paired.keys.single
        : null;
    // User-facing message for the current Bluetooth phase.
    final statusText = switch (_status) {
      'connected' => 'Connected',
      'connecting' => 'Connecting…',
      'pairing' => 'Enter the code shown on the Feather.',
      'scanning' => 'Scanning for BattMon…',
      _ => 'Disconnected',
    };
    return [
      if (address != null)
        Row(
          children: [
            Expanded(child: _monitorLabel(address, text.headlineMedium)),
            if (connected &&
                _nameSupported == true &&
                _paired.containsKey(address))
              IconButton(
                tooltip: 'Rename monitor',
                icon: const Icon(Icons.edit_outlined),
                onPressed: () => _renameMonitor(address),
              ),
          ],
        )
      else
        Text(
          _paired.length > 1 ? 'Paired monitors' : 'Battery monitor',
          style: text.headlineMedium,
        ),
      const SizedBox(height: 4),
      Text(statusText, style: text.titleLarge),
      if (connected && _nameSupported == false)
        const Text(
          'Shared names unavailable on this connection. If the Feather was updated, reconnect. If the problem persists, pair this phone again.',
        ),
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
        for (final device in _paired.entries) ...[
          FilledButton.icon(
            style: buttonStyle,
            onPressed: () => _connect(device.key),
            icon: const Icon(Icons.bluetooth_connected),
            label: _paired.length == 1
                ? const Text('Connect')
                : Column(
                    children: [
                      Text(
                        'Connect to ${_nicknames[device.key] ?? device.value}',
                      ),
                      if (_nicknames.containsKey(device.key))
                        Text(
                          device.value,
                          style: const TextStyle(fontSize: 14),
                        ),
                    ],
                  ),
          ),
          if (_paired.length > 1) const SizedBox(height: 8),
        ],
        if (_paired.isNotEmpty) ...[
          const SizedBox(height: 24),
          Text('Pair another monitor', style: text.titleLarge),
          const SizedBox(height: 8),
        ],
        Text(
          'If the screen is dark, press and release any Feather button. '
          'For first-time pairing, then hold D2 for 3 seconds.',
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
        const PairingRecoveryHelp(),
      ],
    ];
  }

  void _closeSettings() => setState(() => _showSettings = false);

  /// Show live warnings separately from dismissed or recovered events.
  List<Widget> _warningRows(BuildContext context, bool stale) {
    final theme = Theme.of(context);
    final address = _selectedAddress;
    final missed = <BatteryWarning>[
      if (address != null)
        for (final kind in BatteryWarning.values)
          if (_receipts[(address, kind)]?.missed == true) kind,
    ];
    final cleared = missed
        .where((kind) => !_activeWarnings.contains(kind))
        .toList();
    return [
      for (final warning in _activeWarnings) ...[
        Semantics(
          liveRegion: true,
          child: Text(
            warning.label,
            style: theme.textTheme.titleMedium?.copyWith(
              fontSize: 18,
              color: theme.colorScheme.error,
              fontWeight: FontWeight.bold,
            ),
          ),
        ),
        if (missed.contains(warning))
          Text(
            stale
                ? 'Missed alert · Last known state'
                : 'Missed alert · Still active',
          ),
      ],
      if (cleared.isNotEmpty && address != null)
        Card(
          color: theme.colorScheme.surfaceContainerHigh,
          child: Padding(
            padding: const EdgeInsets.fromLTRB(16, 12, 16, 4),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text('Missed alerts', style: theme.textTheme.titleMedium),
                for (final kind in cleared)
                  Text(
                    '${kind.label} · Cleared',
                    style: theme.textTheme.bodyLarge,
                  ),
                Align(
                  alignment: Alignment.centerRight,
                  child: TextButton(
                    onPressed: () => setState(() {
                      for (final kind in cleared) {
                        final key = (address, kind);
                        _receipts[key] = (
                          id: _receipts[key]!.id,
                          missed: false,
                        );
                      }
                    }),
                    child: const Text('Dismiss'),
                  ),
                ),
              ],
            ),
          ),
        ),
    ];
  }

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
                      ? 'Profile, charge, reserve and warning limits'
                      : 'Connect to edit battery settings.',
                ),
                trailing: const Icon(Icons.chevron_right),
                onTap: connected
                    ? () => _openSettingsPage(
                        BatterySettingsScreen(refresh: _settingsRefresh),
                      )
                    : null,
              ),
              ListTile(
                contentPadding: EdgeInsets.zero,
                enabled: connected,
                leading: const Icon(Icons.timer_outlined),
                title: const Text(
                  'Polling and display',
                  style: TextStyle(fontSize: 20),
                ),
                subtitle: Text(
                  connected
                      ? 'Maximum poll interval and Feather screen timeout'
                      : 'Connect to edit polling and display.',
                ),
                trailing: const Icon(Icons.chevron_right),
                onTap: connected
                    ? () => _openSettingsPage(
                        BatterySettingsScreen(
                          refresh: _settingsRefresh,
                          timingOnly: true,
                        ),
                        section: 'Polling and display',
                      )
                    : null,
              ),
              if (_selectedAddress case final String address when connected)
                ListTile(
                  contentPadding: EdgeInsets.zero,
                  leading: const Icon(Icons.system_update_alt),
                  title: const Text(
                    'Firmware Update',
                    style: TextStyle(fontSize: 20),
                  ),
                  subtitle: const Text(
                    'Check the Feather version and install updates',
                  ),
                  trailing: const Icon(Icons.chevron_right),
                  onTap: () => _openSettingsPage(
                    FirmwareUpdateScreen(
                      address: address,
                      monitor: [
                        _nicknames[address],
                        _paired[address] ?? _devices[address] ?? address,
                      ].whereType<String>().join(' / '),
                    ),
                  ),
                ),
              if (_notificationsEnabled != null)
                ListTile(
                  contentPadding: EdgeInsets.zero,
                  leading: Icon(
                    _notificationsEnabled!
                        ? Icons.notifications_active_outlined
                        : Icons.notifications_off_outlined,
                  ),
                  title: const Text(
                    'Alert notifications',
                    style: TextStyle(fontSize: 20),
                  ),
                  subtitle: Text(
                    connected && _alertSupport == false
                        ? 'Missed alerts unavailable on this connection.'
                        : _notificationsEnabled!
                        ? 'Allowed in Android settings'
                        : 'Off in Android settings',
                  ),
                  trailing: const Icon(Icons.open_in_new),
                  onTap: () => _invoke('notificationSettings'),
                ),
              const Divider(height: 40),
              ..._connectionControls(context),
              if (_selectedAddress case final String address when connected)
                ListTile(
                  contentPadding: EdgeInsets.zero,
                  leading: const Icon(Icons.phonelink_outlined),
                  title: const Text(
                    'Paired phones',
                    style: TextStyle(fontSize: 20),
                  ),
                  subtitle: const Text('Manage access to this monitor'),
                  trailing: const Icon(Icons.chevron_right),
                  onTap: () => _openSettingsPage(
                    PairedPhonesScreen(
                      address: address,
                      monitor:
                          _nicknames[address] ??
                          _paired[address] ??
                          _devices[address] ??
                          address,
                    ),
                  ),
                ),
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
            if (_selectedAddress case final String address when paired) ...[
              _monitorLabel(address, text.titleLarge),
              const SizedBox(height: 12),
            ],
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
                Text('Readings are stale.', style: messageStyle)
              else if (reading != null && reading.pollSeconds > 30)
                Text(
                  'Idle polling every ${reading.pollSeconds} seconds.',
                  style: messageStyle,
                ),
              if (reading != null)
                ..._warningRows(context, !connected || _stale),
              if (connected &&
                  _alertSupport == true &&
                  _notificationsEnabled == false)
                TextButton.icon(
                  onPressed: () => _invoke('notificationSettings'),
                  icon: const Icon(Icons.notifications_off_outlined),
                  label: const Text('Notifications off · Open settings'),
                ),
              if (reading?.charge != null && reading?.unmeasuredGap == true)
                Text(
                  'Charge estimate has an unmeasured gap.',
                  style: messageStyle,
                ),
              _ReadingPanel([
                _ReadingRow('Battery voltage', _value(reading?.voltage, 'V')),
                _ReadingRow(
                  'Current',
                  _value(reading?.current, 'A', signed: true),
                ),
                _ReadingRow('Power', _value(reading?.power, 'W', signed: true)),
                _ReadingRow('Charge direction', direction),
                if (reading?.charge == null)
                  const _ReadingRow('Charge', 'Estimate pending')
                else
                  _ReadingRow(
                    reading!.voltageEstimate
                        ? 'Voltage estimate'
                        : 'Estimated charge',
                    _value(reading.charge, '%', places: 1),
                    chargePercent: reading.charge,
                    lowCharge: reading.lowChargeWarning,
                  ),
                if (reading?.direction == ChargeDirection.charging)
                  _ReadingRow(
                    'Estimated time to full',
                    reading?.minutesToFull == 0
                        ? 'Full'
                        : _duration(reading?.minutesToFull),
                  )
                else
                  _ReadingRow(
                    'Estimated runtime',
                    reading?.reserveReached == true
                        ? 'Reserve reached'
                        : _duration(reading?.minutesToReserve),
                  ),
              ]),
            ],
          ],
        ),
      ),
    );
  }
}

/// Keep electrical readings together and charge information together.
class _ReadingPanel extends StatelessWidget {
  const _ReadingPanel(this.readings);

  final List<Widget> readings;

  @override
  Widget build(BuildContext context) {
    Widget card(List<Widget> rows) => Card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: rows,
      ),
    );

    return LayoutBuilder(
      builder: (context, bounds) {
        final scale = MediaQuery.textScalerOf(context).scale(20) / 20;
        if (bounds.maxWidth < 900 || bounds.maxWidth < 900 * scale) {
          return card(readings);
        }
        return Row(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Expanded(child: card(readings.sublist(0, 3))),
            const SizedBox(width: 12),
            Expanded(child: card(readings.sublist(3))),
          ],
        );
      },
    );
  }
}

class _RenameMonitorDialog extends StatefulWidget {
  const _RenameMonitorDialog({
    required this.factory,
    required this.name,
    required this.save,
  });

  final String factory;
  final String name;
  final Future<void> Function(String name) save;

  @override
  State<_RenameMonitorDialog> createState() => _RenameMonitorDialogState();
}

class _RenameMonitorDialogState extends State<_RenameMonitorDialog> {
  late String _value = widget.name;
  String? _error;
  bool _saving = false;

  Future<void> _submit({bool reset = false}) async {
    if (_saving) return;
    final name = reset ? '' : _value.trim();
    if (!reset) {
      if (RegExp(r'[\x00-\x1f\x7f-\x9f\u2028\u2029]').hasMatch(_value)) {
        setState(() => _error = 'Use one line without control characters.');
        return;
      }
      if (name.isEmpty || utf8.encode(name).length > 24) {
        setState(() => _error = 'Enter a name of 1 to 24 UTF-8 bytes.');
        return;
      }
    }
    setState(() {
      _saving = true;
      _error = null;
    });
    try {
      await widget.save(name);
      if (mounted) Navigator.pop(context);
    } on PlatformException catch (error) {
      if (mounted) {
        setState(() {
          _saving = false;
          _error = error.message ?? 'Could not save the name.';
        });
      }
    } on MissingPluginException {
      if (mounted) {
        setState(() {
          _saving = false;
          _error = 'Renaming is unavailable.';
        });
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    return PopScope(
      canPop: !_saving,
      child: AlertDialog(
        scrollable: true,
        title: const Text('Rename monitor'),
        content: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(
              'The Feather saves this name for all paired phones. Its Bluetooth identifier stays ${widget.factory}.',
            ),
            const SizedBox(height: 16),
            TextFormField(
              autofocus: true,
              enabled: !_saving,
              initialValue: widget.name,
              maxLines: 2,
              minLines: 1,
              keyboardType: TextInputType.text,
              textInputAction: TextInputAction.done,
              onChanged: (value) => setState(() {
                _value = value;
                _error = null;
              }),
              onFieldSubmitted: (_) => _submit(),
              decoration: InputDecoration(
                labelText: 'Monitor name',
                counterText: '${utf8.encode(_value.trim()).length}/24 bytes',
                errorText: _error,
                errorMaxLines: 5,
                border: const OutlineInputBorder(),
              ),
            ),
          ],
        ),
        actions: [
          if (widget.name.isNotEmpty)
            TextButton(
              onPressed: _saving ? null : () => _submit(reset: true),
              child: const Text('Reset'),
            ),
          TextButton(
            onPressed: _saving ? null : () => Navigator.pop(context),
            child: const Text('Cancel'),
          ),
          FilledButton(
            onPressed: _saving ? null : () => _submit(),
            child: Text(_saving ? 'Saving…' : 'Save'),
          ),
        ],
      ),
    );
  }
}

/// Keeps the full value readable when larger system fonts need a second line.
class _ReadingRow extends StatelessWidget {
  /// Pair a measurement [label] with its formatted [value].
  const _ReadingRow(
    this.label,
    this.value, {
    this.chargePercent,
    this.lowCharge = false,
  });

  /// Name of the measurement shown on this row.
  final String label;

  /// Formatted reading with units, or a status when unavailable.
  final String value;

  /// Only a known charge percentage gets a background track.
  final double? chargePercent;
  final bool lowCharge;

  /// Lay out both texts within the available width at [context].
  @override
  Widget build(BuildContext context) {
    final reading = Text(
      value,
      style: const TextStyle(fontSize: 26, fontWeight: FontWeight.w600),
    );
    final colors = Theme.of(context).colorScheme;
    return MergeSemantics(
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
        child: Wrap(
          alignment: WrapAlignment.spaceBetween,
          crossAxisAlignment: WrapCrossAlignment.center,
          spacing: 10,
          children: [
            Text(label, style: const TextStyle(fontSize: 20)),
            if (chargePercent case final percent?)
              ClipRRect(
                borderRadius: BorderRadius.circular(8),
                child: ColoredBox(
                  color: colors.onSurface.withValues(alpha: 0.06),
                  child: Stack(
                    children: [
                      Positioned.fill(
                        child: FractionallySizedBox(
                          alignment: Alignment.centerLeft,
                          widthFactor: (percent / 100).clamp(0.0, 1.0),
                          child: ColoredBox(
                            key: const Key('chargeFill'),
                            color: (lowCharge ? colors.error : colors.primary)
                                .withValues(alpha: 0.30),
                          ),
                        ),
                      ),
                      // Keep the track width stable as the number of digits changes.
                      Container(
                        width: MediaQuery.textScalerOf(context).scale(26) * 4.5,
                        alignment: Alignment.center,
                        padding: const EdgeInsets.symmetric(vertical: 4),
                        child: reading,
                      ),
                    ],
                  ),
                ),
              )
            else
              reading,
          ],
        ),
      ),
    );
  }
}
