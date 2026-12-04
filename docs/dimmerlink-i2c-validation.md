# Historical DimmerLink I2C commissioning investigation, 2026-10-30

> Historical evidence only. During this 2026-10-30 investigation, the native
> pump owner was UART-only and did not probe or control DimmerLink over I2C.
> The external I2C pull-ups had not yet been installed. The 2026-11-02 source
> now supports a persisted UART/I2C selection; this historical record does not
> verify the new code on hardware. The user later confirmed that external
> pull-ups are now present.
>
> For the active UART wiring, power DimmerLink VCC from 3.3 V and connect
> grounds. Do not connect VCC to the CoreS3 Port A 5 V rail: DimmerLink logic
> levels follow VCC, so 5 V VCC would put 5 V logic on 3.3 V GPIO. See the
> [vendor voltage guidance](https://www.rbdimmer.com/docs/dimmerlink-tasmota-xdrv-build)
> and [voltage-mismatch FAQ](https://www.rbdimmer.com/blog/faq-9/dimmerlink-not-detected-on-i2c-uart-mode-default-issue-32).
> Current owner behavior is documented in
> [native transport build notes](native-transport-build.md#pump-dimmerlink-connection).
>
> Wiring correction, 2026-11-03: standard Port A uses DimmerLink TX/SDA to
> GPIO2 and RX/SCL to GPIO1. UART2 therefore uses TX GPIO1 and RX GPIO2. The
> pin orientations recorded below describe the earlier rewiring experiments;
> use the current mapping from the native transport notes for present wiring.

Source change: `85a8a06c8eebce0650ac8f59164552bc423fd857`.
Build source: `cda12600c0b90c9f9c861106a833ef6a6a3e232f`.
Firmware version: `20261030094024`.
Release: `6199cb6611cd1e8766272d984b5c2fd923275d72fe6fdae2f18916cc381b3ca1`.
Main SHA-256: `18bc55a6cbb7a79cb7418fcf9e8cdfe8eab7232945c88429069332e5e9d1916c`.

Focused native protocol/power witnesses and native-header staging test pass.
Main and recovery builds completed; main occupies 9,966,656 of 10,027,008 bytes.
The bundle is in `/private/tmp/coffee-uart-build-20261029/artifact-pump-i2c`.
Build log: `/private/tmp/coffee-i2c-build.log`.

## Deployment checkpoint at 08:48 UTC

The prior firmware `20261030000246`, release `97fea5e9...`, was confirmed
GOOD at journal generation 136. The coffee-machine Shelly was already off
and remained off. Upload admission returned HTTP 503, `ota_upload_rejected`,
before receiving or activating the candidate. The native receive path requires
a 16 KiB internal DMA allocation; live largest free internal block was 12,800
bytes. Its generic failure message did not expose that admission failure.

One normal `machine.reset()` was submitted as request
`host-7eddbd584bae4258970bea82a96227b7:1` to recover contiguous memory.
The initial health probe incorrectly reported no new runtime within 150 seconds:
the OTA client truncated the 9,147-byte health JSON at 8 KiB. A full read confirmed
runtime `0200000000a1-13347`, storage ready, GOOD journal and largest internal block
30,720 bytes. No physical reconnection was needed. The client now accepts up to
64 KiB and explicitly reports oversized responses; a regression witness covers
both cases. Do not replay the reset or claim I2C commissioning before deployment.

## Deployed checkpoint

OTA upload and one activation completed successfully. Passive observation
reported `confirmed_candidate`. Live firmware/release match the candidate above,
runtime is `0200000000a1-33898`, journal is GOOD at generation 140, slot 1.
Storage is ready with zero storage errors. Evidence:
`.local/deployments/20261030094024/{boot-observation,post-ota}.json`.

DimmerLink has not responded: native boot reports `uart_get_no_fresh_reply`,
interface unknown. BUS_EN remains false; valid battery/VBUS/TS diagnostics show
no battery, USB present and TS about 2.846 V. A supported external-output
disable, one-second wait and enable left BUS_EN false. This is a latch/ADC
observation, not a measurement of DimmerLink VCC.

With the native worker idle, no active shot and its port drivers released,
temporary UART GET checks on both GPIO1/2 orientations returned no bytes.
Temporary SoftI2C reads of address 0x50 status register on both orientations
returned ENODEV; pins were returned to input afterwards. No EEPROM mode write
was sent without a valid reply. DimmerLink VCC-to-GND measurement is requested
to distinguish supply from wiring/module failure. I2C mode commissioning and
physical pump acceptance remain unconfirmed. The machine stayed off; no pump
or valve command was issued.

Follow-up for OTA diagnostics: report the native receive-admission reason
(especially failed DMA allocation), preserving the CLI's exclusion of raw
response bodies and credentials. This would avoid manual source inspection
after a generic HTTP 503.

## Powered relay tests and physical acceptance

The user authorized three-second pump-relay tests with the valve closed.
The first test produced output frame `80 00 17 00 17` while active and
`80 00 07 00 07` afterwards: pump bit set then cleared, valve bit clear.
The user reported that the physical pump remained off. Wire commands therefore
must not be described as successful physical pump operation.

DimmerLink emitted calibration output identifying 50 Hz and UART readiness
while the relay was on. A subsequent explicit test on runtime
`0200000000a1-13000` received UART readiness at 678 ms, submitted binary SET 40%
then GET, and received neither ACK nor level reply before relay expiry.
The pump owner's desired generation stayed 3 and its power diagnostic sample
stayed 14,413,384 us: it remained idle and did not reconfigure the port during
the diagnostic. Evidence is in the local deployment's
`relay-three-seconds.json` and `manual40-relay-test.json`.

During these October 30/November 2 tests, the receive path DimmerLink TX/SDA to
GPIO1 worked and the GPIO2-to-RX/SCL path remained suspect; no successful mode
write or applied 40% level had been established. Those observations predate the
user's November 3 wiring correction. Current standard Port A uses TX/SDA on
GPIO2 and RX/SCL on GPIO1; the native transport notes describe that mapping.

The vendor's [detailed startup guide](https://www.rbdimmer.com/docs/dimmerlink-getting-started)
says command execution waits for AC calibration, in contrast to its quick-start
claim of commands working without AC. Startup-only failed GET probes before
switched AC is supplied do not establish a broken connection. The explicit
post-readiness SET/GET test above avoids that ambiguity. Commissioning through
the native shot worker may need a bounded startup retry, since its first
200 ms exchange can expire before calibration completes.

## Comparison with the acknowledged October 29 UART test

The original session records a successful SET acknowledgement `00` and GET
readback `00 64` before the three-second relay claim on October 29, runtime
`0200000000a1-31629`. The UART object was configured exactly as today's manual
test: UART2, 115200 requested / 115211 reported baud, 8N1, TX GPIO2, RX GPIO1,
TX buffer 256, RX buffer 512, timeout 10 ms. SET was `02 53 00 64`; GET was
`02 47 00`. The user reports that yesterday's pump test worked physically.
Yesterday also reported external-output latch false and VBUS 5225 mV, so that
latch observation is not a newly demonstrated explanation for today's failure.

The I2C-first commissioning path is new. Live inspection on runtime
`0200000000a1-13000`, request `host-e79f6370085d493582f7604c6e8c5507:1`, found
GPIO2 PAD_DRIVER set (`GPIO_PIN2_REG = 0x4`): UART TX retained I2C open-drain
drive. The local ESP-IDF implementation of `gpio_reset_pin()` does not clear
open-drain, and `uart_set_pin()` routes/enables TX without clearing it either.
UART initialization now explicitly sets TX to push-pull output and RX to input
before routing the UART signals. This corrects a real handoff defect; it does
not establish that it is the only cause of the missing replies.

A live correction changed PAD_DRIVER to zero while preserving UART2 TX routing
(`GPIO_FUNC2_OUT_SEL_CFG_REG = 0x12`). A temporary same-pad RX loopback returned
the transmitted `02 52` exactly, then RX was restored to GPIO1. Frequency, GET
and soft-reset commands still produced no module reply. No actuator was used
for those checks. The native protocol host witness passes; it does not exercise
the ESP32 pad configuration. The permanent source fix has not yet been built
or deployed; only the equivalent live correction was exercised.

One subsequent native three-second relay lease kept the valve closed. Four GET
requests at 47, 964, 1768 and 2516 ms received no bytes, so the conditional SET
100% was never sent. Output was `80 00 17 00 17` during the lease and
`80 00 07 00 07` afterwards. The lower three bits differing from yesterday's
`80 00 10 00 10` are button LED signals; the pump and valve masks are unchanged.
Evidence: `.local/deployments/20261030094024/uart-pushpull-relay-test.json`,
request `host-4aff6563d87f4322865ec2c93068a3cd:1`.

The remaining failure is missing command reception/replies after controller
TX drive was corrected, including while the relay was commanded on. Startup
reception and the user's measured approximately 5 V at the module are separate
positive observations. Neither a failed cable/module RX input nor a stuck
module parser has been established. No further pump pulses are justified by
this comparison alone.

After the user reconnected the whole Port A plug with push-pull TX already
active, request `host-a6e7133cf0cd4b619d786c8e6fd174ef:1` received neither a
startup banner nor frequency/level replies. A subsequent read confirmed UART2
RX matrix selection `0x81` (GPIO1, no inversion) and GPIO1 input enabled;
both signal pads were high when sampled. A fresh module reset was therefore
not confirmed by a banner. The user cannot connect the separate USB-UART
adapter now, so that isolation test remains pending. Stop pump pulses until
new discriminating evidence is available. The source correction is committed
as `9e2ca94`; deployed firmware remains `20261030094024`.
