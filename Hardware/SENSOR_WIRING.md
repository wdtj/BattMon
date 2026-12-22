# Tamura L37S100S05M — BattMon revision I

DigiKey: **132-L37S100S05M-ND**. This is a solid-aperture Hall sensor. It measures bidirectional DC while the existing insulated cable passes through its 20.4 x 10.4 mm opening. It does not clamp open. A cable end must be disconnected; check that both insulation and terminal hardware will fit. Mount externally and do not route primary battery current through the PCB.

## Sensor and carrier connection

Use the Tamura M-variant connector drawing to identify pin 1; cable and header views can appear mirrored. The sensor header is Molex **22-04-1041**. The matching **0022011042** housing is J7 in the schematic and BOM, with three **0008500160** contacts. Leave cavity 1 empty. Use appropriately crimped, strain-relieved wiring and verify continuity/polarity before power.

| Sensor pin | Function | Carrier header J6 | Connection |
| --- | --- | --- | --- |
| 1 | VREF input/output | 1 unused | Leave unconnected; no crimp contact |
| 2 | OUT | 2 | HALL_OUT, then R1/R2 to ADS1115 A0 |
| 3 | GND | 3 | Common monitor ground |
| 4 | +VCC | 4 | Regulated 5V before D5/JP1 |

The carrier J6 is a 2.54 mm Samtec header, while the sensor end uses its specified Molex housing. These are different connector families; this is a wired harness, not a directly mating pair. Select appropriate mating carrier contacts/housing or a prepared cable for the build. J6 pin 1 remains electrically unused even if a four-position carrier plug is used.

The 5 V sensor rail must be 4.75-5.25 V. Do not connect RV 12 V to any sensor terminal. Maximum specified sensor consumption is 20 mA. C3 bypasses this rail near the sensor connector.

## Other off-board interfaces

| Header | Pin 1 | Pin 2 | Pin 3 | Pin 4 | Pin 5 |
| --- | --- | --- | --- | --- | --- |
| J5 — XIAO ESP32S3 + expansion base | 5V_ESP | GND | Shared 3V3 | SDA / D4 / GPIO5 | SCL / D5 / GPIO6 |
| J6 — external Tamura | Unused | OUT | GND | +5V | — |

Header pin numbers are carrier assignments. Wire the external modules by printed signal names and the documented manufacturer pinout, not by an assumed common header order. J5/J6 are low-current power/signal interfaces. F1 is an external inline 1 A fuse at the battery takeoff. Heavy-current J2/J3 and the proposed 277-6402-ND terminal block are not needed.

## Current direction and location

Pass only one current-carrying conductor through the sensor. Select a battery trunk cable carrying every charger/load contribution, with no bypass connections. Positive and negative in the same aperture cancel. Set charging positive by sensor orientation or a firmware sign multiplier; verify with a known load/charging source. The existing main fuse and cable ratings still apply.

## Calibration change

Sensor sensitivity is nominally **0.00625 V/A**. R1/R2 retain the 0.6 divider, so ADS1115 A0 sensitivity is **0.00375 V/A**.

At PGA +/-4.096 V:

```text
A0_volts = ADC_A0_code * 0.000125
A1_volts = ADC_A1_code * 0.000125
A2_volts = ADC_A2_code * 0.000125

battery_volts = A1_volts * 16
sensor_supply_volts = A2_volts / 0.6
current_amps = direction_sign * (A0_volts - zero_A0_volts) / 0.00375
```

The [Feather firmware](../BattMonFirmware/src/main.cpp) uses the measured zero and gain in ADC counts. With the installed orientation, charging decreases the A0 count. The current calculation is `(zero_counts - A0_counts) / counts_per_amp`. Each current sample requires an A2 supply reading from 4.75 to 5.25 V and an A0 reading from 1 to 2 V. A1 remains independent.

The Tamura VREF pin remains unused, as specified when an external reference is not applied. Offset, temperature drift and magnetic hysteresis limit small-current accuracy even with the high-resolution ADC. Recheck zero after installation or significant overloads, under a confirmed zero-current condition.

### Feather calibration over USB

Use the production firmware and a reference instrument on a test setup. Capture both current points on the same assembly. Open its USB serial console at 115200 baud with a newline after each command. Wake the Feather with a button if USB has disappeared. Type `help` for a command list.

1. Send `c` and record the active zero and gain. The initial bench fit is 11925.343 counts and 29.73517 counts/A. Record the battery settings and charge before testing.
2. Confirm independently that **no current flows through the sensed conductor**. Check where BattMon and any battery-powered test meter draw power. Either can draw current through the sensor with the load switched off. An **Idle** reading can include that current. Only after verifying zero, send `zero confirm` and check the proposed zero.
3. Independently measure the steady **total current through the sensed conductor**. A meter on the load branch alone misses any current drawn by BattMon through the same sensor. Send `gain` followed by the signed reading in amperes. For a measured 1.000 A discharge use `gain -1.000`. For a measured 1.001 A charge use `gain +1.001`. Use the actual reading for one of these directions. The console prints the proposed zero and gain together.
4. Review both values. Send `apply` to save the pair to the Feather, or `abort` to discard them. A new zero replaces the trial. A failed gain capture requires another gain capture. Each successful capture keeps the board awake for up to five minutes for the next step. Expiry and power loss discard the trial. Regular monitoring continues using the active calibration until a successful save.
5. Compare the displayed zero and both current directions against reference readings. For the voltage check send `verify 12.640` if the meter reads 12.640 V. Substitute the actual reading from 0 to 18 V. The console reports a fresh battery voltage and the difference in volts (BattMon minus meter). Record the error at several points. The divider stays at 16:1.
6. Cycle power and check `c` again. Verify the same zero and gain after a scheduled sleep. Check the readings against the reference again and record the measured errors. The project has yet to set acceptance tolerances.

The [capture checks](../BattMonFirmware/src/Calibration.h) use 16 fresh A0/A2 pairs per point. Any failed conversion, invalid sensor reading or spread over six A0 counts rejects the capture. The provisional input limits are 11000–13000 counts for zero, 1–100 A for the absolute reference and 15–45 counts/A for positive gain. A rejected capture or failed write leaves the active fit in place. Confirm direction and stability before retrying.

Only the confirmed pair goes into the `current-cal-v1` record. A successful change starts a fresh measurement interval, marks an unmeasured gap and restarts the full-charge and voltage detection timers. It preserves accumulated Ah and existing warning states. The phone's battery presets never include sensor calibration.

### Sensor and carrier references

Source: https://www.tamuracorp.com/global/products/download/pdf/L37SxxxS05_en.pdf — connector drawing on page 3, electrical specifications on page 2.

The buck regulator is now on the carrier: U1 LM2575-5.0WT, L1 330 uH and D6 MBR360. J4 has been removed. The sensor remains powered from the regulated 5 V rail before D5/JP1. Do not wire the sensor to the switching node SW.

J7 is explicitly drawn as the external sensor-end cable plug. Its housing is WM2022-ND and its three contacts are J7-CONTACTS, WM16517-ND. The contact part replaces obsolete 0008500114 / WM1114-ND. Leave cavity 1 empty; connect cavities 2/3/4 to HALL_OUT/GND/5V.

Revision I shows J7 and J6 directly along the OUT signal path before R1 and the ADC. Connector symbols use contact circles as continuous electrical nodes. J7 and J6 are connected by the three-wire harness; J7 plugs into U2, while J6 is on the carrier.
