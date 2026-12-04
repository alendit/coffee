#!/usr/bin/env python3
"""Fit the learned pump response seed from local complete shot recordings."""

import argparse
import bisect
import hashlib
import json
import math
from pathlib import Path


DELAY_CANDIDATES_MS = tuple(range(0, 5001, 250))
SCALE_AVERAGING_LEAD_US = 500_000
ONSET_WARMUP_US = 5_000_000
MAX_INTERPOLATION_GAP_US = 1_000_000
MIN_FLOW_G_S = 0.05
MAX_FLOW_G_S = 10.0
MIN_DRIVE_PERCENT = 40.0
MIN_PRESSURE_BAR = 0.5
DRIVE_EXPONENT_BOUNDS = (0.1, 10.0)
PRESSURE_COEFFICIENT_BOUNDS = (0.0, 2.0)


def rows(part):
    """Expand a columns-v1 section into dictionaries, dropping quality rows."""
    columns = part["columns"]
    if isinstance(columns, list):
        return [dict(zip(columns, item)) for item in part["items"]]
    result = []
    for item in part["items"]:
        kind = item[0]
        if kind in columns:
            result.append(dict(zip(columns[kind], item[1:])))
    return result


def interpolate(times, values, at_us,
                max_gap_us=MAX_INTERPOLATION_GAP_US):
    index = bisect.bisect_left(times, at_us)
    if index == 0 or index == len(times):
        return None
    left_time = times[index - 1]
    right_time = times[index]
    if right_time - left_time > max_gap_us:
        return None
    fraction = (at_us - left_time) / (right_time - left_time)
    return values[index - 1] * (1.0 - fraction) + values[index] * fraction


def free_flow_at(flow_curve_cg_s, drive_percent):
    envelope = [0.0]
    for value in flow_curve_cg_s:
        envelope.append(max(envelope[-1], value / 100.0))
    drive = min(100.0, max(0.0, float(drive_percent)))
    index = min(9, max(0, int(drive // 10)))
    fraction = (drive - index * 10.0) / 10.0
    return envelope[index] + fraction * (envelope[index + 1] - envelope[index])


def pressure_window_is_admissible(times, pressures_mbar, start_us, end_us,
                                  opv_threshold_mbar):
    """Reject recorded or interpolated OPV pressure anywhere in a window."""
    if start_us > end_us:
        return False
    inside = bisect.bisect_left(times, start_us)
    after = bisect.bisect_right(times, end_us)
    if inside == after:
        return False
    first_segment = max(0, bisect.bisect_right(times, start_us) - 1)
    for index in range(first_segment + 1, len(times)):
        if times[index - 1] >= end_us:
            break
        if times[index] > start_us and times[index - 1] < end_us and \
                times[index] - times[index - 1] > MAX_INTERPOLATION_GAP_US:
            return False
    if max(pressures_mbar[inside:after]) >= opv_threshold_mbar:
        return False
    start_pressure = interpolate(times, pressures_mbar, start_us)
    end_pressure = interpolate(times, pressures_mbar, end_us)
    return start_pressure is not None and end_pressure is not None and \
        start_pressure < opv_threshold_mbar and \
        end_pressure < opv_threshold_mbar


def invalid_interval_intersects(intervals, start_us, end_us):
    return any(first_us <= end_us and last_us >= start_us
               for first_us, last_us in intervals)


def response_window_is_admissible(times, pressures_mbar, start_us, end_us,
                                  opv_threshold_mbar, invalid_intervals):
    return pressure_window_is_admissible(times, pressures_mbar, start_us,
        end_us, opv_threshold_mbar) and not invalid_interval_intersects(
            invalid_intervals, start_us, end_us)


def pressure_loss_intervals(quality_rows):
    intervals = []
    for row in quality_rows:
        first_us = row.get("loss_first_received_us")
        last_us = row.get("loss_last_received_us")
        if first_us is None and last_us is None:
            first_us = last_us = row.get("received_us")
        elif first_us is None:
            first_us = last_us
        elif last_us is None:
            last_us = first_us
        if type(first_us) is not int or type(last_us) is not int:
            continue
        intervals.append((min(first_us, last_us), max(first_us, last_us)))
    return intervals


def load_calibration(path):
    record = json.loads(Path(path).read_text())
    settings = record.get("settings")
    if not isinstance(settings, dict):
        raise ValueError("calibration snapshot must contain a settings object")
    flow = settings.get("flow_curve_cg_s")
    pressure = settings.get("pressure_curve_mbar")
    if not isinstance(flow, list) or len(flow) != 10 or \
            not isinstance(pressure, list) or len(pressure) != 10:
        raise ValueError("calibration requires ten flow and pressure points")
    if any(type(value) is not int or value < 0 for value in flow) or \
            any(type(value) is not int or value < 0 for value in pressure):
        raise ValueError("calibration table points must be nonnegative integers")
    q_max = max(flow) / 100.0
    opv_threshold = max(pressure) - 500
    if q_max <= 0.0 or opv_threshold <= 0:
        raise ValueError("calibration must provide positive flow and OPV ceilings")
    return settings, q_max, opv_threshold


def load_recording(path, flow_curve_cg_s):
    data = json.loads(Path(path).read_text())
    if data.get("format") != "columns-v1" or \
            data.get("error") is not None or \
            not isinstance(data.get("shot"), dict) or \
            data["shot"].get("status") != "complete":
        raise ValueError("recording must be a complete columns-v1 shot")
    shot = data["shot"]
    pressure_event_rows = rows(data["pressure_events"])
    quality_rows = [row for row in pressure_event_rows
                    if "reason" in row or "count" in row]
    invalid_pressure_intervals = pressure_loss_intervals(quality_rows)
    pressure_rows = [row for row in pressure_event_rows
        if row.get("pressure_valid") is True and
           row.get("has_filtered_pressure") is True and
           not row.get("quality_flags")]
    pressure_rows.sort(key=lambda row: row["received_us"])
    pressure_times = [row["received_us"] for row in pressure_rows]
    pressure_values = [float(row["filtered_pressure_millibar"])
                       for row in pressure_rows]

    machine_rows = rows(data["samples"])
    machine_times = [(row["interval_start_us"] + row["interval_end_us"]) /
                     2.0 for row in machine_rows]
    machine_drives = [float(row["pump_strength_percent"])
                      for row in machine_rows]

    scale_rows = rows(data["scale_events"])
    scale_rows.sort(key=lambda row: row["received_us"])
    shot_start = shot.get("start_monotonic_us")
    onset_candidates = [shot_start]
    for key in ("normal_brew_start_us", "cup_onset_us"):
        if shot.get(key) is not None:
            onset_candidates.append(shot[key])
    source_start = max(onset_candidates)
    return {
        "shot": shot,
        "pressure_times": pressure_times,
        "pressure_values_mbar": pressure_values,
        "invalid_pressure_intervals": invalid_pressure_intervals,
        "machine_times": machine_times,
        "machine_drives": machine_drives,
        "scale_rows": scale_rows,
        "source_start_us": source_start,
        "end_us": shot["end_monotonic_us"],
        "flow_curve_cg_s": flow_curve_cg_s,
        "path": Path(path),
    }


def observations_for_delay(recordings, delay_ms, q_max, opv_threshold_mbar):
    observations = []
    delay_us = delay_ms * 1000
    for recording in recordings:
        for row in recording["scale_rows"]:
            sample_time = row["received_us"]
            source_time = sample_time - delay_us
            if source_time < recording["source_start_us"] + ONSET_WARMUP_US or \
                    sample_time > recording["end_us"] or \
                    row.get("quality_flags"):
                continue
            observed = row.get("reported_flow_cg_s")
            if observed is None:
                continue
            observed_flow = observed / 100.0
            if observed_flow <= MIN_FLOW_G_S or observed_flow > MAX_FLOW_G_S:
                continue
            pressure_mbar = interpolate(recording["pressure_times"],
                recording["pressure_values_mbar"], source_time)
            drive = interpolate(recording["machine_times"],
                recording["machine_drives"], source_time)
            if pressure_mbar is None or drive is None or \
                    pressure_mbar / 1000.0 < MIN_PRESSURE_BAR or \
                    drive <= MIN_DRIVE_PERCENT:
                continue
            window_start = source_time - SCALE_AVERAGING_LEAD_US
            if not response_window_is_admissible(
                    recording["pressure_times"],
                    recording["pressure_values_mbar"], window_start,
                    sample_time, opv_threshold_mbar,
                    recording["invalid_pressure_intervals"]):
                continue
            free_flow = free_flow_at(recording["flow_curve_cg_s"], drive)
            if free_flow <= 0.0 or free_flow > q_max:
                continue
            observations.append({
                "free_flow_g_s": free_flow,
                "pressure_bar": pressure_mbar / 1000.0,
                "observed_flow_g_s": observed_flow,
                "drive_percent": drive,
                "shot_id": recording["shot"]["id"],
                "source_us": int(source_time),
                "scale_us": sample_time,
            })
    return observations


def fit_two_parameter(observations, q_max):
    sum_xx = sum_xz = sum_zz = 0.0
    sum_xy = sum_zy = 0.0
    for item in observations:
        x = math.log(item["free_flow_g_s"] / q_max)
        z = -item["pressure_bar"]
        y = math.log(item["observed_flow_g_s"] / q_max)
        sum_xx += x * x
        sum_xz += x * z
        sum_zz += z * z
        sum_xy += x * y
        sum_zy += z * y
    determinant = sum_xx * sum_zz - sum_xz * sum_xz
    if sum_xx <= 1e-6 or sum_zz <= 1e-6 or \
            determinant <= sum_xx * sum_zz * 0.001:
        return None
    exponent = (sum_xy * sum_zz - sum_zy * sum_xz) / determinant
    pressure_coefficient = (sum_zy * sum_xx - sum_xy * sum_xz) / determinant
    if not DRIVE_EXPONENT_BOUNDS[0] <= exponent <= DRIVE_EXPONENT_BOUNDS[1] or \
            not PRESSURE_COEFFICIENT_BOUNDS[0] <= pressure_coefficient <= \
                PRESSURE_COEFFICIENT_BOUNDS[1]:
        return None
    log_squared_error = 0.0
    flow_squared_error = 0.0
    for item in observations:
        x = math.log(item["free_flow_g_s"] / q_max)
        y = math.log(item["observed_flow_g_s"] / q_max)
        predicted_log = exponent * x - pressure_coefficient * item["pressure_bar"]
        predicted_flow = q_max * math.exp(predicted_log)
        log_squared_error += (predicted_log - y) ** 2
        flow_squared_error += (predicted_flow -
                              item["observed_flow_g_s"]) ** 2
    count = len(observations)
    return {
        "drive_exponent": exponent,
        "pressure_coefficient_per_bar": pressure_coefficient,
        "observations": count,
        "log_rmse": math.sqrt(log_squared_error / count),
        "flow_rmse_g_s": math.sqrt(flow_squared_error / count),
    }


def flow_rmse_for(observations, q_max, drive_exponent,
                  pressure_coefficient_per_bar):
    if not observations:
        return None
    squared_error = 0.0
    for item in observations:
        predicted = q_max * (item["free_flow_g_s"] / q_max) ** drive_exponent * \
            math.exp(-pressure_coefficient_per_bar * item["pressure_bar"])
        squared_error += (predicted - item["observed_flow_g_s"]) ** 2
    return math.sqrt(squared_error / len(observations))


def fit_seed(calibration_settings, recordings):
    flow_curve = calibration_settings["flow_curve_cg_s"]
    q_max = max(flow_curve) / 100.0
    pressure_threshold = max(calibration_settings["pressure_curve_mbar"]) - 500
    candidates = {
        delay: observations_for_delay(recordings, delay, q_max,
                                      pressure_threshold)
        for delay in DELAY_CANDIDATES_MS
    }
    common_keys = set.intersection(*[
        {(item["shot_id"], item["scale_us"]) for item in observations}
        for observations in candidates.values()])
    common = {}
    for delay, observations in candidates.items():
        common[delay] = [item for item in observations
                         if (item["shot_id"], item["scale_us"]) in common_keys]

    scored = []
    for delay in DELAY_CANDIDATES_MS:
        fit = fit_two_parameter(common[delay], q_max)
        if fit is not None:
            scored.append((fit["log_rmse"], delay, fit))
    if not scored:
        raise ValueError("no delay candidate has an identifiable bounded fit")
    _, selected_delay, selected_fit = min(scored)
    selected = common[selected_delay]
    per_shot = []
    for recording in recordings:
        shot_id = recording["shot"]["id"]
        shot_observations = [item for item in selected
                             if item["shot_id"] == shot_id]
        if not shot_observations:
            continue
        per_shot.append({"id": shot_id,
            "observations": len(shot_observations),
            "flow_rmse_g_s": round(flow_rmse_for(shot_observations, q_max,
                selected_fit["drive_exponent"],
                selected_fit["pressure_coefficient_per_bar"]), 11)})
    return {
        "drive_exponent": selected_fit["drive_exponent"],
        "pressure_coefficient_per_bar":
            selected_fit["pressure_coefficient_per_bar"],
        "delay_ms": selected_delay,
        "observations": len(selected),
        "opv_exclusion_threshold_mbar": pressure_threshold,
        "free_flow_max_g_s": q_max,
        "log_rmse": selected_fit["log_rmse"],
        "flow_rmse_g_s": selected_fit["flow_rmse_g_s"],
        "shots": per_shot,
        "candidate_scores": [{"delay_ms": delay,
            "observations": len(common[delay]),
            "log_rmse": fit["log_rmse"]}
            for _, delay, fit in sorted(scored)],
    }


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(65536), b""):
            digest.update(block)
    return digest.hexdigest()


def build_report(calibration_path, recordings_path):
    settings, q_max, threshold = load_calibration(calibration_path)
    paths = sorted(Path(recordings_path).glob("*.json"))
    if not paths:
        raise ValueError("recordings directory contains no JSON files")
    recordings = [load_recording(path, settings["flow_curve_cg_s"])
                  for path in paths]
    report = fit_seed(settings, recordings)
    report["equation"] = "Qmax*(F(u)/Qmax)^drive_exponent*exp(-pressure_coefficient_per_bar*P_bar)"
    report["source_identities"] = {
        "calibration": {"file": Path(calibration_path).name,
                        "sha256": sha256(calibration_path)},
        "recordings": [{"file": path.name,
            "sha256": sha256(path),
            "shot_id": recording["shot"]["id"]}
            for path, recording in zip(paths, recordings)],
    }
    report["eligibility"] = {
        "common_delay_candidates_ms": list(DELAY_CANDIDATES_MS),
        "source_warmup_us": ONSET_WARMUP_US,
        "scale_averaging_lead_us": SCALE_AVERAGING_LEAD_US,
        "maximum_interpolation_gap_us": MAX_INTERPOLATION_GAP_US,
        "minimum_observed_flow_g_s_exclusive": MIN_FLOW_G_S,
        "maximum_observed_flow_g_s_inclusive": MAX_FLOW_G_S,
        "minimum_source_drive_percent_exclusive": MIN_DRIVE_PERCENT,
        "minimum_source_pressure_bar_inclusive": MIN_PRESSURE_BAR,
        "window_endpoint_pressure_interpolation": True,
        "pressure_quality_loss_intervals": sum(
            len(recording["invalid_pressure_intervals"])
            for recording in recordings),
    }
    if report["opv_exclusion_threshold_mbar"] != threshold or \
            report["free_flow_max_g_s"] != q_max:
        raise ValueError("internal calibration summary mismatch")
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calibration", required=True,
                        help="full local target-flow settings snapshot JSON")
    parser.add_argument("--recordings", required=True,
                        help="directory of complete columns-format recordings")
    parser.add_argument("--output", help="optional local JSON report path")
    args = parser.parse_args(argv)
    try:
        report = build_report(args.calibration, args.recordings)
    except (OSError, KeyError, TypeError, ValueError, json.JSONDecodeError) as exc:
        parser.error(str(exc))
    encoded = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.output:
        Path(args.output).write_text(encoded)
    else:
        print(encoded, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
