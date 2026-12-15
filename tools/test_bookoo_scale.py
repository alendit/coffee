#!/usr/bin/env python3
"""Compile production Bookoo code and exercise captured and fault fixtures."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import sys


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.rust_host import rust_library

FIXTURE = ROOT / "tools/fixtures/captures/bookoo-weight-frames.json"


def fixture_input():
    rows = json.loads(FIXTURE.read_text(encoding="utf-8"))
    lines = []
    for row in rows:
        expected = row["expected"]
        fields = (row["hex"], expected["weight_cg"], expected["flow_cg_s"],
                  expected["scale_timer_ms"], expected["display_unit_code"],
                  expected["battery_percent"], expected["smoothing"],
                  expected["reserved_18"])
        lines.append("%s|%s|%s|%s|%s|%s|%s|%s" % fields)
    return "\n".join(lines) + "\n"


def main():
    compiler = shutil.which("cc")
    if compiler is None:
        raise SystemExit("cc is required for the production Bookoo host checks")
    with tempfile.TemporaryDirectory(prefix="coffee-bookoo-scale-") as temp:
        temp_path = Path(temp)
        fixture_path = temp_path / "captured-fixtures.txt"
        fixture_path.write_text(fixture_input(), encoding="ascii")
        sources = [str(ROOT / "firmware/native_transport/bookoo_scale_gatt.c"),
                   str(ROOT / "firmware/native_transport/bookoo_scale_link_diag.c"),
                   str(ROOT / "firmware/native_transport/bookoo_scale_lifecycle.c"),
                   str(ROOT / "tools/test_bookoo_scale.c")]
        for suffix, diagnostic_flag in (("default", []),
                                        ("diagnostic", ["-DCOFFEE_BLE_ATT_RX_DIAG=1"])):
            executable = temp_path / ("test_bookoo_scale_" + suffix)
            command = [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                       *diagnostic_flag,
                       "-I", str(ROOT / "firmware/native_transport"),
                       *sources, rust_library(), "-o", str(executable)]
            subprocess.run(command, check=True)
            subprocess.run([str(executable), str(fixture_path)], check=True)


if __name__ == "__main__":
    main()
