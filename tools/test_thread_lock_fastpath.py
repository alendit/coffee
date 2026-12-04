"""Host-semantic witness for the pinned ESP32 MicroPython lock patch."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / "firmware/native_transport/micropython-thread-lock-fastpath.patch"
FIXTURE = ROOT / "tools/native_transport/thread_lock_fastpath_fixture"
WITNESS = ROOT / "tools/native_transport/test_thread_lock_fastpath.c"


class ThreadLockFastpathTests(unittest.TestCase):
    def test_patched_upstream_functions_preserve_lock_semantics(self):
        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="coffee-thread-lock-fastpath-") as tmp:
            checkout = Path(tmp) / "micropython"
            shutil.copytree(FIXTURE, checkout)
            subprocess.run(["git", "init", "--quiet", str(checkout)],
                           check=True, cwd=ROOT, capture_output=True, text=True)
            checked = subprocess.run(
                ["git", "-C", str(checkout), "apply", "--check", str(PATCH)],
                check=False, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(checked.returncode, 0, checked.stderr)
            subprocess.run(["git", "-C", str(checkout), "apply", str(PATCH)],
                           check=True, cwd=ROOT, capture_output=True, text=True)

            rejected = subprocess.run(
                ["git", "-C", str(checkout), "apply", "--check", str(PATCH)],
                check=False, cwd=ROOT, capture_output=True, text=True)
            self.assertNotEqual(rejected.returncode, 0,
                                "the vendor patch unexpectedly reapplies")

            for gil_enabled in (1, 0):
                executable = Path(tmp) / ("lock-witness-gil-%d" % gil_enabled)
                command = [compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                           "-Werror", "-pthread",
                           "-DMICROPY_PY_THREAD_GIL=%d" % gil_enabled,
                           "-I", str(checkout), str(WITNESS), "-o",
                           str(executable)]
                if not gil_enabled:
                    command.extend(["-Wno-unused-function",
                                    "-Wno-unused-variable"])
                built = subprocess.run(command, check=False, cwd=ROOT,
                                       capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stderr)
                result = subprocess.run([str(executable)], check=False,
                                        capture_output=True, text=True,
                                        timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("PASS", result.stdout)

            faulty_checkout = Path(tmp) / "faulty-micropython"
            shutil.copytree(checkout, faulty_checkout)
            faulty_source_path = faulty_checkout / "py/modthread.c"
            faulty_source = faulty_source_path.read_text(encoding="utf-8")
            correct_branch = "if (self->waiters == 0)"
            self.assertEqual(faulty_source.count(correct_branch), 1)
            faulty_source_path.write_text(
                faulty_source.replace(correct_branch, "if (1)"),
                encoding="utf-8")
            faulty_executable = Path(tmp) / "lock-witness-bypassed-handoff"
            faulty_command = [compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
                              "-Werror", "-pthread",
                              "-DMICROPY_PY_THREAD_GIL=1", "-I",
                              str(faulty_checkout), str(WITNESS), "-o",
                              str(faulty_executable)]
            faulty_build = subprocess.run(faulty_command, check=False, cwd=ROOT,
                                          capture_output=True, text=True)
            self.assertEqual(faulty_build.returncode, 0, faulty_build.stderr)
            bypassed = subprocess.run([str(faulty_executable)], check=False,
                                       capture_output=True, text=True,
                                       timeout=10)
            self.assertEqual(bypassed.returncode, 42, bypassed.stderr)
            self.assertIn("CONTENDED_HANDOFF_NOT_PRESERVED", bypassed.stderr)

    def test_release_build_applies_patch_inside_nested_micropython_repo(self):
        source = (ROOT / "tools/build-firmware.sh").read_text(encoding="utf-8")
        self.assertIn("micropython_thread_lock_patch=", source)
        self.assertIn('git -C "$workspace/uiflow/micropython" apply --check',
                      source)
        self.assertIn("waiter-aware MicroPython thread-lock patch was not installed",
                      source)


if __name__ == "__main__":
    unittest.main()
