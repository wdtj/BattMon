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

Currents between −0.20 A and +0.20 A show **Idle**. For example, a −0.19 A
load still appears in current and power and counts toward battery use. At
−0.20 A the display shows **Discharging**, and at +0.20 A it shows **Charging**.
Runtime needs two consecutive discharge readings and a valid voltage.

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
- Leave **Starting charge** blank when editing the reserve or full-charge
  settings to keep the running estimate. Entering a percentage resets it.
- Tap **Save to BattMon**. The app reads the settings back from the Feather
  before confirming the save. If confirmation fails, reload the settings
  before trying again.

### Automatic full charge

This option sets the charge estimate to 100% when BattMon detects a full
battery. It does not control the charger. It starts off after a firmware
upgrade and resets when you change the battery profile or capacity.

Turn on **Automatic full charge**, enter the **Charged voltage** for your
battery and charger, review **Tail current** and **Duration**, and save.
The initial test values are 4 A per 100 Ah (0.40 A for 10 Ah) and 180 seconds.
There is no default voltage.

The Feather checks readings every 30 seconds. At least two consecutive readings
must span the duration. Voltage must stay at or above the threshold, and
measured current must stay positive and below the tail current, even if the
display says Idle. A missing or nonqualifying reading restarts the timer.
When the Feather saves the full estimate, it clears the estimate gap warning.

### Bluetooth settings format

The settings characteristic `6fc1c0a2-38de-4be4-bc17-c459c77d9960`
requires an authenticated connection. The first 10 bytes contain the
version and profile index (one byte each), capacity
in mAh (four bytes), reserve and charge in hundredths of a percent (two bytes
each). All multibyte values are little endian. Profile indices 0, 1 and 2
follow the order above. A read with profile
255 indicates an unconfigured monitor. On writes, charge 65535 preserves the
estimate when the profile and capacity match.

Version 2 adds charged voltage in mV (two bytes), tail current in mA (four
bytes), and duration in seconds (two bytes), for 18 bytes total. Three zeros
disable detection. The app still reads and writes 10-byte version 1 settings
on older firmware and hides the detection controls there.
