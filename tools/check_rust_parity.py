"""Re-run deterministic differential witnesses against the unported upstream."""
import gzip
import json
from pathlib import Path
import struct
import re
import subprocess
import tempfile

from tools.rust_host import rust_library

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = "b4539a251239d9a407f93e873c6323e12424cd68"
SOURCES = ("brew_pid.c", "brew_output_stop_decision.cpp", "pressure_sensor.c",
           "bookoo_scale.c", "bookoo_scale_timer.c", "bookoo_scale_lifecycle.c",
           "temperature_learning.c", "transport_core.c", "control_core.c")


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


def run():
    archive = rust_library()
    with tempfile.TemporaryDirectory(prefix="coffee-parity-") as tmp:
        work = Path(tmp)
        flags = ["-O2", "-ffp-contract=off", "-I", ROOT / "firmware/native_transport"]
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
            obj = path.with_suffix(".o")
            compiler = ["cc", "-std=c11"] if path.suffix == ".c" else ["c++", "-std=c++11"]
            subprocess.run([*compiler, *flags, "-c", path, "-o", obj], check=True)
            objects.append(obj)
        binary = work / "compare"
        subprocess.run(["cc", "-std=c11", *flags, ROOT / "tools/native_transport/compare_rust.c",
                        *objects, archive, "-lm", "-o", binary], check=True)
        subprocess.run([binary], check=True, input=replay() * 2 + replay(damaged=True) * 2)
        compare_thermal(work, flags, archive)
        compare_input(work, flags, archive)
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
