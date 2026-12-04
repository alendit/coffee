# Lelit Victoria proxy project overview

This project adds a small touchscreen computer, the **M5Stack CoreS3 SE**, to a **Lelit Victoria PL91T**. It records machine messages and shows how temperature, heating requests and pressure change during brewing. The same connection provides a way to replace the factory heating decisions with custom control. A staged recipe can use measured brew pressure or calibrated inlet flow as its pump target. See the [shot definition and supported imports](staged-recipes.md).

The original display, temperature probe, pump and protective devices remain in use. A modified spare cable connects the CoreS3; the original cable is retained to restore the factory setup.

## Where the proxy fits

Lelit divides control between two boards. The **LCC (LELIT Control Center)** runs the display, settings and heating decisions. The **Gicar board** reads sensors and switches the heater, pump and other outputs. Their six-wire cable carries messages in opposite directions on two wires, and power and ground on the other four.

A **proxy** sits between two communicating devices. Here, the CoreS3 receives each message, records a copy and forwards it, providing access to the existing temperature readings and heating commands.

```mermaid
flowchart LR
    L["LCC<br/>Display, settings and heating decisions"]
    P["CoreS3 proxy<br/>Records and forwards messages"]
    G["Gicar board<br/>Sensor readings and power switching"]
    L -->|Wire 2: commands| P
    P -->|Wire 2: commands| G
    G -->|Wire 3: readings| P
    P -->|Wire 3: readings| L
    L ---|Wires 1, 4, 5, 6: power and ground stay connected| G
```

In this setup, the CoreS3 replaces the factory cable's two direct message paths. Community work on [Bianca](https://github.com/magnusnordlander/lelit-bianca-protocol) and [Elizabeth](https://github.com/4ndrey/lelit-elizabeth-protocol) documents the same cable layout; the message meanings differ between models.

## Parts

### Minimal setup for proxying and recording

| Part | What it does |
| --- | --- |
| **M5Stack CoreS3 SE** | Forwards messages and provides the screen and Wi-Fi dashboard. |
| **Lelit 9600042 spare six-way cable** | The cable to modify, leaving the original intact. |
| **3.3 V / 5 V signal voltage converter**, often sold as a logic level shifter | Connects the Gicar's higher-voltage signals to the CoreS3's 3.3 V pins. |
| **Breadboard set, jumper wires and leads for the CoreS3 rear connector** | Makes the prototype connections and exposes the required pins. |
| **microSD card** | Stores message recordings. |
| **Separate regulated 5 V / USB power supply** | Powers the CoreS3 independently of the machine's supply. |

### Pressure measurement and pump hardware

| Part | What it adds |
| --- | --- |
| **[DFRobot SEN0257](https://wiki.dfrobot.com/sen0257) pressure sensor** | Measures 0-16 bar and represents the pressure as an output voltage. |
| **[M5Stack Unit ADC v1.1, U013-V11](https://docs.m5stack.com/en/unit/Unit-ADC_V1.1), ADS1110** | Reads the sensor output through Port A I2C at address `0x48`. The board's 6.1 divider is included in the nominal sensor conversion. |
| **[Standard RBDimmer module](https://www.rbdimmer.com/shop/ac-dimmer-module-4a-1-channel-33v5v-logic-ac-400v-4a-6)** | Optional pump-drive hardware for the direct wiring described below. |
| **Pressure-rated tee, seals and any required thread adapters** | Adds a sensor branch while retaining the factory pressure gauge. |

The SEN0257 has a **G1/4 connection**; a sensor with the tee's matching **1/8-inch thread** would fit directly. Match the thread standard as well as the size. Fittings and sensor placement must suit the machine's pressure and temperature. Calibration version 1 uses the nominal 0.5–4.5 V to 0–16 bar transfer and remains uncommissioned.

## Wiring

The red edge wire is **wire 6**; wire 1 is at the opposite edge of the ribbon cable. These numbers identify positions on the Lelit connector. **GPIO** numbers identify programmable pins on the CoreS3.

| Cable wire | Purpose | Connection in the proxy setup |
| --- | --- | --- |
| **1** | 12 V display supply | Straight through from Gicar to LCC. |
| **2** | LCC commands, 3.3 V signal | LCC → GPIO8; GPIO9 → Gicar. |
| **3** | Gicar readings, 5 V signal | Gicar → voltage converter → GPIO10;<br/>GPIO17 → voltage converter → LCC. |
| **4** | Ground, the shared signal reference | Straight through, with a ground branch to the CoreS3 and voltage converter. |
| **5** | 3.3 V display supply | Straight through from Gicar to LCC. |
| **6**, red | 3.3 V LCC processor supply | Straight through from Gicar to LCC. |

For both setups, keep wire **4** connected between the two boards and branch an extra wire from it to a **CoreS3 ground pin**. Connect the voltage converter's ground to the same point.

**Listening, or sniffing:** leave wires **2 and 3** connected between LCC and Gicar and attach only the receive connections: GPIO8 for LCC commands and GPIO10 through the converter for Gicar readings. The CoreS3 reads both streams; its sending pins remain inputs so it cannot transmit.

**Proxying:** interrupt wires **2 and 3** in the spare cable and connect both halves as shown in the table. Wires **1, 4, 5 and 6** stay connected one-to-one. Confirm plug orientation and signal voltages before connecting. The proxy needs power to forward messages; reinstalling the original cable restores the direct connection. Assignments are stored in [the hardware configuration](../firmware/hardware.json).

### Current CoreS3 M-Bus breadboard hookup

Use the CoreS3 inner/even M-Bus row. On the breadboard, row 60 receives +5 V
from M-Bus28 and row 52 receives +3.3 V from M-Bus12. Common signal ground is
only M-Bus5 (odd pin) at row 49; the paired even M-Bus6 reset pin is physically
absent and disconnected.

| Breadboard row | M-Bus pin / CoreS3 signal | Connection |
| --- | --- | --- |
| 47 | M-Bus2 / GPIO10 RX | Gicar TX through a 5 V-to-3.3 V level shifter. |
| 48 | M-Bus4 / GPIO8 RX | LCC TX directly. |
| 49 | M-Bus5 / GND | The sole common-ground connection. |
| 50 | M-Bus8 / GPIO5 | Reserved for a future built-in ADC input; the pressure sensor currently uses the external Unit ADC on Port A. |
| 51 | M-Bus10 / GPIO9 TX | Direct to Gicar RX. |
| 52 | M-Bus12 / +3.3 V | Breadboard 3.3 V rail. |
| 54 | M-Bus16 / GPIO17 TX | Through a 3.3 V-to-5 V level shifter to LCC RX. |
| 60 | M-Bus28 / +5 V | Breadboard 5 V rail. |

The machine proxy profile is LCC UART0 RX8/TX17 and Gicar UART1 RX10/TX9; its
`external_i2c` bridge feature remains disabled. The native DimmerLink I2C
selection and Unit ADC share Port A's I2C_NUM_0 bus, SDA GPIO2/SCL GPIO1. UART2
uses TX GPIO1/RX GPIO2. Internal
`M5.In_I2C` remains separate. Pressure status is suspended while UART owns those
Port A pins.

The SEN0257 output feeds the Unit ADC v1.1. Native
code records fresh timestamped measurements, faults and shot pressure traces.
The staged brew controller uses fresh pressure for targets and limits. The
nominal sensor calibration still requires commissioning.

The RBDimmer connects directly to two additional CoreS3 pins. Its **zero-cross signal** marks when the supply voltage passes through zero. The CoreS3 then times a pulse on **DIM**, the control input, to adjust the power reaching the pump. Gicar retains pump on/off control and the dimmer adjusts power while it is enabled. Any existing manual dimmer needs a defined bypass or fixed arrangement.

## How the software is organised

```mermaid
flowchart TB
    M["LCC and Gicar"]
    subgraph C["CoreS3"]
        F["C/C++<br/>Forwarding, recordings and screen"]
        PY["MicroPython<br/>Settings and code access"]
        F <-->|Readings and commands| PY
    end
    M <-->|Machine messages| F
    B["Browser<br/>Live graphs and shot comparisons"]
    A["AI assistant"]
    PY <-->|Local Wi-Fi| B
    A <-->|Python code| PY
    A <-->|JavaScript code| B
```

Fast **C/C++** code forwards messages independently of screen updates, networking and analysis. **MicroPython**, a version of Python for small controllers, handles settings, network access and interactive code. Recording can drop and count observations under load while forwarding continues.

The CoreS3 records messages and updates its screen. A browser on the same network displays graphs and compares recorded shots, running heavy calculations separately from page updates. Pressure comes from the separate SEN0257/Unit ADC measurement path. Temperature is estimated from the machine's sensor messages; heating graphs show the LCC's requests, not measured heater power. The saved target is a display and analysis reference; the LCC still decides when to heat.

Software updates can be installed over Wi-Fi. A separate recovery program restores the previous version if an update fails to start correctly.

## Working with an AI assistant

An **MCP (Model Context Protocol) connector** lets an AI assistant use the controller and browser as tools. Each offers a shared **workspace**: a place to run code and inspect project data. The assistant uses Python on the controller and JavaScript in the browser.

For example, it can compare temperature drops across shots and display the results without changing the shot the operator selected. If a reply is lost, it can check whether the request finished instead of automatically sending it again.

## Starting a rebuild

Follow the [build instructions](firmware-build.md) to install this repository's CoreS3 software, and the [connection guide](bring-up.md) for Wi-Fi and agent access. Start with readable recordings in the listening setup, then connect both forwarding directions. The sensor and pump require physical commissioning to establish achievable tracking. See [pressure recording](pressure-recording.md) and the [recipe validation plan](recipe-profiles-plan.md#release-and-device-acceptance).
