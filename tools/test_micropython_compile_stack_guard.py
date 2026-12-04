"""Production-linked host witness for the pinned MicroPython compiler guard.

Set MICROPYTHON_SOURCE to the checked-out pinned v1.27.0 source tree to run
the mpy-cross compile witness. The test uses an isolated copy and temporarily
sets mpy-cross's host stack to the CoreS3 Workspace stack size; it never edits
the release build workspace or compiles firmware.
"""

import os
import io
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / "firmware/native_transport/micropython-compile-stack-guard.patch"
BUILD = ROOT / "tools/build-firmware.sh"
PINNED_MICROPYTHON = "78ff170de9e32c79db6e64d3e33d2bd60002bdcd"
STACK_INIT = "mp_cstack_init_with_sp_here(40000 * (sizeof(void *) / 4));"


def _run_mpy_cross(binary, directory, source, label):
    source_path = directory / (label + ".py")
    output_path = directory / (label + ".mpy")
    source_path.write_text(source, encoding="utf-8")
    return subprocess.run(
        [str(binary), "-o", str(output_path), str(source_path)],
        cwd=directory, capture_output=True, text=True, timeout=30)


class MicroPythonCompilerStackGuardTests(unittest.TestCase):
    def test_build_entrypoint_applies_compiler_guard_patch(self):
        source = BUILD.read_text(encoding="utf-8")
        self.assertIn("micropython-compile-stack-guard.patch", source)
        self.assertIn("git -C \"$workspace/uiflow/micropython\" apply --unidiff-zero --check \\",
                      source)
        self.assertIn("micropython_compile_stack_guards", source)

    @unittest.skipUnless(os.environ.get("MICROPYTHON_SOURCE"),
                         "set MICROPYTHON_SOURCE to pinned MicroPython checkout")
    def test_mpy_cross_turns_deep_compile_overflow_into_runtime_error(self):
        source_root = Path(os.environ["MICROPYTHON_SOURCE"]).resolve()
        revision = subprocess.run(
            ["git", "-C", str(source_root), "rev-parse", "HEAD"],
            check=True, capture_output=True, text=True).stdout.strip()
        self.assertEqual(revision, PINNED_MICROPYTHON)
        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        make = shutil.which("make")
        git = shutil.which("git")
        self.assertIsNotNone(compiler)
        self.assertIsNotNone(make)
        self.assertIsNotNone(git)

        # A chain of calls is syntactically valid, under the Workspace's
        # 4096-byte source bound, and makes compile_node recurse for each call.
        depth = 1364
        deep_source = "f(" * depth + "0" + ")" * depth + "\n"
        self.assertLessEqual(len(deep_source.encode("utf-8")), 4096)
        comp_depth = 341
        deep_comprehension = "[0" + " for _ in ()" * comp_depth + "]\n"
        self.assertLessEqual(len(deep_comprehension.encode("utf-8")), 4096)
        shallow_source = "value = 1\n"

        with tempfile.TemporaryDirectory(
                prefix="coffee-mpy-cross-stack-guard-") as temporary:
            checkout = Path(temporary) / "micropython"
            archive = subprocess.run(
                [git, "-C", str(source_root), "archive", "--format=tar", "HEAD"],
                check=True, capture_output=True)
            checkout.mkdir()
            with tarfile.open(fileobj=io.BytesIO(archive.stdout), mode="r:") as source:
                source.extractall(checkout, filter="data")
            subprocess.run([git, "init", "--quiet", str(checkout)],
                           check=True, capture_output=True, text=True)

            # Simulate a 5 KiB Workspace thread with the port's 1 KiB check
            # margin in this disposable mpy-cross entrypoint only.
            main_path = checkout / "mpy-cross/main.c"
            main_source = main_path.read_text(encoding="utf-8")
            self.assertEqual(main_source.count(STACK_INIT), 1)
            main_path.write_text(
                main_source.replace(STACK_INIT,
                                    "mp_cstack_init_with_sp_here(5120);"),
                encoding="utf-8")
            cross = checkout / "mpy-cross"

            def build(stage):
                result = subprocess.run(
                    [make, "-C", str(cross), "-j2",
                     "CFLAGS_EXTRA=-DMICROPY_STACK_CHECK_MARGIN=1024"],
                    check=False, capture_output=True, text=True, timeout=180)
                self.assertEqual(
                    result.returncode, 0,
                    "%s mpy-cross build exit %d\n%s" %
                    (stage, result.returncode,
                     (result.stdout + result.stderr)[-3000:]))
                return cross / "build/mpy-cross"

            # Negative control: both builds use the same simulated 5 KiB
            # mpy-cross stack. Without the production compile guards, the
            # host process stack lets these inputs compile.
            binary = build("unpatched baseline")
            baseline = _run_mpy_cross(binary, Path(temporary), deep_source,
                                      "baseline-deep")
            self.assertEqual(baseline.returncode, 0,
                             baseline.stdout + baseline.stderr)
            baseline_comp = _run_mpy_cross(
                binary, Path(temporary), deep_comprehension,
                "baseline-comprehension")
            self.assertEqual(baseline_comp.returncode, 0,
                             baseline_comp.stdout + baseline_comp.stderr)

            checked = subprocess.run(
                [git, "-C", str(checkout), "apply", "--unidiff-zero",
                 "--check", str(PATCH)],
                check=False, capture_output=True, text=True)
            self.assertEqual(checked.returncode, 0, checked.stderr)
            subprocess.run([git, "-C", str(checkout), "apply", "--unidiff-zero",
                            str(PATCH)],
                           check=True, capture_output=True, text=True)
            compile_source = (checkout / "py/compile.c").read_text(
                encoding="utf-8")
            self.assertEqual(compile_source.count("mp_cstack_check();"), 3)
            helper_start = compile_source.index(
                "static void compile_scope_comp_iter(")
            self.assertIn("mp_cstack_check();",
                          compile_source[helper_start:helper_start + 200])

            cleaned = subprocess.run(
                [make, "-C", str(cross), "clean"],
                check=False, capture_output=True, text=True, timeout=120)
            self.assertEqual(cleaned.returncode, 0,
                             cleaned.stdout[-3000:] + cleaned.stderr[-3000:])
            binary = build("patched stack guard")
            shallow = _run_mpy_cross(binary, Path(temporary), shallow_source,
                                     "patched-shallow")
            self.assertEqual(shallow.returncode, 0,
                             shallow.stdout + shallow.stderr)
            for label, source in (("nested-call", deep_source),
                                  ("nested-comprehension", deep_comprehension)):
                guarded = _run_mpy_cross(binary, Path(temporary), source,
                                         "patched-" + label)
                output = guarded.stdout + guarded.stderr
                self.assertGreaterEqual(guarded.returncode, 0,
                                        "compiler process crashed: %s" % output)
                self.assertNotEqual(guarded.returncode, 0,
                                    "%s: %s" % (label, output))
                self.assertIn("maximum recursion depth exceeded", output)


if __name__ == "__main__":
    unittest.main()
