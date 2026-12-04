# DimmerLink UART restoration, 2026-10-30

UART-only firmware is deployed and boot-confirmed. After the user corrected
the wiring contacts and reported a measured supply of about 3 V, DimmerLink
answered frequency, SET and GET commands. A bounded three-second pump command
with the valve closed completed, and GET confirmed the dimmer restored to 0%.
The user confirmed that the pump physically ran. Continuous flow control has
not been accepted by this test.

## Software and deployment

Source commit `0a5f5777d69c71bcb1b89eed1444303bbf521043` restored persistent
native UART2 ownership at 115200 8N1. That historical build routed TX GPIO2 and
RX GPIO1; current standard Port A wiring uses UART TX GPIO1/RX GPIO2 and I2C
SDA GPIO2/SCL GPIO1. The restoration removed automatic I2C probing and the
EEPROM mode-change command, preserved explicit push-pull TX, and allowed
active-shot retries after a missing startup reply. Idle work
waits for notifications. Recipe, manual-override and target-flow generation
fences remain in place. At this historical deployment automatic flow control
was disabled on boot; the later [persistent flow setting](shot-recording.md#automatic-target-flow)
defaults to On when no saved preference exists.

`tools/test_pump_strength.py` passes, as does
`python3 -m unittest tools.test_bookoo_owner_seams` (27 tests, one skipped).
Parent acceptance inspected the native owner, UART status, transaction fences,
and workspace discovery changes. A proposed additional diagnostic API was
canceled after user feedback; its uncommitted changes were removed.

Build `20261030125133` is stamped/tagged at
`a58d54c4b1df63ba0613392e4f35756f916ff7ed`. Main and recovery builds passed.
Main is 9,965,408 bytes, SHA-256
`55a55eec10dd75e256e774047b7f85adedbf6c82bb0d6b1dcb0be0787f248ee7`.
Release identity:
`222115493fd28c12f9a9c5a3c0885375894e9c86f6c4f0682276159325f9b4d6`.
The bundle is `/private/tmp/coffee-uart-build-20261029/artifact-uart-restore`.

Before OTA, the running controller's largest internal free block was 13,824
bytes, below the 16 KiB upload allocation. With DimmerLink disconnected and
the coffee machine's Shelly off, one reboot restored a 30,720-byte block.
The reboot request was reconciled by its changed runtime, not replayed.
OTA activation was sent once and reached GOOD, generation 144, slot 0.
The new runtime is `80456b4e21a0-27826`. Deployment evidence is in
`/private/tmp/coffee-uart-restore-boot.json` and
`/private/tmp/coffee-uart-restore-ota.log`.

## Hardware observations

- A controlled logic-power restart on the earlier build produced a fresh
  `Mode: UART` / `Calibrating...` banner. The module had not switched to I2C.
- An initial relay test had no AC because the Shelly was off. After the user
  enabled it, a bounded three-second pump-relay lease with the valve closed
  produced `UART mode ready` at 50 Hz. Neither GET nor frequency queries replied.
- The vendor explicitly states that DimmerLink logic levels follow VCC.
  The user changed VCC from Port A's 5 V to 3.3 V. See the
  [voltage guidance](https://www.rbdimmer.com/docs/dimmerlink-tasmota-xdrv-build).
  This initial supply correction did not, by itself, restore command replies.
- Local TX-pad loopback returned the exact query bytes `02 47 00` on the
  earlier runtime. That establishes the controller-pad transmission, not cable
  continuity or reception at the module.
- After deployment and reconnection, request
  `host-85a3a3d637e249d48cd1a9753408e7cb:4` received a new 50 Hz / 10,000 us
  calibration-complete banner during the relay lease. A single subsequent
  `02 47 00` query had no reply after 250 ms. The output frame afterward was
  `80 00 07 00 07`, with pump and valve commands clear. No SET command was sent.
- GPIO reads on a UART TX pad need its input path enabled. On the new build,
  an apparent low changed to high when that observation path was enabled;
  the original mux value was restored. Do not infer a short from a TX GPIO
  read alone.

The user disconnected both signal wires from DimmerLink and joined TX to RX
at that cable end. With mains off, request
`host-85a3a3d637e249d48cd1a9753408e7cb:7` returned the exact six-byte pattern
`02 47 00 55 aa ff` through local TX-pad loopback but no bytes through the
external cable loopback. Both the RX matrix and temporary TX observation mux
were restored after the comparison.

Request `host-85a3a3d637e249d48cd1a9753408e7cb:8` temporarily routed GPIO2 to
a slow digital output. For commanded TX levels 0, 1, 0, 1, measured TX followed
each level while measured RX stayed 1. Output routing, latch and mux state
were restored. After the user reseated the join, request `:9` again had no UART
echo, and the slow 0/1 test again left RX at 1. The external loopback was not
electrically continuous. This isolated the investigation to the
connector, signal conductors or temporary join; it does not identify which one
is open and does not prove the module defective.

At that point verification needed a known-good signal cable/jumper or conductor
continuity measurements, and mains remained off. A normal controller reboot
was submitted after testing to remove the temporary Python UART wrapper and
restore native startup configuration; no new diagnostic API was retained.

## Successful retest after contact repair

The user subsequently reported corrected physical contacts and a supply of
about 3 V, and authorized another pump test with the valve closed. Runtime
`80456b4e21a0-13198` initially reported a connected UART interface and a valid
0% level. The Shelly was found off and switched on for this test.

Request `host-42683708a60c4257b570a873bfa9dfb0:4` provided a bounded pump-relay
lease for calibration. DimmerLink announced 50 Hz / 10,000 us, then returned
`00 32` to frequency and `00 00` to GET. Request `:5` then:

- Sent SET 100%, received acknowledgment `00`, and read back `00 64`.
- Applied a native 3,000 ms pump lease with the valve closed. The observed
  outgoing frame was `80 00 17 00 17`; the lease expired as intended.
- Sent SET 0%, received acknowledgment `00`, and read back `00 00`.
- Observed final frame `80 00 07 00 07`, with pump and valve commands clear.

The temporary Python UART wrapper reused the installed native driver. GPIO0
and CTS routing affected by wrapper initialization were restored immediately;
the saved UART configuration register was restored after testing. The driver
was not deinitialized. Command gaps were 200 ms. No firmware changes were
needed for this retest. Mains remains on, with pump and valve commands off and
dimmer level verified at 0%. The user subsequently confirmed: "Yes, pump ran."
This accepts UART communication and physical pump operation for the bounded
100% test; intermediate dimmer levels and continuous flow control remain
untested.

## Retest after another reconnection

On the same runtime, request
`host-92e830d32ecb4b9baff4ef212717fa87:5` supplied pump AC for calibration
with the valve closed. DimmerLink finished calibration but reported a
7,325,600 us phase period and returned `00 00` for frequency. UART worked;
that calibration was invalid, so no nonzero level was tested at this stage.

Request `:6` first acknowledged SET 0%, then supplied pump AC and sent the
[documented UART software reset](https://www.rbdimmer.com/docs/dimmerlink-UartCommunication)
`02 58` after AC was already present. The new startup banner reported
`Phase period: 10100 us [50 Hz]` and `UART mode ready`; frequency returned
`00 31` (49 Hz, consistent with integer division of the measured period),
and GET returned 0%. The relay lease was bounded to 3,000 ms.

Request `:7` acknowledged SET 100% and read back `00 64`, then applied another
3,000 ms pump lease with the valve closed. The outgoing frame was
`80 00 17 00 17`. After lease expiry, SET 0% was acknowledged and GET returned
`00 00`; the final frame was `80 00 07 00 07`. The user confirmed that the pump
ran normally during this repeat test. This demonstrates that a startup-ready banner alone
does not establish valid calibration: verify the measured period/frequency
after reconnecting, and restart calibration with pump AC already present if
the result is invalid. No firmware change was made for this retest.

The [vendor's UART issue](https://github.com/robotdyn-dimmer/DimmerLink/issues/3)
also reports lockups under frequent commands and recommends 50–100 ms command
spacing. This is a possible limitation for continuous control, not an
established explanation for this device's missing single-query reply. No
command-pacing change was made in this repair.

## Intermediate level readback

On runtime `80456b4e21a0-13477`, request
`host-f58a0bc10d9348d7b1e70cab9daeab3a:2` returned 51 Hz and GET 0%.
SET 50% repeatedly acknowledged `00` while GET returned `00 31` (49%).
The first exact-match diagnostic stopped before energizing the pump; request
`:4` accepted this readback and applied a three-second pump lease with the
valve closed. The user confirmed the pump ran for about three seconds.
SET 0% was acknowledged and GET returned 0% afterward. The sampled outgoing
frame was already off, so physical confirmation establishes the run rather
than that frame sample. Request `:5` separately verified that an ACK-based
workspace setter accepts the 50% command with 49% telemetry and restores 0%.

The firmware transaction now accepts acknowledged SET commands with any valid
level readback, stores the actual reported percentage, and settles the desired
generation without repeated SETs for a numerical difference. GET must still
be a valid response; generation/shot ownership fences remain in place. This
source change is host-tested and has not yet been deployed.
