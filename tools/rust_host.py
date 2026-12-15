"""Link native host witnesses against the same no_std crate as the device."""
from functools import cache
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[1]


@cache
def rust_library():
    target = ROOT / "target"
    subprocess.run(["cargo", "build", "--release", "--locked", "--target-dir", str(target)],
                   check=True, cwd=ROOT)
    return str(target / "release" / "libcoffee.a")
