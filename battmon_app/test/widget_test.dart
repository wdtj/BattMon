import 'dart:typed_data';

import 'package:battmon_app/battmon_report.dart';
import 'package:battmon_app/main.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

const _events = EventChannel('battmon/bluetooth/events');
const _paired = {
  'type': 'paired',
  'devices': {'AA': 'BattMon-1234'},
  'lastAddress': 'AA',
  'bluetoothOn': true,
};

Uint8List _dischargeFrame() {
  final frame = ByteData(18)
    ..setUint8(0, 1)
    ..setUint8(1, 0x3f)
    ..setUint8(2, 3)
    ..setUint16(4, 13210, Endian.little)
    ..setInt16(6, -106, Endian.little)
    ..setInt32(8, -14060, Endian.little)
    ..setUint16(12, 9870, Endian.little)
    ..setUint32(14, 722, Endian.little);
  return frame.buffer.asUint8List();
}

void main() {
  testWidgets('An unpaired phone shows first-time setup on the monitor', (
    tester,
  ) async {
    tester.binding.defaultBinaryMessenger.setMockStreamHandler(
      _events,
      MockStreamHandler.inline(
        onListen: (_, events) => events.success({
          'type': 'paired',
          'devices': <String, String>{},
          'lastAddress': null,
          'bluetoothOn': true,
        }),
      ),
    );
    await tester.pumpWidget(const MyApp());
    await tester.pumpAndSettle();
    expect(find.text('Disconnected'), findsOneWidget);
    expect(find.textContaining('D2'), findsOneWidget);
    expect(find.text('Find BattMon'), findsOneWidget);
  });

  testWidgets('Launch connects once and paired controls stay in Settings', (
    tester,
  ) async {
    late MockStreamHandlerEventSink events;
    final calls = <MethodCall>[];
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('battmon/bluetooth'),
      (call) async {
        calls.add(call);
        return null;
      },
    );
    messenger.setMockStreamHandler(
      _events,
      MockStreamHandler.inline(
        onListen: (_, sink) {
          events = sink;
          sink.success(_paired);
        },
      ),
    );
    await tester.pumpWidget(const MyApp());
    await tester.pump();
    expect(calls.single.method, 'connect');
    expect(calls.single.arguments, {'address': 'AA'});
    events.success({'type': 'status', 'value': 'connected'});
    await tester.pumpAndSettle();
    expect(find.text('Disconnect'), findsNothing);
    expect(find.text('Find BattMon'), findsNothing);
    expect(find.textContaining('D2'), findsNothing);

    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('Disconnect'));
    await tester.pump();
    expect(calls.last.method, 'disconnect');
    events.success({'type': 'status', 'value': 'idle'});
    events.success(_paired);
    events.success(_paired);
    await tester.pumpAndSettle();
    expect(calls.map((call) => call.method), ['connect', 'disconnect']);
    expect(find.text('Connect'), findsOneWidget);

    await tester.pageBack();
    await tester.pumpAndSettle();
    expect(find.text('Connect'), findsNothing);
    expect(find.text('Find BattMon'), findsNothing);
    expect(find.textContaining('D2'), findsNothing);
    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('Connect'));
    await tester.pump();
    expect(calls.map((call) => call.method), [
      'connect',
      'disconnect',
      'connect',
    ]);
    expect(calls.last.arguments, {'address': 'AA'});
  });

  testWidgets('Large readings fit a narrow screen with scaled text', (
    tester,
  ) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(320, 760);
    tester.platformDispatcher.textScaleFactorTestValue = 1.5;
    addTearDown(tester.view.resetDevicePixelRatio);
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.platformDispatcher.clearTextScaleFactorTestValue);
    tester.binding.defaultBinaryMessenger.setMockStreamHandler(
      _events,
      MockStreamHandler.inline(
        onListen: (_, events) {
          events.success({'type': 'status', 'value': 'connected'});
          events.success({'type': 'report', 'value': _dischargeFrame()});
        },
      ),
    );

    await tester.pumpWidget(const MyApp());
    await tester.pumpAndSettle();
    final current = find.text('-1.06 A');
    await tester.ensureVisible(current);
    await tester.pumpAndSettle();
    expect(current.hitTestable(), findsOneWidget);
    expect(
      tester.widget<Text>(current).style!.fontSize,
      greaterThanOrEqualTo(24),
    );
    expect(tester.takeException(), isNull);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  test('Decodes signed discharge and estimated runtime', () {
    final report = BattMonReport.decode(_dischargeFrame())!;
    expect(report.voltage, 13.21);
    expect(report.current, -1.06);
    expect(report.power, -14.06);
    expect(report.charge, 98.7);
    expect(report.runtime, 7.22);
    expect(report.direction, ChargeDirection.discharging);
    expect(report.unmeasuredGap, isTrue);
    expect(report.reserveReached, isFalse);
  });

  test('Distinguishes unavailable values from zero', () {
    final packet = Uint8List(18)..[0] = 1;
    final report = BattMonReport.decode(packet)!;
    expect(report.voltage, isNull);
    expect(report.current, isNull);
    expect(report.runtime, isNull);
    expect(report.direction, ChargeDirection.unavailable);
    expect(BattMonReport.decode(Uint8List(17)), isNull);
  });
}
