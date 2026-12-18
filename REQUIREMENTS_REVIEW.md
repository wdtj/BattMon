# BattMon requirements review

Reviewed the working tree on 2026-12-17, including uncommitted files, against [the software requirements](SOFTWARE_REQUIREMENTS.md). The specification groups BM-007 with BM-015 and BM-009 with BM-010. Each ID appears separately below.

**Present** means the code path exists. **Partial** identifies missing behavior or an unresolved implementation question. **Missing** means no implementation was found. **Bench** requires physical measurements to assess. None of these ratings certifies hardware performance.

The preceding test run passed 30 firmware tests on a host with Arduino substitutes, 35 Flutter tests and two standalone Kotlin checks. Gradle did not discover the Kotlin checks automatically. The firmware and debug APK built. These results leave physical sensors, power consumption, board wake and real phone interactions unverified.

## Work to prioritize

1. **Separate battery configuration from charge validity.** A new battery currently needs a percentage even when the owner does not know it. Save a configured battery with a pending estimate, including replacement with the same profile and capacity. Keep voltage warnings and full detection running. Test reboot while pending, a complete qualifying charge, and confirmed rested-voltage initialization for lead-acid only. Preserve the source label until synchronization.
2. **Implement deep sleep together with timekeeping and persistence.** The current loop uses time since boot. A normal restart restores an uncertain estimate. Simply sleeping between polls would lose the preceding sample, timing and detection windows. Preserve continuity over scheduled wakes, distinguish unexpected power loss, and verify that button wakes do not postpone the next poll. Test active pairing, connected phones and advertising resumption before measuring power savings.
3. **Add pairing recovery and revocation.** Let a paired phone remove a peer. Provide a deliberate local clear-all action. Verify that removed phones lose access, pending alerts are retired, and battery settings and calibration survive.
4. **Close configuration and calibration gaps.** Test an open settings form on phone B while A saves. Prevent B from overwriting newer settings silently. Document the calibration procedure and decide which profile parameters owners may override.

## Coverage by requirement

Firmware references below are in [src](BattMonFirmware/src/). Android references cover [Flutter](battmon_app/lib/) and [Kotlin](battmon_app/android/app/src/main/kotlin/com/example/battmon_app/).

| ID | Status | Evidence and remaining check |
| --- | --- | --- |
| BM-000 | Bench | LCD sleep and adaptive polling exist. Measure whole-assembly battery input over full cycles for both display states and zero, one and two phones. Set a current budget. |
| BM-001 | Present | main.cpp sampleMeasurements reads A1 using the 16× ratio in [BattMonAdc.h](Common/BattMonAdc.h). Compare against a meter over the specified range. |
| BM-002 | Present | A0 counts are subtracted from calibrated zero and divided by gain. Verify both signs, range and conductor routing. |
| BM-003 | Partial | main.cpp lines 92–132 seed and restore bench constants. The serial calibration command prints them. No in-device zero/gain adjustment was found. Verify zero, known load, voltage reference and persistence for each assembly. |
| BM-004 | Present | main.cpp lines 209–232 gate current on A0 and A2 success and the 4.75–5.25 V supply window. Test both limits and confirm A1 remains available. |
| BM-005 | Present | ChargeDirection.h uses inclusive ±0.20 A boundaries. Net charge integration retains idle current. Tests cover symmetry and idle loads. |
| BM-006 | Present | BatteryEstimate.h integrates corrected current and reports percent and Ah. Compare against reference charge cycles for each profile. |
| BM-007 | Present | BatteryEstimate.h hoursToReserve uses charge above reserve and a smoothed discharge rate. Validate under changing loads. |
| BM-008 | Present | MonitorTiming.h requires three stable idle samples within 0.05 A before extending 30 s polls up to the configured cap. Check burst-load error. |
| BM-009 | Present | BatteryEstimate.h profiles and battery_settings.dart offer flooded, AGM and LiFePO₄. Confirm suitable defaults for the installed bank. |
| BM-010 | Partial | Capacity and reserve are editable. Efficiency and Peukert exponent are fixed in BatteryEstimate.h lines 431–435. Clarify the scope of battery-specific overrides and show the relevant capacity rating basis. |
| BM-011 | Partial | BattMonBle.cpp supports two connections and 500–750 ms advertising. main.dart marks stale reports. Confirm concurrent delivery and radio sleep between events. |
| BM-012 | Partial | main.cpp lines 170–186 integrate elapsed time within a boot. BatteryEstimate.h flags gaps on restore. No continuous time base across deep sleep was found. |
| BM-013 | Present | detectFullCharge checks positive current below tail, voltage, continuity and duration. Tests cover interruptions and one-time synchronization. Pending startup depends on BM-014. |
| BM-014 | Partial | BatteryEstimate.h lines 202, 241 and 332 couple initialization to capacity. The app requires starting charge for changed capacity/profile. No configured wait-for-full mode or confirmed rested-voltage workflow was found. |
| BM-015 | Present | Runtime requires consecutive discharging samples and resets on idle or invalid input. Check Reserve reached on both displays at the boundary. |
| BM-016 | Present | AlertJournal.h, BattMonBluetooth.kt and MonitoringService.kt handle per-phone pending events, acknowledgments and background delivery. Run the [two-phone bench check](battmon_app/README.md#two-phone-bench-check), including a power cycle. |
| BM-017 | Partial | Timed pairing and bond checks exist. BattMonBle.cpp rejects out-of-window enrollment. No user-directed removal or local clear-all control was found. |
| BM-018 | Partial | Settings are validated, saved and read back by the writer. BattMonBle.cpp processRequests sends a report after edits. No refresh of another phone’s open settings form was found. Test conflicting edits. |
| BM-019 | Present | main.cpp updateDisplay sleeps the panel, disables the backlight and consumes the wake press. Check all buttons, pairing countdown and monitoring with the display off. |
| BM-020 | Present | sampleMeasurements multiplies same-poll voltage and signed current. Invalid inputs leave power unavailable. Verify both signs and each failed channel. |
| BM-021 | Present | sampleVoltage runs independently of current integration. It tracks persistence, resets interrupted windows and retains active warnings through invalid readings. Test both recovery boundaries. |
| BM-022 | Partial | NVS stores calibration, settings, warnings and charge checkpoints. Pre-sleep commit and scheduled wake restoration are missing. Exercise power loss during updates and verify restored state. |
| BM-023 | Missing | main.cpp lines 672 onward repeatedly poll and delay 2 ms. No deep-sleep entry, RTC deadline wake or button wake configuration was found. LCD sleep alone leaves the processor running. |
| BM-024 | Present | hoursToFull uses missing Ah and efficiency-adjusted average charging current. ChargeTime.h formats the result. Tests cover invalid inputs and rate changes. |
| BM-025 | Present | battery_presets.dart and BatteryPresets.kt use phone-local storage and exclude starting charge. Verify restart, reuse on a second module and no change before Apply. |
| BM-026 | Present | ModuleName.h and BattMonBle.cpp store the name and prompt rereads. MonitorNamePacket.kt handles encoding. Verify rename and reset on two phones, including lists and notifications after restart. |

## Verification follow-up

Use the [firmware tests](BattMonFirmware/test/test_battery_settings/) and [Flutter tests](battmon_app/test/) for regression checks. Register the [standalone Kotlin checks](battmon_app/android/app/src/test/) with the Gradle test runner so a normal unit-test invocation exercises them. Record measured values and agreed tolerances from the acceptance table before declaring hardware acceptance.
