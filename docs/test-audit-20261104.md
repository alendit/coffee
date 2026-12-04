# Test suite audit, 2026-11-04

The cleanup removes 19 test cases and a net 631 lines across 28 test files.
Two entire test files were deleted. No production code changed in the cleanup
commits: `aa7b7b45c14128685859eeac9fec658757ef4071` and
`c916a305b56522f15d14ef87eb9c48112decdc39`.

## Review standard and scope

Tests should exercise current, reachable behavior. Hypothetical behavior bans
need a concrete regression justification, with a high burden of proof. The
user explicitly approved removing permanent bans on retired API spellings and
filenames. This rule is now recorded in [AGENTS.md](../AGENTS.md).

The pass covered maintained tests under `tools/`: Python suites, browser suites,
native C/C++ witnesses and their harnesses. Historical `evidence/**` scripts
remain archival. At final verification the checkout contained 93 Python test
files, 3 JavaScript suites and 51 native C/C++ test sources. Concurrent work in
other chats added tests and changed firmware during this audit; those changes
were preserved and excluded from cleanup attribution.

The file-level review covered the suite inventory. Detailed assertion review
challenged source scans, fixture-only tests, duplicate checks, stale expectations
and the principal ownership boundaries. This is not a claim that every retained
assertion is indispensable. An independent reviewer inspected both cleanup
diffs and found no concrete loss of valuable coverage.

## Removed and retained coverage

| Removed | Retained evidence |
| --- | --- |
| Retired route, filename, field and private helper-name bans | Current typed routes, workspace execution, request reconciliation and native owner behavior |
| Fixture-server tests primarily exercising their own synthetic model | Production browser, controller-route, recipe and scale interaction witnesses |
| A fake NVS object's self-test | Production settings persistence, corruption handling and commit reconciliation using the enforcing fake |
| Historical dictionary-key hash, counts, sequence and arbitrary index checks | Compiled marshalling helpers checking key/value semantics and fixed-key allocation behavior |
| Exact private structure sizes | Failure retention and the existing aggregate 256-byte diagnostic snapshot budget |
| CMake source occurrence count and duplicate private helper-spelling checks | Compiled resource-history, thread-lock and SPI cleanup witnesses; applicable build integration checks |
| Exact UI copy, color and cache-version pins | Production browser interaction and cache-versioned asset loading checks |

Meaningful current failure paths remain covered: expired authority, stale
identity, bounded admission, unknown execution outcomes without automatic replay,
storage failure and release recovery. Browser operations remain token-free and
recipe editing remains covered during shots.

Stale fixtures were also aligned with current behavior: graph mask 31 and
invalid mask 32, the current graph settings key, pressure calibration, hardware
profile pins, UART capture settings and the actual job payload limit. Host-only
thread stack and clock shims, source extraction boundaries and reader
synchronization were corrected without changing firmware behavior. A native
process timeout remains a host stall bound, not a performance requirement.

## Verification

The final full Python run tested revision
`ad0291b23fbdc5e4f014f254aacd86393f9e2a58`, including concurrent firmware work:

```sh
PYTHONDONTWRITEBYTECODE=1 PYTHONPATH=. .venv/bin/python -m unittest discover -s tools -p 'test_*.py'
```

Result: **1,040 tests, exit 0, 13 skipped**, in 96.127 seconds. The run used local
loopback access for HTTP integration servers. The
captured output records the
result. All three JavaScript suites and the direct Bookoo, display geometry and
pressure native host scripts also exited 0 at that revision.

SDK/source/capture-dependent coverage remains partial. In addition to the 13
skips, `test_esp32s3_uart_clock.py` was not run because an ESP-IDF root was
unavailable. No firmware build, deployment, device timing measurement or physical
shot acceptance was performed for this test-only work.

The published-source success test now reads `workspace_framework.py`, which
fits the current source-size limit. Publishing the whole larger `workspace.py`
through that interface still exceeds its 65,536-byte limit; this runtime
limitation was not changed by the audit.
