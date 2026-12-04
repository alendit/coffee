# Victoria protocol mapping

Current mapping for this Victoria PL91T, updated 2026-10-18. Names describe the
signal; the registry's `evidence` and `source` fields describe its support.
`confirmed` means a matching live observation, `observed` means correlation
with labeled captures, and `inferred` means a proposed meaning still awaiting
a direct check. User-defined descriptors default to `unverified`.

## Framing

Both directions have repeated checksum-valid Victoria captures and live
forwarding tests:

| Direction | Frame name | Bytes | Layout |
| --- | --- | --- | --- |
| LCC → Gicar | `lcc_command` | 5 | `80 A B C checksum` |
| Gicar → LCC | `gicar_reply` | 18 | `81 flags`, five three-byte channels, checksum |

The checksum is the sum of preceding bytes masked with `0x7f`. Frame structure
and checksum are established; this does not assign meanings to every payload
bit. LCC A, B and C are seven-bit fields, and high-bit values in those bytes
are rejected by both built-in validators. See the
[capture research](protocol-research.md) for raw observations.

The credential-free built-in definitions have one machine-readable source in
`firmware/protocol_schema.json`. Run
`python3 tools/generate_protocol_schema.py --write` after editing it, and
`python3 tools/generate_protocol_schema.py --check` to detect stale Python or
native views. Python custom registrations remain additive and do not change the
compiled native built-in meanings.

## LCC to Gicar

Offsets are zero-based, including the header. A is byte 1, B byte 2, C byte 3.

| Signal | Field | Evidence |
| --- | --- | --- |
| `manometer_light` | A `0x01` | Inferred from brew-correlated changes; light not tested in isolation |
| `top_brew_led` | B `0x01` | Confirmed by visible light animation |
| `bottom_hot_water_led` | B `0x02` | Confirmed by visible light animation |
| `middle_steam_led` | B `0x04` | Confirmed by visible light animation |
| `light_group` | B `0x07` | Aggregate of the three confirmed light bits |
| `heater_request` | B `0x08` | Strong heating-demand correlation; isolated heater actuation untested |
| `brew_path_pump` | B `0x10` | Isolated pulse; user confirmed pump operation |
| `brew_path_valve` | B `0x20` | Isolated pulse; user confirmed espresso valve operation |

The light animation was visible to the user, and the later
one-frame light loop
verified forwarding and timing. The
valve trial
held `0x20` for 4.985 seconds; the
pump trial
held `0x10` for 0.980 seconds. Each preserved other control bits, and the user
confirmed both actuator identities.

The remaining A bits, B `0x40`, and the meaning of C are unassigned. C remained
zero in the labeled captures. The observed word `00 17 00` is pump plus three
light bits; its occurrence around a steam action does not establish a separate
steam-mode command.

### Cleaning flushes and pressure release

The confirmed actuator commands are B `0x10` for pump enable and B `0x20`
for the espresso solenoid valve. Clearing these bits disables their respective
outputs; the lamp and heater bits remain independent. There is no identified
separate OPV command.

The Victoria has a [three-way solenoid valve](https://www.lelit.com/product/victoria-pl91t/).
The [manufacturer's parts diagram](https://www.1st-line.com/wp-content/uploads/2017/11/PL91T.pdf)
lists the solenoid (MC755, PDF page 2) separately from the overpressure valve
(MC097, page 3). The likely cleaning release is the solenoid returning the group
to drain when B `0x20` clears, together with pump stop at B `0x10`. That hydraulic
polarity and the exact per-flush timing still need a continuous capture correlated
with the physical release.

Read-only observations on 2026-11-05
found original LCC frames `80 00 33 00 33` while cleaning was active: pump and
valve enabled, with brew and hot-water lamps on. Later original frames were
`80 00 07 00 07`: both actuator bits clear and all three lamps on. Forwarded
frames matched those originals. These were separated bounded samples with
cursor loss, not a complete flush trace; they do not establish a release edge,
its duration, or measured pressure. Raw UART logging was off and was left off.

## Gicar to LCC

Flags are byte 1. Channel triplets A–E occupy bytes 2–4, 5–7, 8–10, 11–13,
and 14–16 respectively.

| Field | Meaning / evidence |
| --- | --- |
| Flags `0x08` | Brew/top button; observed in labeled button captures |
| Flags `0x10` | Steam/middle button; observed in labeled button captures |
| Flags `0x20` | Proposed hot-water/bottom button; unconfirmed on this Victoria |
| Flags `0x40` | Proposed tank-empty indication; unconfirmed on this Victoria |
| Flags `0x01`, `0x02`, `0x04` | Unassigned |
| Channels A and C | Correlate with boiler temperature; proposed low/high gain paths |
| Channels B, D and E | Physical roles on this single-boiler machine unconfirmed |

The ADC-to-temperature conversion and brew/steam display offsets have not been
independently calibrated on this machine. Raw channel triplets remain
available; roles from other Lelit models do not establish Victoria roles.

A persistent steam-mode field and an LCC temperature-setpoint field have not
been identified. The UI infers mode from button/pump edges and assumes brew at
startup and after observation gaps; those inference rules remain separate from
the confirmed pump mapping.

## Source API names

Protocol frame/signal identifiers now use the plain names above; decoding uses
`decode_frame()`. Browser analysis exposes `signals`, `signal_events`,
`heater_demand`, `pump_command` and `valve_command`. Offline steam reports use
schema v2 with `bit_scope`, `baseword_00_17_00`, `frame_attempts` and
`lcc_00_17_00` in place of the earlier qualified keys. Capture byte schema
revision 3 is unchanged.

This source cleanup has not been deployed. Earlier evidence preserves the
exact source names used for its trials; callers of the next firmware should
use the new names without compatibility aliases.
