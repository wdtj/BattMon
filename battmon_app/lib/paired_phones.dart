import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

/// Available during first-time setup as well, in case all old phones are lost.
class PairingRecoveryHelp extends StatelessWidget {
  const PairingRecoveryHelp({super.key});

  @override
  Widget build(BuildContext context) => const ExpansionTile(
    tilePadding: EdgeInsets.zero,
    title: Text('Clear all pairings on the Feather'),
    expandedCrossAxisAlignment: CrossAxisAlignment.start,
    children: [
      Text(
        'On a Feather with phone management support, wake the display and '
        'release the button. Hold D0 and D1 for 5 seconds. Release both, '
        'then press D2 to confirm or D0 to cancel. Battery settings and '
        'calibration stay intact.',
      ),
      SizedBox(height: 12),
      Text(
        'To pair a removed phone again, forget the monitor in Android '
        'Bluetooth settings if it is still listed. Then open pairing on '
        'the Feather.',
      ),
    ],
  );
}

/// The directory belongs to the connected Feather, independently of the
/// monitors stored in Android's own Bluetooth settings.
class PairedPhonesScreen extends StatefulWidget {
  const PairedPhonesScreen({
    super.key,
    required this.address,
    required this.monitor,
  });

  final String address;
  final String monitor;

  @override
  State<PairedPhonesScreen> createState() => _PairedPhonesScreenState();
}

class _PairedPhonesScreenState extends State<PairedPhonesScreen> {
  static const _channel = MethodChannel('battmon/bluetooth');
  int _revision = 0;
  String? _self;
  List<String> _others = [];
  String? _confirm;
  String? _message;
  bool _busy = false;
  bool _failed = false;

  @override
  void initState() {
    super.initState();
    _request();
  }

  Future<void> _request([String? target]) async {
    if (_busy || (target != null && !_others.contains(target))) return;
    setState(() {
      _busy = true;
      _confirm = null;
      _message = null;
    });
    try {
      final result = await _channel.invokeMapMethod<String, dynamic>(
        target == null ? 'listPhones' : 'removePhone',
        {
          'address': widget.address,
          if (target != null) ...{'id': target, 'revision': _revision},
        },
      );
      if (!mounted) return;
      final revision = result?['revision'];
      final phones = result?['phones'];
      if (revision is! int || revision <= 0 || phones is! List) {
        throw const FormatException();
      }
      String? self;
      final ids = <String>{};
      for (final row in phones) {
        if (row is! Map || row['current'] is! bool) {
          throw const FormatException();
        }
        final id = row['id'];
        if (id is! String ||
            !RegExp(r'^[0-9A-F]{6}$').hasMatch(id) ||
            !ids.add(id)) {
          throw const FormatException();
        }
        if (row['current'] == true) {
          if (self != null) throw const FormatException();
          self = id;
        }
      }
      if (self == null ||
          (target != null &&
              (ids.contains(target) ||
                  self != _self ||
                  revision == _revision))) {
        throw const FormatException();
      }
      ids.remove(self);
      setState(() {
        _self = self;
        _others = ids.toList()..sort();
        _revision = revision;
        _failed = false;
        _busy = false;
        if (target != null) _message = 'Removed phone $target.';
      });
    } on PlatformException catch (error) {
      _fail(
        error.message ??
            'Could not verify the paired phones. Refresh the list.',
      );
    } on FormatException {
      _fail('Could not verify the paired phones. Refresh the list.');
    } on MissingPluginException {
      _fail('Phone management requires an updated Android app.');
    }
  }

  void _fail(String message) {
    if (!mounted) return;
    setState(() {
      _busy = false;
      _failed = true;
      _message = message;
      _others = [];
      _self = null;
    });
  }

  @override
  Widget build(BuildContext context) {
    final theme = Theme.of(context);
    return Scaffold(
      appBar: AppBar(
        title: const Text('Paired phones'),
        actions: [
          IconButton(
            tooltip: 'Refresh phones',
            onPressed: _busy ? null : () => _request(),
            icon: const Icon(Icons.refresh),
          ),
        ],
      ),
      body: SafeArea(
        child: ListView(
          padding: const EdgeInsets.all(20),
          children: [
            Text(widget.monitor, style: theme.textTheme.titleLarge),
            const SizedBox(height: 16),
            if (_busy) const LinearProgressIndicator(),
            if (_message case final message?)
              Semantics(
                liveRegion: true,
                child: Text(
                  message,
                  style: _failed
                      ? TextStyle(color: theme.colorScheme.error)
                      : null,
                ),
              ),
            if (_self != null) ...[
              ListTile(
                contentPadding: EdgeInsets.zero,
                leading: const Icon(Icons.phone_android),
                title: const Text('This phone'),
                subtitle: Text(_self!, style: theme.textTheme.titleMedium),
              ),
              if (_others.isEmpty)
                const Text('No other phones are paired with this monitor.')
              else
                const Text(
                  'Check the “This phone” code on each phone before removing it.',
                ),
              for (final id in _others) ...[
                const Divider(height: 28),
                ListTile(
                  contentPadding: EdgeInsets.zero,
                  title: Text('Phone $id'),
                  trailing: IconButton(
                    tooltip: 'Remove phone $id',
                    icon: const Icon(Icons.link_off),
                    onPressed: _busy
                        ? null
                        : () => setState(() {
                            _confirm = id;
                            _message = null;
                          }),
                  ),
                ),
                // Inline confirmation goes away with the route on disconnect.
                if (_confirm == id) ...[
                  Text(
                    'Remove $id from ${widget.monitor}? It will lose access and pending alerts. Pair it again to restore access.',
                  ),
                  Wrap(
                    alignment: WrapAlignment.end,
                    spacing: 10,
                    children: [
                      TextButton(
                        onPressed: () => setState(() => _confirm = null),
                        child: const Text('Cancel'),
                      ),
                      FilledButton(
                        style: FilledButton.styleFrom(
                          backgroundColor: theme.colorScheme.error,
                        ),
                        onPressed: () => _request(id),
                        child: Text('Remove $id'),
                      ),
                    ],
                  ),
                ],
              ],
            ],
            const Divider(height: 36),
            const PairingRecoveryHelp(),
          ],
        ),
      ),
    );
  }
}
