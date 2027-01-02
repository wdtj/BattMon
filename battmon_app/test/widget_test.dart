import 'dart:typed_data';

import 'package:battmon_app/battmon_report.dart';
import 'package:battmon_app/main.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

/// Mock endpoint for connection events and telemetry from Android.
const _events = EventChannel('battmon/bluetooth/events');

/// Bond snapshot for automatic reconnection to the last selected monitor.
const _paired = {
  'type': 'paired',
  'devices': {'AA': 'BattMon-1234'},
  'lastAddress': 'AA',
  'bluetoothOn': true,
};

Uint8List _dischargeFrame() {
  // Version 1 sample with signed discharge, a gap, and a valid runtime.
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

/// Replay an existing native connection after Android recreates its activity.
Future<MockStreamHandlerEventSink> _connected(
  WidgetTester tester, {
  bool notifications = true,
  bool support = true,
  int ageMs = 0,
  List<String>? calls,
}) async {
  late MockStreamHandlerEventSink events;
  final messenger = tester.binding.defaultBinaryMessenger;
  messenger.setMockMethodCallHandler(const MethodChannel('battmon/bluetooth'), (
    call,
  ) async {
    calls?.add(call.method);
    return null;
  });
  messenger.setMockStreamHandler(
    _events,
    MockStreamHandler.inline(
      onListen: (_, sink) {
        events = sink;
        sink.success({'type': 'status', 'value': 'connected', 'address': 'AA'});
        sink.success({
          'type': 'report',
          'value': _dischargeFrame(),
          'ageMs': ageMs,
        });
        sink.success({'type': 'alertSupport', 'enabled': support});
        sink.success(_paired);
        sink.success({'type': 'notifications', 'enabled': notifications});
      },
    ),
  );
  await tester.pumpWidget(const MyApp());
  await tester.pumpAndSettle();
  return events;
}

Map<String, Object> _alert(
  String kind,
  int id, {
  bool active = false,
  bool missed = true,
  String address = 'AA',
}) => {
  'type': 'alert',
  'kind': kind,
  'address': address,
  'id': id,
  'active': active,
  'missed': missed,
};

/// Each widget test uses its `tester` to drive Flutter and intercept Android
/// events. Stream listeners ignore the unused subscription arguments.
void main() {
  for (final (model, portrait, ratio) in [
    ('Galaxy S7 active SM-G891A', const Size(1440, 2560), 4.0),
    ('Galaxy S21', const Size(1080, 2400), 3.0),
  ]) {
    testWidgets('$model keeps readings and settings accessible on rotation', (
      tester,
    ) async {
      addTearDown(tester.view.resetPhysicalSize);
      addTearDown(tester.view.resetDevicePixelRatio);
      tester.view.devicePixelRatio = ratio;
      tester.view.physicalSize = portrait;
      final calls = <String>[];
      await _connected(tester, calls: calls);
      expect(find.text('Battery voltage').hitTestable(), findsOneWidget);
      tester.view.physicalSize = portrait.flipped;
      await tester.pumpAndSettle();
      await tester.ensureVisible(find.text('Estimated runtime'));
      await tester.pumpAndSettle();
      expect(find.text('Estimated runtime').hitTestable(), findsOneWidget);
      await tester.tap(find.byTooltip('Settings'));
      await tester.pumpAndSettle();
      expect(find.text('Battery settings').hitTestable(), findsOneWidget);
      tester.view.physicalSize = portrait;
      await tester.pumpAndSettle();
      expect(find.text('Polling and display').hitTestable(), findsOneWidget);
      expect(calls, isNot(contains('disconnect')));
      expect(tester.takeException(), isNull);
      await tester.pumpWidget(const SizedBox.shrink());
    });
  }

  testWidgets('Galaxy Tab A8 rotates with live readings and settings intact', (
    tester,
  ) async {
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    tester.view.devicePixelRatio = 1.5;
    tester.view.physicalSize = const Size(1200, 1920);
    final calls = <String>[];
    await _connected(tester, calls: calls);
    final voltage = find.text('Battery voltage');
    final direction = find.text('Charge direction');
    expect(
      tester.getTopLeft(direction).dy,
      greaterThan(tester.getTopLeft(voltage).dy),
    );
    tester.view.physicalSize = const Size(1920, 1200);
    await tester.pumpAndSettle();
    expect(
      tester.getTopLeft(direction).dx,
      greaterThan(tester.getTopLeft(voltage).dx),
    );
    expect(find.text('98.7 %').hitTestable(), findsOneWidget);
    expect(find.text('Estimated runtime').hitTestable(), findsOneWidget);
    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    expect(find.text('Polling and display').hitTestable(), findsOneWidget);
    tester.view.physicalSize = const Size(1200, 1920);
    await tester.pumpAndSettle();
    expect(find.text('Battery settings').hitTestable(), findsOneWidget);
    expect(calls, isNot(contains('disconnect')));
    expect(tester.takeException(), isNull);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  const directory = {
    'revision': 0xff000001,
    'phones': [
      {'id': 'C0FFEE', 'current': true},
      {'id': '123ABC', 'current': false},
    ],
  };

  Future<void> tapLabel(WidgetTester tester, String text) async {
    await tester.ensureVisible(find.text(text));
    await tester.pumpAndSettle();
    await tester.tap(find.text(text));
    await tester.pumpAndSettle();
  }

  Future<void> openPhones(
    WidgetTester tester,
    Future<Object?> Function(MethodCall) reply,
  ) async {
    tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
      const MethodChannel('battmon/bluetooth'),
      reply,
    );
    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    await tapLabel(tester, 'Paired phones');
  }

  testWidgets('Only another phone can be removed after explicit confirmation', (
    tester,
  ) async {
    await _connected(tester);
    final calls = <MethodCall>[];
    await openPhones(tester, (call) async {
      calls.add(call);
      if (call.method == 'listPhones') return directory;
      return {
        'revision': 23,
        'phones': [
          {'id': 'C0FFEE', 'current': true},
        ],
      };
    });
    expect(calls.single.arguments, {'address': 'AA'});
    expect(find.text('C0FFEE'), findsOneWidget);
    expect(find.byTooltip('Remove phone C0FFEE'), findsNothing);
    await tester.tap(find.byTooltip('Remove phone 123ABC'));
    await tester.pumpAndSettle();
    await tapLabel(tester, 'Cancel');
    expect(calls, hasLength(1));
    await tester.tap(find.byTooltip('Remove phone 123ABC'));
    await tester.pumpAndSettle();
    await tapLabel(tester, 'Remove 123ABC');
    expect(calls.last.method, 'removePhone');
    expect(calls.last.arguments, {
      'address': 'AA',
      'id': '123ABC',
      'revision': 0xff000001,
    });
    expect(find.text('Removed phone 123ABC.'), findsOneWidget);
    expect(find.text('Phone 123ABC'), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets(
    'An unchanged phone list cannot confirm removal and disconnect cancels a pending choice',
    (tester) async {
      final events = await _connected(tester);
      var removals = 0;
      await openPhones(tester, (call) async {
        if (call.method == 'removePhone') removals++;
        return directory;
      });
      await tester.tap(find.byTooltip('Remove phone 123ABC'));
      await tester.pumpAndSettle();
      await tapLabel(tester, 'Remove 123ABC');
      expect(find.textContaining('Could not verify'), findsOneWidget);
      expect(find.byTooltip('Remove phone 123ABC'), findsNothing);
      await tester.tap(find.byTooltip('Refresh phones'));
      await tester.pumpAndSettle();
      await tester.tap(find.byTooltip('Remove phone 123ABC'));
      await tester.pumpAndSettle();
      events.success({'type': 'status', 'value': 'idle'});
      await tester.pumpAndSettle();
      expect(find.text('Remove 123ABC'), findsNothing);
      expect(removals, 1);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'Legacy monitor shows the unsupported reason without removal controls',
    (tester) async {
      await _connected(tester);
      await openPhones(tester, (call) async {
        throw PlatformException(
          code: 'phones_unsupported',
          message: 'Update firmware.',
        );
      });
      expect(find.text('Update firmware.'), findsOneWidget);
      expect(find.text('This phone'), findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'A second phone picks up remote renames and resets without writing',
    (tester) async {
      final calls = <String>[];
      final events = await _connected(tester, calls: calls);
      events.success({'type': 'nameSupport', 'enabled': true});
      events.success({
        ..._paired,
        'nicknames': {'AA': 'House battery'},
      });
      await tester.pumpAndSettle();
      expect(find.text('House battery'), findsOneWidget);
      expect(find.text('BattMon-1234'), findsOneWidget);
      await tester.tap(find.byTooltip('Settings'));
      await tester.pumpAndSettle();
      events.success({
        ..._paired,
        'nicknames': {'AA': 'Updated battery'},
      });
      await tester.pumpAndSettle();
      expect(find.text('House battery'), findsNothing);
      expect(find.text('Updated battery'), findsOneWidget);
      events.success({..._paired, 'nicknames': <String, String>{}});
      await tester.pumpAndSettle();
      expect(find.text('Updated battery'), findsNothing);
      expect(find.text('BattMon-1234'), findsOneWidget);
      expect(calls, isNot(contains('renameMonitor')));
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets('Connected monitors share a validated name and can reset it', (
    tester,
  ) async {
    final events = await _connected(tester);
    final writes = <Object?>[];
    tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
      const MethodChannel('battmon/bluetooth'),
      (call) async {
        expect(call.method, 'renameMonitor');
        writes.add(call.arguments);
        if (writes.length == 1) {
          throw PlatformException(code: 'write', message: 'Could not save.');
        }
        return null;
      },
    );
    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    final rename = find.byTooltip('Rename monitor');
    expect(rename, findsNothing);
    events.success({'type': 'nameSupport', 'enabled': true});
    await tester.pumpAndSettle();
    await tester.tap(rename);
    await tester.pumpAndSettle();
    expect(find.textContaining('all paired phones'), findsOneWidget);
    expect(find.text('Reset'), findsNothing);
    final field = find.byType(EditableText);
    for (final invalid in ['   ', 'Bank\nOne', 'Bank\u007f', 'é' * 13]) {
      await tester.enterText(field, invalid);
      await tester.tap(find.text('Save'));
      await tester.pumpAndSettle();
      expect(writes, isEmpty);
    }
    await tester.enterText(field, '  House bank  ');
    await tester.tap(find.text('Save'));
    await tester.pumpAndSettle();
    expect(find.text('Could not save.'), findsOneWidget);
    await tester.tap(find.text('Save'));
    await tester.pumpAndSettle();
    expect(writes.last, {'address': 'AA', 'name': 'House bank'});
    expect(find.text('House bank'), findsOneWidget);
    expect(find.text('BattMon-1234'), findsOneWidget);
    await tester.pageBack();
    await tester.pumpAndSettle();
    expect(find.text('House bank'), findsOneWidget);
    expect(find.text('BattMon-1234'), findsOneWidget);
    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    await tester.tap(rename);
    await tester.pumpAndSettle();
    await tester.tap(find.text('Reset'));
    await tester.pumpAndSettle();
    expect(writes.last, {'address': 'AA', 'name': ''});
    expect(find.text('House bank'), findsNothing);
    expect(find.text('BattMon-1234'), findsOneWidget);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets(
    'Paired picker distinguishes identical names by factory identifier',
    (tester) async {
      final events = await _connected(tester);
      events.success({'type': 'nameSupport', 'enabled': true});
      events.success({'type': 'status', 'value': 'idle'});
      events.success({
        ..._paired,
        'devices': {'AA': 'BattMon-1234', 'BB': 'BattMon-5678'},
        'nicknames': {'AA': 'House', 'BB': 'House'},
      });
      await tester.pumpAndSettle();
      await tester.tap(find.byTooltip('Settings'));
      await tester.pumpAndSettle();
      expect(find.byTooltip('Rename monitor'), findsNothing);
      expect(find.text('Connect to House'), findsNWidgets(2));
      expect(find.text('BattMon-1234'), findsOneWidget);
      expect(find.text('BattMon-5678'), findsOneWidget);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'Missed alerts distinguish recovery, deduplicate, and stay with a monitor',
    (tester) async {
      final events = await _connected(tester);
      events.success(_alert('lowVoltage', 1, active: true));
      events.success(_alert('highVoltage', 2));
      events.success(_alert('lowCharge', 3, address: 'BB'));
      await tester.pumpAndSettle();
      expect(find.text('Low battery voltage'), findsOneWidget);
      expect(find.text('Missed alert · Still active'), findsOneWidget);
      expect(find.text('High battery voltage · Cleared'), findsOneWidget);
      expect(find.textContaining('Low battery charge'), findsNothing);

      await tester.tap(find.text('Dismiss'));
      events.success(_alert('highVoltage', 2));
      await tester.pumpAndSettle();
      expect(find.textContaining('High battery voltage'), findsNothing);
      expect(find.text('Low battery voltage'), findsOneWidget);

      events.success({'type': 'report', 'value': _dischargeFrame()});
      events.success(_alert('highVoltage', 4));
      await tester.pumpAndSettle();
      expect(find.text('Missed alert · Still active'), findsNothing);
      expect(find.text('Low battery voltage · Cleared'), findsOneWidget);
      expect(find.text('High battery voltage · Cleared'), findsOneWidget);

      events.success({'type': 'status', 'value': 'idle'});
      await tester.pumpAndSettle();
      expect(find.text('Readings are stale.'), findsOneWidget);
      events.success({'type': 'status', 'value': 'connected', 'address': 'BB'});
      events.success({'type': 'report', 'value': _dischargeFrame()});
      await tester.pumpAndSettle();
      expect(find.text('Missed alerts'), findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'Extended idle polling adjusts freshness until the next regular report',
    (tester) async {
      final events = await _connected(tester);
      final idle = ByteData.sublistView(_dischargeFrame())
        ..setUint8(1, 0x0f)
        ..setUint8(2, ChargeDirection.idle.index)
        ..setInt16(6, 0, Endian.little)
        ..setUint32(14, 0x40000078, Endian.little);
      events.success({
        'type': 'report',
        'value': idle.buffer.asUint8List(),
        'ageMs': 160000,
      });
      await tester.pumpAndSettle();
      expect(find.text('Idle polling every 120 seconds.'), findsOneWidget);
      expect(find.text('Readings are stale.'), findsNothing);
      await tester.pump(const Duration(seconds: 6));
      expect(find.text('Readings are stale.'), findsOneWidget);
      events.success({'type': 'report', 'value': _dischargeFrame()});
      await tester.pumpAndSettle();
      expect(find.textContaining('Idle polling'), findsNothing);
      await tester.pump(const Duration(seconds: 76));
      expect(find.text('Readings are stale.'), findsOneWidget);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'Alert events do not reset the age of replayed background readings',
    (tester) async {
      final calls = <String>[];
      final events = await _connected(tester, ageMs: 72000, calls: calls);
      expect(calls, isEmpty);
      expect(find.text('Readings are stale.'), findsNothing);
      await tester.pump(const Duration(seconds: 2));
      events.success(_alert('lowCharge', 100, active: true, missed: false));
      await tester.pumpAndSettle();
      expect(find.text('Low battery charge'), findsOneWidget);
      expect(find.textContaining('Missed alert'), findsNothing);
      await tester.pump(const Duration(seconds: 2));
      expect(find.text('Readings are stale.'), findsOneWidget);
      events.success({
        'type': 'report',
        'value': _dischargeFrame(),
        'ageMs': 80000,
      });
      await tester.pumpAndSettle();
      expect(find.text('Readings are stale.'), findsOneWidget);
      expect(find.textContaining('Low battery charge'), findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets(
    'Android notification preferences and warnings fit a narrow screen',
    (tester) async {
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = const Size(320, 760);
      tester.platformDispatcher.textScaleFactorTestValue = 1.5;
      addTearDown(tester.view.resetDevicePixelRatio);
      addTearDown(tester.view.resetPhysicalSize);
      addTearDown(tester.platformDispatcher.clearTextScaleFactorTestValue);
      final calls = <String>[];
      final events = await _connected(
        tester,
        notifications: false,
        calls: calls,
      );
      events.success(_alert('lowVoltage', 5));
      await tester.pumpAndSettle();
      expect(find.text('Low battery voltage · Cleared'), findsOneWidget);
      await tester.tap(find.text('Notifications off · Open settings'));
      await tester.pumpAndSettle();
      expect(calls, ['notificationSettings']);
      events.success({'type': 'notifications', 'enabled': true});
      await tester.pumpAndSettle();
      expect(find.textContaining('Notifications off'), findsNothing);
      await tester.tap(find.byTooltip('Settings'));
      await tester.pumpAndSettle();
      await tester.scrollUntilVisible(
        find.text('Allowed in Android settings'),
        100,
        scrollable: find.byType(Scrollable).first,
      );
      expect(find.text('Allowed in Android settings'), findsOneWidget);
      events.success(_alert('lowCharge', 6, active: true, missed: false));
      await tester.pump(const Duration(milliseconds: 400));
      await tester.pump();
      expect(find.text('Low battery charge'), findsOneWidget);
      expect(tester.takeException(), isNull);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets('Legacy firmware does not prompt for unsupported alerts', (
    tester,
  ) async {
    await _connected(tester, notifications: false, support: false);
    expect(find.textContaining('Notifications off'), findsNothing);
    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    expect(
      find.textContaining('Missed alerts unavailable on this connection.'),
      findsOneWidget,
    );
    await tester.pumpWidget(const SizedBox.shrink());
  });

  test('Voltage warnings survive unavailable measurements', () {
    final bytes = Uint8List(18)..[0] = 1;
    expect(BattMonReport.decode(bytes)?.voltageWarning, isNull);
    bytes[3] = 1;
    expect(BattMonReport.decode(bytes)?.voltageWarning, 'Low battery voltage');
    bytes[3] = 2;
    expect(BattMonReport.decode(bytes)?.voltageWarning, 'High battery voltage');
  });
  testWidgets('An unpaired phone shows first-time setup on the monitor', (
    tester,
  ) async {
    tester.binding.defaultBinaryMessenger.setMockStreamHandler(
      _events,
      MockStreamHandler.inline(
        // Send an empty bond list through the mock events sink.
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
    // Retain the events sink to simulate connection changes after launch.
    late MockStreamHandlerEventSink events;
    // Ordered Android method calls for checking connection attempts.
    final calls = <MethodCall>[];
    // Messenger shared by the method and event channel fakes.
    final messenger = tester.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('battmon/bluetooth'),
      // Record each call so repeated bond snapshots cannot hide a reconnect.
      (call) async {
        calls.add(call);
        return null;
      },
    );
    messenger.setMockStreamHandler(
      _events,
      MockStreamHandler.inline(
        // The sink delivers both the launch snapshot and later status updates.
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
    // Inspect each recorded call by method name to detect automatic retries.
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
    // The final call should come from tapping Connect in Settings.
    expect(calls.map((call) => call.method), [
      'connect',
      'disconnect',
      'connect',
    ]);
    expect(calls.last.arguments, {'address': 'AA'});
  });

  testWidgets(
    'Charge bar fills behind the value and hides for a pending estimate',
    (tester) async {
      final events = await _connected(tester);
      final fill = find.byKey(const Key('chargeFill'));
      Future<void> charge(int? hundredths, {bool low = false}) async {
        final frame = _dischargeFrame();
        if (hundredths == null) {
          frame[1] &= ~0x08;
        } else {
          ByteData.sublistView(frame).setUint16(12, hundredths, Endian.little);
        }
        if (low) frame[1] |= 0x80;
        events.success({'type': 'report', 'value': frame});
        await tester.pumpAndSettle();
      }

      await charge(10000);
      final full = tester.getRect(fill);
      final normal = tester.widget<ColoredBox>(fill).color;
      expect(full.width, greaterThan(0));
      expect(full.contains(tester.getCenter(find.text('100.0 %'))), isTrue);
      await charge(5000);
      expect(tester.getRect(fill).left, full.left);
      expect(tester.getSize(fill).width, closeTo(full.width / 2, 0.01));
      await charge(1000, low: true);
      expect(tester.widget<ColoredBox>(fill).color, isNot(normal));
      await charge(0, low: true);
      expect(tester.getSize(fill).width, 0);
      expect(find.text('0.0 %'), findsOneWidget);
      await charge(null);
      expect(fill, findsNothing);
      expect(find.text('Estimate pending'), findsOneWidget);
      expect(find.textContaining('unmeasured gap'), findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets('Rested charge keeps its source label until synchronization', (
    tester,
  ) async {
    final events = await _connected(tester);
    final frame = _dischargeFrame();
    frame[2] |= 0x80;
    frame[3] = 1;
    events.success({'type': 'report', 'value': frame});
    await tester.pumpAndSettle();
    expect(find.text('Voltage estimate'), findsOneWidget);
    expect(find.text('Discharging'), findsOneWidget);
    expect(find.text('98.7 %'), findsOneWidget);
    expect(find.text('Low battery voltage'), findsOneWidget);
    expect(BattMonReport.decode(frame)!.runtime, 7.22);

    final full = ByteData.sublistView(frame)
      ..setUint8(1, 0x0f)
      ..setUint8(2, ChargeDirection.charging.index)
      ..setUint8(3, 0)
      ..setUint16(12, 10000, Endian.little)
      ..setUint32(14, 0x80000000, Endian.little);
    events.success({'type': 'report', 'value': full.buffer.asUint8List()});
    await tester.pumpAndSettle();
    expect(find.text('Voltage estimate'), findsNothing);
    expect(find.text('Estimated charge'), findsOneWidget);
    expect(find.text('100.0 %'), findsOneWidget);
    await tester.pumpWidget(const SizedBox.shrink());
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
        // The events sink supplies a connected status and a sample for layout.
        onListen: (_, events) {
          events.success({'type': 'status', 'value': 'connected'});
          final frame = _dischargeFrame();
          frame[1] |= 0x80;
          frame[3] = 1;
          ByteData.sublistView(frame).setUint16(12, 1500, Endian.little);
          events.success({'type': 'report', 'value': frame});
        },
      ),
    );

    await tester.pumpWidget(const MyApp());
    await tester.pumpAndSettle();
    expect(find.text('Low battery charge'), findsOneWidget);
    expect(find.text('Low battery voltage'), findsOneWidget);
    // Locate the current value for visibility and font-size checks.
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

  testWidgets('Idle shows module draw and power without a runtime', (
    tester,
  ) async {
    // Idle frame with a 190 mA draw at 13.21 V, below the 200 mA cutoff.
    final frame = ByteData.sublistView(_dischargeFrame())
      ..setUint8(1, 0x0f) // Measurements and charge valid, runtime unavailable.
      ..setUint8(2, 1)
      ..setInt16(6, -19, Endian.little)
      ..setInt32(8, -2510, Endian.little);
    tester.binding.defaultBinaryMessenger.setMockStreamHandler(
      _events,
      MockStreamHandler.inline(
        // Deliver the idle frame through the events sink on subscription.
        onListen: (_, events) {
          events.success({'type': 'status', 'value': 'connected'});
          events.success({
            'type': 'report',
            'value': frame.buffer.asUint8List(),
          });
        },
      ),
    );
    await tester.pumpWidget(const MyApp());
    await tester.pumpAndSettle();
    expect(find.text('Idle'), findsOneWidget);
    expect(find.text('-0.19 A'), findsOneWidget);
    expect(find.text('-2.51 W'), findsOneWidget);
    expect(find.text('—'), findsOneWidget);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('Runtime rounds to HH:MM without wrapping after a day', (
    tester,
  ) async {
    final events = await _connected(tester);
    final frame = _dischargeFrame();
    expect(find.text('07:13'), findsOneWidget);
    for (final entry in {
      0: '00:00',
      1: '00:01',
      99: '00:59',
      100: '01:00',
      489: '04:53',
      2450: '24:30',
      10005: '100:03',
    }.entries) {
      ByteData.sublistView(frame).setUint32(14, entry.key, Endian.little);
      events.success({'type': 'report', 'value': frame});
      await tester.pumpAndSettle();
      expect(find.text(entry.value), findsOneWidget);
    }
    frame[1] |= 0x40;
    events.success({'type': 'report', 'value': frame});
    await tester.pumpAndSettle();
    expect(find.text('Reserve reached'), findsOneWidget);
    expect(find.text('100:03'), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('Charging shows time to full even below reserve', (tester) async {
    final events = await _connected(tester);
    final frame = ByteData.sublistView(_dischargeFrame())
      ..setUint8(1, 0x4f)
      ..setUint8(2, ChargeDirection.charging.index)
      ..setInt16(6, 800, Endian.little)
      ..setInt32(8, 105680, Endian.little)
      ..setUint16(12, 1500, Endian.little);
    for (final entry in {
      0: '—', // Older firmware.
      0x80000087: '02:15',
      0x8000003c: '01:00',
      0x80000023: '00:35',
      0x80000001: '00:01',
      0x80000000 | 6005: '100:05',
      0x80000000: 'Full',
    }.entries) {
      frame.setUint32(14, entry.key, Endian.little);
      events.success({'type': 'report', 'value': frame.buffer.asUint8List()});
      await tester.pumpAndSettle();
      expect(find.text('Estimated time to full'), findsOneWidget);
      expect(find.text(entry.value), findsOneWidget);
      expect(find.text('Estimated runtime'), findsNothing);
      expect(find.text('Reserve reached'), findsNothing);
    }
    await tester.pumpWidget(const SizedBox.shrink());
  });

  test('Time to full requires charging, valid inputs and a tagged field', () {
    final frame = ByteData.sublistView(_dischargeFrame())
      ..setUint8(2, ChargeDirection.charging.index)
      ..setUint32(14, 0x8000005a, Endian.little);
    BattMonReport decode() => BattMonReport.decode(frame.buffer.asUint8List())!;
    for (final flags in [0x0e, 0x0d, 0x07, 0x1f]) {
      frame.setUint8(1, flags);
      expect(decode().minutesToFull, isNull);
      expect(decode().runtime, isNull);
    }
    frame.setUint8(1, 0x0f);
    expect(decode().minutesToFull, 90);
    frame.setUint8(2, ChargeDirection.idle.index);
    expect(decode().minutesToFull, isNull);
    frame.setUint8(2, ChargeDirection.charging.index);
    frame.setUint32(14, 90, Endian.little);
    expect(decode().minutesToFull, isNull);
  });

  test('Decodes signed discharge and estimated runtime', () {
    // Decoded report used to verify signs, unit scales, and status bits.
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
    // Version 1 packet with every measurement validity bit cleared.
    final packet = Uint8List(18)..[0] = 1;
    // The decoded report should leave unavailable readings null.
    final report = BattMonReport.decode(packet)!;
    expect(report.voltage, isNull);
    expect(report.current, isNull);
    expect(report.runtime, isNull);
    expect(report.direction, ChargeDirection.unavailable);
    expect(BattMonReport.decode(Uint8List(17)), isNull);
  });
}
