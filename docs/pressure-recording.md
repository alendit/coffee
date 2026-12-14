# Pressure measurement and shot recording

Native code samples the SEN0257 through the M5Stack Unit ADC v1.1. The pump
controller uses fresh pressure readings, and the recorder stores timestamped
measurements and quality events with each shot.

## Hardware and conversion

The selected hardware is the U013-V11 Unit ADC with an ADS1110 at I2C address
`0x48`. The v1.1 board divides its input by 6.1 before the ADC. The SEN0257
nominal output is 0.5–4.5 V for 0–16 bar, so calibration version 1 uses:

```text
sensor_voltage = adc_voltage × 6.1
raw_pressure_bar = 4 × (sensor_voltage − 0.5 V)
```

The ADC runs single conversions at 15 samples per second. Native code starts a
conversion and reads its result only when the ADS1110 `ST/DRDY` bit confirms a
new result. A repeated or not-yet-ready output is not a sample. The recorded
monotonic timestamp is when the fresh conversion result is read.

Calibration version 3 (2026-11-04) uses 500000 µV as zero. All lower readings
report zero pressure and remain valid samples. The user's analog manometer identifies the old
nominal 10 bar reading (3000000 µV) as 11 bar:

```text
pressure_bar = max(0, 11 × (sensor_voltage_uv − 500000) / 2500000)
```

This is a fixed calibration for this installation. Live acquisition and new
recordings use version 3; stored readings retain their original calibration.
Each sample keeps
the signed ADC code, sensor output voltage in microvolts, raw pressure in
millibar, median-of-three filtered pressure in millibar, sequence, generation,
calibration version, and quality flags. A sample is valid only when the
sensor voltage is at most 4.5 V. An above-range value keeps its
raw evidence, has no filtered value, and breaks the displayed line. Filtering
history resets after a fault or bus transition. Live pressure is fresh for at
most 500 ms; stale or faulted readings are unavailable to the graph and status
indicator.

Port A I2C uses GPIO2 SDA and GPIO1 SCL. The native DimmerLink `PumpDimmerIo`
owns the I2C_NUM_0 master and adds the ADS1110 as a second device on that same
bus. Internal `M5.In_I2C` remains separate. Reads run in the existing pump/Port-A
owner task as nonblocking conversion steps, with short bounded transactions. If
the selected pump interface changes to UART, that owner releases I2C and
pressure status becomes suspended until I2C is selected again.

## Diagnosing a pressure gap

Read `pressure` in `GET /v1/state` or call `workspace.area("pressure").status()`.
The counters `i2c_start_errors` and `i2c_read_errors` count failed transactions
since boot, including retries. The most recent failure remains available as
`last_i2c_operation`, `last_i2c_error_code` and `last_i2c_error_us` after valid
samples resume. Check `sample_fresh` and `quality_flags` for current validity.

For a saved shot, find `reason = "i2c_error"` in `pressure_events`. Each new
fault records the signed ESP-IDF return value in `i2c_error_code` and identifies
the failed transaction in `i2c_operation`.

| Operation | Failed transaction |
| --- | --- |
| `start_conversion` | Writing the one-shot configuration to the ADC |
| `read_conversion` | Reading the three result and status bytes |

Consecutive identical failures produce one gap marker. A change of operation
or error code produces another marker. Subtract the shot's
`start_monotonic_us` from the event's `received_us` to locate it on the graph
in microseconds. The plotted gap spans adjacent recorded averages and can be
longer than the interruption. A `conversion_timeout` has its own reason.
Older faults and missing device handles have no driver result, so their two
diagnostic fields are null.

## Recording and presentation

Pressure sample and quality rows are a separate bounded event stream. They use
native receive time to attach to a shot. The [shot recorder](shot-recording.md#sampling-and-metric-meaning)
averages valid readings during each machine interval. Loss, conversion faults,
bus suspension, and out-of-range readings remain separate quality events.
Recordings that predate pressure capture have an empty pressure event page.
The store adds nullable I²C columns together in a transaction. The previous
schema 24 firmware can still read and append shots after a rollback.

Use `GET /v1/shots/<id>/pressure-events?offset=0&limit=16` to read up to
16 events per page. Follow `next_offset` until `eof` is true. The full
recording response includes the same events in `pressure_events`.
The browser and CoreS3 use a 0–12 bar display
axis. The stored sensor values keep the full 0–16 bar measurement range; values
above 12 bar can reach the graph boundary but are not rewritten as 12 bar.

The Unit ADC v1.1 specification and ADS1110 conversion behavior are documented
by [M5Stack](https://docs.m5stack.com/en/unit/Unit-ADC_V1.1) and the
[TI ADS1110 datasheet](https://www.ti.com/lit/ds/symlink/ads1110.pdf).
