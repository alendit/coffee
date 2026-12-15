"""Re-run deterministic differential witnesses against the unported upstream."""
from pathlib import Path
import re
import subprocess
import tempfile

from tools.rust_host import rust_library

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = "b4539a251239d9a407f93e873c6323e12424cd68"
SOURCES = ("brew_pid.c", "brew_output_stop_decision.cpp", "pressure_sensor.c",
           "bookoo_scale.c", "transport_core.c")


def run():
    archive = rust_library()
    with tempfile.TemporaryDirectory(prefix="coffee-parity-") as tmp:
        work = Path(tmp)
        flags = ["-O2", "-ffp-contract=off", "-I", ROOT / "firmware/native_transport"]
        objects = []
        for source in SOURCES:
            original = subprocess.check_output(
                ["git", "show", f"{UPSTREAM}:firmware/native_transport/{source}"],
                cwd=ROOT, text=True)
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
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    run()
