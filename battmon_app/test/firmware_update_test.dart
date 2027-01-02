import 'dart:typed_data';

import 'package:battmon_app/firmware_update.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';

void main() {
  for (final outcome in [
    'success',
    'rollback',
    'decline',
    'failure',
    'current',
    'legacy',
  ]) {
    testWidgets('OTA $outcome', (tester) async {
      final image = Uint8List(608)..setAll(0, 'BMS3'.codeUnits);
      ByteData.sublistView(image)
        ..setUint32(4, 2, Endian.little)
        ..setUint32(8, 500, Endian.little);
      for (var i = 108; i < image.length; i++) {
        image[i] = i & 255;
      }
      final writes = <int>[];
      var received = 0;
      var done = false;
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        const MethodChannel('battmon/bluetooth'),
        (call) async {
          if (call.method == 'firmwareBundle') return image;
          expect(call.method, 'firmware');
          expect(call.arguments['address'], 'AA');
          final bytes = call.arguments['packet'] as Uint8List?;
          if (bytes == null) {
            if (outcome == 'legacy') {
              throw PlatformException(
                code: 'unsupported',
                message: 'USB required',
              );
            }
            return Uint8List(10)
              ..[0] = (done && outcome == 'success') || outcome == 'current'
                  ? 2
                  : 1
              ..[4] = done ? 2 : 0
              ..[9] = 244;
          }
          writes.add(bytes.first);
          if (bytes.first == 1) expect(bytes.sublist(1), image.sublist(0, 108));
          if (bytes.first == 2) {
            if (outcome == 'failure') {
              throw PlatformException(code: 'write', message: 'Rejected');
            }
            expect(bytes.length, lessThanOrEqualTo(244));
            expect(
              ByteData.sublistView(bytes).getUint32(1, Endian.little),
              received,
            );
            expect(
              bytes.sublist(5),
              image.sublist(108 + received, 108 + received + bytes.length - 5),
            );
            received += bytes.length - 5;
          }
          if (bytes.first == 3) {
            expect(received, 500);
            done = true;
          }
          return null;
        },
      );
      await tester.pumpWidget(
        const MaterialApp(
          home: FirmwareUpdateScreen(address: 'AA', monitor: 'Bench'),
        ),
      );
      await tester.pumpAndSettle();
      expect(writes, isEmpty);
      if (outcome == 'current' || outcome == 'legacy') {
        expect(find.text('Update firmware'), findsNothing);
        expect(
          find.text(
            outcome == 'legacy' ? 'USB required' : 'Firmware is up to date.',
          ),
          findsOneWidget,
        );
        return;
      }
      await tester.tap(find.text('Update firmware'));
      await tester.pumpAndSettle();
      expect(writes, isEmpty);
      await tester.tap(
        find.text(outcome == 'decline' ? 'Cancel' : 'Install update'),
      );
      await tester.pumpAndSettle();
      if (outcome == 'decline') {
        expect(writes, isEmpty);
      } else if (outcome == 'failure') {
        expect(writes, [1, 2, 4]);
        expect(find.text('Rejected'), findsOneWidget);
      } else {
        expect(writes, [1, 2, 2, 2, 3]);
        expect(
          find.textContaining(
            outcome == 'success' ? 'Update successful' : 'did not take effect',
          ),
          findsOneWidget,
        );
      }
    });
  }
}
