# Hardware bill of materials and setup

Coffee targets a Lelit Victoria **PL91T** with a separate LCC display board and
Gicar machine board joined by a six-wire ribbon cable. The CoreS3 SE can
listen to both directions with the factory cable path intact, then take over
forwarding when you wire it inline. Start by confirming the connector and
voltage levels on your machine.

## Parts

| Qty | Part | Purpose |
| --- | --- | --- |
| 1 | Lelit Victoria PL91T | Espresso machine with its original LCC and Gicar boards. |
| 1 | [M5Stack CoreS3 SE](https://docs.m5stack.com/en/core/CoreS3-SE) (ESP32-S3, 16 MiB flash) | Runs the software and provides the touchscreen and Wi-Fi. |
| 1 | Lelit 9600042 spare six-way ribbon cable | Makes a reversible tap or inline harness. Keep the factory cable for restoring the original connection. |
| 1 | Logic level shifter with 3.3 V and 5 V rails and two channels usable in opposite directions | Shifts the Gicar-to-LCC signal on the proxy's input and output sides. |
| 1 set | CoreS3 M-Bus breakout or connector leads, hookup wire, and insulated mounting hardware | Brings out the UART pins and secures the completed harness. |
| 1 | Regulated 5 V USB supply and a data-capable USB-C cable | Powers the controller separately and connects it to the host for the initial firmware install. |
| 1 | FAT32 microSD card | Stores recordings and stages firmware updates. |

### Optional parts

| Qty | Part | Purpose |
| --- | --- | --- |
| 1 | [DFRobot SEN0257](https://wiki.dfrobot.com/sen0257), 5 V, 0–16 bar, G1/4 | Measures brew pressure for traces and pressure-target recipes. |
| 1 | [M5Stack Unit ADC v1.1, U013-V11](https://docs.m5stack.com/en/unit/Unit-ADC_V1.1) and a Port A cable | Reads the analog sensor over I²C. The project uses the ADS1110 at `0x48`. |
| 1 set | Pressure-rated tee, seals, and thread adapters | Adds a sensor branch alongside the factory gauge. Match both the thread standard and size at every joint. |
| 1 | [DimmerLink](https://www.rbdimmer.com/docs/dimmerlink-I2CCommunication) pump dimmer and a 3.3 V logic harness | Provides software-adjustable drive for the vibration pump. Gicar retains on/off switching. |
| 1 | Compatible BOOKOO Bluetooth scale | Adds cup weight and flow, timer synchronization, and weight-based stopping. See the [scale guide](ble-scale.md). |

## 1. Prepare the controller

Install the firmware and private Wi-Fi settings over USB with the machine
disconnected. Follow the [firmware guide](firmware-build.md) for the initial
install and the [bring-up guide](bring-up.md) to open the dashboard. Fit the
microSD card and check that the board starts and serves the dashboard before
connecting the machine harness.

## 2. Build the low-voltage harness

Unplug the Victoria and let it cool before opening it. Keep the controller and
its wiring physically separated from the machine's mains wiring. Confirm the
cable orientation and pin voltages before attaching the controller. On the
reference harness, the red edge is **wire 6**. Count from the opposite edge
for **wire 1**.

| Ribbon wire | Signal | Inline wiring |
| --- | --- | --- |
| 1 | 12 V supply | Straight through between the factory boards. |
| 2 | LCC commands, 3.3 V | LCC TX → CoreS3 GPIO8 (M-Bus 4). CoreS3 GPIO9 (M-Bus 10) → Gicar RX. |
| 3 | Gicar replies, 5 V | Gicar TX → 5 V-to-3.3 V shifter → CoreS3 GPIO10 (M-Bus 2). CoreS3 GPIO17 (M-Bus 16) → 3.3 V-to-5 V shifter → LCC RX. |
| 4 | Common ground | Straight through, with a branch to CoreS3 GND (M-Bus 5) and the shifter. M-Bus 6 is reset. |
| 5 | 3.3 V display supply | Straight through between the factory boards. |
| 6 | 3.3 V processor supply | Straight through between the factory boards. |

The reference harness takes the shifter's 3.3 V and 5 V rails from M-Bus 12
and 28. Power the CoreS3 from its USB supply. The UART assignments and
inverted 9600 baud, 8N1 settings are in [the hardware profile](../firmware/hardware.json).

1. **Listen first.** Leave all six ribbon wires continuous. Tap wire 2 into
   GPIO8 and wire 3 into GPIO10 via the level shifter. Leave both CoreS3 TX
   pins disconnected. Power up and check that both directions show decoded
   traffic in the dashboard.
2. **Connect inline.** With the machine unplugged again, interrupt only wires
   2 and 3 of the spare cable and connect both directions as shown in the
   table. Verify continuity and absence of shorts. Power the CoreS3 before
   starting the Victoria and check that the LCC responds and both UART
   directions are present. Refit the original cable to restore direct
   factory-board communication.

## 3. Add sensors and pump control

- **Pressure.** Plumb the SEN0257 into the rated tee with the machine cold and
  depressurized. Connect its signal to the Unit ADC input with regulated 5 V
  and common ground. Port A uses SDA GPIO2 and SCL GPIO1. Check for leaks,
  verify the zero reading, and compare the reported pressure with a reference
  gauge before using pressure-target recipes. The firmware starts with the
  sensor's nominal 0.5–4.5 V transfer function.
- **Pump drive.** Have a qualified technician fit the mains-side dimmer in an
  insulated enclosure. Power its logic from 3.3 V with common ground. The
  default UART interface uses GPIO1 for CoreS3 TX and GPIO2 for RX at 115200
  baud, 8N1. UART occupies Port A while selected. To use the Unit ADC and
  dimmer together, configure DimmerLink for I²C at `0x50` and use GPIO2 for
  SDA and GPIO1 for SCL with pull-ups to 3.3 V. Verify readback and commission
  pump flow before enabling flow or pressure targets. See the [interface and calibration notes](native-transport-build.md#pump-dimmerlink-connection).
- **Cup output.** Pair the BOOKOO scale from the dashboard or controller and
  verify live grams and flow with an empty cup before enabling a yield stop.
  The [scale guide](ble-scale.md) describes the supported measurements and timer.
