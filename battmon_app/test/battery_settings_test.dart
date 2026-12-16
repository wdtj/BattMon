import 'dart:typed_data';

import 'package:battmon_app/battery_settings.dart';
import 'package:battmon_app/main.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

/// Build a settings packet for protocol [version] with firmware [profile] ID,
/// [capacity] in mAh, and [reserve] and [charge] in hundredths of a percent.
/// A [profile] of 255 means unconfigured. A [charge] of 65535 preserves charge.
/// Version 2 adds minimum [voltageMv] in mV, exclusive [tailMa] in mA, and
/// the qualifying period in [seconds]. Three zeros disable detection.
Uint8List _packet({
  int version = 1,
  int profile = 2,
  int capacity = 100250,
  int reserve = 2000,
  int charge = 8250,
  int voltageMv = 0,
  int tailMa = 0,
  int seconds = 0,
}) {
  // Independent wire buffer for mocked replies and expected writes.
  final bytes = ByteData(version == 1 ? 10 : 18)
    ..setUint8(0, version)
    ..setUint8(1, profile)
    ..setUint32(2, capacity, Endian.little)
    ..setUint16(6, reserve, Endian.little)
    ..setUint16(8, charge, Endian.little);
  if (version == 2) {
    bytes
      ..setUint16(10, voltageMv, Endian.little)
      ..setUint32(12, tailMa, Endian.little)
      ..setUint16(16, seconds, Endian.little);
  }
  return bytes.buffer.asUint8List();
}

/// Use [tester] to open the form with [handler] answering native method calls.
Future<List<bool?>> _open(
  WidgetTester tester,
  Future<Object?> Function(MethodCall) handler,
) async {
  tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
    const MethodChannel('battmon/bluetooth'),
    handler,
  );
  await tester.pumpWidget(const MaterialApp(home: Scaffold()));
  // Empty while open, then true for a confirmed save or null for cancellation.
  final result = <bool?>[];
  tester
      .state<NavigatorState>(find.byType(Navigator))
      .push<bool>(
        // The form does not need the route builder context.
        MaterialPageRoute<bool>(builder: (_) => const BatterySettingsScreen()),
      )
      .then(result.add);
  await tester.pumpAndSettle();
  return result;
}

/// Locate the editable field at zero-based [index] in form order.
Finder _field(int index) => find.byType(TextField).at(index);

/// Use [tester] to reveal and press the control labeled [text].
Future<void> _tap(WidgetTester tester, String text) async {
  // Find the button by its visible label, even when it starts off screen.
  final button = find.text(text);
  await tester.ensureVisible(button);
  await tester.pumpAndSettle();
  await tester.tap(button);
  await tester.pumpAndSettle();
}

/// In each widget test, `tester` drives the form and `call` represents a method
/// request to the mock Bluetooth bridge. Each `result` records route completion.
void main() {
  testWidgets(
    'Disconnect discards the unsaved battery form and keeps Settings open',
    (tester) async {
      // Retain the event sink so the test can disconnect during an edit.
      late MockStreamHandlerEventSink events;
      // Messenger shared by the fake connection and settings channels.
      final messenger = tester.binding.defaultBinaryMessenger;
      messenger.setMockStreamHandler(
        const EventChannel('battmon/bluetooth/events'),
        MockStreamHandler.inline(
          // The sink emits Android events. Subscription arguments are unused.
          onListen: (_, sink) {
            events = sink;
            sink.success({
              'type': 'paired',
              'devices': {'AA': 'BattMon-1234'},
              'lastAddress': 'AA',
              'bluetoothOn': true,
            });
            sink.success({'type': 'status', 'value': 'connected'});
          },
        ),
      );
      messenger.setMockMethodCallHandler(
        const MethodChannel('battmon/bluetooth'),
        // Allow the launch connect call before returning the current settings.
        (call) async {
          if (call.method == 'connect') return null;
          expect(call.method, 'readSettings');
          return _packet();
        },
      );
      await tester.pumpWidget(const MyApp());
      await tester.pumpAndSettle();
      await tester.tap(find.byTooltip('Settings'));
      await tester.pumpAndSettle();
      await _tap(tester, 'Battery settings');
      await tester.enterText(_field(1), '30');
      events.success({'type': 'status', 'value': 'idle'});
      await tester.pumpAndSettle();
      expect(find.byType(BatterySettingsScreen), findsNothing);
      expect(find.text('Settings'), findsOneWidget);
      expect(find.text('Connect'), findsOneWidget);
      expect(find.byType(TextField), findsNothing);
    },
  );

  testWidgets(
    'A reserve edit preserves charge and accepts a drifting estimate',
    (tester) async {
      // Capture writes to check that the live charge is preserved.
      final writes = <Uint8List>[];
      // The route result should confirm the edit even if charge has drifted.
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') return _packet();
        expect(call.method, 'writeSettings');
        writes.add(call.arguments as Uint8List);
        return _packet(reserve: 1550, charge: 8248);
      });
      expect(find.text('100.25'), findsOneWidget);
      expect(find.text('Automatic full charge'), findsNothing);
      expect(tester.widget<TextField>(_field(2)).controller!.text, isEmpty);
      await tester.enterText(_field(1), '15.5');
      await _tap(tester, 'Save to BattMon');
      expect(
        writes.single,
        orderedEquals(_packet(reserve: 1550, charge: 0xffff)),
      );
      expect(result, [true]);
    },
  );

  testWidgets('A new battery needs a profile and starting charge', (
    tester,
  ) async {
    // Writes must stay empty until the battery has a starting charge.
    final writes = <Uint8List>[];
    // The route result tracks completion of the first configuration.
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        return _packet(profile: 255, capacity: 0, reserve: 0, charge: 0xffff);
      }
      writes.add(call.arguments as Uint8List);
      return writes.last;
    });
    await tester.enterText(_field(0), '4294967.295');
    await _tap(tester, 'Save to BattMon');
    expect(find.text('Choose a profile.'), findsOneWidget);
    await _tap(tester, 'AGM');
    expect(find.text('50'), findsOneWidget);
    await _tap(tester, 'LiFePO4');
    expect(find.text('20'), findsOneWidget);
    await _tap(tester, 'Save to BattMon');
    expect(writes, isEmpty);
    await tester.enterText(_field(2), '100');
    await _tap(tester, 'Save to BattMon');
    expect(
      writes.single,
      orderedEquals(_packet(capacity: 0xffffffff, charge: 10000)),
    );
    expect(result, [true]);
  });

  testWidgets('Enabling detection needs a voltage and keeps live charge', (
    tester,
  ) async {
    // Record writes to check the enabled detection fields and charge sentinel.
    final writes = <Uint8List>[];
    // The result must confirm the change only after a voltage is supplied.
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') return _packet(version: 2);
      writes.add(call.arguments as Uint8List);
      return _packet(
        version: 2,
        charge: 8249,
        voltageMv: 14267,
        tailMa: 4010,
        seconds: 180,
      );
    });
    expect(find.text('Charged voltage'), findsNothing);
    await _tap(tester, 'Automatic full charge');
    expect(tester.widget<TextField>(_field(3)).controller!.text, isEmpty);
    expect(find.text('4.01'), findsOneWidget);
    expect(find.text('180'), findsOneWidget);
    await _tap(tester, 'Save to BattMon');
    expect(find.textContaining('0.001 to 18 V'), findsOneWidget);
    expect(writes, isEmpty);
    await tester.enterText(_field(3), '14.267');
    await _tap(tester, 'Save to BattMon');
    expect(
      writes.single,
      orderedEquals(
        _packet(
          version: 2,
          charge: 0xffff,
          voltageMv: 14267,
          tailMa: 4010,
          seconds: 180,
        ),
      ),
    );
    expect(result, [true]);
  });

  testWidgets(
    'Detector rejects invalid thresholds and encodes the full wire range',
    (tester) async {
      // Capture accepted writes to verify the protocol’s maximum values.
      final writes = <Uint8List>[];
      // The route result should confirm only the valid threshold combination.
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') return _packet(version: 2);
        writes.add(call.arguments as Uint8List);
        return _packet(
          version: 2,
          voltageMv: 18000,
          tailMa: 100000,
          seconds: 65535,
        );
      });
      await _tap(tester, 'Automatic full charge');
      // Invalid inputs for voltage in V, tail in A, and duration in seconds.
      for (final (voltage, tail, duration) in [
        ('0', '0', '0'),
        ('18.001', '100.001', '65536'),
        ('14.0001', '4.0001', '1.5'),
      ]) {
        await tester.enterText(_field(3), voltage);
        await tester.enterText(_field(4), tail);
        await tester.enterText(_field(5), duration);
        await _tap(tester, 'Save to BattMon');
        expect(find.textContaining('0.001 to 18 V'), findsOneWidget);
        expect(find.textContaining('0.001 to 100 A'), findsOneWidget);
        expect(find.textContaining('whole seconds'), findsOneWidget);
      }
      expect(writes, isEmpty);
      await tester.enterText(_field(3), '18');
      await tester.enterText(_field(4), '100');
      await tester.enterText(_field(5), '65535');
      await _tap(tester, 'Save to BattMon');
      expect(
        writes.single,
        orderedEquals(
          _packet(
            version: 2,
            charge: 0xffff,
            voltageMv: 18000,
            tailMa: 100000,
            seconds: 65535,
          ),
        ),
      );
      expect(result, [true]);
    },
  );

  testWidgets('Disabling detection clears all three thresholds', (
    tester,
  ) async {
    // Capture the write to verify that all thresholds become zero together.
    final writes = <Uint8List>[];
    // The route result should confirm that detection was disabled.
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        return _packet(
          version: 2,
          voltageMv: 14300,
          tailMa: 3150,
          seconds: 240,
        );
      }
      writes.add(call.arguments as Uint8List);
      return _packet(version: 2);
    });
    expect(find.text('14.3'), findsOneWidget);
    expect(find.text('3.15'), findsOneWidget);
    expect(find.text('240'), findsOneWidget);
    await _tap(tester, 'Automatic full charge');
    await _tap(tester, 'Save to BattMon');
    expect(writes.single, orderedEquals(_packet(version: 2, charge: 0xffff)));
    expect(result, [true]);
  });

  testWidgets('A different battery needs new detection thresholds', (
    tester,
  ) async {
    await _open(
      tester,
      // The initial read call returns thresholds for an existing battery.
      (call) async =>
          _packet(version: 2, voltageMv: 14300, tailMa: 3150, seconds: 240),
    );
    await _tap(tester, 'AGM');
    expect(find.text('Charged voltage'), findsNothing);
    await _tap(tester, 'Automatic full charge');
    expect(tester.widget<TextField>(_field(3)).controller!.text, isEmpty);
    await tester.enterText(_field(3), '14.2');
    await tester.enterText(_field(0), '50');
    await tester.pumpAndSettle();
    expect(find.text('Charged voltage'), findsNothing);
    await _tap(tester, 'Automatic full charge');
    expect(tester.widget<TextField>(_field(3)).controller!.text, isEmpty);
    expect(tester.widget<TextField>(_field(4)).controller!.text, '2');
    expect(tester.widget<TextField>(_field(5)).controller!.text, '180');
  });

  testWidgets('A detector readback mismatch prevents save confirmation', (
    tester,
  ) async {
    // An empty result keeps the form open after an unconfirmed save.
    final result = await _open(
      tester,
      // Both calls return the old duration to simulate a readback mismatch.
      (call) async =>
          _packet(version: 2, voltageMv: 14300, tailMa: 3150, seconds: 240),
    );
    await tester.enterText(_field(5), '300');
    await _tap(tester, 'Save to BattMon');
    expect(find.textContaining('Save unconfirmed'), findsOneWidget);
    expect(result, isEmpty);
  });

  testWidgets(
    'Partial detector settings cannot be edited or silently disabled',
    (tester) async {
      // The read call returns a tail current without a voltage or duration.
      await _open(tester, (call) async => _packet(version: 2, tailMa: 100));
      expect(find.textContaining('invalid battery settings'), findsOneWidget);
      expect(find.text('Save to BattMon'), findsNothing);
    },
  );

  testWidgets('Rejects invalid values and requires charge for a new capacity', (
    tester,
  ) async {
    // No writes are expected until every edited field is valid.
    final writes = <Uint8List>[];
    // The result should confirm a new capacity with an explicit zero charge.
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') return _packet();
      writes.add(call.arguments as Uint8List);
      return writes.last;
    });
    // Each input is an invalid capacity in Ah or an unparseable value.
    for (final input in ['0', '4294967.296', '0.0001', 'NaN']) {
      await tester.enterText(_field(0), input);
      await tester.enterText(_field(2), '80');
      await _tap(tester, 'Save to BattMon');
      expect(find.textContaining('0.001 to'), findsOneWidget);
    }
    await tester.enterText(_field(0), '0.001');
    await tester.enterText(_field(1), '100');
    await tester.enterText(_field(2), '100.01');
    await _tap(tester, 'Save to BattMon');
    expect(find.textContaining('0 to 99.99%'), findsOneWidget);
    expect(find.textContaining('0 to 100%'), findsOneWidget);
    await tester.enterText(_field(1), '99.99');
    await tester.enterText(_field(2), '');
    await _tap(tester, 'Save to BattMon');
    expect(writes, isEmpty);
    await tester.enterText(_field(2), '0');
    await _tap(tester, 'Save to BattMon');
    expect(
      writes.single,
      orderedEquals(_packet(capacity: 1, reserve: 9999, charge: 0)),
    );
    expect(result, [true]);
  });

  // The timeout variable selects which native request fails in this run.
  for (final timeout in ['readSettings', 'writeSettings']) {
    testWidgets('A $timeout timeout requires reconnection', (tester) async {
      // The route result records cancellation after the simulated timeout.
      final result = await _open(tester, (call) async {
        if (call.method == timeout) {
          throw PlatformException(code: 'settings_timeout');
        }
        return _packet(version: 2);
      });
      if (timeout == 'writeSettings') {
        await _tap(tester, 'Save to BattMon');
      }
      expect(find.textContaining('Disconnect and reconnect'), findsOneWidget);
      expect(find.text('Reload settings'), findsNothing);
      await _tap(tester, 'Back to Settings');
      expect(result, [null]);
    });
  }

  testWidgets('A mismatched readback requires a fresh read before retrying', (
    tester,
  ) async {
    // Count settings reads to verify that Reload fetches a fresh packet.
    var reads = 0;
    // Count writes to catch unintended retries after ambiguous results.
    var writes = 0;
    // The result remains empty while the user reviews the fresh settings.
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        reads++;
        return _packet();
      }
      writes++;
      return _packet();
    });
    await _tap(tester, 'Flooded');
    await _tap(tester, 'Save to BattMon');
    expect(writes, 0);
    await tester.enterText(_field(2), '90');
    await _tap(tester, 'Save to BattMon');
    expect(find.textContaining('Save unconfirmed'), findsOneWidget);
    expect(find.text('Save to BattMon'), findsNothing);
    expect(result, isEmpty);
    await _tap(tester, 'Reload settings');
    expect(reads, 2);
    expect(writes, 1);
    expect(tester.widget<TextField>(_field(2)).controller!.text, isEmpty);
  });
}
