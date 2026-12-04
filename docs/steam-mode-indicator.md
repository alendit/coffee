# Steam-mode signals and event tracking

The machine owner selected button-driven steam tracking with pump activation
as an additional exit on 2026-10-16. Since 2026-11-04, pump engagement must
remain active for more than two seconds before it exits steam. The detector
follows these events:

| Current inferred mode | Validated mirrored event | Next inferred mode |
| --- | --- | --- |
| Brew | Gicar steam-button release followed by press | Steam |
| Steam | Gicar steam-button release followed by press | Brew |
| Steam | LCC pump-command off followed by on for more than 2 seconds | Brew |

Gicar flag `0x10` reports the steam button. The pump-command candidate is LCC
control byte B bit `0x10` (raw frame byte 2): it is present in the initial brew
words `01 30/31 00` and the observed return word `00 17 00`. That correlation
supports the event rule; physical pump/valve outputs have not been independently
measured. The inferred mode remains latched after button release, and held
button or pump levels do not produce repeated events.

Entering steam mode resets the idle DimmerLink drive target to 100% and clears
any idle pump override. The next shot can apply its recipe target. The built-in
steam-water override consumes the Gicar hot-water button while steam mode and
its sensor inputs are known and fresh. It requests the LCC pump bit with the
brew-path valve closed. The detector suppresses that fresh held-water pump
command as a steam exit. A pump-off edge after release re-arms ordinary
pump-exit tracking. Raw Gicar input remains available to telemetry.

The continuously repeated LCC LED pattern remains diagnostic evidence. Its
complete physical mode mapping is provisional, and the newer transition has no
independently aligned human mode label. The selected detector uses button and
pump-command events to update the display state.

## Evidence

These observations are specific to the captured Victoria traffic. The LCC sends
five-byte frames `80 A B C checksum`; the Gicar sends eighteen-byte replies.
Frames below pass the seven-bit checksum and framing checks. Masking out bit
`0x08` in `B` removes the varying heater-output candidate, leaving the base word
`A (B & ~0x08) C`.

| Capture | Ground truth | Valid LCC / Gicar frames | Observed base words |
| --- | --- | ---: | --- |
| 2026-10-13 brew | Owner-confirmed brew interval, 26.38 s | 327 / 327 | `01 30/31 00` during the initial brew activity, then `00 07 00` |
| 2026-10-13 steam | Owner-labelled steam observation, with 9.85 s pre-roll and 30.67 s after the mark | 459 / 481 | Repeated `00 04 00` / `00 00 00`, interrupted by a short `00 17 00` exchange |
| 2026-10-16 native tail | Unlabelled historical interval, 45.97 s | 424 / 425 | Repeated `00 04 00` / `00 00 00`; no Gicar button flags |
| 2026-10-16 native transition | Pattern transition, 14.48 s; physical mode and wall-clock alignment unconfirmed | 132 / 133 | `00 04 00` / `00 00 00` changes to `00 07 00`, then `00 17 00`; no Gicar button flags |

The old captures have no reported byte-offset gaps or rejected frames. Their
timestamps are chunk-observation times, sometimes batched; they do not establish
precise wire timing. The native excerpt has one runtime and uninterrupted global
sequences 14806–15654. The native transition likewise has uninterrupted
sequences 15716–15980 and no rejected frames. Both belong to capture runtime
`80456b4e21a0-6733`. Partial JSONL lines at excerpt boundaries were discarded.
Tail provenance
and transition provenance
record source byte ranges and SHA-256 hashes. The reader's runtime had changed
by the later download; download identity is distinct from recorded identity.

Reproduce the framing checks, word counts, and observed runs from the repository
root. The checked summary
retains the input hashes and observed runs; all thirteen focused analyser tests
passed at revision `6fed980`.

```sh
.venv/bin/python -m unittest tools.test_analyze_steam_mode
.venv/bin/python tools/analyze_steam_mode.py --detail lcc.masked \
  evidence/P4/20261013T065231Z-interval/capture.json \
  evidence/P4/20261013T070403Z-steam/capture.json \
  evidence/steam-mode-indicator/20261016-native-tail.jsonl \
  evidence/steam-mode-indicator/20261016-return/transition.jsonl > /tmp/steam-analysis.json
```

The analyser checks source-local byte offsets in old RAM captures and global
sequence/runtime boundaries in native logs. Generated records advance the
native sequence but never enter the received-frame decoder. Output distinguishes
raw observations from mode interpretation; this tool assigns no physical mode.

## Candidate and rejected shortcuts

In the brew capture, the base word becomes `00 07 00` about 8.09 s after the
start and remains there for 231 frames. In the steam-labelled capture, the
`00 04 00` / `00 00 00` pattern appears before the button pulses and continues
afterward, including approximately 30.7 s after the owner's steam mark. The
early, more finely sampled runs alternate roughly every half-second. This agrees
with the existing middle/steam LED candidate on `B & 0x04`; it does not prove the
electrical function of that output.

The native excerpt independently repeats the same pattern: 217 frames have base
`00 04 00` and 207 have `00 00 00`, while all 425 Gicar flag bytes are zero.
This demonstrates an ongoing LCC pattern that does not require seeing a button
press. It does not independently label that excerpt as steam.

The newer transition changes from the blinking pattern to `00 07 00` at
26,143.169 s on the native boot clock (record 15847), followed by `00 17 00`
at 26,143.277 s (record 15849). All 133 Gicar flag bytes in the continuous
14.48 s excerpt are zero, including roughly seven seconds on either side of
the change. This supports a return sequence that a press counter would miss,
consistent with the owner's automatic-return observation. It does not establish
that these are the same event.

Nine sparse samples
across the same closed file show the blinking pattern near its start and
`00 07 00` from the sample about 93 s later through its final sample. The
samples have deliberate holes between them and must not be concatenated as a
continuous capture. Intermediate probes also contain `00 17 00`; the final
transition excerpt ends while that word is still active.

Three shortcuts would misclassify the existing evidence:

- Gicar `0x10` occurs only briefly: two pulses in the old steam capture,
  approximately 5.0 s and 2.7 s before the mark. It is absent for the subsequent
  steam-labelled interval.
- Testing only LCC `B & 0x04` would turn steam off during every dark blink and
  also match the brew base word `00 07 00`. The other LED candidates and the
  repeated pattern matter.
- Treating `00 17 00` as a lasting steam word is unsupported. It appears for
  about 2.2 s in the old capture, from approximately 4.83 s to 2.63 s before
  the mark. In the newer capture it follows the change away from the blinking
  pattern and persists for at least 7.12 s. Its request/output meaning remains
  unresolved; it is part of the observed return sequence, not an established
  steam indicator.

The remaining Gicar bytes in the labelled captures vary with the ADC channels
or remain common to both captures. The disjoint temperature-byte ranges reflect
different temperatures; they do not establish a mode flag. A hot boiler can
remain hot after the machine returns to brew.

## Event model and remaining validation

The detector assumes brew at startup and after signal loss. It requires clean
button-release and pump-off observations before accepting their respective
edges. A validated pump-on edge starts a duration check; repeated validated
on frames must span more than 2 seconds before clearing active steam. Exactly
2 seconds does not exit steam. Pump-off, a mode change, or a signal-gap reset
discards the pending duration, so short pulses never accumulate.
Sustained pump activation clears active steam and restores the brew
temperature profile, including on an automatic return without another button
press. It leaves the button's held/released state intact. Generated commands,
corrupted frames, heater changes, LED blinking, and output bit `0x20` do not
produce pump-exit events.

During a fresh held-water override, LCC pump-on commands are ignored by the
duration detector while the hot-water button remains freshly observed. Release,
mode change, or signal-gap reset clears that exemption, so an unrelated
pump-off/on sequence can still end steam.

The return excerpt supports an independent end event: LCC bit `0x10` becomes
active at record 15849, while the Gicar steam-button flag stays clear. The
owner's rule identifies sustained pump activation as a steam exit; the capture supports
this bit as the command candidate. A command reports the LCC's request, not
measured pump operation.

Physical validation should start from known brew, verify entry and manual exit,
then verify a pump-triggered automatic exit with independently observed times.
Starting or resuming observation mid-session can still miss the selected mode;
the detector does not reconstruct unseen button events from LED patterns or
temperature. Firmware and screenshot validation on the machine remain separate
from deterministic repository tests.

The running firmware's active log appeared as zero bytes and its range read
returned an empty completed result while telemetry remained fresh; the
readback
records this limitation. A file subsequently closed and became readable,
allowing the transition investigation above. The captured boot-clock times
cannot yet be aligned with the owner's report from filenames alone. The
active-log read path needs a separate fix or a prepared bounded view of the last
validated LCC word in live telemetry. Do not close the writer, reboot, or access
its SD peripheral from another owner to obtain that evidence.
