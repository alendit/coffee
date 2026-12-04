"""Production image/SD source owner with only the SDK relocator replaced."""
import ctypes
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools import release_payload

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
STUB = ROOT / "tools/native_transport/elf_loader_stub"


class Input(ctypes.Structure):
    _fields_ = [("bytes", ctypes.c_void_p), ("length", ctypes.c_size_t),
                ("owned", ctypes.c_void_p), ("from_sd", ctypes.c_bool)]


class NativeModuleLoaderTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix="coffee-native-loader-")
        cls.elf = (ROOT / "tools/native_transport/fixtures/brew_algorithm_esp32s3.elf").read_bytes()
        # Both paths use real release packaging and the same native lookup.
        cls.paths = ["controller/brew/algorithm.so", "controller/other/task.so"]
        payload, identity, _ = release_payload.build_payload(
            {path: cls.elf for path in cls.paths})
        packed = Path(cls.build.name) / "image.c"
        packed.write_text(release_payload.render_c_source(payload, identity))
        library = Path(cls.build.name) / "loader.so"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2",
            "-Wall", "-Wextra", "-Werror", "-fPIC", "-shared", "-I", str(NATIVE),
            "-I", str(STUB), str(NATIVE / "native_module_loader.c"),
            str(NATIVE / "release_asset.c"), str(NATIVE / "brew_elf_check.c"),
            str(STUB / "sdk.c"), str(packed), "-o", str(library)],
            check=True, capture_output=True, text=True)
        cls.owner = ctypes.CDLL(str(library))
        cls.owner.coffee_native_module_read.argtypes = [ctypes.POINTER(Input),
            ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_size_t]
        cls.owner.coffee_native_module_read.restype = ctypes.c_bool
        cls.owner.coffee_native_module_release.argtypes = [ctypes.POINTER(Input)]
        cls.owner.coffee_native_module_open.argtypes = [ctypes.POINTER(Input)]
        cls.owner.coffee_native_module_open.restype = ctypes.c_void_p
        cls.owner.coffee_native_module_symbol.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        cls.owner.coffee_native_module_symbol.restype = ctypes.c_void_p
        cls.owner.coffee_native_module_close.argtypes = [ctypes.c_void_p]
        cls.owner.coffee_brew_elf_validate.argtypes = [ctypes.c_void_p, ctypes.c_size_t,
            ctypes.c_uint16, ctypes.c_bool, ctypes.c_void_p, ctypes.c_size_t]
        cls.owner.coffee_brew_elf_validate.restype = ctypes.c_bool

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="coffee-native-source-")
        self.addCleanup(self.directory.cleanup)
        self.sd = Path(self.directory.name) / "module.so"
        self.input = Input()
        self.reason = ctypes.create_string_buffer(128)
        for name in ("test_heap_fail", "test_init_fail", "test_relocate_fail",
                     "test_relocations", "test_deinitializations"):
            ctypes.c_int.in_dll(self.owner, name).value = 0
        self.assertEqual(ctypes.c_int.in_dll(self.owner, "test_heap_live").value, 0)

    def tearDown(self):
        self.owner.coffee_native_module_release(ctypes.byref(self.input))
        self.assertEqual(ctypes.c_int.in_dll(self.owner, "test_heap_live").value, 0)

    def read(self, path=None, *, from_sd=False):
        return self.owner.coffee_native_module_read(ctypes.byref(self.input),
            (path or self.paths[0]).encode(), os.fsencode(self.sd) if from_sd else None,
            self.reason, len(self.reason))

    def relocate(self, expected):
        self.assertTrue(self.owner.coffee_brew_elf_validate(self.input.bytes,
            self.input.length, 94, True, self.reason, len(self.reason)), self.reason.value)
        ctypes.c_size_t.in_dll(self.owner, "test_input_length").value = len(expected)
        handle = self.owner.coffee_native_module_open(ctypes.byref(self.input))
        self.assertTrue(handle)
        try:
            actual = (ctypes.c_uint8 * len(expected)).in_dll(self.owner, "test_input")
            self.assertEqual(bytes(actual), expected)
            self.assertFalse(self.input.bytes)
            self.assertEqual(self.owner.coffee_native_module_symbol(handle, b"entry"), 0x1234)
            self.assertIsNone(self.owner.coffee_native_module_symbol(handle, b"absent"))
        finally:
            self.assertEqual(self.owner.coffee_native_module_close(handle), 0)

    def test_embedded_and_sd_modules_use_the_same_relocation_lifecycle(self):
        for path in self.paths:
            with self.subTest(path=path):
                self.sd.unlink(missing_ok=True)
                self.assertTrue(self.read(path), self.reason.value)
                self.assertFalse(self.input.from_sd)
                self.assertEqual(self.input.bytes % 4, 0)
                self.assertFalse(self.sd.exists())
                self.relocate(self.elf)
                # Snapshot remains stable if an SD file changes after reading.
                self.sd.write_bytes(self.elf)
                self.assertTrue(self.read(path, from_sd=True))
                self.assertTrue(self.input.from_sd)
                self.sd.write_bytes(b"replacement after admission")
                self.relocate(self.elf)
        self.assertEqual(ctypes.c_int.in_dll(self.owner, "test_relocations").value, 4)

    def test_sd_file_requires_explicit_selection_and_does_not_change_image_load(self):
        self.sd.write_bytes(b"broken custom module")
        self.assertTrue(self.read())
        self.assertFalse(self.input.from_sd)
        self.relocate(self.elf)
        self.assertTrue(self.read(from_sd=True))
        self.assertTrue(self.input.from_sd)
        self.assertEqual(ctypes.string_at(self.input.bytes, self.input.length),
                         b"broken custom module")
        self.assertFalse(self.owner.coffee_brew_elf_validate(self.input.bytes,
            self.input.length, 94, True, self.reason, len(self.reason)))
        self.assertEqual(ctypes.c_int.in_dll(self.owner, "test_relocations").value, 1)
        self.sd.unlink()
        self.assertFalse(self.read(from_sd=True))
        self.assertEqual(self.reason.value, b"module_missing")
        self.assertTrue(self.read())
        self.assertFalse(self.input.from_sd)
        self.relocate(self.elf)

    def test_failed_initialization_and_relocation_release_temporary_memory(self):
        self.sd.write_bytes(self.elf)
        for flag in ("test_heap_fail", "test_init_fail", "test_relocate_fail"):
            with self.subTest(flag=flag):
                self.assertTrue(self.read(from_sd=True))
                ctypes.c_int.in_dll(self.owner, flag).value = 1
                self.assertIsNone(self.owner.coffee_native_module_open(ctypes.byref(self.input)))
                ctypes.c_int.in_dll(self.owner, flag).value = 0
                self.assertFalse(self.input.bytes)
                self.assertEqual(ctypes.c_int.in_dll(self.owner, "test_heap_live").value, 0)

    def test_missing_image_and_unreadable_or_oversized_custom_file_report_errors(self):
        self.assertFalse(self.read("missing/image.so"))
        self.assertEqual(self.reason.value, b"module_missing")
        self.sd.mkdir()
        self.assertFalse(self.read(from_sd=True))
        self.sd.rmdir()
        self.sd.write_bytes(b"x" * (256 * 1024 + 1))
        self.assertFalse(self.read(from_sd=True))
        self.assertEqual(self.reason.value, b"module_size_invalid")


if __name__ == "__main__":
    unittest.main()
