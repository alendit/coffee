# Lelit Victoria LCC Proxy — System Specification v0.1

**Target:** Lelit Victoria PL91T, retaining the original LCC and Gicar electronics, with an M5Stack CoreS3 SE as the proxy and additional controller.

**Status:** Development specification. The actual Victoria cable pinout, electrical levels, protocol fields and failure behaviour still need validation.

**Development and interface design:** [Federated workspaces](federated-workspaces.md)
defines the separate connection and code-mode protocols, direct network
connectivity, and shared browser workspace for user-agent cooperation.

## 1. Objective

Build a **reversible, bidirectional proxy between the LCC and Gicar power/I/O board**. Initially, the proxy records and forwards communication unchanged. Subsequent milestones progressively introduce command modification, pump modulation, pressure regulation and user-interface integration.

The original temperature probe, factory power electronics, mechanical protections and LCC remain in use. Additional hardware is introduced only where the existing interfaces cannot provide the required function.

The baseline deliberately excludes an external watchdog and automatic relay bypass. **Pass-through means software forwarding, not a physical bypass.** Restoring the original electrical connection means powering down and reinstalling the untouched original cable.

**Scope boundary:** The proxy wraps the **LCC–Gicar communication interface**, not automatically every circuit inside the LCC. Access to local buttons and the original display must be established separately.

---

## 2. Architecture

### Communication path

```text
                        CoreS3 SE
                  ????????????????????????
LCC TX ???????????? UART_LCC.RX           ?
                  ?             forward  ?
Gicar RX ?????????? UART_GICAR.TX         ?
                  ?                      ?
Gicar TX ?????????? UART_GICAR.RX         ?
                  ?             forward  ?
LCC RX ???????????? UART_LCC.TX           ?
                  ?                      ?
                  ? capture / decode     ?
                  ? control policies     ?
                  ? touchscreen / web UI ?
                  ????????????????????????
```

Each UART is named after the device it faces:

```text
UART_LCC.RX   ? UART_GICAR.TX
UART_GICAR.RX ? UART_LCC.TX
```

Only the two verified data conductors are interrupted. Every non-data conductor remains connected **one-to-one**, including separate supply rails. Their functions must be verified before wiring.

The Bianca reverse-engineering project and Grace telemetry project are starting references, **not authoritative Victoria wiring or protocol specifications**. [GitHub](https://github.com/magnusnordlander/lelit-bianca-protocol)

### Hardware baseline

| Function | Planned implementation | Qualification |
|---|---|---|
| Controller and additional UI | **CoreS3 SE** | Mounted externally |
| Machine connection | Modified spare **Lelit 9600042** cable | Original cable retained for rollback |
| UART interface | Appropriate signal conditioning | Determined by measured levels, polarity and isolation |
| Controller power | Separate regulated **5 V** initially | No assumption of spare capacity on the LCC supply |
| GPIO access | Rear M5-Bus, optionally Bottom3 | M123 compatibility is not a dependency |
| Pump modulation | **RBDimmer with DimmerLink over UART2 (115200 8N1)** | Must be validated with the actual pump |
| Pressure measurement | **SEN0257 + U013-V11 ADC** | Installation and measurement-chain validation required |
| I?C distribution | **U006 hub**, where useful | Shared bus, not additional independent GPIOs |

The proposed controller pin assignment is:

| Interface | CoreS3 GPIOs |
|---|---|
| UART facing LCC | RX **G8**, TX **G9** |
| UART facing Gicar | RX **G18**, TX **G17** |
| External I?C | SDA **G2**, SCL **G1** |

The SE’s onboard Grove connector is Port A. The other pairs are accessible through the M5-Bus or as Grove connectors through Bottom3. These are **controller-side assignments**, not Lelit cable pin numbers. [M5Stack Docs](https://docs.m5stack.com/en/core/M5CoreS3%20SE)

DimmerLink can perform zero-cross detection and triac firing internally. The active controller connection is its existing UART2 link. The current wiring has no external I?C pull-ups, so I?C is not active. Any future I?C connection also requires DimmerLink VCC to match the CoreS3 3.3 V logic and common ground. The U006 connects its ports in parallel; it does not add UARTs or independent GPIOs. [RBDIMMER](https://www.rbdimmer.com/dimmerlink)

### Temperature, pump and pressure paths

**Temperature:** Keep the existing probe connected to Gicar and obtain its measurement from the serial stream. No additional temperature probe or temperature ADC is planned.

**Pump:** Keep the existing pump and switched supply path. Gicar controls pump enable; the additional dimmer controls pump drive. The existing manual dimmer must not remain an undocumented variable in series with the new controller.

**Pressure:** Add a sensor branch at the existing manometer connection, preserving the original gauge and capillary. The precise tee, sealing arrangement and thermal placement remain installation decisions—not a confirmed universal fitting kit.

The selected pressure-sensor candidate has a 0–16-bar range and 0.5–4.5-V output at 5-V supply. Its temperature limit is 85°C; the ADC module’s ambient specification is 0–40°C. These limits constrain placement. [DFRobot Wiki](https://wiki.dfrobot.com/sen0257)

---

## 3. Common software requirements

### Separate transport, observation and control

```text
UART ingress
    ?
    ?
Transport / validated frame transformation
    ?
    ?????????????????????????????? UART egress
    ?
    ???? bounded capture queue
              ?
              ?
       decoder / state model
              ?
              ???? history / UI / export
              ?
              ???? control policy
                         ?
                         ?
                   output intent
                         ?
                         ?
                  safety arbitration
```

**Forwarding must never wait for the display, network, logging, storage or successful decoding.**

Maintain separate representations of:

- **Original requests:** what the LCC or Gicar sent.
- **Effective commands:** what the proxy actually transmitted.
- **Physical observations:** what a sensor or verified status signal reports.

A transmitted heater command is not proof of heater energization. Unknown values remain `unknown`, rather than becoming plausible defaults.

For each actuator, arbitration priority is **fault/stop handling ? explicitly authorized controller ? native request**. Only one normal controller owns an actuator at a time.

### Operating modes

| Mode | Behaviour |
|---|---|
| `PASS_THROUGH` | Forward without intentional modification |
| `SHADOW` | Forward unchanged while calculating proposed modifications |
| `OVERRIDE` | Apply explicitly enabled transformations and control policies |
| `FAULT_LATCHED` | Inhibit new actuation, attempt the validated stop sequence, require recovery |

Overrides must have explicit scope, limits and expiry. Interactive overrides use a short lease; autonomous profiles have bounded local execution times.

A reboot must not silently restore an active override or resume a shot. Switching back to pass-through is a controlled handover, **not necessarily a stop**: the LCC could still be requesting heat or pumping.

### Observability

Every captured exchange should retain incoming and outgoing bytes, their association, direction, timestamps, transport errors, decode status and any transformation applied. Logs also carry firmware, decoder and configuration versions.

Once available, add temperature, pressure, pump drive, controller terms, button events, ownership transitions and faults.

Use a monotonic clock for timing. Distinguish receive, queue and transmit-completion timestamps where available; software timestamps must not be presented as exact wire-edge timestamps.

A bounded logger may drop records under overload, but must expose that loss and must not block forwarding.

**Runtime direction (updated 2026-10-11):** MicroPython on the CoreS3, with
interactive development organised through [federated workspaces](federated-workspaces.md).
This supersedes the original C++/ESP-IDF application proposal. The concrete
firmware distribution and any native transport support remain undecided; the
requirement that forwarding never wait for evaluation, UI, logging, or networking
still applies and needs validation. Keep parsers and control policies testable
against captured sessions, and pin firmware and dependency versions. No firmware
implementation or timing acceptance is implied by this runtime choice.

---

# M1 — Pure capturing, forwarding and observability

## Goal

Establish a transparent proxy and a trustworthy recording/analysis workflow **without intentionally changing machine behaviour**.

## Required functionality

**Electrical characterization comes first.** Produce a verified cable map covering connector orientation, continuity, supply rails, data directions, signal voltage and polarity. Establish the electrical isolation arrangement before connecting USB-referenced development hardware.

Begin with receive-only capture. Enable active forwarding after the interface is verified.

The forwarding path must preserve received byte order without depending on understanding the protocol. The decoder operates alongside it. Unknown frames must not stop communication.

Characterize baud rate, framing, message boundaries, request/response timing, integrity fields and timeout behaviour. Do not assume the Grace sketch’s framing or temperature conversion is definitive.

Capture representative sessions covering startup, warm idle, heater cycling, brewing, steam, hot water, transitions and button actions. Associate observed changes with candidate field meanings and confidence levels.

The CoreS3 and browser interfaces should expose raw traffic, decoded trends, original commands, traffic rates, forwarding latency, errors, stale values and capture-drop counters. Export sessions in a versioned replayable format, with convenient NDJSON/CSV views.

## Exit criteria

M1 is complete when:

1. The verified wiring and electrical configuration are documented.
2. A representative capture corpus exists.
3. A **two-hour supervised normal-operation run** demonstrates no proxy-attributable byte loss, corruption, duplication or reordering.
4. Forwarding still works during network loss, logging/storage failure and UI load.
5. Measured latency remains within an explicitly documented budget derived from actual peer timing.

The run must include brew, steam and hot-water operation, not just idle traffic.

**Deliverables:** reproducible firmware build, capture files, initial protocol description, decoder/replay tooling and rollback instructions.

Replay into live actuator hardware is disabled by default.

---

# M2 — Updating the signal

## Goal

Modify selected, validated protocol fields while preserving the surrounding exchange.

The first useful control application is **replacing the heater decision without replacing the original temperature probe or Gicar power electronics**.

## Required functionality

Introduce a versioned codec and allowlisted transformation engine. Each modification identifies its direction, frame type, field/mask, permitted values and applicability conditions.

Preserve unrelated and unknown bits. Recompute checksums or other integrity fields according to the verified protocol.

Support transformation in both directions architecturally, but initially allow live changes only to established actuator fields. **Real temperature, water state and faults remain truthful during normal operation.** Synthetic sensor data belongs in explicitly labelled simulation or bench sessions.

The implementation progression is:

```text
Shadow calculations
        ?
Heater inhibit
        ?
Bounded supervised heater override
        ?
Own temperature controller
```

Heater, pump enable and valve have independent ownership. Taking control of heating must not implicitly take over the pump or valve.

For temperature regulation, expose a proxy setpoint and calculate heating requests from fresh decoded temperature. Apply them through the validated heater-command field, respecting native command cadence and output behaviour.

Do not assume the LCC’s internal target is remotely writable. The CoreS3 displays the actual active proxy target; the original LCC continues receiving truthful measurements.

Initially restrict custom temperature regulation to validated brew mode. Steam, refill and hot-water transitions require explicit handling before overrides are permitted there.

## Exit criteria

Pass-through remains byte-identical in regression tests. Fixture tests prove that edits change only approved fields and integrity bytes.

Demonstrate heater inhibit, bounded override, shadow-versus-active comparison and a supervised setpoint test. Characterize the extra latency introduced by full-frame buffering.

Stale temperature, unresolved machine mode or missing prerequisites must inhibit custom heating. Override expiry and ownership handover must not produce unintended reactivation.

**Deliverable:** auditable signal modification and temperature-control logic that can be tested against recorded sessions without running the machine.

---

# M3 — Flow control

## Goal

Replace manual dimmer adjustment with **repeatable pump-drive profiles**, including ramps, holds, pauses and timed preinfusion.

## Scope distinction

With the hardware discussed, this milestone provides **open-loop pump modulation**, not measured flow regulation.

```text
pump_drive = 0.40
```

means a defined dimmer command. It does **not** mean 40% electrical power, 40% flow or a known number of millilitres per second.

True flow-setpoint control requires a flow measurement or a validated estimator. A scale measures beverage mass flow, which is not automatically the same as the pump’s volumetric flow.

## Required functionality

Integrate one validated dimmer implementation behind a narrow interface:

```text
enable / disable
set normalized drive
read health
stop
```

The application must not depend directly on dimmer-specific registers.

The selected candidate is DimmerLink over UART2, which performs firing timing internally. Its suitability for this actual pump remains an M3 commissioning requirement. [RBDIMMER](https://www.rbdimmer.com/dimmerlink)

Profiles execute locally against monotonic time. Each phase has a bounded duration, target drive or ramp, permitted pump/valve state and termination condition.

Initially permit attenuation only during an authorized native brew session. Independent pump-enable timing requires the corresponding M2 command mapping and a validated brew-session state.

Keep factory steam, hot-water and refill behaviour native unless explicitly implemented. Profile cancellation and blocking machine conditions take priority over progression.

The manual dimmer must be removed from the control path or fixed/bypassed in a documented, electrically appropriate way.

## Exit criteria

Characterize startup, usable drive range, repeatability under defined hydraulic loads, Gicar switching, dimmer reset and communication loss.

Repeated profiles must produce the intended command timeline and obey duration and drive limits. Logs distinguish requested drive, transmitted drive and independently measured outcomes.

Loss of the UI or network must not leave an indefinitely running profile. The local deadline remains authoritative.

**Deliverable:** programmable extraction actuation. Measured-flow claims require the additional measurement/estimation path and its own validation.

---

# M4 — Pressure control

## Goal

Use pressure feedback to regulate pump drive and execute pressure-versus-time profiles.

## Required functionality

Install and validate the pressure branch while retaining the factory gauge and mechanical pressure protection. Verify the entire branch’s pressure, temperature and wetted-material suitability, including steam operation and heat soak.

Implement the measurement chain:

```text
ADC counts
    ?
sensor output voltage
    ?
calibrated pressure
    ?
filtered control measurement
```

For the SEN0257’s nominal transfer function:

```text
pressure_bar = 16 ? (sensor_output_volts ? 0.5) / 4.0
```

This refers to voltage at the sensor output, **not the ADC chip’s internally divided input**. The actual ADC scaling and calibration must be applied first. [DFRobot Wiki](https://wiki.dfrobot.com/sen0257)

Record raw counts, voltage, raw pressure, filtered pressure, sample age and calibration version. Out-of-range values are faults, not silently clamped normal readings.

Verify the delivered U013-V11’s converter and conversion timing. Its manufacturer page contains inconsistent converter/rate entries, so software must not assume every advertised rate/resolution combination is valid. [M5Stack Docs](https://docs.m5stack.com/en/unit/Unit-ADC_V1.1)

Implement PI/PID control with saturation, anti-windup, drive-rate limits, controlled startup and explicit handover between open-loop and pressure control.

An initial design target is **20–50 control updates per second**, selected after measuring fresh-sample rate and total delay. Repeated reads of one conversion do not count as fresh feedback.

Filter pump ripple without hiding sustained excess pressure. The regulated quantity is pressure at the installed tap; do not describe it as direct puck pressure under every operating condition.

Only one normal controller owns pump drive: M3 open-loop or M4 closed-loop. Operator abort and overpressure handling have higher priority.

## Exit criteria

Demonstrate calibration, stable pressure tracking, ramp following and repeatability on defined, reachable hydraulic loads.

Before testing, declare numerical bounds for steady-state error, overshoot, settling and maximum pressure. Preserve the limits and results with each test session.

Sensor disconnect, stale samples, ADC/I?C failure, out-of-range signals and unattainable targets must trigger the specified bounded fault response rather than maximum drive.

**Deliverable:** closed-loop pressure profiling with observable controller behaviour and demonstrated interaction with temperature control.

---

# M5 — Button control

## Goal

Observe, inject and remap physical user actions while retaining understandable local operation and a reliable stop action.

## Required functionality

Treat these as distinct input classes:

| Input class | Required investigation |
|---|---|
| Machine-function buttons connected through Gicar | Whether their state crosses the proxy and can be modified |
| LCC-local `+` / `?` buttons | Whether they are merely reported or actually controllable through the bus |
| CoreS3 touchscreen actions | Directly owned by our firmware |

**Observability does not imply controllability.** A local button may appear in an outgoing status field even though changing that report cannot simulate a press inside the LCC. The Bianca reference contains an example of outgoing LCC button information; Victoria semantics must be established independently. [GitHub](https://github.com/magnusnordlander/lelit-bianca-protocol)

For bus-controllable inputs, introduce events for press, release, duration and relevant repeat/long-press behaviour. Preserve physical-versus-synthetic provenance.

Implement bounded injection, deduplication and automatic release. A consumed input must not also cause an unintended native action.

A useful first workflow is **native brew button ? selected profile**, with the native stop action aborting that profile. Remote commands must not suppress the local stop path.

LCC-local buttons that cannot be driven through the protocol require a separate hardware extension. Their emulation must not be presented as firmware-only.

## Exit criteria

Produce an **observe/inject/remap capability matrix** for every button.

Test taps, holds, repeats, simultaneous actions, duplicate requests, restart and stuck-input scenarios. Every synthetic press has a bounded release.

Demonstrate a useful integrated workflow without double execution, loss of local stopping or misleading factory state.

**Deliverable:** a verified input-control layer, with unsupported controls explicitly marked unavailable.

---

# M6 — Factory LCD/OLED control, aspirational

## Goal

Reuse the original LCC display for custom information or interaction, without making earlier milestones depend on it.

The **CoreS3 touchscreen is already part of M1**; this milestone concerns the factory display.

## Required investigation

First determine what useful display behaviour can be produced through verified protocol semantics. Distinguish influencing existing native screens from arbitrary text or graphics.

Do not falsify temperature or suppress faults merely to make the display show custom values.

If rendering is local to the LCC, investigate the display controller, interface, initialization, power sequencing and bus ownership. Direct display interception or replacement is additional hardware—not an automatic capability of the six-wire proxy.

Possible outcomes are limited integration with native screens, read-only reconstruction of display state, or genuine custom rendering. Report which was actually achieved.

## Exit criteria

A feasibility report is a valid initial deliverable.

A working implementation must retain readable fault/state information, support recovery to factory operation and introduce no material regression in control timing. Arbitrary rendering requires managed display-bus ownership, not two controllers driving the same interface.

**M6 is not a release dependency for M1–M5.**

---

## 4. Failure handling and commissioning gates

**This architecture has no automatic physical fallback.** A stopped CoreS3 can interrupt communication. The Bianca project reports retention of the last output state after communication loss; the Victoria’s equivalent behaviour remains a commissioning question. [GitHub](https://github.com/magnusnordlander/lelit-bianca-protocol)

A software abort must request the validated heater/pump-off and valve-safe sequence. The correct valve state and sequencing must be established from the machine, not assumed from an all-zero packet.

While a validated link remains usable, fault handling must **continue inhibiting conflicting actuator-on commands**. Sending OFF once and then forwarding the next native ON request is not a latched stop.

Built-in watchdogs and task timeouts are useful, but do not guarantee shutdown after complete controller failure. Existing independent thermal protection remains untouched and is not treated as normal recovery.

The following are release gates:

- Verified electrical interface, power sequencing and isolation.
- Characterized Gicar and dimmer behaviour on reset and communication loss.
- Configured, tested limits for temperature, pressure, sample age, drive and duration.
- Controlled ownership handover and recovery without automatic shot resumption.
- No live reflashing, debugger halt or actuator replay while unsafe continued heating/pumping is possible.

The machine’s physical power control remains the recovery mechanism when communications cannot guarantee cessation. The specification does not claim unattended or single-fault-safe appliance operation.

## 5. Project deliverables

Maintain a versioned hardware profile, verified wiring record, protocol description, capture fixtures, reproducible firmware build, host-side tests, calibration records and milestone acceptance results.

The intended progression is:

**M1 establishes evidence ? M2 controls validated outputs ? M3 modulates the pump ? M4 closes the pressure loop ? M5 integrates physical interaction ? M6 optionally integrates the factory display.**