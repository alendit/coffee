"""Fit and check a 500 ms pressure forecast on separate, ordered shots.

Pass decoded flow-debug JSONL files in chronological order. For approximate
replay of older column recordings supply --calibration and --stage as well.
"""
import argparse
from bisect import bisect_right
import json
import math
from pathlib import Path
from statistics import mean

from tools.seed_pump_flow_model import free_flow_at, interpolate, rows


HORIZON_US = 500_000


def requested_samples(path, settings, stage):
    """Only legacy archives need an explicit stage and a drive proxy."""
    recording = json.loads(path.read_text())
    shot = recording["shot"]
    exits = {event["stage"]: event for event in shot["stage_trace"]
             if event["reason"] == "stage_exit"}
    if stage not in exits or exits[stage]["pump"] != "pressure":
        raise ValueError(f"{path}: no completed pressure stage {stage}")
    start = shot["start_monotonic_us"]
    left = start + (exits[stage - 1]["elapsed_ms"] * 1000 if stage else 0)
    right = start + exits[stage]["elapsed_ms"] * 1000
    pressure = [row for row in rows(recording["pressure_events"])
                if row.get("has_filtered_pressure") and row["pressure_valid"]
                and not row["quality_flags"] and left <= row["received_us"] < right]
    times = [row["received_us"] for row in pressure]
    curve = settings["flow_curve_cg_s"]
    maximum = max(curve) / 100
    for sample in rows(recording["samples"]):
        at, drive = sample["interval_end_us"], sample["pump_strength_percent"]
        index = bisect_right(times, at) - 1
        if (index < 0 or drive is None or sample["quality_flags"]
                or at >= right or at - times[index] > 150_000):
            continue
        p = pressure[index]["filtered_pressure_millibar"] / 1000
        ratio = free_flow_at(curve, drive) / maximum
        q = maximum * ratio ** settings["drive_exponent"] * math.exp(
            -settings["pressure_coefficient_per_bar"] * p)
        yield times[index], p, q, stage, None


def captured_samples(path):
    records = [json.loads(line) for line in path.read_text().splitlines() if line.strip()]
    if (not records or records[0]["kind"] != 1 or records[-1]["kind"] != 4
            or any(r["sequence"] != i for i, r in enumerate(records))):
        raise ValueError(f"{path}: expected one complete flow-debug capture")
    for record in records:
        if record["kind"] != 2:
            continue
        d = record["data"]
        flags = d["flags_set"]
        if "pressure_valid" not in flags or "pressure_ramp" not in flags:
            continue
        q = d["predicted_flow_g_s"] if "acknowledged" in flags else None
        yield (d["pressure_received_us"], d["pressure_mbar"] / 1000,
               q, d["stage"], d["forecast_bar"])


def examples(samples, max_gap):
    events = list(samples)
    times = [s[0] for s in events]
    pressures = [s[1] for s in events]
    for i, (at, p, q, stage, forecast) in enumerate(events):
        if not i or q is None or events[i - 1][3] != stage:
            continue
        dt = at - times[i - 1]
        if not 0 < dt <= max_gap:
            continue
        end = at + HORIZON_US
        j = bisect_right(times, end - 1)
        if j >= len(times) or events[j][3] != stage:
            continue
        if any(not 0 < times[k] - times[k - 1] <= max_gap for k in range(i + 1, j + 1)):
            continue
        actual = interpolate(times, pressures, end, max_gap)
        slope = (p - pressures[i - 1]) * 1_000_000 / dt
        yield [1.0, p, slope, q], actual - p, forecast


def report(shots):
    if any(not shot for shot in shots):
        raise ValueError("no usable ramp window in one or more shots")
    test = shots[-1]
    result = {"test_windows": len(test),
              "constant_mae_bar": mean(abs(y) for _, y, _ in test)}
    recorded = [abs(pred - x[1] - y) for x, y, pred in test if pred is not None]
    if recorded:
        result.update(shadow_windows=len(recorded), shadow_mae_bar=mean(recorded),
                      shadow_constant_mae_bar=mean(abs(y) for _, y, pred in test
                                                   if pred is not None),
                      shadow_max_error_bar=max(recorded))
    if len(shots) > 1:
        import numpy as np

        train = [row for shot in shots[:-1] for row in shot]
        x, y, _ = zip(*train)
        beta, _, rank, _ = np.linalg.lstsq(x, y, rcond=None)
        if rank != 4:
            raise ValueError("training ramps do not identify all four coefficients")
        errors = [abs(np.dot(b, beta) - delta) for b, delta, _ in test]
        result.update(train_windows=len(train), coefficients=beta.tolist(),
                      test_mae_bar=float(np.mean(errors)), test_max_error_bar=float(max(errors)))
    elif not recorded:
        raise ValueError("provide training shots before the test shot or a shadow capture")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("shots", type=Path, nargs="+", help="last shot is held out")
    parser.add_argument("--calibration", type=Path, help="archived flow settings JSON")
    parser.add_argument("--stage", type=int, help="zero-based ramp index in old recordings")
    args = parser.parse_args()
    if (args.stage is None) != (args.calibration is None):
        parser.error("--stage and --calibration must be supplied together")
    try:
        if len({path.resolve() for path in args.shots}) != len(args.shots):
            raise ValueError("use distinct shots")
        if args.calibration:
            settings = json.loads(args.calibration.read_text())
            shots = [list(examples(requested_samples(p, settings, args.stage), 650_000))
                     for p in args.shots]
        else:
            shots = [list(examples(captured_samples(p), 300_000)) for p in args.shots]
        print(json.dumps(dict(report(shots), test_shot=str(args.shots[-1]),
                              drive="requested proxy" if args.calibration else "acknowledged"),
                         indent=2, allow_nan=False))
    except (KeyError, OSError, ValueError, IndexError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
