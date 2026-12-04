# Completed-shot persistence review

Result: `implementation-plan-fixed-point`.

Reviewed plan: [completed-shot-transactions-plan.md](completed-shot-transactions-plan.md),
SHA256 `848e886d2ac270c165859179ab6f143b92ad56eb73be861c02cea1e1b414c2f4`.
Source dependencies: `55afe52c1d905bae154d123bf800c4f0b9ebc890` (native
behavior equivalent to `0a1c70a43d7c10fd7226fd02ecb2e3c395adf36e`).

Independent read-only reviewer `/root/shot_persistence_review` cleared all six
contract rows and the CS1 delivery relation on 26 October 2026. Implementation,
device performance, allocator/stack headroom and physical stopping were not
reviewed as established behavior.

Two plan findings were resolved before admission:

- A queued terminal/tail close could otherwise commit before a pending matching
  loss latch was drained. CS1 now orders discard before finalization and freezes
  further persistence emission for finalized identities.
- Six FAT file slots cannot admit the scratch descriptor with all existing
  persistent/transient file operations. CS1 admits eight, records the pinned
  allocation cost `2*sizeof(FIL)+8` before allocator overhead, and tests open
  exhaustion without losing recipe/query access. Target costs remain unverified.

The existing UART spool assessment found that it lacks scale observations,
recipe identity, and shot UTC. CS1 therefore reuses the event representation and
storage owner with one capped scratch file, avoiding whole-shot PSRAM staging
and another copy of UART traffic. No unresolved plan cells remain. Changes to
plan-owning content or its recording/queue/loss dependencies invalidate this
result until reviewed again.

## Implementation acceptance

Independent executable review cleared
`3b6f2eda8640143caed4ff6280c7d9fbc1904ff3`, comprising CS1 commit
`049c4a3c0ac4472a96763fc0c569d45db8cdbab8` and its R1 correction, with result
`code_ready: cleared`. All six contract cells are cleared. The parent accepted
the package from this review, source inspection, and the focused host evidence.

R1 was a P2 allocation-isolation defect: the first implementation closed healthy
SQLite when allocating only recording bookkeeping failed. The correction keeps
recipe/query access usable, discards recording and loss events without SQL,
and restores recording after a normal reopen. The allocation-injection witness
checks those outcomes with real SQLite. No other executable findings remain.

The ordinary task view retains final live metrics and graph bytes during the
tail, so delayed database publication does not require a partial saved row.
The parent-owned recording documentation was reconciled and independently
checked. Host evidence
records exact candidate boundaries, transaction counts, faults, resource limits
and checks. Device timings, stack/allocator headroom, the original card error,
and physical 40 g stopping remain unverified. No firmware was built or flashed.
