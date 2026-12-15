"""Link native host witnesses against the same no_std crate as the device."""
from functools import cache
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parents[1]


@cache
def rust_library(root=ROOT, *, feature=None):
    target = root / "target"
    if feature:
        target /= feature
    subprocess.run(["cargo", "build", "--release", "--locked", "--target-dir", str(target),
                    *(["--features", feature] if feature else [])],
                   check=True, cwd=root)
    return str(target / "release" / "libcoffee.a")


def rust_link_args(root=ROOT, *, feature=None):
    """The host C linker needs libm after the Rust static archive."""
    return rust_library(root, feature=feature), "-lm"
