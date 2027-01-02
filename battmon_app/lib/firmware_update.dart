import 'dart:math' as math;
import 'dart:typed_data';

import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

class FirmwareUpdateScreen extends StatefulWidget {
  const FirmwareUpdateScreen({
    super.key,
    required this.address,
    required this.monitor,
  });

  final String address;
  final String monitor;

  @override
  State<FirmwareUpdateScreen> createState() => _FirmwareUpdateState();
}

class _FirmwareUpdateState extends State<FirmwareUpdateScreen> {
  static const channel = MethodChannel('battmon/bluetooth');
  static const header = 108;
  Uint8List? bundle;
  int? installed, available;
  int packetSize = 0;
  bool loading = true, updating = false, cancel = false, finishing = false;
  double progress = 0;
  String? message;
  bool canStart = false;

  @override
  void initState() {
    super.initState();
    load();
  }

  Future<Uint8List?> exchange([Uint8List? packet]) =>
      channel.invokeMethod<Uint8List>('firmware', {
        'address': widget.address,
        'packet': ?packet,
      });

  Future<bool> readStatus() async {
    final bytes = await exchange();
    if (bytes == null || bytes.length != 10) throw const FormatException();
    final data = ByteData.sublistView(bytes);
    installed = data.getUint32(0, Endian.little);
    final attempted = data.getUint32(4, Endian.little);
    packetSize = bytes[9];
    if (bytes[8] != 0) {
      message =
          'The monitor is busy. Check again after the update or startup check.';
      return false;
    }
    canStart =
        available != null && installed! < available! && packetSize > header;
    if (attempted > installed!) {
      message =
          'Build $attempted did not start successfully. Build $installed is running.';
    } else if (available == null) {
      message = 'This app has no bundled firmware.';
    } else if (installed! >= available!) {
      message = 'Firmware is up to date.';
    } else if (packetSize <= header) {
      message = 'Bluetooth packets are too small. Reconnect and try again.';
    } else {
      message = null;
    }
    return true;
  }

  Future<void> load() async {
    setState(() {
      loading = true;
      canStart = false;
      message = null;
    });
    try {
      bundle = await channel.invokeMethod<Uint8List>('firmwareBundle');
      final image = bundle;
      if (image != null) {
        if (image.length <= header ||
            String.fromCharCodes(image.take(4)) != 'BMS3' ||
            ByteData.sublistView(image).getUint32(8, Endian.little) !=
                image.length - header) {
          throw const FormatException();
        }
        available = ByteData.sublistView(image).getUint32(4, Endian.little);
      }
      if (mounted) await readStatus();
    } on PlatformException catch (e) {
      message = e.message;
    } on FormatException {
      message = 'Invalid firmware information. Check the app and reconnect.';
    } finally {
      if (mounted) setState(() => loading = false);
    }
  }

  Future<void> confirm() async {
    final yes = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        title: const Text('Update firmware?'),
        content: Text(
          'Install build $available on ${widget.monitor}? Keep power on and stay nearby. Monitoring pauses briefly while the Feather restarts.',
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(context, false),
            child: const Text('Cancel'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(context, true),
            child: const Text('Install update'),
          ),
        ],
      ),
    );
    if (!mounted || yes != true) return;
    final image = bundle!;
    final size = image.length - header;
    setState(() {
      canStart = cancel = finishing = false;
      updating = true;
      progress = 0;
      message = 'Keep the app open and stay near the monitor.';
    });
    bool started = false;
    try {
      await exchange(Uint8List.fromList([1, ...image.take(header)]));
      started = true;
      for (int pos = 0; pos < size;) {
        if (!mounted || cancel) {
          message = 'Transfer cancelled. The running firmware is unchanged.';
          return;
        }
        final end = math.min(size, pos + packetSize - 5);
        final packet = Uint8List(5 + end - pos)..[0] = 2;
        ByteData.sublistView(packet).setUint32(1, pos, Endian.little);
        packet.setRange(5, packet.length, image, header + pos);
        await exchange(packet);
        pos = end;
        if (mounted && pos / size - progress >= 0.005) {
          setState(() => progress = pos / size);
        }
      }
      if (!mounted || cancel) {
        message = 'Transfer cancelled.';
        return;
      }
      setState(() {
        finishing = true;
        progress = 1;
        message = 'Verifying firmware and waiting for restart...';
      });
      await exchange(Uint8List.fromList([3]));
      started = false;
      installed = null;
      for (int retry = 0; mounted && retry < 120; retry++) {
        await Future<void>.delayed(const Duration(seconds: 1));
        if (!mounted) return;
        try {
          if (!await readStatus()) continue;
          if (installed == available) {
            message = 'Update successful. Build $installed is running.';
          } else {
            message =
                'Update did not take effect. Build $installed is running.';
          }
          return;
        } on PlatformException catch (e) {
          if (e.code != 'disconnected' && e.code != 'settings_busy') rethrow;
        }
      }
      message = 'Restart could not be verified. Reconnect to check the running version.';
    } on PlatformException catch (e) {
      message =
          e.message ?? 'Update interrupted. Reconnect and check the version.';
    } on FormatException {
      message = 'Invalid reply. Reconnect and check the running version.';
    } finally {
      if (started) {
        try {
          await exchange(Uint8List.fromList([4]));
        } on PlatformException {
          // The Feather discards incomplete transfers when the link closes.
        }
      }
      if (mounted) setState(() => updating = false);
    }
  }

  @override
  Widget build(BuildContext context) => PopScope(
    canPop: !updating,
    child: Scaffold(
      appBar: AppBar(
        title: const Text('Firmware Update'),
        automaticallyImplyLeading: !updating,
      ),
      body: SafeArea(
        child: ListView(
          padding: const EdgeInsets.all(20),
          children: [
            Text(
              widget.monitor,
              style: Theme.of(context).textTheme.headlineSmall,
            ),
            const SizedBox(height: 20),
            Text('Installed firmware: ${installed ?? "Unknown"}'),
            Text('Available firmware: ${available ?? "Unavailable"}'),
            const SizedBox(height: 20),
            if (loading || updating)
              LinearProgressIndicator(
                value: loading || finishing ? null : progress,
              ),
            if (updating && !finishing)
              Text('${(progress * 100).floor()}% transferred'),
            if (message != null)
              Padding(
                padding: const EdgeInsets.symmetric(vertical: 16),
                child: Text(message!),
              ),
            if (canStart && !updating)
              FilledButton(
                onPressed: confirm,
                child: const Text('Update firmware'),
              ),
            if (!loading && !updating)
              OutlinedButton(onPressed: load, child: const Text('Check again')),
            if (updating && !finishing)
              OutlinedButton(
                onPressed: cancel ? null : () => setState(() => cancel = true),
                child: const Text('Cancel transfer'),
              ),
          ],
        ),
      ),
    ),
  );
}
