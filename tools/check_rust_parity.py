"""Re-run deterministic differential witnesses against the unported upstream."""
import gzip
import json
import os
from pathlib import Path
import struct
import re
import subprocess
import tempfile

from tools.rust_host import rust_library, rust_link_args

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = "b992e86366c965ee872e5d42815d8cfc11236341"
SOURCES = ("brew_pid.c", "brew_output_stop_decision.cpp", "pressure_sensor.c",
           "bookoo_scale.c", "bookoo_scale_timer.c", "bookoo_scale_lifecycle.c",
           "temperature_learning.c", "transport_core.c", "control_core.c", "ota_transaction.c",
           "usb_ota_poc.c")


def upstream(name):
    return subprocess.check_output(
        ["git", "show", f"{UPSTREAM}:firmware/native_transport/{name}"],
        cwd=ROOT, text=True)


def replay(damaged=False):
    stream = bytearray()
    start = None
    with gzip.open(ROOT / "tools/fixtures/captures/brew-shot.jsonl.gz", "rt") as rows:
        for index, line in enumerate(rows):
            row = json.loads(line)
            if start is None:
                start = row["elapsed_us"]
            direction = {"lcc": 0, "gicar": 1}[row["source"]]
            payload = bytearray.fromhex(row["hex"])
            if damaged:
                # Insert stray headers, truncate frames, corrupt checksums
                # and skip records so held prefixes cross the timeout.
                if index % 17 == 0:
                    continue
                if index % 7 == 0:
                    payload[:0] = payload[:2]
                if index % 3 == 0:
                    payload[-1] ^= 0x40
                if index % 5 == 0:
                    del payload[-2:]
            for byte in payload:
                stream.extend(struct.pack("<QBB", row["elapsed_us"] - start + 100, direction, byte))
    stream.extend(bytes(8))
    return stream


def compare_telemetry(work, flags, archive):
    # Extract the original prefix shifters and graph sampler unchanged.
    # The reference observes the wire boundary before shot side effects.
    def source(name):
        return upstream("data_plane_" + name + ".inc.hpp")

    def interval(name, start, end=None):
        data = source(name)
        return data[data.index(start):data.index(end) if end else None]

    reference = work / "original_telemetry.hpp"
    reference.write_text(
        interval("machine_events", "int adc_value(") + "\n" +
        interval("gicar_parser", "void feed_gicar(") + "\n" +
        interval("lcc_parser", "void feed_lcc(") + "\n" +
        interval("telemetry_thermal_history", "void heater_prune(", "int32_t thermal_milli(") +
        interval("telemetry_cleaning_state", "void set_steam_mode(") +
        "\nvoid publish(TelemetryState *state, uint64_t now) {\n"
        "    heater_prune(state, now);\n" +
        interval("telemetry_publish", "    if (state->graph_at_us", "    publish_machine_snapshot(") +
        "}\n")
    binary = work / "telemetry"
    subprocess.run(["c++", "-std=c++17", "-I", work, *flags,
                    ROOT / "tools/native_transport/compare_telemetry.cpp",
                    archive, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True, input=replay() + replay(damaged=True))


def compare_display(work, flags, archive):
    # The reference frame also needs the upstream temperature classifier.
    # Comparing it with the classifier that ships in Rust must stay independent.
    model = upstream("display_model.h")
    plane = upstream("data_plane.h")
    start = plane.index("static inline coffee_machine_timer_state_t coffee_machine_temperature_state(")
    end = plane.index("static inline const char *coffee_machine_temperature_label(", start)
    (work / "original_model.h").write_text(
        '#include "data_plane.h"\n' + plane[start:end] + model)
    binary = work / "display"
    subprocess.run(["cc", "-std=c11", "-I", work, *flags,
                    ROOT / "tools/native_transport/compare_display.c",
                    archive, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True)
    helpers = model[model.index("static inline int coffee_display_profile_pump("):]
    (work / "original_objectives.h").write_text(helpers[:helpers.index("typedef struct {")])
    (work / "original_bindings.hpp").write_text(upstream("display_bindings.hpp"))
    subprocess.run(["c++", "-std=c++11", "-I", work, *flags,
                    ROOT / "tools/native_transport/compare_labels.cpp",
                    archive, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True)
    original = work / "original"
    original.mkdir(exist_ok=True)
    owner = upstream("data_plane_display_owner.inc.hpp")
    (original / "update.hpp").write_text(
        owner[owner.index("template <typename Canvas>\nvoid display_ota_draw_text("):
              owner.index("bool take_display_button_wake(")])
    (original / "ota_display.h").write_text(upstream("ota_display.h"))
    helpers = upstream("data_plane_display_helpers.inc.hpp")
    (original / "plot.hpp").write_text(
        helpers[helpers.index("constexpr uint8_t kTaskGraphTemperature"):helpers.index("bool display_ui_command_valid(")])
    render = upstream("display_render.hpp")
    (original / "pages.hpp").write_text(
        render[render.index("static void fit_plan_text("):render.index("void display_live_graph(")]
        + render[render.index("static void display_version("):render.index("void display_retained_apply(")])
    for name in ("ready_graph.h", "display_chart.h", "display_shot_plot.hpp", "display_standby.hpp"):
        (original / name).write_text(upstream(name))
    subprocess.run(["c++", "-std=c++11", "-I", work, *flags,
                    ROOT / "tools/native_transport/compare_charts.cpp",
                    archive, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True)


def compare_calendar(work, flags, archive):
    # Compare against both upstream's Berlin policy and the format it
    # renders through gmtime_r and strftime on the first Brew frame.
    (work / "original_clock.h").write_text(upstream("display_timing.h"))
    binary = work / "calendar"
    subprocess.run(["c++", "-std=c++11", "-I", work, *flags,
                    ROOT / "tools/native_transport/compare_calendar.cpp",
                    archive, "-o", binary], check=True)
    subprocess.run([binary], check=True)


def compare_responses(work, base, archive):
    results = []
    for root, name in [(base, "base"), (ROOT, "rust")]:
        native = root / "firmware/native_transport"
        binary = work / ("responses-" + name)
        subprocess.run(["c++", "-O2", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-I", native, ROOT / "tools/native_transport/compare_responses.cpp",
                        native / "shot_json.cpp" if root == base else archive,
                        "-lm", "-o", binary], check=True)
        results.append(subprocess.check_output([binary]).splitlines())
    expected, actual = results
    if expected != actual:
        first = next((i for i, (a, b) in enumerate(zip(expected, actual)) if a != b),
                     min(len(expected), len(actual)))
        raise RuntimeError(f"workspace response {first}: {expected[first:first+1]} vs {actual[first:first+1]}")
    print(f"PASS workspace JSON: {len(expected)} responses and resume cursors")


def compare_admission(work, base):
    import sqlite3
    from tools.stage_sqlite import stage

    sqlite = stage(Path(tempfile.gettempdir()) / "coffee-sqlite-3.54.1")
    engine = work / "engine.o"
    subprocess.run(["cc", "-std=c99", "-D_POSIX_C_SOURCE=200809L", "-I", sqlite,
                    "-c", ROOT / "firmware/native_transport/coffee_sqlite3.c",
                    "-o", engine], check=True)

    def replay_sql(directory, name, libraries):
        native = directory / "firmware/native_transport"
        database = work / f"{name}.db"
        binary = work / name
        subprocess.run(["c++", "-std=c++11", "-O2", "-D_POSIX_C_SOURCE=200809L",
                        "-D_DARWIN_C_SOURCE=1", "-I", sqlite, "-I", native,
                        ROOT / "tools/native_transport/compare_admission.cpp",
                        native / "shot_store.cpp", native / "coffee_sqlite_vfs.cpp",
                        engine, *libraries, "-lm", "-o", binary], check=True)
        replies = subprocess.check_output([binary, database]).splitlines()
        connection = sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)
        try:
            rows = {name: connection.execute(f'SELECT * FROM "{name}" ORDER BY rowid').fetchall()
                    for name, in connection.execute(
                        "SELECT name FROM sqlite_master WHERE type='table' AND "
                        "(name LIKE 'shot%' OR name LIKE 'recipe%' OR name='selected_recipe' "
                        "OR name IN ('stop_learning_state','temperature_learning_state'))")}
        finally:
            connection.close()
        return replies, rows

    expected, tables = replay_sql(base, "admit-old", [])
    actual, history = replay_sql(ROOT, "admit-new", [rust_library(feature="sqlite-host")])
    if not expected or actual != expected:
        first = next((i for i, pair in enumerate(zip(expected, actual))
                      if pair[0] != pair[1]), min(len(expected), len(actual)))
        raise RuntimeError(f"admission receipt {first}: {expected[first:first+1]} vs {actual[first:first+1]}")
    required = ("shots", "shot_samples", "shot_flow_debug_events", "shot_reviews", "recipes", "recipe_revisions",
                "recipe_profile_text_chunks", "selected_recipe", "stop_learning_state",
                "temperature_learning_state")
    if not all(tables.get(key) for key in required) or tables != history:
        changed = [key for key, rows in tables.items() if history.get(key) != rows]
        raise RuntimeError(f"unexpected durable shot histories, changed tables {changed}")
    print(f"PASS admission: {len(expected)} storage receipts, {len(tables['shots'])} durable shots, {sum(map(len, tables.values()))} SQLite rows")


def compare_recording(work, flags, archive):
    baseline = work / "recorder"
    baseline.mkdir()
    source = upstream("shot_recorder.cpp")
    (baseline / "shot_recorder.cpp").write_text(source)
    for name in ["shot_recorder.h", "brew_cup_metrics.hpp", *re.findall(r'#include "(.*?\.inc\.hpp)"', source)]:
        (baseline / name).write_text(upstream(name))

    def observe(directory, libraries):
        binary = work / "recording"
        subprocess.run(["c++", "-std=c++11", "-I", directory, *flags,
                        ROOT / "tools/native_transport/compare_recording.cpp",
                        directory / "shot_recorder.cpp", *(["-DCOFFEE_ORIGINAL_RECORDER"] if not libraries else []), *libraries, "-o", binary], check=True)
        return subprocess.check_output([binary]).splitlines()

    expected = observe(baseline, [])
    actual = observe(ROOT / "firmware/native_transport", [archive])
    if not expected or actual != expected:
        first = next((i for i, pair in enumerate(zip(expected, actual))
                      if pair[0] != pair[1]), min(len(expected), len(actual)))
        raise RuntimeError(f"recorder event {first}: {expected[first:first+1]} vs {actual[first:first+1]}")
    print(f"PASS recording: {len(actual)} events from 2048 shot pairs with damaged frames and late scale, pressure and thermal data")


def compare_thermal(work, flags, archive):
    # Compile the live physics directly from the original brew owner.
    # Its C-only globals are used for admission, outside the integration step.
    original = upstream("brew_runtime_thermal_model.inc.h")
    history = original[original.index("static float thermal_clamp"):
                       original.index("static void thermal_model_select_parameters")]
    water = original[original.index("static float thermal_planned_water"):
                     original.index("static uint64_t thermal_bloom_end_us")]
    projection = original[original.index("static float thermal_project_at_heater_delay"):]
    update = original.index("static void thermal_model_update")
    admission = original[original.index("    if (model == NULL", update):
                         original.index("    if (!model->params_initialized)", update)]
    start = original.index("    if (!model->initialized) {", update)
    integration = admission + original[start:original.index("    model->loading_active = model->request_active", start)]
    (work / "upstream_thermal.h").write_text(history + water + projection)
    (work / "upstream_integrate.h").write_text(integration)
    binary = work / "live"
    subprocess.run(["cc", "-std=c11", *flags, "-I", work,
                    ROOT / "tools/native_transport/compare_thermal.c",
                    archive, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True)


def compare_input(work, flags, archive):
    safety = upstream("brew_safety.h")
    steam = upstream("steam_temperature_pid.h")
    data = upstream("data_plane.h")
    gesture = data.index("static inline void coffee_brew_gesture_observe")
    original = (safety[safety.index("static inline"):safety.rindex("#endif")]
                + steam[steam.index("static inline"):steam.rindex("#endif")]
                + data[gesture:data.index("\n}", gesture) + 2])
    (work / "upstream_input.h").write_text(
        re.sub(r"\b(coffee_\w+)\(", r"upstream_\1(", original))
    binary = work / "input"
    subprocess.run(["cc", "-std=c11", *flags, "-I", work,
                    ROOT / "tools/native_transport/compare_input.c",
                    archive, "-lm", "-o", binary], check=True)
    subprocess.run([binary], check=True)


def compare_profile(work, flags, archive, idf):
    source = upstream("machine_profile.c")
    parser = source[source.index("static const cJSON *field"):source.index("bool coffee_machine_profile_load")]
    admission = source[source.index("    bool ok = false;"):source.index("        uint8_t hash[32];")]
    (work / "upstream_profile.h").write_text("""
bool upstream_coffee_validate_uart_pair(const coffee_uart_config_t [2], uint64_t, uint32_t, uint32_t);
""" + parser.replace("coffee_validate_uart_pair", "upstream_coffee_validate_uart_pair") + """
static bool original_decode(char *bytes, size_t size, coffee_uart_config_t ports[2]) {
    enum { PROFILE_BYTES = 4096 };
""" + admission + """
        ok = root && admit(root, ports);
        cJSON_Delete(root);
    }
done:
    return ok;
}
""")
    directory = Path(idf) / "components/json/cJSON"
    binary = work / "boot"
    subprocess.run(["cc", "-std=c11", *flags, "-I", work, "-I", directory,
                    ROOT / "tools/native_transport/compare_profile.c", directory / "cJSON.c",
                    work / "transport_core.o", archive, "-lm", "-o", binary], check=True)
    sample = (ROOT / "firmware/hardware.json").read_bytes()
    cases = [sample, b"\xef\xbb\xbf" + sample, sample.ljust(4096), sample.ljust(4097),
             b"{" * 4096, b"[" * 4096, sample + b"{}",
             sample.replace(b'"rx"', b'"tx"'), sample.replace(b"9600,", b"2147483648,")]
    for parity in (None, "odd", "even", "none"):
        for baud in (1199, 1200, 115200, 115201):
            profile = json.loads(sample)
            for name in ("lcc", "gicar"):
                profile["interfaces"][name].update(parity=parity, baudrate=baud, invert_rx=False)
            cases.append(json.dumps(profile, sort_keys=True, separators=(",", ":")).encode())
    subprocess.run([binary], check=True,
                   input=b"".join(str(len(s)).encode() + b":" + s for s in cases))


def reference_tree(work):
    base = work / "reference"
    base.mkdir()
    with subprocess.Popen(["git", "archive", UPSTREAM, "firmware/native_transport",
                           "tools/native_transport"], cwd=ROOT, stdout=subprocess.PIPE) as archive:
        subprocess.run(["tar", "-xf", "-", "-C", base], stdin=archive.stdout, check=True)
        if archive.wait():
            raise RuntimeError("could not load upstream native sources")
    return base


def build_dimmer(binary, root, archive=None, reference=False):
    tests = ROOT / "tools/native_transport"
    native = root / "firmware/native_transport"
    extra = []
    if reference:
        pressure = binary.with_suffix(".o")
        subprocess.run(["cc", "-O2", "-std=c11", "-ffp-contract=off", "-c",
                        native / "pressure_sensor.c", "-o", pressure], check=True)
        extra = ["-DREFERENCE", pressure, archive, "-lm"]
    else:
        # Use the shared publication guard. Keep an instrumented capture
        # sink so the comparison can see every reservation and receipt.
        extra = rust_link_args(feature="record-host", discard_unused=True)
    subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2",
                    "-ffp-contract=off", "-I", native, "-I", tests / "port",
                    tests / "compare_dimmer.cpp", *extra, "-o", binary],
                   check=True)


def compare_pump(base, archive):
    outputs = []
    for label, root in (("original", base), ("rust", ROOT)):
        binary = base / ("decisions-" + label)
        native = root / "firmware/native_transport"
        args = ["-DREFERENCE"] if root == base else [archive]
        # Exercise the production publisher and calibration admission with
        # the same state each completed transaction exposes to the UI.
        publication = (native / "data_plane.cpp").read_text()
        commands = (native / "data_plane_pump_flow_api.inc.hpp").read_text()
        (base / "pump_publication.inc").write_text(
            (publication[publication.index("void pump_strength_copy_status("):
                         publication.index("void pump_strength_notify_worker(")]
             if root == base else "") +
            commands[commands.index('extern "C" bool coffee_data_plane_pump_flow_configure_state('):
                     commands.index('extern "C" bool coffee_data_plane_pump_flow_shot_fit(')])
        subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-O2", "-ffp-contract=off", "-I", native, "-I", base,
                        ROOT / "tools/native_transport/compare_pump_transaction.cpp",
                        native / "brew_pump_decision.cpp", *args, "-lm", "-o", binary],
                       check=True)
        outputs.append(subprocess.check_output([binary], timeout=30).splitlines())
    for count, (old, new) in enumerate(zip(*outputs, strict=True), 1):
        if old != new:
            raise RuntimeError(f"pump decision {count} differs: {old!r} != {new!r}")
    if not outputs[0]:
        raise RuntimeError("empty decision comparison")
    print(f"PASS {len(outputs[0])} pump transactions including staged and Victoria shots", flush=True)


def compare_dimmer(base, archive):
    outputs = []
    for label, root in (("original", base), ("rust", ROOT)):
        binary = base / ("pump-" + label)
        build_dimmer(binary, root, archive, root == base)
        outputs.append(subprocess.check_output([binary], timeout=30).splitlines())
    count = 0
    for count, (old, new) in enumerate(zip(*outputs, strict=True), 1):
        if old != new:
            raise RuntimeError(f"dimmer trace {count} differs: {old!r} != {new!r}")
    if not count:
        raise RuntimeError("empty dimmer comparison")
    print(f"PASS pump task, {count} waits with control, wire and pressure traces", flush=True)


def compare_brew_turns(base):
    """Trace the old and new task at the same point after every turn."""
    from tools.test_brew_native import build_runtime_witness

    tests = ROOT / "tools/native_transport"
    header = tests / "trace_brew.h"
    def trace(src, name):
        binary = base / name
        output = base / f"{name}.trace"
        harness = base / "trace.c"
        fixtures = src / "tools/native_transport"
        harness.write_text(f'#include "{header}"\n'
                           f'#include "{fixtures}/test_brew_runtime_cycle.c"\n')
        if src == ROOT:
            build_runtime_witness(binary, harness)
        else:
            native = base / "firmware/native_transport"
            objects = []
            for unit in ("brew_runtime.c", "brew_pid.c", "temperature_learning.c",
                         "transport_core.c", "control_core.c", "brew_output_stop_decision.cpp",
                         harness):
                path = native / unit
                obj = base / (path.name + ".o")
                hooks = (["-Dcoffee_brew_pid_step=test_pid_step",
                          "-Dcoffee_brew_pid_reset=test_pid_reset"] if unit == "brew_runtime.c" else [])
                args = ["cc", "-std=c11"] if path.suffix == ".c" else ["c++", "-std=c++11"]
                subprocess.run([*args, "-ffp-contract=off", "-O2",
                                "-DCOFFEE_BREW_RUNTIME_HOST_TEST=1", *hooks,
                                "-I", native, "-I", fixtures, "-c", path, "-o", obj], check=True)
                objects.append(obj)
            subprocess.run(["c++", *objects, "-lm", "-o", binary], check=True)
        subprocess.run([binary], env=dict(os.environ, COFFEE_BREW_TRACE=str(output)),
                       stdout=subprocess.DEVNULL, check=True)
        return output

    reference = trace(base, "before")
    candidate = trace(ROOT, "after")
    count = 0
    with reference.open("rb") as old, candidate.open("rb") as new:
        for count, (expected, actual) in enumerate(zip(old, new, strict=True), 1):
            if actual != expected:
                raise RuntimeError(f"brew status differs at turn {count}: "
                                   f"{expected!r} != {actual!r}")
    if not count:
        raise RuntimeError("empty brew lifecycle comparison")
    print(f"PASS brew runtime, {count} complete task snapshots", flush=True)


def run():
    archive = rust_library()
    with tempfile.TemporaryDirectory(prefix="coffee-parity-") as tmp:
        work = Path(tmp)
        flags = ["-O2", "-ffp-contract=off", "-I", ROOT / "firmware/native_transport"]
        # Keep the upstream C implementation paired with its own capture
        # ring, control layout, scale startup ABI and recovery callbacks.
        for name in ("transport_core.h", "control_core.h", "bookoo_scale.h",
                     "bookoo_scale_lifecycle.h",
                     "usb_ota_poc.h"):
            (work / name).write_text(upstream(name))
        objects = []
        for source in SOURCES:
            original = re.sub(r'^#include "(control_core_\w+\.inc\.h)"$',
                              lambda m: upstream(m[1]), upstream(source), flags=re.MULTILINE)
            # Compile both implementations against the same ABI. Give only
            # the upstream objects a private prefix, including internal calls.
            names = sorted(set(re.findall(r"\b(coffee_\w+)\s*\(", original)))
            path = work / source
            path.write_text("".join(f"#define {n} upstream_{n}\n" for n in names)
                            + original, encoding="utf-8")
            if source == "control_core.c":
                with path.open("a") as out:
                    out.write('\n#include "upstream_control_probe.inc"\n')
            obj = path.with_suffix(".o")
            compiler = ["cc", "-std=c11"] if path.suffix == ".c" else ["c++", "-std=c++11"]
            subprocess.run([*compiler, *flags, "-I", ROOT / "tools/native_transport", "-c", path, "-o", obj], check=True)
            objects.append(obj)
        # This directory is also on the include path. A file named
        # "compare" would shadow the C++ standard header <compare>.
        binary = work / "compare.bin"
        subprocess.run(["cc", "-std=c11", *flags, ROOT / "tools/native_transport/compare_rust.c",
                        *objects, archive, "-lm", "-o", binary], check=True)
        subprocess.run([binary], check=True, input=replay() * 2 + replay(damaged=True) * 2)
        subprocess.run(["cc", "-std=c11", *flags, ROOT / "tools/native_transport/compare_ota.c",
                        work / "ota_transaction.o",
                        archive, "-lm", "-o", binary], check=True)
        subprocess.run([binary], check=True)
        subprocess.run(["cc", "-std=c11", *flags, ROOT / "tools/native_transport/compare_usb_ota.c",
                        work / "usb_ota_poc.o",
                        archive, "-lm", "-o", binary], check=True)
        subprocess.run([binary], check=True)
        reference = upstream("machine_event_subscription.h")
        (work / "reference_subscription.inc").write_text(
            reference[reference.index("typedef bool (*coffee_machine_subscription_emit_fn)"):
                      reference.rindex("#endif")])
        subprocess.run(["cc", "-std=c11", *flags, "-I", work,
                        ROOT / "tools/native_transport/compare_subscription.c",
                        archive, "-lm", "-o", binary], check=True)
        subprocess.run([binary], check=True)
        original = upstream("coffee_uart_supervisor.inc.h")
        (work / "upstream_uart_supervisor.inc").write_text(
            original[:original.index("static void native_supervisor(")])
        subprocess.run(["cc", "-std=c11", *flags, "-I", work,
                        ROOT / "tools/native_transport/compare_uart.c",
                        work / "transport_core.o", archive, "-lm", "-o", binary], check=True)
        subprocess.run([binary], check=True)
        base = reference_tree(work)
        compare_brew_turns(base)
        compare_dimmer(base, archive)
        compare_pump(base, archive)
        compare_responses(work, base, archive)
        compare_admission(work, base)
        compare_calendar(work, flags, archive)
        compare_display(work, flags, archive)
        compare_telemetry(work, flags, archive)
        compare_recording(work, flags, archive)
        compare_thermal(work, flags, archive)
        compare_input(work, flags, archive)
        if idf := os.environ.get("COFFEE_IDF_SOURCE"):
            compare_profile(work, flags, archive, idf)
        # C++ argument-dependent lookup would otherwise also see the new
        # global functions while compiling the original inline definitions.
        status = upstream("pump_strength_status.h")
        start = status.index("static inline bool coffee_pump_flow_settings_valid")
        validators = status[start:status.index("typedef struct", start)]
        original = (validators + upstream("pump_flow_model.hpp")
                    + upstream("pump_flow_controller.hpp"))
        recipe = upstream("recipe_profile.h")
        original += recipe[recipe.index("static inline"):recipe.rindex("#endif")]
        original += upstream("preinfusion_controller.hpp")
        for header in ("brew_time_priority.hpp", "brew_profile.hpp", "brew_pressure_tracker.hpp"):
            original += upstream(header)
        pump = upstream("brew_pump_decision.cpp")
        original += pump[pump.index("static float staged_drive"):pump.index("static void calculate_staged_shot")]
        for name in set(re.findall(r"^static .*? (coffee_\w+)\(", original, re.M)):
            original = re.sub(r"\b" + name + r"\b", "upstream_" + name, original)
        (work / "upstream_pump_flow_model.hpp").write_text(original)
        subprocess.run(["c++", "-std=c++11", *flags, "-I", work,
                        ROOT / "tools/native_transport/compare_pump.cpp",
                        archive, "-lm", "-o", binary], check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    run()
