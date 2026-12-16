import 'dart:typed_data';

import 'package:battmon_app/battery_settings.dart';
import 'package:battmon_app/main.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

Uint8List _packet({
  int profile = 2,
  int capacity = 100250,
  int reserve = 2000,
  int charge = 8250,
}) {
  final bytes = ByteData(10)
    ..setUint8(0, 1)
    ..setUint8(1, profile)
    ..setUint32(2, capacity, Endian.little)
    ..setUint16(6, reserve, Endian.little)
    ..setUint16(8, charge, Endian.little);
  return bytes.buffer.asUint8List();
}

Future<List<bool?>> _open(
  WidgetTester tester,
  Future<Object?> Function(MethodCall) handler,
) async {
  tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
    const MethodChannel('battmon/bluetooth'),
    handler,
  );
  await tester.pumpWidget(const MaterialApp(home: Scaffold()));
  final result = <bool?>[];
  tester
      .state<NavigatorState>(find.byType(Navigator))
      .push<bool>(
        MaterialPageRoute<bool>(builder: (_) => const BatterySettingsScreen()),
      )
      .then(result.add);
  await tester.pumpAndSettle();
  return result;
}

Finder _field(int index) => find.byType(TextField).at(index);

Future<void> _tap(WidgetTester tester, String text) async {
  final button = find.text(text);
  await tester.ensureVisible(button);
  await tester.pumpAndSettle();
  await tester.tap(button);
  await tester.pumpAndSettle();
}

void main() {
  testWidgets(
    'Disconnect discards the unsaved battery form and keeps Settings open',
    (tester) async {
      late MockStreamHandlerEventSink events;
      final messenger = tester.binding.defaultBinaryMessenger;
      messenger.setMockStreamHandler(
        const EventChannel('battmon/bluetooth/events'),
        MockStreamHandler.inline(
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
      final writes = <Uint8List>[];
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') return _packet();
        expect(call.method, 'writeSettings');
        writes.add(call.arguments as Uint8List);
        return _packet(reserve: 1550, charge: 8248);
      });
      expect(find.text('100.25'), findsOneWidget);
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
    final writes = <Uint8List>[];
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

  testWidgets('Rejects invalid values and requires charge for a new capacity', (
    tester,
  ) async {
    final writes = <Uint8List>[];
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') return _packet();
      writes.add(call.arguments as Uint8List);
      return writes.last;
    });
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

  testWidgets('A mismatched readback requires a fresh read before retrying', (
    tester,
  ) async {
    var reads = 0;
    var writes = 0;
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
