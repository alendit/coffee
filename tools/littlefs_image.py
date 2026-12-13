"""Create, personalize and migrate flash images with the firmware's LittleFS2."""
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def build_tool(workspace, output):
    littlefs = Path(workspace) / "micropython/lib/littlefs"
    subprocess.run(["cc", "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-DLFS2_NO_DEBUG", "-DLFS2_NO_WARN", "-DLFS2_NO_ERROR", "-I", str(littlefs),
        str(ROOT / "tools/littlefs_image.c"), str(littlefs / "lfs2.c"),
        str(littlefs / "lfs2_util.c"), "-o", str(output)], check=True)


def pack(workspace, source, image, size, *, append=False):
    """Write only the supplied files, then remount and compare their bytes."""
    source = Path(source).resolve()
    entries = [path.relative_to(source).as_posix() + ("/" if path.is_dir() else "")
               for path in sorted(source.rglob("*"))]
    if not entries:
        raise ValueError("configuration directory is empty")
    with tempfile.TemporaryDirectory() as tmp:
        binary = Path(tmp) / "littlefs-image"
        build_tool(workspace, binary)
        subprocess.run([binary, "--add" if append else "--create",
                        Path(image).resolve(), str(size), *entries], cwd=source, check=True)
