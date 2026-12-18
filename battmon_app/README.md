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
direction, estimated charge, and time to full or to reserve. Readings are
marked stale on disconnect or 45 seconds after the next expected update
(75 seconds from the last reading at the default interval).

On the Feather home screen and Android dashboard, the bar behind the
estimated percentage fills from left to right. It turns red during a
low-charge warning and disappears when the estimate is pending. The bar
is read-only. Use **Starting charge** in Battery settings to reset the estimate.

Currents between −0.20 A and +0.20 A show **Idle**. For example, a −0.19 A
load still appears in current and power and counts toward battery use. At
−0.20 A the display shows **Discharging**, and at +0.20 A it shows **Charging**.
Runtime needs two consecutive discharge readings and a valid voltage.

### Estimated time to full

While charging, the Feather home screen shows **To full** in place of watts.
Use **Next** to view power or the larger time estimate. Android shows
**Estimated time to full** even if the bank is still below reserve. For
example, a 100 Ah AGM bank at 62% taking in 10 A has 38 Ah left to add.
At 95% efficiency, the estimate is 4 hours.

The projection uses the first measured net input, then weights each new
reading 25% and the previous average 75%. It resets after a gap or change
of direction. It assumes the recent rate continues, so tapering near full
charge or changes in battery loads can extend the time. A dash means the
charge estimate or measurements are unavailable. **Full** means estimated
charge has reached 100%. This display does not change full-charge detection.

## Background monitoring and missed alerts

Update the app and Feather together. Pair each phone separately using the
Feather's pairing button. Up to two phones can monitor at once. On Android,
allow notifications when prompted. Open **Settings** in BattMon and tap
**Alert notifications** to review Android notification settings.

A monitoring service keeps an established Bluetooth session running when
you leave the app. The quiet **BattMon monitoring** notification opens the
dashboard. **Battery warnings** is a separate notification channel for low
charge, low voltage and high voltage. Use **Settings** in BattMon to
disconnect. A lost Bluetooth link, force stop or powered-off phone prevents
live delivery. Reconnect to collect pending warnings.

The Feather keeps one unacknowledged event of each type per bonded phone,
including while all phones are out of range. A recurrence replaces the
older pending event of that type. Acknowledging an event on one phone does
not affect any other phone or clear the warning on the Feather. The app
acknowledges receipt automatically and suppresses repeat deliveries.
If notifications are off and the app is in the background, the event stays
pending for delivery when the app returns to the foreground.

On reconnect, check **Missed alerts** for warnings that have cleared.
Dismiss clears the displayed receipts. Active warnings remain visible until
recovery. A stale reading describes the last known state. Older firmware can
still send readings, but needs an upgrade for missed alerts. If an upgraded
Feather still appears to lack support, Android may have cached its previous
Bluetooth services. Reconnect first and see the pairing instructions below.

## Battery settings

### Name a module

Connect and open **Settings**. Tap the pencil beside the module name,
enter a name such as **Trailer** and save. **Reset** restores the factory
name. The Feather stores and advertises the name, so choose a public label.
Names can contain up to 24 UTF-8 bytes. The pairing display keeps the
factory ID and shows custom names supported by its ASCII font.

Other connected phones refresh the name with the next report. Offline
phones show the last name they received until they reconnect. Renaming
does not change the Bluetooth address or require pairing again.

### Save and reuse a battery preset

1. Open **Settings → Battery settings**. Edit the profile, capacity,
   reserve, detection limits, warnings and timing.
2. Tap **Save as preset**, enter a name of up to 40 characters and tap
   **Save preset**. Reusing the same name asks before replacing it.
3. Connect to any compatible module, open **Battery settings**, then tap
   **Load preset**. Select the preset and review the form. The trash button
   deletes the local copy after confirmation.
4. Tap **Save to BattMon** to apply the settings. A preset never includes
   the module name or starting charge. Enter a fresh starting charge when
   changing battery profile or capacity.

Presets belong to this app installation. Other phones see applied settings
but do not receive your preset library.

### Apply settings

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

### Polling and display

Open **Settings → Battery settings → Polling and display** and save both
values in whole seconds. The Feather stores them across restarts. Leave
**Starting charge** blank to keep the running estimate.

- **Maximum poll interval** defaults to 30 seconds. Choose 30–300 seconds.
  At 30 the cadence stays fixed. With a higher limit, three consecutive
  idle readings with a total spread no greater than 0.05 A allow the next
  interval to double. It continues doubling up to your limit. The dashboard
  shows the extended interval. Each phone uses that interval to detect
  stale readings.
- **Feather display timeout** defaults to 60 seconds. Choose 5–3,600 seconds.
  The first button press wakes the screen without performing the button's
  other action. Bluetooth traffic and measurement updates leave it asleep.
  Monitoring and warning checks continue.

Charging, discharging, invalid readings, active or pending warnings and
full-charge detection use the 30-second interval. A change between polls
can go undetected until the next sample. For the quickest response, keep
the maximum at 30 seconds. This setting controls sampling only. It does
not put the processor into deep sleep.

### Automatic full charge

This option sets the charge estimate to 100% when BattMon detects a full
battery. It does not control the charger. It starts off after a firmware
upgrade and resets when you change the battery profile or capacity.

Turn on **Automatic full charge**, enter the **Charged voltage** for your
battery and charger, review **Tail current** and **Duration**, and save.
The initial test values are 4 A per 100 Ah (0.40 A for 10 Ah) and 180 seconds.
There is no default voltage.

The Feather checks for full charge on each poll. At least two consecutive readings
must span the duration. Voltage must stay at or above the threshold, and
measured current must stay positive and below the tail current, even if the
display says Idle. A missing or nonqualifying reading restarts the timer.
When the Feather saves the full estimate, it clears the estimate gap warning.

### Low charge alert

Open **Battery settings → Low charge alert** to set the estimated charge
threshold and recovery margin. The provisional defaults trigger at or below
20% and clear only above 25% (a margin of 5 percentage points). The margin
must be positive and the sum must be below 100% so full charge can clear
the warning. The runtime reserve is independent.

The Feather saves the active warning across power cycles. A missing estimate
cannot trigger it. A missing current sample leaves it unchanged. A restored
estimate still shows the gap indicator. Both the Feather and Android can
show low charge and a voltage warning at the same time.

### Voltage alerts

Under **Battery settings → Voltage alerts**, check the provisional limits
against your battery specifications. The Feather starts monitoring even
before charge setup. Defaults are 11.5 V low, 15.0 V high, a 0.2 V recovery
margin and 60 seconds of sustained readings. At the normal 30-second cadence,
three consecutive readings at or beyond a limit trigger a warning.

A missed or invalid reading restarts the timer and leaves an active warning
in place. With the defaults, a valid reading at or above 11.7 V clears a low
warning and one at or below 14.8 V clears a high warning. Active warnings
survive a restart. The Feather summary and app show the latest warning.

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

Version 3 appends four little-endian unsigned 16-bit fields for low mV,
high mV, recovery margin in mV and duration in seconds. A complete write
requires an ATT MTU of at least 29 bytes. Update the app before the firmware.
The updated app also supports versions 1 and 2, hiding voltage settings on
older monitors. Byte 3 of the 18-byte report is 0 for clear, 1 for low
voltage and 2 for high voltage.

Version 4 adds two unsigned little-endian 16-bit values at offsets 26 and 28
for the low-charge threshold and recovery margin in hundredths of a percentage
point. A 30-byte write needs an ATT MTU of at least 33. The app hides these
controls with versions 1 through 3. Bit 7 of report byte 1 indicates an
active low-charge warning.

In the 18-byte version 1 report, the final four bytes at offset 14 still
hold discharge runtime in hundredths of an hour when flag 4 is set.
During charging, flag 4 is clear. Bit 31 of that little-endian value marks
a time-to-full estimate, with whole minutes rounded up in bits 0 through 30.
A tagged zero means full. Older firmware sends no tag, so the app shows a dash.

Version 5 adds the maximum polling interval and display timeout at offsets
30 and 32, both unsigned 16-bit seconds, little-endian. The 34-byte settings
write needs an ATT MTU of at least 37. The app hides timing controls on older
firmware. In an idle version 1 report with flag 4 clear, the time field can
contain 0x40000000 plus the extended interval in seconds. A zero field still
means the default 30-second cadence.

### Bluetooth alert delivery

The protected read/write characteristic
`6fc1c0a3-38de-4be4-bc17-c459c77d9960` is available after subscribing to
reports. The phone reads its own snapshot on connection and after report
notifications. The 14-byte packet has the following little-endian fields.

| Offset | Value |
| --- | --- |
| 0 | Format version 1 |
| 1 | Active mask. Bits 0, 1 and 2 indicate low charge, low voltage and high voltage respectively. |
| 2 | Pending low-charge ID (uint32) |
| 6 | Pending low-voltage ID (uint32) |
| 10 | Pending high-voltage ID (uint32) |

Zero means no event is pending. An acknowledgement writes the same format
with zero in any ID slot the app has yet to receive. The Feather ignores
the mask on writes and clears matching IDs only for the sending bond.
It commits changes to flash before confirming the write.

### Two-phone bench check

Use a bench monitor with test settings. Record the original configuration
and restore it afterwards. Use a simulated sensor input for voltage tests. Keep the battery and
charger within their normal operating range.

1. Pair A and B in separate pairing windows. Verify both show fresh reports
   while one phone edits settings. Grant notifications on both and leave
   B in the background with the phone locked.
2. With a valid estimate below 100%, choose a low-charge threshold at or
   above the estimate and a reachable recovery level. Check for one warning
   on each phone. Check that another poll adds no duplicate.
3. On a bench with a simulated voltage input, disconnect both phones.
   Hold the input beyond a configured voltage threshold for the detection
   period, then return it inside the recovery margin. Repeat this sequence
   before reconnecting. Power-cycle the Feather.
4. Reconnect A twice. Expect one cleared missed warning on the first
   connection. Reconnect B and verify it still gets its own missed warning.
   Repeat with a warning left active and verify the active label.
5. Disable notifications on B, put B in the background and repeat a warning.
   Check that it appears when B returns to the foreground. Re-enable
   notifications and verify background delivery after the next recovery
   and recurrence.
