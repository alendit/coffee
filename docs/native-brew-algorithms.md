# Native brew PID

The [brew task](../firmware/native_transport/brew_runtime.c) owns the
[PID](../firmware/native_transport/brew_pid.c), its working state and the
heater lease. The firmware links the PID into the application. Changing the
calculation requires a [firmware build](firmware-build.md) and update. The
controller ignores any old algorithm files on the SD card.

## Configuration and activation

[BrewTemperatureService](../firmware/brew_temperature_lifecycle.py) reads
saved settings and sends the brew, steam and preheat parameters to the task.
Each command copies six floats into native storage. The
[binding](../firmware/native_transport/coffee_uart_brew_api.inc.h) checks
the packet length, finite values and ranges before submitting it.

The task accepts configuration at the start of a cycle. It rejects arming
before the first brew configuration. The service reports `configured` once
all three configurations succeed. It arms the brew path with a fresh control
session even when the temperature overrides are disabled. `armed` describes
that session and `active` reports heater engagement.

Saving new tuning parameters resets the PID history and preserves the
session. Disarming releases the outputs and retains configuration. A
MicroPython soft reset revokes the session, releases the outputs and requires
configuration again. A caller that times out leaves its command with the task.
The settings worker retries a busy or unavailable task.

## Execution

The [control cycle](../firmware/native_transport/brew_runtime_cycle.inc.h)
checks input freshness and authority, projects boiler temperature and
supplies feedforward demand. A new sensor timestamp advances the PID.
Between samples the task can adjust feedforward while retaining the last
PID correction. It hands a bounded ON duration and a stable window origin
to the UART control core, which selects the heater bit on outgoing frames.
Python and storage work stay outside this loop.

See [thermal control](native-brew-thermal-control.md) for the model and
[temperature learning](temperature-learning.md) for persisted parameters.

## Verification

Run `python3 -m unittest tools.test_brew_native tools.test_brew_temperature_native`
to check PID traces, configuration, activation, reset, freshness, command
timeouts and session revocation against the host runtime. Device timing and
physical temperature response require separate measurements.
