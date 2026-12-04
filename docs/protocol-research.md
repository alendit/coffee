# LCC protocol research

Research started 2026-10-12 and was updated with receive-only Victoria evidence
on 2026-10-13. The labeled captures establish observed five-byte `0x80` LCC and
eighteen-byte `0x81` Gicar frames with the family checksum. A complete protocol,
field identities, calibration, and actuator behavior remain unconfirmed. Keep
raw bytes and source labels alongside every decoder candidate.

## Sources and what they establish

The [Bianca V2 notes](https://github.com/magnusnordlander/lelit-bianca-protocol/tree/a2f47bc5f2c8e3efc706e4b412c235ead33f5bd9)
document 9600 baud, 8N1, inverted signalling, with LCC requests followed by
control-board replies. Commands contain five bytes beginning with `0x80`; replies
contain eighteen beginning with `0x81`. The checksum is the sum of preceding
bytes modulo 128. Replies carry flags and five three-byte analogue readings;
the notes provide candidate ADC-to-temperature conversions. Their connector
description has different TX/RX voltage levels. None of these electrical values
is a Victoria measurement. The author also reports retained outputs after link
loss and differences between Bianca V2 and V3. Treat those as model-specific
observations, not a Victoria shutdown contract.

The successor [OpenLCC firmware](https://github.com/variegated-coffee/open-lcc-rp2040-bianca/tree/dcddc1d5b4bb3a11425f17bc95d8c244e1eda65c)
provides an executable reference: `src/smart_lcc.cpp` configures inverted RX and
TX at 9600 baud; `src/Controller/Core0/Protocol/` defines packet layouts and
validation; `src/utils/checksum.cpp` implements the seven-bit sum. Its
temperature conversion uses a thermistor model. This is replacement-LCC
firmware, so its scheduling and validation policies are not transparent-proxy
requirements.

The [Elizabeth V3 adaptation](https://github.com/4ndrey/lelit-elizabeth-protocol/tree/78630d23b7434abff8b96ebeebd899def93da5f6)
retains the same nominal serial settings and packet lengths but documents
different button, LED, relay, and connector meanings. This is concrete evidence
that family resemblance does not establish identical field semantics.

The [Grace PL81T project](https://github.com/MoDevIO/LELIT-PL81T-UART/tree/a55ade60e38f001bc1957de99664afa937ad54d0)
is a useful single-boiler lead. Its `SNIFFER.ino` requests 9600 8N1 without
inversion, scans eight-byte groups starting with `0x3F`, and derives temperature
through complement/shift arithmetic and filtering. It supplies neither a
complete bidirectional protocol nor checksum validation. **Inference:** apparent
framing could be affected by inversion or another decoding mismatch; these
bytes alone do not establish a distinct on-wire protocol. Do not adopt this
temperature formula as the Victoria decoder.

Manufacturer parts drawings for [Victoria, sheet 2](https://www.1st-line.com/wp-content/uploads/2017/11/PL91T.pdf)
and [Grace, sheet 2](https://www.1st-line.com/wp-content/uploads/2020/02/Lelit-PL81T-parts-diagram-REV02.pdf)
list cable `9600042`, LCC `9600054`, and electronics `9600059`. **Inference:**
Grace deserves investigation alongside Bianca because the listed electronics
overlap. Shared part numbers do not prove firmware, connector orientation,
voltages, or packet compatibility for the user's particular machine revision.

## Implementation consequences

Use Bianca's framing and checksum as a named candidate decoder, with fixtures
labelled by source/model. Keep unknown bytes and undecoded fields available.
Forwarding must preserve bytes independently of whether a candidate decoder
recognizes a packet. Do not import actuator meanings, temperature calibration,
or an all-zero shutdown command into Victoria control logic.

Keep baud, data bits, parity, stop bits, and RX/TX inversion in the versioned
hardware profile alongside GPIO assignments. Inversion defaults describe the
Bianca candidate; configuration remains inactive while machine I/O is disabled.
The board pin map and the machine connector mapping are separate records.

Before connection, check the actual revision, connector orientation, continuity,
signal levels, and polarity. Once connected receive-only, compare raw captures
against the candidate lengths/checksum and observed actions; investigate only
the differences. This is compatibility validation using existing knowledge,
not a requirement to rediscover the entire interface.

At 9600 8N1, serialization takes about 1.04 ms per byte: 5.21 ms for five bytes
and 18.75 ms for eighteen. These calculated durations are **not** a peer timeout
or an allowed proxy delay. P3 tests our byte preservation and forwarding under
development load; P4 establishes actual peer timing. Neither a documented
protocol nor a successful decoder proves those implementation properties.

## Victoria LCC control-word candidates

Two user-correlated Victoria captures establish that the LCC transmits a
continuous five-byte command at about 11–12 frames per second while the machine
is active. The command is `80 A B C checksum`; `checksum` is the seven-bit sum.
The observed third payload byte `C` remained zero. These are correlations, not
yet electrical measurements of the controlled outputs.

Bit `0x08` of control byte `B` is the strongest boiler-heater output candidate. During
the confirmed brew phase the stable base word was `00 07 00`, alternating with
`00 0f 00`; only `0x08` changes. The on/off runs lasted roughly 0.8–1.2 seconds,
forming a roughly two-second time-proportioning window. Across the full brew
capture this bit changed 27 times in 327 frames. It changed 30 times in 459 LCC
frames around the steam observation. This agrees with a time-proportioned heater
request shape; it is not an electrical measurement of the output.

Masking out `0x08` produces a slower base control word. The brew transition
changed `01 30/38/39/31 00` to base `00 07 00`. A steam-correlated exchange held
`00 17 00` for about 2.2 seconds. Treat the complete word as a steam-exchange
candidate; the request/acknowledgement/activation meaning is unresolved. Bits
`B 0x10` and `B 0x20` remain brew-path outputs with pump/valve identities
unconfirmed.

## Browser candidate vocabulary

The receive-only Python and browser decoders retain full bytes, validate source,
length, header, and checksum, and attach a confidence and evidence basis to
candidate meanings. Gicar `0x08` is the brew/top button press candidate and
`0x10` is the steam/middle button press candidate; their user-labeled capture
correlations agree with Elizabeth's button map. Gicar `0x20` remains a
low-confidence hot-water/bottom button candidate, and `0x40` a low-confidence
tank-empty candidate.

LCC `A 0x01` is a manometer-light candidate; it was set during marked brew and
cleared at the marked stop, though the light output was not physically checked.
LCC `B 0x01` is the top/brew LED candidate, `B 0x02` the bottom/hot-water LED
candidate, and `B 0x04` the middle/steam LED candidate. `B 0x08` is the
boiler-heater output candidate; `B 0x10`/`0x20` remain brew-path outputs with
pump/valve identity unconfirmed.

Gicar channel A is the Victoria boiler-temperature low-gain candidate; channel
C is the high-gain/live candidate. Their ADC correlation is 0.9993 across all
808 labeled replies, while absolute calibration remains provisional. Elizabeth
maps B/D to second/service-boiler low/high gain; Victoria B remained 32 and D
0–1, so both appear unused or tied off on this single-boiler machine. Elizabeth
maps E to service-boiler level; Victoria E remained 120–123 and appears unused
or unconfirmed. Raw triplets and per-channel confidence/basis remain available.
These family-derived roles stay explicit candidates rather than Victoria facts.

The browser charts continuous temperature estimates and heater duty. Its
date-grouped, newest-first log records decoded state transitions with poll time,
value, confidence, evidence basis, and frame reference. Initial attachment seeds
candidate states silently; only later changes are listed. Times are browser
observations, not wire timestamps; discrete transitions stay out of continuous
series.
