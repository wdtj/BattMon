import 'dart:async';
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

Uint8List _timingPacket(int poll, int timeout, {int charge = 8250}) {
  final data = ByteData(34);
  data.buffer.asUint8List().setAll(0, _packet(version: 2, charge: charge));
  data
    ..setUint8(0, 5)
    ..setUint16(18, 11500, Endian.little)
    ..setUint16(20, 15000, Endian.little)
    ..setUint16(22, 200, Endian.little)
    ..setUint16(24, 60, Endian.little)
    ..setUint16(26, 2000, Endian.little)
    ..setUint16(28, 500, Endian.little)
    ..setUint16(30, poll, Endian.little)
    ..setUint16(32, timeout, Endian.little);
  return data.buffer.asUint8List();
}

/// V6 keeps the V5 layout and uses reserved charge codes for initialization.
Uint8List _startPacket({
  int profile = 2,
  int charge = 8250,
  int reserve = 2000,
  bool automatic = false,
}) {
  final bytes = _timingPacket(30, 60);
  bytes.setAll(
    0,
    _packet(
      version: 2,
      profile: profile,
      capacity: profile == 255 ? 0 : 100250,
      reserve: profile == 255 ? 0 : reserve,
      charge: charge,
      voltageMv: automatic ? 14200 : 0,
      tailMa: automatic ? 4010 : 0,
      seconds: automatic ? 180 : 0,
    ),
  );
  bytes[0] = 6;
  return bytes;
}

Uint8List _factorPacket({
  int profile = 2,
  int charge = 8250,
  int efficiency = 9800,
  int peukert = 1010,
  bool automatic = false,
}) {
  final data = ByteData(38);
  data.buffer.asUint8List().setAll(
    0,
    _startPacket(profile: profile, charge: charge, automatic: automatic),
  );
  data
    ..setUint8(0, 7)
    ..setUint16(34, efficiency, Endian.little)
    ..setUint16(36, peukert, Endian.little);
  return data.buffer.asUint8List();
}

Uint8List _revisionPacket(
  int revision, {
  int reserve = 2000,
  int charge = 8250,
}) {
  final data = ByteData(42);
  data.buffer.asUint8List().setAll(0, _factorPacket(charge: charge));
  data
    ..setUint8(0, 8)
    ..setUint16(6, reserve, Endian.little)
    ..setUint32(38, revision, Endian.little);
  return data.buffer.asUint8List();
}

/// Use [tester] to open the form with [handler] answering native method calls.
Future<List<bool?>> _open(
  WidgetTester tester,
  Future<Object?> Function(MethodCall) handler, {
  Listenable? refresh,
  bool timingOnly = false,
}) async {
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
        MaterialPageRoute<bool>(
          builder: (_) =>
              BatterySettingsScreen(refresh: refresh, timingOnly: timingOnly),
        ),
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
  // Let validation text and the field's automatic scroll finish before
  // calculating where the button will be on the resized form.
  await tester.pumpAndSettle();
  await tester.ensureVisible(button);
  await tester.pumpAndSettle();
  await tester.tap(button);
  await tester.pumpAndSettle();
}

/// In each widget test, `tester` drives the form and `call` represents a method
/// request to the mock Bluetooth bridge. Each `result` records route completion.
void main() {
  testWidgets('Reports coalesce and the next save uses the latest revision', (
    tester,
  ) async {
    final refresh = ValueNotifier(0);
    final pending = Completer<Uint8List>();
    var reads = 0;
    final writes = <Uint8List>[];
    const revision = 0xfedcba98;
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        if (++reads == 1) return _revisionPacket(1);
        if (reads == 2) return pending.future;
        return _revisionPacket(revision, reserve: 2500);
      }
      writes.add(call.arguments as Uint8List);
      refresh.value++; // The Feather reports while confirming this save.
      return _revisionPacket(revision + 1, reserve: 3100, charge: 8248);
    }, refresh: refresh);
    refresh.value++;
    await tester.pump();
    refresh.value++;
    refresh.value++;
    await tester.pump();
    expect(reads, 2);
    pending.complete(_revisionPacket(2, reserve: 2200));
    await tester.pumpAndSettle();
    expect(reads, 3);
    expect(tester.widget<TextField>(_field(1)).controller!.text, '25');
    await tester.enterText(_field(1), '31');
    await _tap(tester, 'Save to BattMon');
    expect(
      writes.single,
      _revisionPacket(revision, reserve: 3100, charge: 0xffff),
    );
    expect(result, [true]);
    expect(reads, 3);
  });

  testWidgets(
    'Charge drift and conflicting updates preserve unfinished edits',
    (tester) async {
      final refresh = ValueNotifier(0);
      var packet = _revisionPacket(7);
      await _open(tester, (call) async {
        expect(call.method, 'readSettings');
        return packet;
      }, refresh: refresh);
      await tester.enterText(_field(1), '');
      packet = _revisionPacket(7, charge: 8200);
      refresh.value++;
      await tester.pumpAndSettle();
      final warning = find.textContaining('Settings changed on BattMon');
      expect(warning, findsNothing);
      expect(tester.widget<TextField>(_field(1)).controller!.text, isEmpty);

      packet = _revisionPacket(8, reserve: 2300);
      refresh.value++;
      await tester.pumpAndSettle();
      expect(warning, findsOneWidget);
      expect(tester.widget<TextField>(_field(1)).controller!.text, isEmpty);
      final save = find.widgetWithText(FilledButton, 'Save to BattMon');
      expect(tester.widget<FilledButton>(save).onPressed, isNull);
      packet = _revisionPacket(9, reserve: 2700);
      await _tap(tester, 'Discard edits and reload');
      expect(warning, findsNothing);
      expect(tester.widget<TextField>(_field(1)).controller!.text, '27');
      expect(tester.widget<FilledButton>(save).onPressed, isNotNull);
    },
  );

  testWidgets('A rejected stale save keeps the draft available as a preset', (
    tester,
  ) async {
    final entries = <String, Uint8List>{};
    tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
      const MethodChannel('battmon/presets'),
      (call) async {
        if (call.method == 'list') return entries;
        final args = call.arguments as Map;
        entries[args['name']] = args['settings'];
        return null;
      },
    );
    final refresh = ValueNotifier(0);
    var packet = _revisionPacket(5);
    var writes = 0;
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') return packet;
      writes++;
      throw PlatformException(code: 'settings_stale');
    }, refresh: refresh);
    await _tap(tester, 'Save as preset');
    await tester.enterText(find.byType(TextFormField), 'Default');
    await _tap(tester, 'Save preset');
    expect(entries['Default'], _timingPacket(30, 60, charge: 0xffff));
    // The confirmation snackbar briefly covers the bottom save button.
    await tester.pump(const Duration(seconds: 5));
    await tester.pumpAndSettle();
    // Saving an unchanged form locally does not make it a draft.
    packet = _revisionPacket(6, charge: 7900);
    refresh.value++;
    await tester.pumpAndSettle();
    expect(find.textContaining('Settings changed on BattMon'), findsNothing);
    expect(find.textContaining('79% when opened'), findsOneWidget);
    await tester.enterText(_field(2), '96.5');
    await _tap(tester, 'Save to BattMon');
    expect(writes, 1);
    expect(result, isEmpty);
    expect(find.textContaining('Settings changed on BattMon'), findsOneWidget);
    expect(tester.widget<TextField>(_field(2)).controller!.text, '96.5');
    final save = find.widgetWithText(FilledButton, 'Save to BattMon');
    expect(tester.widget<FilledButton>(save).onPressed, isNull);
    await _tap(tester, 'Save as preset');
    await tester.enterText(find.byType(TextFormField), 'Draft');
    await _tap(tester, 'Save preset');
    expect(entries['Draft'], _factorPacket(charge: 0xffff, efficiency: 9650));
    expect(writes, 1);
  });

  testWidgets('A refresh failure keeps edits and blocks saves until retry', (
    tester,
  ) async {
    final refresh = ValueNotifier(0);
    var reads = 0;
    await _open(tester, (call) async {
      expect(call.method, 'readSettings');
      if (++reads == 2) throw PlatformException(code: 'settings_read');
      return _revisionPacket(1);
    }, refresh: refresh);
    await tester.enterText(_field(1), '23');
    refresh.value++;
    await tester.pumpAndSettle();
    final save = find.widgetWithText(FilledButton, 'Save to BattMon');
    expect(tester.widget<FilledButton>(save).onPressed, isNull);
    expect(tester.widget<TextField>(_field(1)).controller!.text, '23');
    await _tap(tester, 'Retry');
    expect(tester.widget<FilledButton>(save).onPressed, isNotNull);
    expect(tester.widget<TextField>(_field(1)).controller!.text, '23');
  });

  testWidgets('Edits started during a refresh survive the incoming revision', (
    tester,
  ) async {
    final refresh = ValueNotifier(0);
    final pending = Completer<Uint8List>();
    var reads = 0;
    await _open(tester, (call) async {
      expect(call.method, 'readSettings');
      if (++reads == 1) return _revisionPacket(10);
      return pending.future;
    }, refresh: refresh);
    refresh.value++;
    await tester.pump();
    await tester.enterText(_field(1), '29');
    pending.complete(_revisionPacket(11, reserve: 3100));
    await tester.pumpAndSettle();
    expect(find.textContaining('Settings changed on BattMon'), findsOneWidget);
    expect(tester.widget<TextField>(_field(1)).controller!.text, '29');
  });

  testWidgets('Profile defaults and capacity hints follow battery chemistry', (
    tester,
  ) async {
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        return _factorPacket(
          profile: 255,
          charge: 0xffff,
          efficiency: 0,
          peukert: 0,
        );
      }
      expect(call.arguments, _factorPacket(charge: 7500));
      return call.arguments;
    });
    expect(find.text('Charge efficiency'), findsNothing);
    for (final profile in ['Flooded', 'AGM']) {
      await _tap(tester, profile);
      expect(find.textContaining('20-hour capacity'), findsOneWidget);
      expect(tester.widget<TextField>(_field(2)).controller!.text, '95');
      expect(tester.widget<TextField>(_field(3)).controller!.text, '1.25');
      await tester.enterText(_field(2), '89');
      await tester.enterText(_field(3), '1.11');
    }
    await _tap(tester, 'LiFePO4');
    expect(
      find.textContaining('rated capacity for the LiFePO4'),
      findsOneWidget,
    );
    expect(tester.widget<TextField>(_field(2)).controller!.text, '98');
    expect(tester.widget<TextField>(_field(3)).controller!.text, '1.01');
    await tester.enterText(_field(0), '100.25');
    await tester.pumpAndSettle();
    await tester.enterText(_field(4), '75');
    await _tap(tester, 'Save to BattMon');
    expect(result, [true]);
  });

  testWidgets('V7 validates both factors and edits without resetting charge', (
    tester,
  ) async {
    final writes = <Uint8List>[];
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        return _factorPacket(efficiency: 9712, peukert: 1077);
      }
      writes.add(call.arguments as Uint8List);
      return _factorPacket(efficiency: 10000, peukert: 2000, charge: 8200);
    });
    await _tap(tester, 'AGM');
    expect(tester.widget<TextField>(_field(2)).controller!.text, '95');
    await _tap(tester, 'LiFePO4');
    expect(tester.widget<TextField>(_field(2)).controller!.text, '97.12');
    expect(tester.widget<TextField>(_field(3)).controller!.text, '1.077');
    await _tap(tester, 'Reset factors to profile defaults');
    expect(tester.widget<TextField>(_field(2)).controller!.text, '98');
    expect(tester.widget<TextField>(_field(3)).controller!.text, '1.01');
    for (final (efficiency, exponent) in [
      ('0', '0.999'),
      ('100.01', '2.001'),
      ('97.123', '1.0001'),
    ]) {
      await tester.enterText(_field(2), efficiency);
      await tester.enterText(_field(3), exponent);
      await _tap(tester, 'Save to BattMon');
      expect(find.textContaining('0.01 to 100%'), findsOneWidget);
      expect(find.textContaining('1 to 2,'), findsOneWidget);
      expect(writes, isEmpty);
    }
    await tester.enterText(_field(2), '100');
    await tester.enterText(_field(3), '2');
    await _tap(tester, 'Save to BattMon');
    expect(
      writes.single,
      _factorPacket(charge: 0xffff, efficiency: 10000, peukert: 2000),
    );
    expect(result, [true]);
  });

  testWidgets('Invalid or truncated V7 factors prevent editing', (
    tester,
  ) async {
    for (final packet in [
      _factorPacket(efficiency: 0),
      _factorPacket(efficiency: 10001),
      _factorPacket(peukert: 999),
      _factorPacket(peukert: 2001),
      _factorPacket(profile: 255, charge: 0xffff),
      _factorPacket().sublist(0, 37),
    ]) {
      await _open(tester, (call) async => packet);
      expect(find.textContaining('invalid battery settings'), findsOneWidget);
      await tester.pageBack();
      await tester.pumpAndSettle();
    }
  });

  testWidgets(
    'Factor edits preserve pending and voltage-based starting points',
    (tester) async {
      for (final charge in [0xfffe, 0x4000 + 4210]) {
        final result = await _open(tester, (call) async {
          final writing = call.method == 'writeSettings';
          if (writing) {
            expect(
              call.arguments,
              _factorPacket(
                profile: 1,
                charge: 0xffff,
                efficiency: 9425,
                peukert: 1250,
                automatic: true,
              ),
            );
          }
          return _factorPacket(
            profile: 1,
            charge: charge,
            efficiency: writing ? 9425 : 9500,
            peukert: 1250,
            automatic: true,
          );
        });
        await tester.enterText(_field(2), '94.25');
        await _tap(tester, 'Save to BattMon');
        expect(result, [true]);
      }
    },
  );

  testWidgets('Confirmation checks each factor even when live charge drifts', (
    tester,
  ) async {
    for (final applied in [
      _factorPacket(efficiency: 2, peukert: 1000),
      _factorPacket(efficiency: 1, peukert: 1001),
    ]) {
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') return _factorPacket();
        expect(
          call.arguments,
          _factorPacket(charge: 0xffff, efficiency: 1, peukert: 1000),
        );
        return applied;
      });
      await tester.enterText(_field(2), '0.01');
      await tester.enterText(_field(3), '1');
      await _tap(tester, 'Save to BattMon');
      expect(find.textContaining('Save unconfirmed'), findsOneWidget);
      expect(result, isEmpty);
      await tester.pageBack();
      await tester.pumpAndSettle();
    }
  });

  testWidgets(
    'V7 presets preserve overrides and load old presets with profile defaults',
    (tester) async {
      final entries = <String, Uint8List>{
        'Flooded bank': _startPacket(profile: 0, reserve: 5000, charge: 0xffff)
          ..[0] = 5,
      };
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        const MethodChannel('battmon/presets'),
        (call) async {
          if (call.method == 'list') return entries;
          final args = call.arguments as Map;
          entries[args['name']] = args['settings'];
          return null;
        },
      );
      await _open(tester, (call) async {
        expect(call.method, 'readSettings');
        return _factorPacket(efficiency: 9712, peukert: 1077);
      });
      await _tap(tester, 'Save as preset');
      await tester.enterText(find.byType(TextFormField), 'Custom');
      await _tap(tester, 'Save preset');
      expect(
        entries['Custom'],
        _factorPacket(charge: 0xffff, efficiency: 9712, peukert: 1077),
      );
      await _tap(tester, 'Load preset');
      await _tap(tester, 'Flooded bank');
      expect(tester.widget<TextField>(_field(2)).controller!.text, '95');
      expect(tester.widget<TextField>(_field(3)).controller!.text, '1.25');
      await _tap(tester, 'Save as preset');
      await tester.enterText(find.byType(TextFormField), 'Portable');
      await _tap(tester, 'Save preset');
      expect(entries['Portable'], entries['Flooded bank']);
      await _tap(tester, 'Load preset');
      await _tap(tester, 'Custom');
      expect(tester.widget<TextField>(_field(2)).controller!.text, '97.12');
      expect(tester.widget<TextField>(_field(3)).controller!.text, '1.077');
      await tester.pageBack();
      await tester.pumpAndSettle();
      await _open(tester, (call) async {
        expect(call.method, 'readSettings');
        return _startPacket();
      });
      expect(find.text('Charge efficiency'), findsNothing);
      await _tap(tester, 'Load preset');
      await _tap(tester, 'Custom');
      expect(find.textContaining('Update this monitor'), findsOneWidget);
    },
  );

  testWidgets('New LiFePO4 bank can wait with valid detection limits', (
    tester,
  ) async {
    final writes = <Uint8List>[];
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        return _startPacket(profile: 255, charge: 0xffff);
      }
      writes.add(call.arguments as Uint8List);
      return writes.last;
    });
    await _tap(tester, 'LiFePO4');
    await tester.enterText(_field(0), '100.25');
    await _tap(tester, 'Wait for full charge');
    expect(find.text('Use rested voltage'), findsNothing);
    expect(find.text('Keep current'), findsNothing);
    expect(find.text('Known charge'), findsNothing);
    final detection = tester.widget<SwitchListTile>(
      find.byType(SwitchListTile),
    );
    expect(detection.value, isTrue);
    expect(detection.onChanged, isNull);
    await _tap(tester, 'Save to BattMon');
    expect(writes, isEmpty);
    expect(find.textContaining('0.001 to 18 V'), findsOneWidget);
    await tester.enterText(_field(2), '14.2');
    await _tap(tester, 'Save to BattMon');
    expect(writes.single, _startPacket(charge: 0xfffe, automatic: true));
    expect(result, [true]);
  });

  testWidgets(
    'Pending charge survives unrelated edits without restarting detection',
    (tester) async {
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') {
          return _startPacket(charge: 0xfffe, automatic: true);
        }
        expect(
          call.arguments,
          _startPacket(charge: 0xffff, reserve: 2500, automatic: true),
        );
        return _startPacket(charge: 0xfffe, reserve: 2500, automatic: true);
      });
      expect(find.text('Estimate pending'), findsOneWidget);
      await tester.enterText(_field(1), '25');
      await _tap(tester, 'Save to BattMon');
      expect(result, [true]);
    },
  );

  testWidgets(
    'Same-profile replacement can replace a voltage estimate with known zero',
    (tester) async {
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') {
          return _startPacket(profile: 1, charge: 0x4000 | 6250);
        }
        expect(call.arguments, _startPacket(profile: 1, charge: 0));
        return call.arguments;
      });
      expect(find.textContaining('Voltage estimate · 62.5%'), findsOneWidget);
      await _tap(tester, 'Enter percentage');
      await tester.enterText(_field(2), '0');
      await _tap(tester, 'Save to BattMon');
      expect(result, [true]);
    },
  );

  testWidgets(
    'Rest confirmation applies to one profile and a single successful write',
    (tester) async {
      var writes = 0;
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') return _startPacket(profile: 0);
        expect(
          call.arguments,
          _startPacket(profile: 1, reserve: 5000, charge: 0xfffd),
        );
        if (++writes == 1) {
          throw PlatformException(
            code: 'initialization_rejected',
            message: 'Invalid sample',
          );
        }
        return _startPacket(profile: 1, reserve: 5000, charge: 0x4000 | 6500);
      });
      Future<void> confirmRest() async {
        final check = find.byType(CheckboxListTile);
        await tester.ensureVisible(check);
        await tester.pumpAndSettle();
        await tester.tap(check);
        await tester.pumpAndSettle();
      }

      await _tap(tester, 'Use rested voltage');
      expect(find.textContaining('11.51–12.73 V'), findsOneWidget);
      await confirmRest();
      await _tap(tester, 'AGM');
      await _tap(tester, 'Use rested voltage');
      expect(find.textContaining('11.64–12.84 V'), findsOneWidget);
      await _tap(tester, 'Save to BattMon');
      expect(find.textContaining('Confirm the table'), findsOneWidget);
      expect(writes, 0);
      await confirmRest();
      await _tap(tester, 'Save to BattMon');
      expect(find.text('Invalid sample'), findsOneWidget);
      expect(result, isEmpty);
      expect(
        tester.widget<CheckboxListTile>(find.byType(CheckboxListTile)).value,
        isFalse,
      );
      await confirmRest();
      await _tap(tester, 'Save to BattMon');
      expect(writes, 2);
      expect(result, [true]);
    },
  );

  testWidgets(
    'Wait request requires pending readback even on identical hardware',
    (tester) async {
      final result = await _open(tester, (call) async {
        if (call.method == 'writeSettings') {
          expect(call.arguments, _startPacket(charge: 0xfffe, automatic: true));
        }
        return _startPacket(automatic: true);
      });
      await _tap(tester, 'Wait for full charge');
      await _tap(tester, 'Save to BattMon');
      expect(find.textContaining('Save unconfirmed'), findsOneWidget);
      expect(result, isEmpty);
    },
  );

  testWidgets('Invalid starting states are rejected on read', (tester) async {
    for (final packet in [
      _startPacket(charge: 0xfffe), // Detection disabled.
      _startPacket(profile: 0, charge: 0xfffd), // Write-only command.
      _startPacket(charge: 0x4000 | 5000), // LiFePO4.
      _startPacket(profile: 1, charge: 0x4000 | 10001),
      _timingPacket(30, 60, charge: 0xfffe), // Legacy protocol.
    ]) {
      await _open(tester, (call) async => packet);
      expect(find.textContaining('invalid battery settings'), findsOneWidget);
      await tester.pageBack();
      await tester.pumpAndSettle();
    }
  });

  testWidgets('Presets omit waiting state and remain usable on V5', (
    tester,
  ) async {
    final entries = <String, Uint8List>{};
    tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
      const MethodChannel('battmon/presets'),
      (call) async {
        if (call.method == 'list') return entries;
        final args = call.arguments as Map;
        entries[args['name']] = args['settings'];
        return null;
      },
    );
    await _open(tester, (call) async {
      expect(call.method, 'readSettings');
      return _startPacket(automatic: true);
    });
    await _tap(tester, 'Wait for full charge');
    await _tap(tester, 'Save as preset');
    await tester.enterText(find.byType(TextFormField), 'House');
    await _tap(tester, 'Save preset');
    expect(
      entries['House'],
      _startPacket(automatic: true, charge: 0xffff)..[0] = 5,
    );
    await _tap(tester, 'Load preset');
    await _tap(tester, 'House');
    expect(
      tester
          .widget<ChoiceChip>(find.widgetWithText(ChoiceChip, 'Keep current'))
          .selected,
      isTrue,
    );
  });

  testWidgets(
    'Presets stay on the phone, exclude charge and fill a different module for review',
    (tester) async {
      final entries = <String, Uint8List>{};
      tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        const MethodChannel('battmon/presets'),
        (call) async {
          if (call.method == 'list') return entries;
          final args = call.arguments as Map;
          if (call.method == 'save') entries[args['name']] = args['settings'];
          if (call.method == 'delete') entries.remove(args['name']);
          return null;
        },
      );
      var writes = 0;
      await _open(tester, (call) async {
        if (call.method != 'readSettings') writes++;
        return _timingPacket(120, 60);
      });
      await tester.enterText(_field(2), '69');
      await _tap(tester, 'Save as preset');
      await tester.enterText(find.byType(TextFormField), '  House bank  ');
      await _tap(tester, 'Save preset');
      expect(entries['House bank'], _timingPacket(120, 60, charge: 65535));
      expect(writes, 0);
      await tester.pageBack();
      await tester.pumpAndSettle();
      await _open(tester, (call) async {
        if (call.method != 'readSettings') writes++;
        return _timingPacket(30, 30);
      });
      await _tap(tester, 'Load preset');
      await _tap(tester, 'House bank');
      expect(tester.widget<TextField>(_field(2)).controller!.text, isEmpty);
      expect(find.text('Maximum poll interval'), findsNothing);
      expect(writes, 0);
      await _tap(tester, 'Load preset');
      await tester.tap(find.byTooltip('Delete House bank'));
      await tester.pumpAndSettle();
      await _tap(tester, 'Delete');
      expect(entries, isEmpty);
      expect(writes, 0);
    },
  );

  testWidgets('Timing edits preserve the battery snapshot and revision', (
    tester,
  ) async {
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') {
        return _revisionPacket(12, reserve: 2500);
      }
      expect(
        call.arguments,
        _revisionPacket(12, reserve: 2500, charge: 65535)..[30] = 120,
      );
      return _revisionPacket(13, reserve: 2500, charge: 8240)..[30] = 120;
    }, timingOnly: true);
    expect(find.text('Load preset'), findsNothing);
    await tester.enterText(_field(0), '120');
    await _tap(tester, 'Save to BattMon');
    expect(result, [true]);
  });

  testWidgets('Battery changes retain monitor timing', (tester) async {
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') return _revisionPacket(3)..[30] = 120;
      expect(
        call.arguments,
        _revisionPacket(3, reserve: 2500, charge: 65535)..[30] = 120,
      );
      return _revisionPacket(4, reserve: 2500)..[30] = 120;
    });
    expect(find.text('Maximum poll interval'), findsNothing);
    await tester.enterText(_field(1), '25');
    await _tap(tester, 'Save to BattMon');
    expect(result, [true]);
  });

  testWidgets('V5 timing limits round trip without resetting charge', (
    tester,
  ) async {
    var writes = 0;
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') return _timingPacket(30, 60);
      writes++;
      expect(call.arguments, _timingPacket(300, 3600, charge: 65535));
      return _timingPacket(300, 3600, charge: 8249);
    }, timingOnly: true);
    expect(find.byType(TextField), findsNWidgets(2));
    expect(tester.widget<TextField>(_field(0)).controller!.text, '30');
    expect(tester.widget<TextField>(_field(1)).controller!.text, '60');
    for (final pair in [('29', '4'), ('301', '3601'), ('30.5', '5.5')]) {
      await tester.enterText(_field(0), pair.$1);
      await tester.enterText(_field(1), pair.$2);
      await _tap(tester, 'Save to BattMon');
      expect(find.text('Enter 30 to 300 whole seconds.'), findsOneWidget);
      expect(find.text('Enter 5 to 3600 whole seconds.'), findsOneWidget);
      expect(writes, 0);
    }
    await tester.enterText(_field(0), '300');
    await tester.enterText(_field(1), '3600');
    await _tap(tester, 'Save to BattMon');
    expect(writes, 1);
    expect(result, [true]);
  });

  testWidgets('Out-of-range timing from firmware blocks editing', (
    tester,
  ) async {
    await _open(tester, (call) async => _timingPacket(30, 4));
    expect(
      find.text('BattMon returned invalid battery settings.'),
      findsOneWidget,
    );
    expect(find.byType(TextField), findsNothing);
  });

  testWidgets(
    'Charge alert edits preserve charge and reject unreachable recovery',
    (tester) async {
      Uint8List packet(int low, int margin, int charge) {
        final data = ByteData(30);
        data.buffer.asUint8List().setAll(
          0,
          _packet(version: 2, charge: charge),
        );
        data
          ..setUint8(0, 4)
          ..setUint16(18, 11500, Endian.little)
          ..setUint16(20, 15000, Endian.little)
          ..setUint16(22, 200, Endian.little)
          ..setUint16(24, 60, Endian.little)
          ..setUint16(26, low, Endian.little)
          ..setUint16(28, margin, Endian.little);
        return data.buffer.asUint8List();
      }

      var writes = 0;
      final result = await _open(tester, (call) async {
        if (call.method == 'readSettings') return packet(2000, 500, 8250);
        writes++;
        expect(call.arguments, packet(3050, 225, 65535));
        return packet(3050, 225, 8240);
      });
      expect(find.text('Polling and display'), findsNothing);
      await tester.enterText(_field(7), '95');
      await _tap(tester, 'Save to BattMon');
      expect(writes, 0);
      await tester.enterText(_field(7), '30.5');
      await tester.enterText(_field(8), '2.25');
      await tester.pumpAndSettle();
      expect(
        find.text('The warning clears above 32.75% charge.'),
        findsOneWidget,
      );
      await _tap(tester, 'Save to BattMon');
      expect(writes, 1);
      expect(result, [true]);
    },
  );

  testWidgets('Voltage limits validate recovery and round trip in v3', (
    tester,
  ) async {
    Uint8List packet(int low, int charge) {
      final data = ByteData(26);
      data.buffer.asUint8List().setAll(0, _packet(version: 2, charge: charge));
      data
        ..setUint8(0, 3)
        ..setUint16(18, low, Endian.little)
        ..setUint16(20, 15000, Endian.little)
        ..setUint16(22, 200, Endian.little)
        ..setUint16(24, 60, Endian.little);
      return data.buffer.asUint8List();
    }

    var writes = 0;
    final result = await _open(tester, (call) async {
      if (call.method == 'readSettings') return packet(11500, 8250);
      writes++;
      expect(call.arguments, packet(11900, 65535));
      return packet(11900, 8250);
    });
    await tester.enterText(_field(3), '14.6');
    await _tap(tester, 'Save to BattMon');
    expect(writes, 0);
    await tester.enterText(_field(3), '11.9');
    await _tap(tester, 'Save to BattMon');
    expect(writes, 1);
    expect(result, [true]);
  });

  testWidgets(
    'Reports refresh the open form until a disconnect discards its edits',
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
      var packet = _revisionPacket(1);
      messenger.setMockMethodCallHandler(
        const MethodChannel('battmon/bluetooth'),
        // Allow the launch connect call before returning the current settings.
        (call) async {
          if (call.method == 'connect') return null;
          expect(call.method, 'readSettings');
          return packet;
        },
      );
      await tester.pumpWidget(const MyApp());
      await tester.pumpAndSettle();
      await tester.tap(find.byTooltip('Settings'));
      await tester.pumpAndSettle();
      await _tap(tester, 'Polling and display');
      expect(find.byType(TextField), findsNWidgets(2));
      await tester.pageBack();
      await tester.pumpAndSettle();
      await _tap(tester, 'Battery settings');
      expect(tester.widget<TextField>(_field(1)).controller!.text, '20');
      packet = _revisionPacket(2, reserve: 2500);
      events.success({'type': 'report', 'value': Uint8List(18)..[0] = 1});
      await tester.pumpAndSettle();
      expect(tester.widget<TextField>(_field(1)).controller!.text, '25');
      await tester.enterText(_field(1), '30');
      events.success({'type': 'status', 'value': 'idle'});
      await tester.pumpAndSettle();
      expect(find.byType(BatterySettingsScreen), findsNothing);
      expect(find.text('Settings'), findsOneWidget);
      expect(find.text('Connect'), findsOneWidget);
      expect(find.byType(TextField), findsNothing);
      await tester.pumpWidget(const SizedBox.shrink());
    },
  );

  testWidgets('A fresh read catches a conflicting legacy edit before writing', (
    tester,
  ) async {
    var packet = _factorPacket();
    final calls = <String>[];
    final result = await _open(tester, (call) async {
      calls.add(call.method);
      return packet;
    });
    await tester.enterText(_field(1), '22');
    packet = _factorPacket(peukert: 1150);
    await _tap(tester, 'Save to BattMon');
    expect(result, isEmpty);
    expect(calls, ['readSettings', 'readSettings']);
    expect(find.textContaining('Settings changed on BattMon'), findsOneWidget);
    expect(tester.widget<TextField>(_field(1)).controller!.text, '22');
  });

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
    expect(
      reads,
      3,
    ); // Initial load, legacy pre-write check and explicit reload.
    expect(writes, 1);
    expect(tester.widget<TextField>(_field(2)).controller!.text, isEmpty);
  });
}
