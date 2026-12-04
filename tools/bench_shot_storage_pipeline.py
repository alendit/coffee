"""Benchmark the production shot store against the pinned SQLite engine."""

from pathlib import Path
import argparse
import hashlib
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.stage_sqlite import stage


NATIVE = ROOT / "firmware" / "native_transport"
SQLITE_STAGE = Path(tempfile.gettempdir()) / "coffee-sqlite-3.54.1"
BENCH_SOURCE = ROOT / "tools" / "native_transport" / "bench_shot_storage.cpp"


def run(command, *, timeout=120):
    return subprocess.run(command, cwd=ROOT, text=True, capture_output=True,
                          timeout=timeout)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sqlite-heap-bytes", type=int,
                        default=2 * 1024 * 1024)
    arguments = parser.parse_args()
    compiler = shutil.which("c++") or shutil.which("clang++") or \
        shutil.which("g++")
    c_compiler = shutil.which("cc") or shutil.which("clang") or \
        shutil.which("gcc")
    if compiler is None or c_compiler is None:
        raise SystemExit("a C and C++ host compiler are required")
    compiler_info = run([compiler, "--version"])
    sqlite_dir = stage(SQLITE_STAGE)
    definitions = [
        "-DSQLITE_OS_OTHER=1", "-DSQLITE_THREADSAFE=0",
        "-DSQLITE_ENABLE_MEMSYS5=1", "-DSQLITE_WITHOUT_ZONEMALLOC=1",
        "-DSQLITE_OMIT_WAL=1", "-DSQLITE_OMIT_LOAD_EXTENSION=1",
        "-DSQLITE_DEFAULT_MEMSTATUS=0", "-DSQLITE_TEMP_STORE=3",
        "-DSQLITE_DEFAULT_PAGE_SIZE=4096", "-DSQLITE_MAX_PAGE_SIZE=4096",
        "-DSQLITE_MAX_LENGTH=8192", "-DSQLITE_MAX_SQL_LENGTH=8192",
    ]
    with tempfile.TemporaryDirectory(prefix="coffee-shot-bench-",
                                     dir="/private/tmp") as work_name:
        work = Path(work_name)
        sqlite_object = work / "sqlite3.o"
        temperature_object = work / "temperature_learning.o"
        executable = work / "bench-shot-storage"
        built = run([
            c_compiler, "-std=c99", "-O2", "-D_POSIX_C_SOURCE=200809L",
            *definitions, "-I", str(sqlite_dir), "-c",
            str(sqlite_dir / "sqlite3.c"), "-o", str(sqlite_object),
        ])
        if built.returncode != 0:
            raise SystemExit(built.stdout + built.stderr)
        built = run([
            c_compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), "-c", str(NATIVE / "temperature_learning.c"),
            "-o", str(temperature_object),
        ])
        if built.returncode != 0:
            raise SystemExit(built.stdout + built.stderr)
        built = run([
            compiler, "-std=c++11", "-O2", "-D_POSIX_C_SOURCE=200809L",
            "-D_DARWIN_C_SOURCE=1", "-DCOFFEE_SQLITE_VFS_TESTING=1",
            "-DCOFFEE_SHOT_STORE_TESTING=1", "-Wall", "-Wextra", "-Werror",
            "-DCOFFEE_SHOT_SQLITE_HEAP_BYTES=%d" % arguments.sqlite_heap_bytes,
            "-I", str(sqlite_dir), "-I", str(NATIVE), str(BENCH_SOURCE),
            str(NATIVE / "shot_store.cpp"), str(NATIVE / "shot_json.cpp"),
            str(NATIVE / "coffee_sqlite_vfs.cpp"), str(sqlite_object),
            str(temperature_object), "-o", str(executable),
        ])
        if built.returncode != 0:
            raise SystemExit(built.stdout + built.stderr)
        revision = run(["git", "rev-parse", "HEAD"])
        status = run(["git", "status", "--short"])
        tracked = [
            "firmware/native_transport/shot_store.cpp",
            "firmware/native_transport/shot_store.h",
            "firmware/native_transport/coffee_sqlite_vfs.cpp",
            "firmware/native_transport/coffee_sqlite_vfs.h",
            "tools/native_transport/bench_shot_storage.cpp",
        ]
        patch = run(["git", "diff", "--binary", "--", *tracked])
        print("revision=" + revision.stdout.strip())
        print("tracked_worktree_patch_sha256=" +
              hashlib.sha256(patch.stdout.encode()).hexdigest())
        print("other_worktree_status=" +
              (status.stdout.strip().replace("\n", ";") or "clean"))
        print("compiler=" + compiler)
        print("compiler_version=" +
              " ".join(compiler_info.stdout.splitlines()[:2]))
        print("compiler_flags=-O2; sqlite_build_flags=-O2 " +
              "TEMP_STORE=3 MEMSYS5=1 OMIT_WAL=1 synchronous=PERSIST/FULL "
              "heap=%d" % arguments.sqlite_heap_bytes)
        print("input_rates=user-requested pressure/scale 80ms; machine history "
              "uses synthetic five qualified cycles per saved interval "
              "(5x80ms=400ms; installed cadence not measured); stress scale "
              "cadence=40ms")
        print("benchmark=production coffee_shot_store API; host timings only")
        result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                capture_output=True, timeout=180)
        print(result.stdout, end="")
        if result.returncode != 0:
            raise SystemExit(result.stderr or
                             "shot storage benchmark failed with status %d" %
                             result.returncode)
        if result.stderr:
            print(result.stderr, end="")


if __name__ == "__main__":
    main()
