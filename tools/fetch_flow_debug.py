#!/usr/bin/env python3
"""Fetch paged shot flow-debug records and emit validated JSONL."""

import argparse
import json
import math
import struct
import sys
import urllib.error
import urllib.parse
import urllib.request


SNAPSHOT = struct.Struct("<HH65sIIIQQHH6fBB10H10H5IH5f21f")
DECISION = struct.Struct("<HHIIIIQQQiii4fBB")
DECISION_WITH_ERROR = struct.Struct("<HHIIIIQQQiii4fBBh")
STAGED_DECISION = struct.Struct(DECISION_WITH_ERROR.format + "BB3f")
COMMAND = struct.Struct("<HHIIQQQQBBB")
KINDS = {1: "start_snapshot", 2: "decision", 3: "command", 4: "end_snapshot"}
DECISION_FLAGS = ("pressure_valid", "scale_valid", "ramp_complete",
                  "pressure_limited", "slew_limited", "learning_context_valid",
                  "learner_updated", "acknowledged", "staged", "pressure_ramp")


def decode(record):
    """Decode the packed V1 production wire layout without native padding."""
    kind = record.get("kind")
    if record.get("version") != 1 or kind not in KINDS:
        raise ValueError("unsupported flow-debug record kind or version")
    payload = bytes.fromhex(record.get("payload_hex", ""))
    layout = SNAPSHOT if kind in (1, 4) else DECISION if kind == 2 else COMMAND
    if kind == 2 and len(payload) == DECISION_WITH_ERROR.size:
        layout = DECISION_WITH_ERROR
    elif kind == 2 and len(payload) == STAGED_DECISION.size:
        layout = STAGED_DECISION
    if len(payload) != layout.size:
        raise ValueError("flow-debug payload length does not match its kind")
    values = layout.unpack(payload)
    if values[0] != record["version"]:
        raise ValueError("flow-debug envelope and payload versions differ")
    if kind in (1, 4):
        data = dict(zip(("format_version", "flags", "runtime_id",
                         "flow_revision", "model_revision", "recipe_revision",
                         "captured_us", "shot_start_us", "delay_ms",
                         "max_pressure_mbar", "drive_slew_percent_per_s",
                         "drive_exponent", "pressure_coefficient_per_bar",
                         "delay_learning_rate", "log_flow_observation_noise_sd",
                         "posterior_process_noise_per_shot", "flow_valid",
                         "pressure_valid"), values[:18]))
        data["runtime_id"] = data["runtime_id"].split(b"\0", 1)[0].decode("utf-8")
        data["flow_enabled"] = bool(data["flags"] & 1)
        data["posterior_valid"] = bool(data["flags"] & 2)
        data["flow_curve_cg_s"] = list(values[18:28])
        data["pressure_curve_mbar"] = list(values[28:38])
        data.update(zip(("independent_observations", "delay_observations",
                         "completed_shots", "dropped_decisions", "dropped_commands",
                         "posterior_delay_ms", "posterior_mean_drive_exponent",
                         "posterior_mean_pressure_coefficient_per_bar",
                         "covariance_nn", "covariance_nk", "covariance_kk"),
                        values[38:49]))
        data["delay_log_evidence"] = list(values[49:70])
    elif kind == 2:
        data = dict(zip(("format_version", "flags", "sequence", "pressure_sequence",
                         "scale_sequence", "independent_observations", "decision_us",
                         "pressure_received_us", "scale_received_us", "pressure_mbar",
                         "weight_cg", "reported_flow_cg_s", "target_flow_g_s",
                         "predicted_flow_g_s", "target_drive_percent",
                         "observed_prediction_error_g_s", "desired_percent",
                         "acknowledged_percent", "flow_error_percent", "stage",
                         "profile_pump", "forecast_bar", "preview_bar",
                         "shadow_drive_percent"), values))
        data.setdefault("flow_error_percent", 0)
        data["flags_set"] = [name for bit, name in enumerate(DECISION_FLAGS)
                             if data["flags"] & (1 << bit)]
    else:
        data = dict(zip(("format_version", "flags", "sequence", "desired_generation",
                         "sent_us", "acknowledged_us", "retry_deadline_us",
                         "finished_us", "percent", "result", "interface_mode"), values))
        data["result_name"] = {1: "ack", 2: "failed", 3: "stale"}.get(data["result"], "unknown")
        finish = data["acknowledged_us"] or data["finished_us"]
        data["elapsed_us"] = finish - data["sent_us"]
    if kind in (2, 3) and data["sequence"] != record.get("sequence"):
        raise ValueError("flow-debug envelope and payload sequences differ")
    # Invalid input/prediction floats remain in the raw payload; JSON uses null.
    data = {key: None if isinstance(value, float) and not math.isfinite(value)
            else value for key, value in data.items()}
    return dict(record, kind_name=KINDS[kind], payload_length=len(payload), data=data)


def fetch(base, shot_id, output):
    offset = 0
    expected_sequence = 0
    last_kind = None
    while True:
        query = urllib.parse.urlencode({"offset": offset, "limit": 4})
        url = f"{base.rstrip('/')}/v1/shots/{shot_id}/flow-debug?{query}"
        with urllib.request.urlopen(url, timeout=15) as response:
            envelope = json.load(response)
        page = envelope.get("value", envelope)
        if not isinstance(page, dict) or page.get("shot_id") != shot_id:
            raise ValueError("response shot identity does not match request")
        records = page.get("records")
        if not isinstance(records, list) or page.get("offset") != offset:
            raise ValueError("flow-debug page is malformed or out of order")
        if page.get("next_offset") != offset + len(records):
            raise ValueError("flow-debug page offset did not advance by row count")
        for record in records:
            if record.get("sequence") != expected_sequence:
                raise ValueError("flow-debug sequence is missing or duplicated")
            if expected_sequence == 0 and record.get("kind") != 1 or last_kind == 4:
                raise ValueError("flow-debug snapshot framing is invalid")
            record = decode(record)
            output.write(json.dumps(record, separators=(",", ":"), allow_nan=False) + "\n")
            last_kind = record["kind"]
            expected_sequence += 1
        if page.get("eof") is True:
            if last_kind == 4:
                return expected_sequence
            if expected_sequence:
                raise ValueError("flow-debug capture has no end snapshot")
            raise ValueError("selected shot has no flow-debug capture")
        if not records:
            raise ValueError("non-EOF page made no progress")
        offset = page["next_offset"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base_url", help="controller base URL, for example http://victoria.local")
    parser.add_argument("shot_id")
    parser.add_argument("output", help="output JSONL path")
    args = parser.parse_args()
    try:
        with open(args.output, "w", encoding="utf-8") as output:
            count = fetch(args.base_url, args.shot_id, output)
    except (OSError, ValueError, urllib.error.URLError, json.JSONDecodeError) as exc:
        print(f"flow debug fetch failed: {exc}", file=sys.stderr)
        return 1
    print(f"wrote {count} records for shot {args.shot_id} to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
