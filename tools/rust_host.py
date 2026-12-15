"""Link native host witnesses against the same no_std crate as the device."""
from functools import cache
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[1]


@cache
def rust_library(root=ROOT):
    target = root / "target"
    subprocess.run(["cargo", "build", "--release", "--locked", "--target-dir", str(target)],
                   check=True, cwd=root)
    return str(target / "release" / "libcoffee.a")


def rust_link_args(root=ROOT):
    """The host C linker needs libm after the Rust static archive."""
    return rust_library(root), "-lm"
