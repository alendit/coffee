"""Link native host witnesses against the same no_std crate as the device."""
from functools import cache
from pathlib import Path
import subprocess
import sys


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


def rust_link_args(root=ROOT, *, feature=None, discard_unused=False):
    """The host C linker needs libm after the Rust static archive."""
    args = (rust_library(root, feature=feature), "-lm")
    # Narrow witnesses can link a production owner without providing the
    # platform APIs of unrelated tasks compiled in the same codegen unit.
    if discard_unused:
        return ("-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections", *args)
    return args
