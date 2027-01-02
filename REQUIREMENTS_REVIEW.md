# BattMon requirements review

Reviewed the working tree on 2026-12-18, including uncommitted files, against [the software requirements](SOFTWARE_REQUIREMENTS.md). Updated the bench results through 2026-12-29. The specification groups BM-007 with BM-015 and BM-009 with BM-010. Each ID appears separately below.

**Present** means the code path exists. **Partial** identifies missing behavior or an unresolved implementation question. **Missing** means no implementation was found. **Bench** requires physical measurements to assess. None of these ratings certifies hardware performance.

The latest firmware run passed 71 host tests, including the [adaptive polling tests](BattMonFirmware/test/test_battery_settings/test_monitor_sleep.h). Earlier checks passed 60 Flutter tests and four standalone Kotlin checks. The Kotlin checks run directly because Gradle does not discover their main functions automatically. A Galaxy S9+ and S25 Ultra connected to one Feather and displayed the same saved name after the S9+ refreshed its cached Bluetooth services. Both phones running 1.0.2 showed the same runtime (04:53) as the Feather's USB output. USB confirmed [individual wakes from D0, D1 and D2](#individual-button-wakes-on-2026-12-21). Physical sensor accuracy and power consumption remain open.

## Galaxy S7 active, S21 and Tab A8 support on 2027-01-02

The SM-G891A test uses 1440 × 2560 pixels at a simulated pixel ratio
of 4 in both orientations. All 65 Flutter tests passed. The APK requires
API 24 or later. Check the installed Android version, BLE scanning,
pairing and background alerts on the physical S7 active before sign-off.

The Galaxy S21 5G test simulates 1080 × 2400 and 2400 × 1080 pixels
at a test pixel ratio of 3. It checks dashboard scrolling, rotation and
access to both settings pages. All 64 Flutter tests passed. The S21
can replace either phone in the three-device bench check.

The Flutter dashboard test simulates the 10.5-inch tablet at 1200 × 1920
and 1920 × 1200 pixels with a test pixel ratio of 1.5. It verifies the
reading layout, settings access and rotation with a simulated BLE link.
On the physical tablet, verify pairing,
rotation during monitoring, background warnings, settings synchronization
with both phones and reconnection at the 300 s reporting interval.
The five-link design passed 73 host tests, including directory entries
for five devices and independent alert acknowledgement after restart.
Physical verification is limited to two phones and one tablet. Run the
[three-device check](battmon_app/README.md#three-device-bench-check)
on hardware and measure draw with three links for both LCD states.

## Calibration and battery settings follow-up

Run the [USB calibration procedure](Hardware/SENSOR_WIRING.md#feather-calibration-over-usb) on each assembly. Compare the readings with the instruments in both directions. Confirm that an invalid supply rejects a capture, voltage verification still works and cancelling a trial leaves the saved pair intact. Record the spread in counts to review the provisional capture limits. The [calibration tests](BattMonFirmware/test/test_battery_settings/test_calibration.h) use simulated inputs and RAM storage.

Test the [battery factors](battmon_app/README.md#charge-and-discharge-factors) with simulated inputs. Record the profile, charge source, warnings and remaining Ah before updating. Check that an older checkpoint restores the profile defaults and keeps the original state. Use **Keep current** to change both factors. Verify the readback after sleep and a power cycle. For a 100 Ah bank at 70% with a 50% reserve, a steady +10 A at 80% efficiency gives about 3.75 hours to full. Starting again at 70%, a steady −20 A with exponent 1.5 gives about 0.5 hours to reserve. Check both projections before appreciable charge has moved. The [override tests](BattMonFirmware/test/test_battery_settings/test_override.h) exercise the calculations and migration.

## Battery initialization follow-up

BM-014 now supports [four starting methods](battmon_app/README.md#starting-charge). The [firmware initialization tests](BattMonFirmware/test/test_battery_settings/test_initialization.h) cover persistence, interrupted full detection, failed writes, voltage warning continuity and replacement with the same profile and capacity. The [voltage tests](BattMonFirmware/test/test_battery_settings/test_rested_voltage.h) cover interpolation, range limits and invalid samples.

For bench acceptance, use simulated inputs and a test configuration. Record the original settings and charge before resetting the estimate.

1. Select **Wait for full charge**. Reboot during a qualifying charge. Check for **Estimate pending** on the Feather and phone, valid measurements, functioning voltage warnings and no low-charge warning. Verify that the complete detection period must elapse again before both displays show 100%.
2. At idle current and a simulated 12.24 V, check for approximately 60% flooded and 50% AGM. Confirm **Voltage estimate** survives reboot and clears after full synchronization. Verify that invalid current, active current and out-of-table voltage leave settings unchanged.
3. Replace the starting point with a known percentage on the same profile and capacity. Verify that the old source label disappears and that a later reserve edit preserves the new estimate. Check that LiFePO4 offers no voltage option.

### Keep current and charge tracking on 2026-12-22

The operator reported a full battery at the start of the test. When we
opened settings on December 21, BattMon already showed 50.23% and an
unmeasured gap. We preserved that estimate and the calibration. This
test checks changes in charge and consistency across displays. The
absolute percentage and time predictions lack a verified starting point.

We kept the 10 Ah LiFePO₄ profile, 98% charge efficiency, 1.01 Peukert
exponent and 30-second polling interval. The S9+ and S25 Ultra both
offered **Keep current**, **Enter percentage** and **Wait for full charge**.
Neither offered **Use rested voltage** for LiFePO₄.

On the S9+ we selected **Keep current** for both reserve edits. The S25
Ultra read back the shared settings. Both dashboards and the USB console
showed **Reserve reached** at 55% and returned to unavailable runtime at
idle after restoring 20%. The existing gap indicator stayed visible.

| Reserve | Charge in settings | Net counter at a nearby USB poll |
| ---: | ---: | ---: |
| 20% before editing | 44.93% | +3.972 Ah |
| 55% | 44.92% | +3.971 Ah |
| 20% restored | 44.91% | +3.970 Ah |

The five scheduled readings from 10:29:21 to 10:31:21 were all −0.06 A.
Over two minutes that predicts a decrease of 0.002 Ah, or 0.02 percentage
points on this battery. Both changes matched the displayed precision.

The following one-minute checks use three samples 30 seconds apart.
We integrated the displayed currents by averaging each adjacent pair.
The net counter uses raw current. The percentage calculation applies the
profile's efficiency and Peukert correction to the samples first.

| Check and local start time | Current samples (A) | Calculated net change | USB net counter (Ah) | Calculated change (percentage points) | USB estimate |
| --- | --- | ---: | --- | ---: | --- |
| Dec 21, 23:58:51, charging sample | −0.16, +7.51, −0.02 | +0.0618 Ah | +4.494 → +4.556 | +0.606 | 50.2% → 50.8% |
| Dec 22, 10:35:21, load on, charger off | −1.20, −1.23, −1.20 | −0.0203 Ah | +3.962 → +3.941 | −0.204 | 44.8% → 44.6% |
| Dec 22, 10:38:21, charger test, load off | −0.09, +9.36, −0.06 | +0.0774 Ah | +3.934 → +4.011 | +0.758 | 44.5% → 45.3% |

Both phones and USB showed no runtime at the first loaded sample and
**02:01** at the second. At +9.36 A and 14.00 V, both phones showed
**Charging** and matched the USB time to full of **00:37**. At the next
poll they returned to **Idle** and cleared the projection. The calculations
agree within display rounding. With only one positive sample per event,
the duration and actual charge transferred remain unknown. We did not
independently check the Feather LCD.

The external voltage/current monitor drew power even with the load off.
For the unloaded check we disconnected both and left the charger off.
From 10:36:51 to 10:38:21 the readings were −0.09, −0.09, −0.12 and
−0.09 A. After switching the charger off again, both phones and USB
agreed on 13.48 V and −0.12 A at 10:40:21.

### Low-current comparison on 2026-12-22

The operator measured **0.010 A** drawn by BattMon's supply branch and
confirmed it was the only branch connected through the Hall sensor.
The installed [U3 power LED](Hardware/README.md#ads1115-breakout-wiring)
remained on. At 10:47:51 and 10:48:21 the Feather reported **−0.12 A**
at 13.43 V. With discharge negative, the reference is −0.010 A. The
Feather indicated about **0.11 A more discharge** than the meter.
This comparison includes BattMon's own draw. It does not isolate LED
consumption or establish the cause of the discrepancy.

The saved calibration was 11925.343 counts at zero and 29.73517 counts/A.
One ADC count represents about 34 mA. The difference corresponds to
roughly three counts. [Idle](BattMonFirmware/src/ChargeDirection.h)
includes currents below 0.20 A in magnitude, which still count toward
the estimate. If sustained for 24 hours, a 0.11 A error would add about
2.64 Ah of apparent discharge on top of actual consumption. This
projection uses the original calibration and a constant error.

With the charger off, the operator measured **1.071 A** on the external
load branch alone. The Feather reported **−1.20 A** at 10:52:51,
10:53:21 and 10:53:51. Assuming BattMon continued to draw 0.010 A,
the expected total was −1.081 A. The loaded reading indicated about
0.12 A of excess discharge, similar to the 0.11 A at idle.

With only BattMon drawing again, the Feather read −0.16 A at 10:54:21
and 10:54:51, about one ADC count from the earlier −0.12 A. The displayed
change was 1.08 A when the load was added and 1.04 A when it was removed.
These differ from the measured 1.071 A by 9 mA and 31 mA respectively,
both less than one ADC count. This suggests a zero offset. The check
does not resolve a gain error over this range or establish accuracy at
higher currents or during charging. We kept the original calibration
throughout this comparison.

For future unloaded checks, disconnect the external monitor as well as
the load. The 10 mA reference cannot serve as a zero-current capture.
For [zero calibration](Hardware/SENSOR_WIRING.md#feather-calibration-over-usb),
verify zero current through the cable with the Hall sensor powered.
For gain calibration, measure the total current through that cable,
including any monitor draw.

### Hall sensor calibration and verification on 2026-12-22

The operator independently confirmed zero current through the aperture
with the Hall sensor powered. At 10:57:18 the Feather accepted a
16-sample zero capture of **11927.938 counts**. The previous calibration
would have reported about −0.087 A at that input. The 10:57:51 poll
still used the previous calibration and showed −0.09 A at 13.36 V.

For the gain capture, the operator confirmed that the meter measured
**1.081 A total discharge** through the sensor. At 10:59:19 the Feather
accepted `gain -1.081`. At 10:59:34 it reported that it saved the pair
to nonvolatile storage. The USB readback matched the proposed values.

| Calibration | Zero (counts) | Gain (counts/A) |
| --- | ---: | ---: |
| Before | 11925.343 | 29.73517 |
| Saved | 11927.938 | 29.94912 |

The next two loaded polls read −1.07 A and −1.04 A, 11 mA and 41 mA
from the reference used for calibration. The operator then restored
verified zero current. The next two polls read −0.04 A and −0.00 A.
One count represents about 33 mA with the new gain.

At 11:01:02 and 11:01:12 two further 16-sample zero checks each
averaged 11928.062 counts, equivalent to about −4 mA with the saved
calibration. We discarded both trials with `abort` and confirmed the
active pair with `c`. The charge estimate remained in place with the
existing gap. Calibration does not correct past charge drift.

These checks cover short-term repeatability at zero and near the
discharge reference. The [USB bench check](#usb-bench-check-on-2026-12-26)
confirmed readback after restart. A separate reference load and a
measured charging current remain to be checked.

### Confirmed full charge on 2026-12-22

The operator confirmed full charge independently after charging the
10 Ah LiFePO₄ battery. The last USB poll before synchronization showed
44.5% with a gap, 14.62 V and +0.03 A. At 11:04:12 the Feather accepted
`set lifepo4 10 100` over USB and reported that it saved the estimate.
This was a manual starting point. Automatic full-charge detection
remained disabled.

At 11:04:21 USB showed **100.0%** with no estimate gap. Both the Galaxy
S9+ and S25 Ultra displayed 100.0% without the gap warning. The separate
net counter stayed at +3.935 Ah and retained its historical gap marker.
The S25 Ultra read back 10 Ah, 20% reserve, 98% efficiency and a 1.01
Peukert exponent. USB confirmed the saved Hall calibration was unchanged.

## Deep-sleep bench checks

The target is the [Adafruit ESP32-S3 Reverse TFT Feather](https://learn.adafruit.com/esp32-s3-reverse-tft-feather/pinouts). The [ESP-IDF sleep configuration](https://docs.espressif.com/projects/esp-idf/en/v4.4.7/esp32s3/api-reference/system/sleep_modes.html) uses the RTC timer, active-low EXT0 on GPIO0 and active-high EXT1 on GPIO1 and GPIO2. The internal [RTC oscillator](https://docs.espressif.com/projects/esp-idf/en/v4.4.7/esp32s3/api-reference/system/system_time.html) can drift. Compare actual poll spacing and elapsed charge against an independent reference.

1. Use a current logger at the assembly input and an independent BLE scanner. Run on independent power with the PC USB data cable disconnected. Set a 5 s screen timeout and 30 s maximum poll time. Disconnect all phones and close pairing. Expect a low-current interval followed by recurring polls with the display dark and at least five seconds of advertising after each restart. Measure the controller and peripheral loads together.
2. Set the maximum to 300 s and provide steady idle readings. Verify 30 s measurement wakes on the current logger while advertising windows grow farther apart. Check that intervening idle wakes return to sleep without starting BLE or postponing the next report. Measure boot latency and average power, including checkpoint writes. Apply a sustained load and confirm that the next measurement restarts advertising and 30 s reports.
3. From a detail page, let the board sleep. Wake with each button in separate cycles. Check for a fresh reading on the same page. Keep D2 held through wake and verify that only a new three-second press opens pairing. Check that an early wake never delays the original poll.
4. Leave pairing open, then connect one and two phones. Verify continued polling with the LCD dark, including a connection begun near the end of advertising. Disconnect one phone and confirm the other keeps receiving reports. Disconnect both and confirm the reconnect window before sleep.
5. Simulate a voltage excursion and a qualifying charge across several timer wakes. Verify warning persistence, delivery after reconnect and full-charge detection. Compare Ah under a known load across scheduled sleeps and check for no new gap. Remove power during sleep and verify that configuration and warnings return, charge shows a gap and detection starts a new window.

The [clock and scheduling tests](BattMonFirmware/test/test_battery_settings/test_monitor_sleep.h) and [estimator sleep tests](BattMonFirmware/test/test_battery_settings/test_estimate_sleep.h) simulate the timing and checkpoint logic. They do not exercise the physical pins, BLE stack or RTC hardware.

### USB bench check on 2026-12-26

Before the change, Windows recorded a removal of the Feather about every
30.8 seconds. COM10 reported a timer wake and restored RTC state after
25.3 seconds of sleep. The repeated USB enumeration caused connection
sounds even with the serial terminal closed.

After updating the firmware, we left COM10 closed for more than two
minutes after restart. Windows recorded no Feather removals across the
60-second display timeout and the next two poll intervals. Opening the
port and sending `c` confirmed that the Feather loaded 11927.938 counts
at zero and 29.94912 counts/A from NVS. At 12:10:01 the Feather reported
151 seconds of uptime, 30-second polling and 100.0% charge with the
expected gap after a restart. The next poll at 12:10:31 showed 181 seconds
of uptime. Both readings were 14.62 V and +0.06 A. Windows logged no
Feather removal during either poll.

### Independent power check on 2026-12-26

COM10 stayed connected until the first manual unplug at 12:19:03.
Two manual USB disconnects ended in fresh boots. In both cases the
first poll after reconnecting showed one second of uptime, 100.0%
charge with a gap and no timer-wake report. During the second test,
the display stayed dark after a D0 press. The PC saw BattMon-8D21
advertising before and after the disconnect. The only intervening
Bluetooth event was a [Windows out-of-range indication](https://learn.microsoft.com/en-us/uwp/api/windows.devices.bluetooth.advertisement.bluetoothleadvertisementreceivedeventargs)
at −127 dBm. Neither test demonstrated a wake from deep sleep.

The operator confirmed that JP1 was open and the Feather had no separate
battery. Unplugging USB therefore cut power to the Feather. In the
[schematic](Hardware/BattMon.kicad_sch), the Hall sensor uses the 5 V
rail upstream of D5 and JP1. The Feather's USB pin is on `5V_ESP`
downstream of JP1. Keep JP1 open when using USB power. A standalone USB
wall adapter can power the Feather without a PC data connection.

For the follow-up we powered the Feather from a USB wall adapter with
JP1 open. The phones stayed disconnected. A Windows BLE scanner filtered
for the BattMon service and the address of BattMon-8D21. We excluded
out-of-range notifications and counted multiple packets from a single
wake window only once.

| First packet received | Time since previous window |
| --- | ---: |
| 12:30:44.893 | — |
| 12:31:17.963 | 33.1 s |
| 12:31:45.730 | 27.8 s |
| 12:32:18.798 | 33.1 s |

These four windows averaged 31.3 seconds apart, consistent with the
30-second poll schedule. The PC missed the first expected window after
display timeout. Reception times do not measure exact wake times, time
asleep or current draw.

### Feather USB power measurements on 2026-12-26

With JP1 open, a USB meter between the wall adapter and the Feather
measured only the loads supplied through the Feather's USB port.
The battery supplied the Hall sensor and carrier regulator separately.
The meter showed 0.14 A with the screen lit and 0.12 A with the screen
dark and both phones connected. With no phones connected it displayed
0.00 A between wakes and peaked at 0.12 A during a wake. The 0.01 A
display step limits the usefulness of an instantaneous sleep reading.

For the comparison, the screen stayed dark and polling remained at
30 seconds. We used changes in the meter's cumulative Wh counter and
timed the readings with the PC clock. Each interval excludes the time
spent changing connections.

| Connected phones | Approximate interval | Meter start → end | Energy used | Average USB power |
| --- | ---: | ---: | ---: | ---: |
| S9+ only | 2 min | 0.011 → 0.033 Wh | 0.022 Wh | 0.66 W |
| None | 4 min | 0.038 → 0.045 Wh | 0.007 Wh | 0.105 W |

Dividing energy by hours gives about **84% lower average USB power**
with no phones connected. At the reported 5.05 V, the disconnected
average corresponds to about **21 mA**, including wake periods. Windows
received six distinct advertising bursts during that interval. Manual
timing and the 0.001 Wh counter step make this an approximate comparison.
The readings do not isolate the sleep-only current or establish total
battery draw. Those require finer current logging and measurement at
the complete assembly's battery input.

### Five-minute idle polling on 2026-12-26

With the Feather still on the metered USB wall adapter, we raised the
maximum poll interval from 30 to 300 seconds using **Keep current**.
After the battery charger was switched off, the app reported intervals
of 60, 120, 240 and 300 seconds at 17:37:24, 17:38:24, 17:40:24 and
17:44:26 respectively. Current ranged from 0.00 to +0.03 A during
that sequence.

With both apps disconnected, the PC received the first Bluetooth
advertisements of two successive wake windows at 17:49:23.875 and
17:54:23.440, **299.565 seconds apart**. This confirms the expected
cadence within the timing uncertainty of Bluetooth reception.

The USB meter started at 0.197 Wh. The ten-minute endpoint was missed.
The next available total, 24.63 Wh on December 28, includes time after
the test ended. It cannot establish average USB power at 300 seconds.

### Adaptive polling repeat on 2026-12-28

Both phones showed a 300-second idle interval before disconnecting.
The meter read 24.72 Wh at approximately 11:00:42. During the next
ten minutes the PC received 14 distinct advertising bursts, with the
first packets of successive bursts about 28 to 95 seconds apart. The
receiver can miss bursts. Even so, the Feather clearly woke more often
than once every five minutes during this run.

The ending reading of 24.75 Wh was taken around 11:17. The 0.03 Wh
increase over roughly 17 minutes gives **about 0.11 W** on the Feather
USB supply. One 0.01 Wh counter step over that interval corresponds to
about 0.036 W. There were 25 observed bursts by 11:17:26. This result
cannot establish the power savings of sustained five-minute polling.

The monitored battery feed was disconnected at the end of the test.
The Feather remained powered by USB. On reconnection the S9+ reported an
active low-voltage warning with 0.02 V and no current reading. An active
voltage warning forces 30-second polling even when the configured
maximum is 300 seconds. The Bluetooth log cannot establish the exact
onset of the warning.

We restored the maximum using **Keep current**. Reopening settings on
the S9+ confirmed a 30-second maximum and a 60-second display timeout.
After the battery feed was restored, the warning cleared and both phones
showed approximately 13.30 V. The S9+ still indicated the existing gap
in the charge estimate.

### Extended adaptive polling check on 2026-12-28

The monitored battery stayed connected with the external load and
charger off. The USB wall adapter powered the Feather through the meter.
The S9+ showed 13.30 V, +0.03 A and a 300-second idle interval before
the last phone disconnected at 11:50. The first wake was seen at 11:55,
followed by two more windows about 30 seconds apart.

With both phones disconnected and the display dark, the USB meter
rose from 25.07 Wh at about 11:56 to 25.11 Wh at about 13:22. The
0.04 Wh increase over 86 minutes gives **about 0.028 W** average USB
power. This was roughly **73% lower** than the earlier 0.105 W reading
at fixed 30-second polling. The comparison is approximate. The new
reading spans only four counter steps, each equivalent to about 0.007 W
over this interval. The earlier measurement lasted only four minutes.
Both measurements cover the Feather USB supply alone.

The PC observed 35 distinct advertising windows over 86 minutes,
including 24 in the first hour. We grouped receptions separated by
at most ten seconds into one window. The first sustained run of
five-minute intervals began at 12:19.

| First advertisement received | Time since previous window |
| --- | ---: |
| 12:19:11.655 | 242.167 s |
| 12:24:13.723 | 302.068 s |
| 12:29:09.860 | 296.137 s |
| 12:34:12.866 | 303.006 s |
| 12:39:13.609 | 300.743 s |

Those four intervals averaged 300.49 seconds. Another four from
12:53:50.352 to 13:13:52.041 averaged 300.42 seconds. Elsewhere
the log shows bursts as close as 27 seconds apart. Gaps of 330 and
361 seconds exceed the configured maximum and may include missed
advertisements. The power figure therefore describes adaptive operation
with a 300-second maximum. It cannot isolate power at a fixed five-minute
interval or explain why the schedule changed.

Both phones resumed monitoring. The S9+ showed 13.30 V and no active
voltage warning. We used **Keep current** and reopened the settings to
verify the restored 30-second maximum and 60-second display timeout.
The existing gap in the charge estimate remained visible.

### Assembly input current on December 30 and 31, 2026

For BM-000, the operator recorded assembly current with an Amprobe
37XR-A. The plan called for USB disconnected, a 30 s maximum polling
interval and 10 minutes per run. The table uses the planned LCD and
phone states. The operator confirmed phone counts for Tests 2–3,
charger operation for Tests 1–3 and 14.7 V for Tests 1–3 and 5.
Calculations assume 14.7 V for Tests 4 and 6.

| Test | LCD | Phones | Min (mA) | Max (mA) | Avg (mA) | Avg (mW) | Wh/day | Ah/day | Ah/30 days |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | Off | 0 | 9.16 | 70.44 | 10.55 | 155 | 3.72 | 0.253 | 7.60 |
| 2 | Off | 1 | 50.73 | 61.06 | 56.45 | 830 | 19.92 | 1.355 | 40.64 |
| 3 | Off | 2 | 55.03 | 61.36 | 56.65 | 833 | 19.99 | 1.360 | 40.79 |
| 4 | On | 2 | 65.87 | 76.44 | 67.8 | 997 | 23.92 | 1.627 | 48.82 |
| 5 | On | 1 | 65.30 | 76.54 | 67.1 | 986 | 23.67 | 1.610 | 48.31 |
| 6 | On | 0 | 66.10 | 76.92 | 67.6 | 994 | 23.85 | 1.622 | 48.67 |

Test 2 averaged 45.90 mA more than Test 1. Test 3 averaged only
0.20 mA (0.35%) more than Test 2. Repeat runs would help distinguish
that small difference from measurement variation. Test 4 averaged
11.15 mA (19.7%) more than Test 3. With one phone, Test 5 averaged
10.65 mA (18.9%) more than Test 2. With the LCD on, all three
averages fell within 0.7 mA of each other. With no phones, the
57.05 mA difference between Tests 6 and 1 includes the effect of
keeping the controller awake as well as powering the display.

The estimates assume the recorded average persists around the clock.
With the charger on, these figures describe monitor
consumption and do not establish net battery discharge.
The meter samples current and may miss short peaks. Repeat this
baseline to check consistency before setting a current budget.

### Adaptive assembly current on January 1, 2027

Test 7 targeted a 300 s maximum BLE reporting interval with 30 s
battery measurements, LCD asleep and no phones connected. The plan
allowed 30 minutes to settle and 30 minutes to record. The operator
confirmed 14.7 V with the charger on for both Tests 1 and 7. Actual
timing and BLE reporting intervals remain unconfirmed.

| Test | Maximum interval | Min (mA) | Max (mA) | Avg (mA) | Ah/day | Ah/30 days |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 30 s | 9.16 | 70.44 | 10.55 | 0.253 | 7.60 |
| 7 | 300 s | 10.00 | 64.25 | 10.51 | 0.252 | 7.57 |

Average input power was approximately 155.1 mW in Test 1 and
154.5 mW in Test 7. Average current fell by 0.04 mA (0.38%) while
the minimum rose by 0.84 mA. These two runs alone cannot establish
a repeatable saving.
Repeat the 30 s baseline at the same voltage and charger state as
Test 7 and check actual advertising intervals with a BLE scanner.

### AD2 idle baseline on January 1, 2027

With the LCD off and 30 s polling, the [one-phone capture](BattMon-dark-30s.svg)
averaged 58.96 mA over 96 s. After both phones disconnected, the
[idle capture](BattMon-idle-30s.svg) showed three wakes at 6.79, 37.58
and 68.38 s. The two complete cycles averaged 20.17 and 20.15 mA.
Their combined average of 20.16 mA projects to 0.484 Ah/day or
14.52 Ah per 30 days if this pattern continues.

Each cycle spent 5.76 s above 35 mA using 10 ms averages. Those
intervals accounted for 53% of charge. The AD2 sampled at 2 kHz.
We subtracted 1.34 mV for zero offset and assumed a nominal 1 Ω
shunt (5% tolerance). Input voltage was unrecorded for this battery-only
test. Use this baseline for a matched adaptive run. The earlier
Amprobe idle readings at 14.7 V are unverified as full-cycle averages.

### AD2 adaptive polling on January 1, 2027

With the maximum set to 300 s, display timeout at 5 s and both phones
disconnected, the [21-minute capture](BattMon-adaptive-300s.svg)
averaged 13.52 mA including the ramp and partial cycles. The AD2
recorded 2,520,000 samples without reported loss or corruption using
the same shunt and correction as the 30 s baseline.

| Time between long wakes (s) | Short wakes | Average current (mA) |
| ---: | ---: | ---: |
| 30.80 | 0 | 20.20 |
| 60.78 | 1 | 16.18 |
| 120.72 | 3 | 14.18 |
| 240.62 | 7 | 13.15 |
| 300.62 | 9 | 12.97 |
| 300.58 | 9 | 12.98 |

Intervals run from the start of one long wake to the next. We used
10 ms averages above 20 mA to locate wakes, grouped gaps under 1 s
and classified wakes longer than 3 s as long. All samples between
boundaries contribute to the mean. The trace shows current only.
It cannot confirm BLE packet delivery or battery measurement values.

The two complete five-minute cycles averaged 12.97 mA, 35.7% below
the fixed 30 s baseline of 20.16 mA. Sustained idle at this interval
projects to 0.311 Ah/day or 9.34 Ah per 30 days, saving 5.18 Ah per
30 days. Input voltage was unrecorded. Absolute currents depend on
the 5% shunt tolerance. Check phone reconnection at long intervals.

### Checking automatic reconnection at timer wake

1. With a 30-second polling interval, let the display time out. Record the
   Feather's USB uptime, charge and gap indicator at 115200 baud.
2. Use **Settings > Disconnect** on both phones. With the Feather powered
   independently, disconnect the USB data cable. Closing the terminal
   alone leaves the host active. Observe two sleep and wake cycles using
   a current logger and an independent BLE scanner.
3. During sleep, launch a fresh instance of BattMon on each phone.
   Returning from Home leaves a manual disconnect in effect. Leave
   **Connect** untouched and check whether both dashboards receive
   readings at the next wake. Reconnect USB and look for `Wake: timer`
   and `RTC state restored`. Compare the following poll with both phones
   and check that uptime includes the time asleep.

During the connected baseline on 2026-12-18, the Galaxy S9+ matched the
Feather's voltage, current, power and charge. The estimate already showed
an unmeasured gap. Two consecutive USB samples were about 30 seconds apart
with the port continuously present and the display timeout set to 60 seconds.

### Timer wake results on 2026-12-19

Before the fix, USB returned after 0.66 seconds twice, well before the next
scheduled poll. The firmware now disables each button's opposing RTC pull
before enabling the pull that holds the button at its idle level.

With both phones disconnected, four consecutive wakes reported **timer**
and successful RTC restoration. The first interval from sleep entry to
restoration was 15.7 seconds because the phones disconnected partway
through a poll interval. The next three were 25.3 seconds each. USB returned
every 30.8–31.0 seconds with polling set to 30 seconds. Uptime continued
across all four wakes. The existing gap indicator prevented a check for a
new gap using that indicator alone.

Launching BattMon 1.0.3 about 22 seconds before a wake exposed a separate
phone timeout. The S9+ stopped after two five-second attempts (status 133)
and the S25 Ultra stopped after ten seconds (status 147). Relaunching about
six seconds before the next wake connected both phones automatically.
Both matched the Feather's next voltage, current and charge readings.

With BattMon 1.0.4 the S9+ launched about 22 seconds before timer wake.
Android logged three five-second timeouts, then connected on the fourth
attempt without a tap. The dashboard and the following USB poll both showed
14.61 V, −0.06 A and 85.7% charge. The S25 Ultra was offline for the
December 19 retest. Its ten-second timeout pattern is covered by the
[Kotlin retry tests](battmon_app/android/app/src/test/kotlin/com/example/battmon_app/BatterySettingsPacketTest.kt).

### Two-phone wake test on 2026-12-21

Both phones ran the signed BattMon 1.0.4 release. We disconnected both
phones, observed a timer wake, then relaunched both apps during the next
sleep interval, about 22 seconds before wake. The S9+ logged three
timeouts (status 133) and the S25 Ultra logged two (status 147). Both
connected automatically at the next timer wake without tapping **Connect**.

The Feather reported successful RTC restoration 25.3 seconds after sleep
entry. Both dashboards matched USB at wake (14.61 V) and at the next poll
30 seconds later (14.62 V). Both samples showed −0.06 A and 56.9% charge.
Both phones remained connected. The pre-existing gap indicator stayed visible.

### Two-phone reconnection on wall power on 2026-12-26

The Feather ran on a USB wall adapter with JP1 open. The S9+ used
Wi-Fi debugging and the S25 Ultra used USB debugging. Both ran
BattMon 1.0.4 and communicated with the Feather over Bluetooth.

We closed both apps at 17:12:56. After a quiet interval, the PC received
a BattMon advertisement at 17:13:35. We relaunched both apps at 17:13:43
without tapping **Connect** or pressing a Feather button. Both showed
**Connecting** and retried until the Feather became reachable.

| Phone | Failed attempts in the Android log | Successful attempt |
| --- | --- | ---: |
| Galaxy S9+ | Four with status 133 | 5 |
| Galaxy S25 Ultra | One with status 147 | 2 |

Both dashboards showed 14.59 V on connection and 14.60 V at the next
poll. Both showed +0.10 A, 100.0% charge and the existing gap warning.
We left both phones monitoring. The Feather had no USB data connection,
so this verifies automatic reconnection and matching updates without
an independent reading of the RTC wake source.

### Individual button wakes on 2026-12-21

We left the Feather on **Current**, disconnected both phones and kept the
30-second poll interval and 60-second display timeout. The USB listener
sent no commands. Each trial required the USB port to disappear and the
firmware to identify the pressed button as the wake source. We repeated
the first D0 trial because the firmware reported a timer wake.

| Button | Sleep entry to RTC restoration | Poll uptime before sleep | Next poll uptime |
| --- | ---: | ---: | ---: |
| D0 | 0.557 s | 00:08:33 | 00:09:03 |
| D1 | 22.475 s | 00:09:33 | 00:10:03 |
| D2 | 6.393 s | 00:11:03 | 00:11:33 |

Each button woke the display on **Current** with an amp reading. D0 left
the detail page selected and D1 did not advance to Power. Holding D2 for
four seconds after the screen lit kept the reading visible. Releasing it
and making a new three-second press opened the pairing countdown. D0
closed it.

For each button, the Feather logged exactly 30 seconds of uptime between
the two scheduled polls. USB reports only scheduled samples. We could
see the current on the display but could not independently time the
extra measurement taken on wake.

Both phones reconnected with their existing pairings. The S9+ and S25
Ultra matched USB at 14.61 V, −0.06 A and 53.6% charge. The existing
gap indicator remained visible.

### Adaptive polling on 2026-12-21

We changed the maximum poll interval from 30 to 300 seconds, left the
display timeout at 60 seconds and disconnected both phones. A passive
USB listener recorded the timer wake source, RTC restoration and the
scheduled samples. Each printed interval applies to the *next* poll.
Times between USB reports include startup and host USB enumeration.

The first idle run reached 240 seconds. The following sample arrived
240.4 seconds later. Although the reading was still idle, current had
ranged from +0.01 A to −0.06 A across the run. This exceeded the 0.05 A
stability limit, so the Feather returned to 30 seconds before we switched
on any load.

The next idle run stayed between −0.09 A and −0.06 A. The Feather
selected the five-minute maximum after six scheduled samples.

| Selected interval | Time between USB reports | Sleep entry to RTC restoration | Current on wake | Next interval |
| ---: | ---: | ---: | ---: | ---: |
| 30 s | 30.816 s | 25.297 s | −0.06 A | 30 s |
| 30 s | 30.828 s | 25.298 s | −0.06 A | 60 s |
| 60 s | 60.784 s | 55.298 s | −0.09 A | 120 s |
| 120 s | 120.693 s | 115.239 s | −0.06 A | 240 s |
| 240 s | 240.593 s | 235.298 s | −0.06 A | 300 s |
| 300 s | 300.525 s | 295.298 s | −1.23 A | 30 s |
| 30 s | 30.828 s | 25.298 s | −1.27 A | 30 s |

We switched on the bench load during the final minute of the 300-second
interval. The Feather woke on its timer, detected the load and returned
to 30-second polling. The second loaded reading confirmed the shorter
interval. The net counter fell from +4.602 Ah to +4.548 Ah over the long
interval. It averages the two endpoint currents, so a change late in the
interval can overstate discharge. Measuring that error requires an
independent reference.

After switching the load off, both phones reconnected. The S9+ restored
the 30-second maximum and the S25 Ultra confirmed it. The display timeout
remained at 60 seconds. Both dashboards matched USB at 13.38 V, −0.16 A
and 50.5% charge. The pre-existing gap indicator remained visible.

### Net amp-hours under load on 2026-12-29

The battery was fully charged before the test. With JP1 open, the PC
powered the Feather and logged the raw USB net counter. The charger
was off. The independent ammeter measured the switched 12 Ω load
alone, in 0.1 A increments. The Feather measured the whole Hall path.
We used differences in the signed net counter within one boot. The
estimate continued tracking with its existing gap flag. Calibration
was unchanged.

At 30-second polling, 21 consecutive loaded samples from 13:17:24 to
13:27:24 covered ten minutes. Voltage fell from 13.43 to 13.24 V.
The net counter fell from +11.809 to +11.628 Ah, giving **0.181 Ah**
of discharge. Trapezoidal integration of the printed current samples
gave 0.1811 Ah. This checks the arithmetic using the same sensor.

Two-minute unloaded windows before and after the run averaged 0.043 A
and 0.030 A of indicated discharge. Subtracting their mean as a constant
background gives **about 0.175 Ah** for the load. This adjustment includes
any idle sensor offset. The meter showed 1.0 A at all three checks,
equivalent to about 0.167 Ah if steady. The difference corresponds to
about 0.05 A, half a meter display step. The reference cannot resolve
a calibration error of this size.

With the same 30-second polling, we switched the load on twice for
two minutes each. For each pulse the Feather logged four loaded readings
between unloaded samples. The load meter still showed 1.0 A.

| Sample window including both transitions | Net counter (Ah) | Discharge (Ah) |
| --- | ---: | ---: |
| 13:31:24 to 13:33:54 | +11.612 → +11.576 | 0.036 |
| 13:35:54 to 13:38:24 | +11.576 → +11.540 | 0.036 |

From 13:31:24 to 13:38:24 the raw counter fell by 0.072 Ah. Using the
same background estimate over all seven minutes gives about 0.068 Ah
for the two pulses, compared with about 0.067 Ah from the nominal four
minutes at 1.0 A. The USB timestamps identify sample times. Exact switch
times were not logged.

We then raised the maximum poll interval to 300 seconds using **Keep
current**. USB logging kept the controller awake, allowing a direct
test of the polling schedule without deep sleep. The interval advanced
through 60, 120 and 240 seconds before reaching 300 seconds at 13:47:24.

| Five-minute window | Load during window | Hall readings at endpoints | Net counter (Ah) | Total discharge | Load meter × time |
| --- | --- | --- | --- | ---: | ---: |
| 13:47:24 to 13:52:24 | Two minutes entirely between polls | 0.00 → −0.04 A | +11.536 → +11.535 | 0.001 Ah | ≈0.033 Ah |
| 13:52:24 to 13:57:24 | Final minute only | −0.04 → −1.04 A | +11.535 → +11.490 | 0.045 Ah | ≈0.017 Ah |

The first pulse was invisible at both endpoints. The small change in
the net counter is consistent with idle readings. For the second test,
the load ran from 13:56:24 to 13:58:00. Averaging the two endpoints
assigned 0.54 A of discharge to the full five minutes. Subtracting
the initial 0.04 A as background gives about **0.042 Ah** for the
load, roughly **2.5 times** the one-minute reference. The remaining
36 seconds of load fall outside that comparison.

The Feather immediately returned to 30-second polling when it detected
the load. The next two samples were −1.10 A at 13:57:54 and −0.07 A at
13:58:24. The S9+ confirmed the restored 30-second maximum and 60-second
display timeout. It showed 13.30 V, Idle and an estimated 96.6% with
the existing gap flag. Use the shorter interval for intermittent loads.
Even at 30 seconds a pulse can fall completely between samples.

### Intermediate sample simulation

The firmware change after this bench run separates 30-second measurements
from adaptive reports. The host tests replayed an ideal 1 A load with
no background current or profile correction. A two-minute pulse inside
a five-minute report interval counted as 0.0333 Ah in both the net
counter and the estimate. For a switch near the four-minute mark, the
calculation counted 45 or 75 seconds of discharge by the end of the
window, depending on which side of the sample the switch fell. The old
two-endpoint calculation counted 150 seconds.

The December 26 and 28 USB power measurements predate this change.
Additional measurement wakes can increase power use and flash writes
when charge changes. The following tests cover pulse detection on PC
USB and average idle power on a wall adapter.

### Two-minute load with intermediate measurements on 2026-12-29

With firmware `9b256f4`, the Feather reached a 300-second report
interval at 18:04:20. Both phones showed that interval. USB logging
kept the Feather awake. The battery charger was off, and the independent
meter showed 1.0 A through the 12 Ω load during a timed two-minute pulse.

| USB time | Current (A) | Net counter (Ah) | Report interval (s) |
| --- | ---: | ---: | ---: |
| 18:05:20 | −0.07 | +12.073 | 300 |
| 18:05:50 | −1.07 | +12.068 | 30 |
| 18:06:20 | −1.10 | +12.059 | 30 |
| 18:06:50 | −1.10 | +12.050 | 30 |
| 18:07:20 | −1.07 | +12.041 | 30 |
| 18:07:50 | −0.04 | +12.037 | 30 |

The first loaded measurement triggered an early report. The S9+ and
S25 Ultra both showed 13.33 V, −1.07 A and Discharging. Both later
showed 13.34 V, −0.04 A and Idle. The pulse ended before the original
18:09:20 report deadline.

The counter fell by 0.036 Ah over the 150 seconds bracketed by unloaded
samples. Using their mean of 0.055 A as background gives about
**0.034 Ah** for the load, close to the meter-based estimate of 0.033 Ah
for 120 seconds. The 0.1 A meter step and 0.001 Ah counter resolution
limit the comparison. This confirms pulse detection with PC USB attached.
Pulse detection during deep sleep still needs bench verification.

Across the full 18:04:20 to 18:09:20 window, USB logged 11 measurements
at 30-second spacing. Total discharge including background was 0.038 Ah
(+12.074 to +12.036 Ah). After the test, we used **Keep current** and
verified the 30-second maximum and 60-second display timeout on the S9+.

### Idle USB power with intermediate measurements on 2026-12-29

Firmware `9b256f4` samples every 30 seconds. We set the maximum report
interval to 300 seconds and confirmed the Feather reached it before
closing both apps. A wall adapter powered the Feather through the USB
meter with JP1 open. The monitored battery stayed connected with its
charger and the 12 Ω load off.

From about 18:27 to 19:28 local time, the meter rose from 0.079 to
0.109 Wh. That gives **about 30 mW** average for the Feather USB supply
alone (0.030 Wh over approximately 61 minutes). Times are based on
when the readings were reported. The PC received 16 distinct Bluetooth
advertising bursts, some less than five minutes apart. The 300-second
setting was a maximum. The radio log cannot establish the number of
measurement wakes.

Average USB power was about **72% lower** than the earlier four-minute
test at fixed 30-second polling (105 mW). The previous adaptive run
averaged 28 mW. A single meter step in that run represented about 7 mW,
so the difference is too small to isolate the cost of intermediate wakes.

After reconnecting, the S25 Ultra reported a 300-second interval.
We selected **Keep current**, restored the 30-second maximum and read
back that setting and the 60-second display timeout. Both phones showed
13.33 V, Idle and 99.4% with the existing measurement gap.

## Work to prioritize

1. **Bench-test battery initialization.** Follow the checks above on a Feather and paired phone.
2. **Complete the deep-sleep checks.** Measure current draw and advertising duration. Repeat the [changing-load checks](#net-amp-hours-under-load-on-2026-12-29) during actual deep sleep with an independent integrating meter on the full battery path.
3. **Verify calibration and battery overrides.** Run the reference checks and migration checks above.
4. **Check radio power.** Measure radio activity between events with the battery settings form open on one and two phones.

## Two-phone settings check

With BattMon 1.0.3 on both phones, the Galaxy S9+ changed the Feather display
timeout from 60 to 61 seconds. The S25 Ultra's open form updated to 61 seconds
without reopening it. With an unsaved 62-second draft on the S25 Ultra, the S9+
restored 60 seconds. The S25 Ultra retained the draft, displayed the conflict
warning and disabled **Save to BattMon**. After **Discard edits and reload**,
both forms showed 60 seconds and allowed saving. The Feather's USB output
independently confirmed the 60-second timeout.

## Two-phone alert check

On 2026-12-18, the Galaxy S9+ (Android 10) and S25 Ultra (Android 17) ran
BattMon 1.0.3 with notifications allowed. With the Feather reporting 96.6%
charge, the S9+ temporarily set the low-charge threshold to 98% and the
recovery margin to 1 percentage point. Restoring the original settings
cleared the warning between tests.

| Test | Observed result |
| --- | --- |
| Both phones connected, BattMon in the background on the unlocked S25 Ultra | Android logged one low-charge notification on each phone. The next poll produced no duplicates. |
| S25 Ultra disconnected before the next warning and reconnected after it cleared | The S9+ received the warning immediately. The S25 Ultra received it once on reconnect. Both its Android notification and its **Missed alerts** entry said the warning had cleared. |
| S25 Ultra reconnected a second time | The existing entry remained visible. Neither phone posted another warning. |

Both phones confirmed the restored threshold of **20%** and recovery
margin of **5 percentage points**, then resumed live readings. The remaining
[bench checks](battmon_app/README.md#two-phone-bench-check) cover a locked
phone, blocked notifications, a warning still active at reconnect and
repeated voltage warnings with both phones offline across a Feather power cycle.

## Two-phone pairing check

On 2026-12-21, the Galaxy S9+ and S25 Ultra running BattMon 1.0.4 showed
the same two codes. Each phone's **This phone** code matched the other
phone's removable entry. Neither phone offered to remove itself.

On each phone, the confirmation named the monitor and the selected phone
code and warned about losing access and pending alerts. After **Cancel**
and **Refresh phones**, both entries remained. Both dashboards matched
the Feather's next USB reading. The S25 Ultra kept receiving readings
while the S9+ was disconnected, and the S9+ reconnected without pairing again.
With the S9+ offline, the S25 Ultra still listed it after both refreshing
and reopening **Paired phones**.

After the S9+ reconnected, the S25 Ultra removed it and verified that
only its own entry remained. The S9+ disconnected immediately. A connection
attempt using the old Android pairing failed while pairing mode was closed.
The S25 Ultra kept access throughout.

After opening pairing with D2 and pairing the S9+ again, both phones
reported the same two codes as before. Both matched USB at 14.62 V,
−0.02 A and 54.6% charge. The monitor retained its name, current calibration,
10 Ah LiFePO₄ profile, 20% reserve, 20% low-charge threshold, 5 percentage
point recovery margin, 30-second polling and 60-second display timeout.
Uptime advanced continuously through the test.

The [alert journal tests](BattMonFirmware/test/test_battery_settings/test_alert_journal.h)
simulate a restart after the controller removes an offline phone but the
journal write fails. On startup, the firmware reconciles pending alerts
with the remaining bonds. After another restart and re-pairing, the removed
phone had no old alerts and the other phone retained its original alert ID.

### Offline revocation on 2026-12-21

With the S9+ disconnected and estimated charge at 53.8%, the S25 Ultra
raised the low-charge threshold from 20% to 55%. The S25 Ultra displayed
the warning and Android posted one notification. Restoring the threshold
to 20% cleared the warning. The recovery margin stayed at 5 percentage
points throughout.

The S25 Ultra removed the offline S9+ and confirmed that only its own
entry remained. After a Feather reset, the S25 Ultra reconnected without
pairing again. With pairing closed, the S9+ tried its old bond and
disconnected with Bluetooth code 22. The S25 Ultra still listed only itself.

After D2 pairing, both phones listed the original two phone codes. Across
two 30-second polls, both dashboards matched USB at 14.62 V, −0.06 A and
53.7% charge. The S9+ showed no missed warning and Android logged no
warning notification for it. The pre-existing charge gap remained visible.
The monitor retained its name, current calibration, 10 Ah LiFePO₄ profile,
20% reserve, restored alert settings and 60-second display timeout.

### Pending alert retention on 2026-12-21

For the remaining [pairing recovery check](battmon_app/README.md#pairing-recovery-bench-check),
we disconnected BattMon on the S25 Ultra and used nRF Connect on that
phone to subscribe to reports. This let us read the S25 Ultra’s pending
alerts without acknowledging them. The S9+ stayed connected in BattMon.

With 50.4% estimated charge, the S9+ raised the low-charge threshold
from 20% to 55%, then restored it to 20%. The recovery margin stayed at
5 percentage points. We checked the following values on the S25 Ultra.

| When the S25 Ultra read the alert characteristic | Active warnings | Pending low-charge ID |
| --- | --- | ---: |
| Before the test | None | 0 |
| After raising the threshold | Low charge | 4 |
| After restoring the threshold | None | 4 |
| After removing the S9+ | None | 4 |
| After reconnecting BattMon on the S25 Ultra | None | 0 |

The S9+ disconnected and the updated directory listed only the S25 Ultra.
BattMon on the S25 Ultra showed **Low battery charge · Cleared** under
**Missed alerts**. Android posted one warning notification. A fresh read
in nRF Connect confirmed that the Feather had cleared the pending ID.

After D2 pairing restored the S9+, both phones listed the original two
codes. Reconnecting BattMon on the S25 Ultra a second time left the
existing missed alert visible and produced no second warning notification.
The S25 Ultra confirmed the restored 20% threshold and 5 percentage point
margin. Both phones showed 13.38 V, −0.12 A and 50.3% charge.

### Local pairing recovery on 2026-12-21

With both phones disconnected, a six-second D0 + D1 hold woke the Feather
without starting the removal countdown. USB reported a D0 wake and RTC
restoration 19.558 seconds after sleep entry. With the display awake, a
second hold started the countdown and releasing after two seconds canceled
it. Both phones reconnected with their original pairings. The Feather
reported 53.7% charge and +4.849 Ah net before and after sleep.

Two more five-second holds reached the removal prompt. Tapping D0 after
release canceled the first attempt. The second prompt expired after
15 seconds. Both phones refreshed their lists and still showed both
original entries.

On the final attempt, a separate D2 press confirmed removal. Both phones
disconnected and the Feather displayed **Pairings cleared**. After a power
cycle with pairing closed, neither old bond restored access. BattMon on
the S9+ reported Bluetooth code 22 and the S25 Ultra reported code 19.

The last USB sample before power loss showed +4.847 Ah net. The first
sample after startup showed +4.849 Ah, consistent with restoring the last
saved checkpoint. The charge estimate stayed at 53.7% and the unmeasured
gap indicator remained visible.

After pairing again, the S9+ listed only itself. After the S25 Ultra
paired, each phone listed both original phone codes and correctly identified
itself. Both dashboards matched USB at 14.62 V and 53.7% as the current
changed from −0.06 A to −0.02 A. The monitor retained its name, current
calibration, 10 Ah LiFePO₄ profile, 20% reserve, 20% low-charge threshold,
5 percentage point recovery margin, 30-second polling and 60-second
display timeout.

## Coverage by requirement

Firmware references below are in [src](BattMonFirmware/src/). Android references cover [Flutter](battmon_app/lib/) and [Kotlin](battmon_app/android/app/src/main/kotlin/com/example/battmon_app/).

| ID | Status | Evidence and remaining check |
| --- | --- | --- |
| BM-000 | Bench | [USB meter readings](#feather-usb-power-measurements-on-2026-12-26) cover the Feather alone. [Six assembly runs](#assembly-input-current-on-december-30-and-31-2026) cover both display states with zero, one and two phones. Confirm [adaptive test conditions](#adaptive-assembly-current-on-january-1-2027), repeat the idle baseline and set a current budget. |
| BM-001 | Present | main.cpp sampleMeasurements reads A1 using the 16× ratio in [BattMonAdc.h](Common/BattMonAdc.h). Compare against a meter over the specified range. |
| BM-002 | Present | A0 counts are subtracted from calibrated zero and divided by gain. Verify both signs, range and conductor routing. |
| BM-003 | Present | [USB calibration](#hall-sensor-calibration-and-verification-on-2026-12-22) saved a verified zero and a −1.081 A reference together. The calibration survived a restart. Check charging current and A1 voltage against a meter. |
| BM-004 | Present | main.cpp readHallCounts and Calibration.h gate current on A0 and A2 success and the 4.75–5.25 V supply window. Test both limits and confirm A1 remains available. |
| BM-005 | Present | ChargeDirection.h uses inclusive ±0.20 A boundaries. Net charge integration retains idle current. Tests cover symmetry and idle loads. |
| BM-006 | Present | [Sampled charge and discharge](#keep-current-and-charge-tracking-on-2026-12-22) matched calculated changes within display rounding. Compare against reference charge cycles for each profile. |
| BM-007 | Present | hoursToReserve uses charge above reserve and a smoothed discharge rate. Both phones and USB showed 02:01 under load. Validate under changing loads. |
| BM-008 | Present | The [adaptive polling check](#adaptive-polling-on-2026-12-21) verified extension from 30 to 300 seconds and return to 30 seconds on a sustained load. The [changing-load test](#net-amp-hours-under-load-on-2026-12-29) demonstrated a missed pulse and excess discharge counted after a late switch-on. |
| BM-009 | Present | BatteryEstimate.h profiles and battery_settings.dart offer flooded, AGM and LiFePO₄. Confirm suitable defaults for the installed bank. |
| BM-010 | Present | Battery settings show the capacity rating basis and allow overrides for capacity, reserve, charge efficiency and Peukert exponent. Verify defaults, custom presets and readback on a second phone. |
| BM-011 | Partial | BattMonBle.cpp allows five connections and 500–750 ms advertising. main.dart marks stale reports. Verify simultaneous delivery to both phones and the tablet, and radio sleep between events. |
| BM-012 | Present | MonitorClock.h bridges monotonic timestamps across planned sleep using elapsed RTC ticks. main.cpp resumes the previous current sample only after checking retained state. Verify long-run timing and Ah. |
| BM-013 | Present | detectFullCharge checks positive current below tail, voltage, continuity and duration. Tests cover interruptions and one-time synchronization. Pending startup depends on BM-014. |
| BM-014 | Present | Both phones and USB verified the [known starting point](#confirmed-full-charge-on-2026-12-22) for the same profile and capacity. Pending and rested-voltage starts still need bench checks. |
| BM-015 | Present | Both phones and USB showed Reserve reached at 55% reserve and cleared it after restoring 20%. Runtime appeared on the second discharge sample and cleared at idle. Check the exact boundary and LCD. |
| BM-016 | Present | The [two-phone alert check](#two-phone-alert-check) verified background low-charge delivery, a cleared missed warning and duplicate suppression. The [retention check](#pending-alert-retention-on-2026-12-21) verified that the same pending ID survived removal of another phone until the remaining phone acknowledged it. |
| BM-017 | Present | The [two-phone pairing check](#two-phone-pairing-check) verified peer identification, self-removal protection, cancellation, offline listing and revocation on connected and offline phones. The [local recovery check](#local-pairing-recovery-on-2026-12-21) verified cancellation, timeout, removal of both phones, rejection of both old bonds after power loss and re-pairing. |
| BM-018 | Present | SharedSettings.h checks a revision before the Feather applies a write. Reports refresh clean forms. A conflicting edit stays visible with saving disabled until reload. Firmware tests cover two writes with the same revision. Flutter tests cover refresh, conflicts and local presets. |
| BM-019 | Present | The [button wake check](#individual-button-wakes-on-2026-12-21) verified page retention and that D2 requires a fresh hold to open pairing. Check countdown expiry and continued monitoring with the display off. |
| BM-020 | Present | sampleMeasurements multiplies same-poll voltage and signed current. Invalid inputs leave power unavailable. Verify both signs and each failed channel. |
| BM-021 | Present | sampleVoltage runs independently of current integration. It tracks persistence, resets interrupted windows and retains active warnings through invalid readings. Test both recovery boundaries. |
| BM-022 | Present | NVS holds calibration, settings, warnings and charge checkpoints. Changed totals are saved before sleep. A checksummed RTC snapshot restores sample history and timers only when flash agrees. Exercise power loss during updates. |
| BM-023 | Present | The [timer wake check](#timer-wake-results-on-2026-12-19) and [adaptive polling check](#adaptive-polling-on-2026-12-21) verified RTC restoration at 30 through 300 seconds. The [two-phone wake test](#two-phone-wake-test-on-2026-12-21) verified automatic reconnection and the [button wake check](#individual-button-wakes-on-2026-12-21) verified that all three buttons preserved the poll schedule. |
| BM-024 | Present | hoursToFull uses missing Ah and efficiency-adjusted average charging current. Both phones and USB showed 00:37 at +9.36 A. Check the LCD during sustained charging. |
| BM-025 | Present | battery_presets.dart and BatteryPresets.kt use phone-local storage and exclude starting charge. Verify restart, reuse on a second module and no change before Apply. |
| BM-026 | Present | ModuleName.h and BattMonBle.cpp store the name and prompt rereads. BattMonBluetooth.kt checks for outdated services on paired phones. Both phones displayed the stored name and factory ID. Flutter tests cover remote rename and reset. Verify live changes, lists and notifications after restart on hardware. |
| BM-027 | Partial | [BLE updates](battmon_app/README.md#firmware-update) use a signed APK asset, inactive-slot verification and deferred trial confirmation. Verify live transfer, loss of power or link, simultaneous clients, startup rollback and recovery on the bench. |

## Verification follow-up

Use the [firmware tests](BattMonFirmware/test/test_battery_settings/) and [Flutter tests](battmon_app/test/) for regression checks. Register the [standalone Kotlin checks](battmon_app/android/app/src/test/) with the Gradle test runner so a normal unit-test invocation exercises them. Record measured values and agreed tolerances from the acceptance table before declaring hardware acceptance.


## OTA preparation on 2027-01-02

The USB installation of Feather build 1 reported ota_0 and restored the
saved Hall calibration. The Android debug APK bundles build 2. The host
verifier checked the exact APK asset against the firmware binary and
public key, and rejected unsigned, truncated and eight modified inputs.
All 71 Flutter tests passed, including simulated success, rollback,
declined confirmation, write rejection, current firmware and legacy firmware.
These checks do not establish that a physical OTA transfer or rollback works.

For the bench check, record the module name, settings, calibration,
charge and pending alerts. Install from one paired device, verify another
cannot start a competing update, and check progress with the LCD awake
and asleep. After restart, compare the reported build with the serial
`firmware` command, verify gap reporting and reconnect the other devices.
On a test unit exercise cancellation, timeout, interrupted power, bad
signature and failed startup. Verify retry, rollback, preserved NVS data
and USB recovery before accepting BM-027.
