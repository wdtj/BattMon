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
4. Tap **Disconnect**, then select the same Feather to reconnect using the
   saved Bluetooth bond.

The monitor displays battery voltage, signed current and power, charge
direction, estimated charge, and estimated hours to reserve. Readings are
marked stale on disconnect or after 75 seconds without an update.
