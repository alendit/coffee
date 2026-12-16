"""Replay recorded pressure-stage handoffs through the host-native pump decision."""

import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlencode

from firmware.coffee_control_flow_settings import normalize_target_flow_settings
from tools.seed_pump_flow_model import rows
from tools.rust_host import rust_link_args
from tools.workspace_connection import (WorkspaceConnection, WorkspaceConnectionError,
                                        load_private_token)


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_CONFIG = ROOT / ".local/workspace.json"
FORMAT = "pressure-handoff-v1"
PRESSURE_WINDOW_US = 500_000
PUMP_WINDOW_US = 1_000_000


def recipe_definition(client, runtime_id, shot):
    recipe_id, revision = shot["recipe_id"], shot["recipe_revision"]
    query = urlencode({"runtime_id": runtime_id, "recipe_id": recipe_id, "revision": revision})
    job_id = client.request("GET", "/v1/recipes?" + query)["job_id"]
    path = "/v1/recipes/jobs/%d?%s" % (job_id, urlencode({"runtime_id": runtime_id}))
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        job = client.request("GET", path)
        if job["state"] == "completed":
            value = job["value"]
            if (value.get("id"), value.get("revision"), value.get("profile_kind")) != (
                    recipe_id, revision, "stages"):
                raise ValueError("recording does not resolve to an exact staged recipe revision")
            return value["profile"]["definition"]
        if job["state"] == "failed":
            raise ValueError("could not read recorded recipe revision: %s" % job.get("error"))
        time.sleep(0.05)
    raise ValueError("timed out reading recorded recipe revision")


def handoff_cases(recording, definition):
    shot = recording["shot"]
    start = shot["start_monotonic_us"]
    stages = definition["stages"]
    pressure = [(p["received_us"] - start, p["filtered_pressure_millibar"])
                for p in rows(recording["pressure_events"])
                if p.get("pressure_valid") is True and p.get("has_filtered_pressure") is True
                and not p.get("quality_flags")]
    drives = sorted((p["interval_end_us"] - start, p["pump_strength_percent"])
                    for p in rows(recording["samples"])
                    if type(p.get("pump_strength_percent")) is int)
    stage_started = 0
    active_stage = 0
    cases = []
    for event in shot.get("stage_trace", []):
        # Native stage traces record the outgoing stage on each advance.
        if event.get("reason") != "stage_exit" or event.get("action") != 1:
            continue
        index = event["stage"]
        at = event["elapsed_ms"] * 1000
        if index != active_stage or at < stage_started:
            raise ValueError("shot %s has a gap in its stage trace" % shot["id"])
        active_stage += 1
        previous_start, stage_started = stage_started, at
        if index + 1 >= len(stages):
            continue
        previous, following = stages[index:index + 2]
        if previous["exits"][event["rule"]]["axis"] not in ("stage_time", "shot_time") or any(
                stage["pump"]["target"] != "pressure" for stage in (previous, following)):
            continue
        nearest = min(pressure, default=None, key=lambda p: abs(p[0] - at))
        before = next((p for p in reversed(drives) if p[0] < at), None)
        after = next((p for p in drives if p[0] >= at), None)
        if (nearest is None or abs(nearest[0] - at) > PRESSURE_WINDOW_US or
                before is None or at - before[0] > PUMP_WINDOW_US or
                after is None or after[0] - at > PUMP_WINDOW_US):
            raise ValueError("shot %s lacks pressure or pump samples near %.3f s" %
                             (shot["id"], at / 1e6))
        cases.append({"stage": index, "stage_start_us": previous_start,
                      "handoff_us": at, "pressure": nearest,
                      "prior_drive": before, "recorded_drive": after,
                      "previous_target_bar": event["target"]})
    if not cases:
        raise ValueError("shot %s has no time-triggered pressure-to-pressure advance" % shot["id"])
    return cases


def capture(config_path, ids):
    config = json.loads(config_path.read_text())
    if not config.get("token"):
        config["token"] = load_private_token(config_path.resolve().parent /
                                             "atomic-bigbang/workspace_secrets.board.py")
    client = WorkspaceConnection(config, timeout=30)
    health = client.request("GET", "/v1/health")
    model = client.request("GET", "/v1/auto-flow")
    runtime = health["runtime_id"]
    if model["runtime_id"] != runtime or not (model["flow_model_flow_valid"] and
                                               model["flow_model_pressure_valid"]):
        raise ValueError("controller runtime changed or calibration is unavailable")
    if not ids:
        page = client.request("GET", "/v1/shots?offset=0&limit=2")
        ids = [row["id"] for row in page["items"]]
        if len(ids) != 2:
            raise ValueError("fewer than two shots are available; pass a shot ID explicitly")
    entries = []
    definitions = {}
    for shot_id in ids:
        if re.fullmatch(r"[a-z0-9_-]{1,32}", shot_id) is None:
            raise ValueError("invalid shot ID: %s" % shot_id)
        recording = client.request("GET", "/v1/shots/%s/recording?format=columns" % shot_id)
        shot = recording["shot"]
        if (recording.get("format") != "columns-v1" or recording.get("error") is not None or
                shot["id"] != shot_id or shot["status"] != "complete" or
                not all(recording[key].get("eof") is True for key in ("samples", "pressure_events"))):
            raise ValueError("recording %s is incomplete or does not match" % shot_id)
        key = (shot["recipe_id"], shot["recipe_revision"])
        if key not in definitions:
            definitions[key] = recipe_definition(client, runtime, shot)
        definition = definitions[key]
        entries.append({"shot_id": shot_id, "start_utc_us": shot["start_utc_us"],
                        "recipe_id": key[0], "recipe_revision": key[1],
                        "shot_runtime_id": shot["runtime_id"],
                        "definition": definition, "cases": handoff_cases(recording, definition)})
    return {"format": FORMAT, "captured_at_utc": datetime.now(timezone.utc).isoformat(),
            "capture_runtime_id": runtime, "capture_firmware_version": health["firmware_version"],
            "flow_model_revision": model["flow_model_revision"], "settings": model["settings"],
            "shots": entries}


def replay(data, ref):
    if data["format"] != FORMAT or not data["shots"]:
        raise ValueError("unsupported or empty handoff capture")
    settings = normalize_target_flow_settings(data["settings"])
    if not settings["flow_curve_cg_s"] or not settings["pressure_curve_mbar"]:
        raise ValueError("replay requires both calibration tables")
    revision = subprocess.check_output(
        ["git", "rev-parse", "--verify", "--end-of-options", (ref or "HEAD") + "^{commit}"],
        cwd=ROOT, text=True).strip()
    print("Controller code", revision, "(archived revision)" if ref else "(current working tree)")
    print("Calibration model %s captured on firmware %s" %
          (data["flow_model_revision"], data["capture_firmware_version"]))
    with tempfile.TemporaryDirectory(prefix="coffee-pressure-replay-") as temporary:
        tmp = Path(temporary)
        source = ROOT
        if ref:
            source = tmp
            archive = tmp / "source.tar"
            with archive.open("wb") as stream:
                # Old controller revisions predate the Rust crate. When a
                # manifest exists, compile the library at the replay revision.
                manifests = subprocess.check_output(
                    ["git", "ls-tree", "--name-only", revision, "Cargo.toml", "Cargo.lock", "build.rs"],
                    cwd=ROOT, text=True).splitlines()
                subprocess.run(["git", "archive", revision, "firmware", *manifests], cwd=ROOT,
                               stdout=stream, check=True)
            subprocess.run(["tar", "-xf", str(archive), "-C", str(source)], check=True)
        native = source / "firmware/native_transport"
        link = rust_link_args(source) if (source / "Cargo.toml").exists() else []
        runner = tmp / "replay"
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror", "-I", str(native),
                        str(ROOT / "tools/native_transport/replay_pressure_handoff.cpp"),
                        str(native / "brew_pump_decision.cpp"), *link, "-o", str(runner)], check=True)
        plan = tmp / "recipe.bin"
        for shot in data["shots"]:
            if shot["shot_runtime_id"] != data["capture_runtime_id"]:
                print("Warning: calibration was captured on a different runtime from", shot["shot_id"])
            with plan.open("wb") as out:
                subprocess.run([sys.executable, "-B", "-c",
                                "import json,sys; from firmware.recipe_profiles import compile_definition; "
                                "sys.stdout.buffer.write(compile_definition(json.load(sys.stdin)))"],
                               cwd=source, input=json.dumps(shot["definition"]), text=True,
                               stdout=out, check=True)
            for case in shot["cases"]:
                at = case["handoff_us"]
                pressure_at, pressure = case["pressure"]
                before, after = case["prior_drive"][1], case["recorded_drive"][1]
                args = (case["stage"], case["stage_start_us"], at, min(at, pressure_at), pressure,
                        before, case["previous_target_bar"], settings["max_pressure_mbar"],
                        settings["drive_exponent"], settings["pressure_coefficient_per_bar"],
                        *settings["flow_curve_cg_s"], *settings["pressure_curve_mbar"])
                run = subprocess.run([str(runner), str(plan)], input=" ".join(map(str, args)),
                                     text=True, stdout=subprocess.PIPE, check=True)
                target, requested = run.stdout.split()
                stages = shot["definition"]["stages"]
                left, right = stages[case["stage"]:case["stage"] + 2]
                print("%s  %s → %s at %.3f s | pressure sample %+.0f ms | target %s bar | "
                      "recorded %s%% → %s%% | replay %s%% → %s%%" % (
                          shot["shot_id"], left["name"], right["name"], at / 1e6,
                          (pressure_at - at) / 1000, target, before, after, before, requested))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("shot_ids", nargs="*", help="completed shot IDs, default: two newest recordings")
    parser.add_argument("--config", type=Path, help="private controller config, default: .local/workspace.json")
    parser.add_argument("--save-input", type=Path, help="save a new offline capture without credentials")
    parser.add_argument("--input", type=Path, help="replay an offline capture without contacting the controller")
    parser.add_argument("--ref", help="compile firmware sources from this Git revision instead of the working tree")
    args = parser.parse_args(argv)
    if args.input and (args.config or args.save_input or args.shot_ids):
        parser.error("--input is an offline capture and cannot be combined with live capture options")
    try:
        data = (json.loads(args.input.read_text()) if args.input else
                capture(args.config or DEFAULT_CONFIG, args.shot_ids))
        if args.save_input:
            args.save_input.parent.mkdir(parents=True, exist_ok=True)
            descriptor = os.open(args.save_input, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
            with os.fdopen(descriptor, "w") as stream:
                json.dump(data, stream, indent=2)
                stream.write("\n")
            print("Saved replay input", args.save_input)
        replay(data, args.ref)
    except (OSError, ValueError, KeyError, TypeError, WorkspaceConnectionError,
            subprocess.CalledProcessError) as exc:
        parser.exit(1, "Pressure replay failed: %s\n" % exc)


if __name__ == "__main__":
    main()
