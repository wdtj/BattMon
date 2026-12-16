# BattMon for Android

From this directory, run `flutter build apk --debug`. The debug APK is at
`build/app/outputs/flutter-apk/app-debug.apk`. With an Android phone connected
and USB debugging authorized, `flutter run` builds and installs it.

1. Wake the Feather if its display is asleep. Then hold **D2** for three
   seconds to open pairing and display its `BattMon-XXXX` identifier.
2. Open BattMon on Android, allow Bluetooth access, and tap **Find BattMon**.
   Select the identifier that matches the TFT.
3. If Android requests a code, enter the six digits shown on the TFT. The app
   reads the latest sample and receives updates at the firmware's polling interval.
4. On subsequent launches, BattMon automatically connects to the last paired
   monitor you used. If Android knows only one BattMon, it can also reconnect
   after an app upgrade without a new scan.

Once paired, use the **Settings** gear to disconnect or reconnect. A manual
disconnect lasts until you tap **Connect** or relaunch the app. To switch to
another monitor, disconnect first and select a paired monitor or use **Find
BattMon** in Settings. When no pairing exists, setup stays on the main screen.

The monitor displays battery voltage, signed current and power, charge
direction, estimated charge, and estimated hours to reserve. Readings are
marked stale on disconnect or after 75 seconds without an update.

## Battery settings

Connect to the Feather and open **Settings → Battery settings**. The form reads the
saved profile, rated capacity in Ah, reserve percentage and current charge
estimate from the connected monitor.

If readings work but settings are unavailable after a firmware upgrade, the
phone may still be using the old Bluetooth service list. Check that the
firmware supports settings. If it does, forget just this BattMon in Android
Bluetooth settings and follow the pairing steps above.

- Choose Flooded, AGM or LiFePO4. Changing profiles suggests a reserve of
  50% for Flooded and AGM or 20% for LiFePO4. You can edit it before saving.
- Enter the battery bank's rated capacity. For a new profile or capacity,
  enter a known starting charge from 0 to 100%.
- Leave **Starting charge** blank to change only the reserve and keep the
  running estimate. Entering a percentage resets that estimate.
- Tap **Save to BattMon**. The app reads the settings back from the Feather
  before confirming the save. If confirmation fails, reload the settings
  before trying again.

The settings characteristic `6fc1c0a2-38de-4be4-bc17-c459c77d9960`
requires an authenticated connection. The 10-byte
little-endian value contains version 1, profile index (one byte each), capacity
in mAh (four bytes), reserve and charge in hundredths of a percent (two bytes
each). Profile indices 0, 1 and 2 follow the order above. A read with profile
255 indicates an unconfigured monitor. On writes, charge 65535 preserves the
estimate when the profile and capacity match.
