# Pump failure and frozen display, 2 November 2026

The display stopped receiving fresh frames while machine UART forwarding
continued. Dimmer communication was healthy when inspected after the user's
controller restart and machine/dimmer power cycle. The available records do
not establish a common cause or the physical cause of the pump stoppage.
No firmware, settings, pump outputs, or machine power were changed during
this investigation. Temporary RAM-only display probes were restored.

## Identity and shot evidence

The inspected controller ran build `20261101232340`, source `2ee636e`, release
`278716640f561503fdaa42ac6794484430668ee3cef57b8b373b8c9955e21ba4`, runtime
`0200000000a1-16791`. Startup synchronization reported 50 Hz and GET 0%; the
current idle target and last acknowledged SET were 100%, without a UART error
or uncertain acknowledgment. The historical GET is not current output sensing.

The latest durable records used the earlier runtime `0200000000a1-17471`:

| Berlin start | Shot ID | Machine duration | Final yield |
| --- | --- | --- | --- |
| 08:30:44 | `aaaac47b1837b7ce628219d378b23722` | 36.363 s | 40.70 g |
| 08:35:06 | `0c276fe77360df4beee020ce2f90e326` | 18.499 s | 0 g |
| 08:36:02 | `358e63d985cd236da9c80f4441573171` | 34.480 s | 39.80 g |

All used Pinoro revision 6, with recipe strength 68%, target 40 g/30 s and
94 C. The zero-yield shot has no cup onset. All 41 machine samples requested
68%; they do not record SET replies or actual pump power. A retained control
frame at `2978836793` us admitted outgoing `80 01 38 00 39` to the TX FIFO,
with pump and valve bits set. That single frame establishes a pump-on request
about 0.96 s after shot start, not relay operation throughout the shot.

The user subsequently placed the reported failure at approximately 08:40–08:45
Berlin time. These durable records predate that failure; the 08:35 zero-yield
shot and its 68% samples must not be attributed to it. A fresh shot-list query
still returned the same latest records, and recording health reported one
dropped shot event. Its relationship to the missing later attempt is unknown.
By the follow-up inspection, the raw capture catalog no longer retained files
from 08:40–08:45. The missing record prevents a shot-specific diagnosis. A
`complete` recording describes recorder completion, not successful extraction.

## What the red pump icon established during investigation

`task_display.pump_indicator_color` selects red when `interface_connected`
is false. A normal SET that receives no valid response within 200 ms marks
UART disconnected and latches `set_ack_uncertain`. Normal shot/flow updates
preserve that latch. An explicit pump Reset authorizes one recovery SET;
it does not reset or recalibrate the DimmerLink hardware.

The timeout path does not send a pump-off frame or a SET 0%. Therefore it
explains loss of further adjustment, but alone does not explain physical pump
stoppage. The previous read/set/read starvation path has already been replaced:
normal work uses one UART owner, latest-target SET/ACK, no routine GET/FREQ,
and at least 100 ms between commands.

The [vendor's UART freeze report](https://github.com/robotdyn-dimmer/DimmerLink/issues/3)
supports module lockup, VCC instability and interference as hypotheses. Its
reporter still saw failures at 200 ms spacing with raw-byte writes. Increasing
spacing alone is not an established cure for this machine. Recovery after
cycling both controller and dimmer does not distinguish those hypotheses.

## Frozen display evidence

On the current boot, native display status at `517070730` us reported its last
publication at `434801612` us: about 82.3 seconds without a fresh publication.
The worker remained running, with 119 native UI errors. Observed errors were
`invalid or busy display command list` and
`display composition exceeded its freshness window`. Native render errors
were zero, and machine forwarding continued. The dimmer simultaneously
reported connected, calibrated and no error.

The parser's first message is misleading: a busy parser takes a separate
return path; this ValueError identifies invalid input syntax. The offending
command was not retained. Later read-only compositions for standby, ready,
brew, result and history all validated. The display resumed on the same boot,
without a display reset. This is recovery, not evidence that the defect is fixed.

An initial valid 16.924-second CPU interval charged raw capture storage about
33.49% of both cores combined, equivalent to 66.98% of one core. Storage also
reported 81,826 dropped raw capture records and a queue high-water of 32.
This is substantial competing work, not proof it caused either fault.

The existing profiler then sampled 33 frame attempts over 20.127 seconds:
composition maximum 445.1 ms, complete-frame maximum 460.8 ms, snapshot maximum
15.7 ms, and frame-attempt interval maximum 1.433 s. No new UI/render errors
occurred; 25 native renders completed. The requested host wait was 15 seconds;
controller request timing made the observed interval longer. Evidence is
saved in `evidence/dimmerlink/20261102/render.json`. All profiler cleanup was
confirmed. This recovered ready-screen workload does not reproduce the freeze
or establish real-shot acceptance.

## Repair order

1. Retain the failed dimmer command percentage, timestamp, shot ID, ACK result
   and UART receive/error summary through the existing pump owner and shot
   recorder. The existing recording omits exactly the evidence needed after a
   restart. Keep output uncertainty and the failure visible until an ACK.
2. Distinguish pump target recovery from hardware resynchronization. The user
   requested autonomous recovery; the SET retry implementation below replaces
   the manual-only policy. Repeated failures remain visible. Any
   idle resynchronization must reuse the guarded startup owner, zero-output
   preparation, bounded AC window and frequency/GET checks. It cannot recover
   a module whose firmware no longer processes UART; that case needs a verified
   module power cycle and electrical investigation.
3. Report the rejected display command index/opcode and retain bounded frame
   timing/failure counters. Keep publication contention distinct from invalid
   syntax and stale composition. Reproduce under the failing view and active
   traffic before choosing a rendering fix or changing the freshness limit.
4. Profile capture logging under matched active traffic and make detailed raw
   capture demand-driven or cheaper if it accounts for the competing load.
   Preserve durable shots and forwarding independence. Validate pump control
   and display together through physical shots after any firmware repair.

The diagnostic, hardware-resynchronization and display changes above remain
proposals. Automatic SET recovery is implemented below. Investigation-time host
checks passed: `python3 -m unittest tools.test_pump_strength tools.test_display_ui`
(40 tests). They validate software state/protocol and composition witnesses;
they cannot establish electrical reliability or eliminate intermittent failures.

## Automatic SET recovery

The user rejected requiring manual recovery. Commit `3e70de3` changes the
existing UART worker to retry after 500 ms, 1 s, 2 s, then every 5 s until an
ACK. Each delay starts after the failed attempt completes. Notifications,
flow updates, shot transitions and optional Reset handback cannot shorten
the absolute retry deadline. After waiting, the worker snapshots the latest
target instead of replaying the percentage from the failed attempt. An ACK
clears output uncertainty and resets the backoff; a matching acknowledged
target then produces no extra SETs.

The worker retains `set_no_ack` and error readiness during recovery. The
browser says it is retrying automatically. Reset remains an optional target
handback, not a prerequisite for recovery. This change sends no UART RESET,
GET/FREQ, pump-relay/valve command or startup prime; startup calibration keeps
its separate guarded owner. A module that stops processing UART may still
require external recovery. These retries will resume communication if it
becomes responsive again, without another user command.

Commit `b7df2c3` adds a witness that compiles and executes the production worker,
deadline helper, target transport and retry headers with fake time and UART.
It drives four early notification wakes, changes the target across two shots,
observes no early SET, then observes the latest 61% target at the deadline,
ACK/error clearing and the worker's indefinite idle wait. Other focused host
checks cover capped repeated backoff, same-percentage recovery, flow/status
projection, browser wording and API/fixture behavior. No firmware image was
built or deployed, and no physical retry/shot acceptance has been performed.

Acceptance on `b7df2c3` passed five focused pump, worker, status and driver
checks and all four browser checks. The broader native transport, driver and
owner-seam run executed 134 tests with two failures, one error and one skip.
An isolated run at pre-change commit `1c459b8` reproduced the same failures
among 133 tests: an outdated Gicar pin expectation, an outdated dimmer-owner
source assertion and a missing display-filter dependency in a test harness.
Those existing failures remain unresolved by this recovery change.

## Live L/G label colour correction

The L/G letters inherited the preceding Bluetooth text colour. A reconnecting
scale therefore coloured both letters amber independently of UART traffic.
Commit `32cdaff` resets text colour before those labels; 40 display tests passed.

At the user's request, the display workspace persisted and activated an
equivalent composition override on runtime `0200000000a1-16791`, without a
firmware flash or restart. It preserves the active source and inserts the text
colour command immediately before the L label in composed task frames.
Baseline revision `4065ccf07028ba84704811a50cbc1b96b6e05d3fe53590aab7b92e2cec456be9`
became override revision `1ed140093a28143329afa17ae193e1ed082162cbcc6810138060cae954391a66`.
Device preview passed, and device composition witnesses confirmed both labels
use the normal text colour with reconnecting, connected and disabled Bluetooth.
After activation, native generation advanced from 3808 to 3947, stale was false,
and the native UI error count remained 123. This verifies publication, not a
physical visual inspection. The override persists across reboot and application
OTA; select the updated shipped baseline with `display.ui_reset` after a future
firmware deployment. Automatic dimmer recovery remains undeployed.
