"""Bounded output contract for the helper used by production C/C++ owners."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CoffeeTextTests(unittest.TestCase):
    def test_output_lengths_truncation_and_integer_boundaries(self):
        with tempfile.TemporaryDirectory(prefix="coffee-text-") as directory:
            for language, compiler, standard in (
                ("c", "cc", "c11"), ("c++", "c++", "c++11")
            ):
                with self.subTest(language=language):
                    binary = Path(directory) / compiler.replace("+", "p")
                    subprocess.run([
                        shutil.which(compiler), "-x", language, "-std=" + standard,
                        "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", str(ROOT / "firmware/native_transport"),
                        str(ROOT / "tools/native_transport/test_coffee_text.c"),
                        "-o", str(binary),
                    ], check=True, capture_output=True, text=True)
                    subprocess.run([str(binary)], check=True, capture_output=True,
                                   text=True, timeout=20)
