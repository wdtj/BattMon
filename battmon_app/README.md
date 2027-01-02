# BattMon for Android

## Supported devices

Use the same APK on the Samsung
[Galaxy S7 active (SM-G891A)](https://www.samsung.com/us/business/support/owners/product/galaxy-s7-active-at-t/),
Galaxy S9+,
[Galaxy S21 5G](https://www.samsung.com/ae/business/smartphones/galaxy-s/galaxy-s21-5g-g991-sm-g991bzagmea/),
Galaxy S25 Ultra and
[Galaxy Tab A8 10.5](https://image-us.samsung.com/SamsungUS/samsungbusiness/pdfs/spec-sheet/Galaxy-Tab-A8-Series-Spec-Sheet.pdf).
The tablet uses the same pairing, alert and settings controls as a phone.
The **Paired phones** list includes tablets. With the updated Feather firmware,
up to five devices can monitor the same module simultaneously. The
bench test covers any two phones and the tablet together.
Earlier firmware accepts only two connections.

On wide screens the dashboard places voltage, current and power beside
charge and runtime. Narrow windows and larger text can switch it back
to one column. Physical S7 active, S21 and Tab A8 verification is pending.

BattMon requires Android 7.0 (API 24) or later. Check the S7 active's
Android version before installing. Its original Android 6.0.1 release
cannot run this APK. Enable Location and grant location permission for
Bluetooth scanning on Android 7 and 8.

## Install and pair

From this directory, run `flutter build apk --debug`. The debug APK is at
`build/app/outputs/flutter-apk/app-debug.apk`. With an Android phone connected
and USB debugging authorized, `flutter run` builds and installs it.

1. Wake the Feather if its display is asleep. Then hold **D2** for three
   seconds to open pairing and display its `BattMon-XXXX` identifier.
2. Open BattMon on Android, allow Bluetooth access, and tap **Find BattMon**.
   Tap the entry that matches the Feather's display. A renamed monitor may
   appear under its saved name in the scan results.
3. If Android requests a code, enter the six digits shown on the TFT. The app
   reads the latest sample and receives updates at the firmware's polling interval.
4. On subsequent launches, BattMon automatically connects to the last paired
   monitor you used. If Android knows only one BattMon, it can also reconnect
   after an app upgrade without a new scan.

Once paired, use the **Settings** gear to disconnect or reconnect. A manual
disconnect lasts until you tap **Connect** or relaunch the app. To switch to
another monitor, disconnect first and select a paired monitor or use **Find
BattMon** in Settings. When no pairing exists, setup stays on the main screen.

**Reconnecting a paired phone** can take up to five minutes when the
Feather is asleep. It advertises briefly at scheduled reports and can
take intermediate readings with Bluetooth off. While **Connecting…**
the phone retries short Bluetooth timeouts for up to 5 minutes 30 seconds
in total. Press and release any Feather button to wake it sooner, or tap
**Cancel** in Settings to stop. If the connection times out, wake the
Feather and tap **Connect**. An existing bond needs no new pairing.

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

### Estimated runtime and time to full

The Feather and Android show time estimates as **HH:MM**. For example,
**04:53** means 4 hours and 53 minutes remaining. Hours can exceed 24.
Runtime to reserve rounds to the nearest minute. Time to full rounds up
so the final minute stays visible until the battery reaches **Full**.

While charging, the Feather home screen shows **To full** in place of watts.
Use **Next** to view power or the larger time estimate. Android shows
**Estimated time to full** even if the bank is still below reserve. For
example, a 100 Ah AGM bank at 62% taking in 10 A has 38 Ah left to add.
At 95% efficiency, the estimate is **04:00**.

The projection uses the first measured net input, then weights each new
reading 25% and the previous average 75%. It resets after a gap or change
of direction. It assumes the recent rate continues, so tapering near full
charge or changes in battery loads can extend the time. A dash means the
charge estimate or measurements are unavailable. **Full** means estimated
charge has reached 100%. This display does not change full-charge detection.

## Firmware Update

The first OTA-capable Feather build must be installed by USB. Connect
a paired device and open **Settings → Firmware Update**. Check the
module and both build numbers. With the Feather powered and the phone
nearby, tap **Update firmware**, then **Install update**. The update
works offline. Keep the app open. You can cancel before verification.
Monitoring pauses during restart. Only the initiating phone attempts
automatic reconnection. Check the actual running build after restart.

A phone must negotiate an ATT MTU of at least 112. Close local pairing
mode before starting. Only one subscribed, bonded session owns a transfer.
The Feather drops incomplete transfers after disconnection or 30 seconds
without a packet. Retry from the beginning. A sleeping screen stays dark
until a button press. If the new service is missing after USB setup, check
the serial `firmware` command and reconnect to refresh the GATT cache.

### Package a signed update on Windows

Use a higher build number in the board marker in `BattMonFirmware/src/Ota.cpp`
for each release. From the repository root, use the signing Windows account:

```powershell
pio run -d BattMonFirmware
.\BattMonFirmware\tools\Sign-Firmware.ps1
Set-Location battmon_app
flutter build apk --debug
Set-Location ..
python BattMonFirmware/tools/verify_bundle.py --apk
```

The verifier requires Python's cryptography package. The generated
`assets/feather.bmu` is ignored by Git. Fresh checkouts need a signed
bundle before packaging an update. A build without it can still monitor.
The private P-256 key is held by Windows CNG under the current user as
`BattMon.Feather.OTA.P256`. Protect this Windows profile. Losing the key
requires a USB installation of a new public key on every existing board.
Use `-Provision` only for a new trust anchor. The script refuses to
overwrite the existing public header.

The protected a6 characteristic returns little-endian running and attempted
build numbers and a busy byte. Opcode 1 carries a 108-byte manifest:
BMS3, uint32 build and size, SHA-256 of the application, and a 64-byte
P-256 signature (big-endian r and s) over the first 44 bytes using SHA-256.
Opcode 2 carries a uint32 byte offset and sequential data. Opcode 3 verifies
the inactive slot and selects it for restart. Opcode 4 cancels. The new
build must reach BLE advertising or a connection with the alert journal
saved and bonds synchronized within 30 seconds. On failure the trial
resets for bootloader rollback. The serial `firmware` command reports the
running slot. Keep USB recovery available.

## Manage paired phones

Connect to the intended Feather, then open **Settings → Paired phones**.
The list comes from the monitor. It includes offline phones. Each phone
has a six-character code. To identify a phone, open the same page on it
and compare its **This phone** code. Record the codes before a phone is
lost. These codes identify phones and do not grant access.

1. Check the monitor name and the code of the phone you want to remove.
2. Tap the broken-link icon beside that phone. Check the code again and
   tap **Remove** with the matching code, or tap **Cancel**.
3. Wait for confirmation. A connected target loses its link and its
   unacknowledged alerts are retired. If the list changed or the connection
   failed, refresh the list before deciding whether to retry.

Each paired phone can remove another phone. The app protects its own
entry. If the list is unavailable, check the firmware version and see
[Missing features after a Feather update](#missing-features-after-a-feather-update).

### Clear all pairings without a phone

Use this when all phones are lost or the remaining codes cannot be identified.
This disconnects every phone and clears the Feather's stored phone bonds.
Battery configuration, calibration, charge tracking, active battery warnings
and the monitor name remain in place.

1. If the display is dark, press and release a button to wake it.
2. Hold **Home (D0)** and **Next (D1)** together for five seconds.
   Release early to cancel. When prompted, release both buttons.
3. Press **Pair (D2)** once to confirm. **Home (D0)** cancels, and the
   prompt expires 15 seconds after the hold completes.
4. Wait for **Pairings cleared**. If the screen says **Clear incomplete**,
   some pairings may already be gone. Repeat the procedure to finish.

To restore access, forget any old entry on the phone in Android Bluetooth
settings, return to the Feather's normal screen, hold D2 for three seconds
and pair again. The local operation cannot erase a phone's Android records.

## Background monitoring and missed alerts

Update the app and Feather together. Pair each phone separately using the
Feather's pairing button. Up to five devices can monitor at once. On Android,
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
still send readings, but needs an upgrade for missed alerts.

### Missing features after a Feather update

Android can remember an older list of Bluetooth services for a paired
Feather. A phone may show live readings while shared names, missed alerts
or the paired phone list are unavailable. In **Settings**, disconnect and
reconnect on the affected phone.

BattMon 1.0.1 checks the Feather's battery settings format when these
features are missing. If the format indicates the Feather supports them,
the app tries to refresh Android's list and reconnect once. This keeps
the pairing intact. If your phone cannot refresh the list and the features
remain unavailable, forget just this Feather in that phone's Bluetooth
settings and repeat the pairing steps at the top of this page.

## Battery settings

### Name a module

Connect and open **Settings**. Tap the pencil beside the module name,
enter a name such as **Trailer** and save. **Reset** restores the factory
name. The Feather stores and advertises the name, so choose a public label.
Names can contain up to 24 UTF-8 bytes. The pairing display keeps the
factory ID and shows custom names supported by its ASCII font.

Other connected phones refresh the name with the next report. Offline
phones show the last name they received until they reconnect. Renaming
does not change the Bluetooth address or require pairing again. If the
pencil is missing on one phone, see
[Missing features after a Feather update](#missing-features-after-a-feather-update).

### Save and reuse a battery preset

1. Open **Settings → Battery settings**. Edit the profile, capacity,
   reserve, charge efficiency, Peukert exponent, detection limits and warnings. Applying a preset preserves the connected monitor's polling and display settings.
2. Tap **Save as preset**, enter a name of up to 40 characters and tap
   **Save preset**. Reusing the same name asks before replacing it.
3. Connect to any compatible module, open **Battery settings**, then tap
   **Load preset**. Select the preset and review the form. The trash button
   deletes the local copy after confirmation.
4. Tap **Save to BattMon** to apply the settings. A preset never includes
   sensor calibration, the module name, starting charge or rest confirmation. Choose a fresh
   starting method when changing battery profile or capacity.

Presets belong to this app installation. Other phones can read the applied
settings from the Feather. Presets with custom factors require version 7 or newer
firmware. Presets with profile defaults remain usable on version 5 and 6
monitors. Loading an older preset on a version 7 monitor fills in the
defaults for the preset's profile. Review them before saving.

### Edit settings from multiple devices

Update all devices to BattMon 1.0.3 or newer before installing Feather
firmware with version 8 battery settings. Earlier apps can still display
readings but cannot edit the new settings.

When one phone saves, the Feather sends a fresh report to all connected devices.
An open **Battery settings** form checks for changes on each report and
when the app returns to the foreground. If the form is untouched, it
updates automatically. Normal changes in the charge estimate leave the
form alone.

If you have unsaved edits, **Settings changed on BattMon** appears and
**Save to BattMon** is disabled. You can still use **Save as preset** to
keep the battery parameters on this phone. Tap **Discard edits and reload**
to see the latest settings, then make and save your changes. Review all
fields before applying a preset because it can replace the other phone's
changes.

The Feather checks the settings revision before accepting each save, even
when multiple devices save at once. Older firmware lacks this check. The app
rereads older settings before writing, but simultaneous saves can still
overlap on those monitors.

### Apply settings

Connect to the Feather and open **Settings → Battery settings**. The form reads the
saved profile, rated capacity in Ah, reserve percentage and current charge
estimate from the connected monitor.

If readings work but settings are unavailable after a firmware upgrade,
check that the firmware supports settings. The automatic service check
requires access to battery settings. If reconnecting does not restore
access, forget just this BattMon in Android Bluetooth settings and follow
the pairing steps above.

- Choose Flooded, AGM or LiFePO4. Changing profiles suggests a reserve of
  50% for Flooded and AGM or 20% for LiFePO4. You can edit it before saving.
- Enter the bank's capacity in Ah. Use the 20-hour rating for lead-acid
  or rated capacity for LiFePO4.
- Choose a **Starting charge** method below. When replacing a battery,
  choose a fresh starting point even if the profile and capacity match.
- Tap **Save to BattMon**. The app reads the settings back from the Feather
  before confirming the save. If confirmation fails, reload the settings
  before trying again.

### Charge and discharge factors

Update each phone's app before updating the Feather. Version 7 battery
settings add two editable fields under **Charge and discharge factors**.
Earlier firmware uses fixed values and the app hides these fields.

| Profile | Capacity rating | Charge efficiency | Peukert exponent |
| --- | --- | ---: | ---: |
| Flooded or AGM | 20-hour bank rating | 95% | 1.25 |
| LiFePO4 | Rated bank capacity | 98% | 1.01 |

Charge efficiency controls how much incoming charge adds to the estimate
and affects time to full. Enter 0.01–100% with up to two decimal places.
The Peukert exponent adjusts discharge above one twentieth of the bank's
Ah capacity in amps. Enter 1–2 with up to three decimal places. At 1,
there is no extra deduction for higher current.

Choose the battery manufacturer's values when available. **Reset factors
to profile defaults** restores both fields in the form. Select **Keep
current** and **Save to BattMon** to change the factors without resetting
charge. They apply from the time of the change. The app checks both
values on readback. Sensor zero and gain belong to the individual Feather.
Use the [USB calibration procedure](../Hardware/SENSOR_WIRING.md#feather-calibration-over-usb)
to adjust them and compare voltage with a meter.

### Starting charge

Update the app on each phone before installing the new firmware. Older
firmware still uses a numeric field. On those monitors, leave the field
blank to preserve a matching battery's charge.

| Method | When to use it |
| --- | --- |
| **Keep current** | Keep tracking the same battery while changing other settings. This also preserves a pending estimate or a voltage estimate. |
| **Enter percentage** | Start tracking from a known charge between 0 and 100%. |
| **Wait for full charge** | Start without a known percentage. Review the required automatic full-charge settings below and supply the charged voltage for your battery and charger. |
| **Use rested voltage** | Start from a rough voltage estimate for a compatible 12 V flooded or AGM bank. This option is unavailable for LiFePO4. |

**Wait for full charge** clears the previous estimate when saved. While
**Estimate pending** is displayed, BattMon still measures voltage and
current and checks voltage warnings. Charge, runtime, time to full and
low-charge warnings require a starting point. After a restart the battery
stays configured and the full-charge detection period starts again. A
successful full-charge checkpoint starts tracking at 100%.

For **Use rested voltage**, confirm the selected 12 V table applies to
your bank and the battery has rested without charging or discharging for
at least 6 hours, preferably 24. See the [Trojan Battery User’s Guide,
Table 7 and section 9.4](https://assets.ctfassets.net/nh2mdhlonj7m/6lQJqxzrc3Yh5dg8HNHknR/85b0d103cb3f5f85f8ba2b7c3c3ab27b/2023005-Users-Guide-FLOODED-AES-AGM-GEL-WEB.pdf#page=22).
The Feather takes a fresh sample when you save. It requires a valid idle
current and interpolates between table entries for flooded (11.51–12.73 V)
or AGM (11.64–12.84 V). A failed check leaves the previous settings intact.
An idle sample alone cannot verify the rest period.

After this one-time reading, BattMon tracks current normally. The
**Voltage estimate** label survives restarts and settings edits until
full-charge synchronization or an explicit change of starting point.

### Polling and display

After configuring the battery, open **Settings → Polling and display**
and save both values in whole seconds. The Feather stores them across
restarts. Saving preserves battery settings and the running charge estimate.

- **Maximum poll interval** defaults to 30 seconds. Choose 30–300 seconds.
  At 30 the cadence stays fixed. With a higher limit, three consecutive
  idle readings with a total spread no greater than 0.05 A allow the next
  interval to double. It continues doubling up to your limit. The dashboard
  shows the extended reporting interval. Each phone uses that interval
  to detect stale readings. The Feather still schedules measurements
  every 30 seconds during extended intervals to track charge and warnings.
- **Feather display timeout** defaults to 60 seconds. Choose 5–3,600 seconds.
  The first button press wakes the screen without performing the button's
  other action. Bluetooth traffic and measurement updates leave it asleep.
  Monitoring and warning checks continue.

Charging, discharging, invalid readings, active or pending warnings and
full-charge detection use the 30-second interval. A load that starts
and stops between measurements can still go undetected. For the most
frequent Bluetooth reconnect opportunities, keep the maximum at 30 seconds.

### Deep sleep and reconnecting

With the display asleep, no phone connected, pairing closed and no
active USB host, the Feather can pause Bluetooth and sleep until the
next scheduled measurement.
It allows at least five seconds of advertising after BLE startup and keeps
the radio available for at least five seconds after the last disconnect.
It stays awake if it cannot save a checkpoint or confirm the radio is idle.

On the bench, the Feather stays awake while a computer has an active USB
data connection, even with the serial terminal closed. This keeps the COM
port available between polls. The display still times out and the polling
schedule is unchanged. A power-only connection does not keep the Feather
awake. After the host disconnects or suspends USB, a five-second grace
period lets the bus recover before sleep can resume. A staged calibration
still holds the Feather awake until confirmation, cancellation or timeout.

A timer wake takes a reading with the display dark and checks warnings.
An intermediate idle check can return to sleep without starting Bluetooth.
A regular report or a condition requiring fast polling restarts advertising.
A button wake also takes
a fresh reading and restores the last page. Release the button before
pressing it again. A wake press cannot advance the page or open pairing.
An early refresh can shorten the next interval if conditions change.

Scheduled sleep preserves charge tracking and detection windows. After
a power loss, BattMon restores the last saved charge and flags the gap.
See the [bench checks](../REQUIREMENTS_REVIEW.md#deep-sleep-bench-checks)
for wake timing, current draw and two-phone behavior.

### Automatic full charge

This option sets the charge estimate to 100% when BattMon detects a full
battery. It does not control the charger. Review the limits whenever
you change the battery profile or capacity. Detection is required while
waiting for a full charge.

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

Version 6 keeps the 34-byte layout. At offset 8, 0–10000 is a known
percentage in hundredths, 0xffff on write keeps the existing state and
0xfffe means waiting for full charge. Write 0xfffd only after rest
confirmation. A voltage estimate reads back as 0x4000 plus the current
percentage in hundredths. Presets remain compatible with version 5 and
store 0xffff. A rejected rested reading returns ATT error 0x9d. Waiting
without detection returns 0x9e.

In the 18-byte report, bit 7 of byte 2 marks a voltage estimate. Mask
it off before decoding direction. The charge-valid flag stays clear while
pending. An older app cannot edit version 6 settings and may show direction
as unavailable for voltage estimates.

Version 7 keeps the charge codes and appends two unsigned 16-bit values.
Offset 34 holds efficiency in hundredths of a percent (1–10000) and
offset 36 holds the Peukert exponent in thousandths (1000–2000).
An unconfigured read returns zero for both. A 38-byte write needs an
ATT MTU of at least 41. The Feather returns version 7 on every read.
It accepts complete 34-byte version 5 and 6 writes, retaining both
factors for an unchanged profile and using defaults for a new profile.
Apps limited to version 6 cannot edit the new settings. A preset with
custom factors uses version 7 with charge 0xffff. A preset with default
factors created on a version 7 monitor uses version 5.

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

### Bluetooth phone directory

The protected read/write characteristic
`6fc1c0a5-38de-4be4-bc17-c459c77d9960` requires an authenticated,
subscribed caller whose identity is present in the bond directory.
The version 1 read contains version and count (one byte each), a nonzero
little-endian 32-bit revision, the caller's zero-based index (one byte)
and one three-byte code per identity. Display codes in wire order as six
hexadecimal digits. The current target supports up to 15 stored bonds and
five simultaneous connections.

To remove one other phone, write version 1, the revision from the read
and the three-byte target code, eight bytes in total. The Feather rejects
stale revisions, ambiguous codes and self-removal. It disconnects the target,
uses the [ESP-IDF bond removal API](https://docs.espressif.com/projects/esp-idf/en/v4.4.7/esp32s3/api-reference/bluetooth/esp_gap_ble.html)
and checks the saved directory and pending alerts before replying. Android
reads the list back to verify removal. There is no Bluetooth clear-all command.

### Three-device bench check

1. Connect any two supported phones. Open a pairing window on the Feather
   and pair the Tab A8. Check that each device lists all three identities
   and correctly marks its own entry.
2. Compare readings for three reports with all devices connected. Rotate
   the tablet, then change the display timeout on it. Check that both
   phones show the change and restore the original timeout.
3. Disconnect the tablet. Trigger and clear a warning using simulated
   input. Verify both phones receive it and the tablet receives one missed
   warning when it reconnects. Check that neither phone loses its link.
4. Disconnect one phone and reconnect it while the other two devices keep
   monitoring. Repeat for the other phone. Check all three recover after
   restarting the Feather.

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

### Pairing recovery bench check

Use a test Feather and phones that can be paired again. Record the monitor
name, battery configuration, charge estimate and calibration before testing.

1. Connect A and B. Verify both show the same two phone codes and identify
   themselves correctly. Cancel removal on A and confirm B still receives reports.
2. Remove B from A. Confirm B disconnects, A continues monitoring and B
   cannot reconnect after the Feather restarts without pairing again.
3. Re-pair B. Leave A offline during an alert that clears. Remove A from B.
   After re-pairing, A should receive no old cleared warning.

   To test B's pending alert separately, disconnect BattMon on B. Use a
   BLE client such as nRF Connect on B to subscribe to reports without
   automatically acknowledging alerts. Trigger and clear a warning from A
   and restore the original settings. Read B's pending ID, remove A using
   the [phone directory](#bluetooth-phone-directory) on B, then read B's
   alerts again. The same nonzero ID should remain. Reconnect BattMon on
   B and verify one cleared missed warning. After acknowledgment, the ID
   should read zero. Re-pair A.

4. Let the Feather sleep. Wake it with the buttons held and check that the
   wake press cannot clear anything. Release them, try the hold again, then
   test early release, D0 cancellation and timeout separately.
5. Complete the local clear with D2. Confirm neither phone can return using
   its old bond after a power cycle. Pair again and verify the original
   calibration, name, settings and charge history, allowing for measured
   current and the power-cycle gap.
