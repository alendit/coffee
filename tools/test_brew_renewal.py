"""Exercise the production renewal bridges against the real control core."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_library
from tools.native_source import read_native_source

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


def renewal_bridge(source):
    sections = (
        ("static bool control_session_matches_locked(const char *session_id) {",
         "\nstatic void control_encode_u32("),
        ("static void control_sync_owned_mask_locked(void) {",
         "\nstatic void control_sync_owned_mask(void) {"),
        ("static uint8_t brew_owner_mask_locked(const char *session_id, uint32_t owner_id) {",
         "\nbool coffee_uart_brew_program("),
        ("bool coffee_uart_brew_session_renew(", "\nstatic bool brew_claim_descriptor("),
        ("bool coffee_uart_brew_renew(", "\nvoid coffee_uart_brew_release("),
    )
    output = []
    for start, end in sections:
        first = source.index(start)
        output.append(source[first:source.index(end, first)])
    return "\n".join(output)


def build_witness(directory, source):
    directory = Path(directory)
    (directory / "brew_renewal_bridge.inc").write_text(renewal_bridge(source))
    binary = directory / "brew-renewal"
    subprocess.run([
        shutil.which("cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-I", str(NATIVE), "-I", str(directory),
        str(ROOT / "tools/native_transport/test_brew_renewal.c"),
        str(NATIVE / "control_core.c"), rust_library(), "-o", str(binary),
    ], check=True, capture_output=True, text=True)
    return binary


class BrewRenewalTests(unittest.TestCase):
    def test_renewals_do_not_drain_commands_and_preserve_lifecycle_and_duty(self):
        source = read_native_source((NATIVE / "coffee_uart.c"))
        with tempfile.TemporaryDirectory(prefix="coffee-brew-renewal-") as directory:
            binary = build_witness(directory, source)
            result = subprocess.run([str(binary)], capture_output=True,
                                    text=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("one lock, zero barriers/drains", result.stdout)
            self.assertIn("10000 renewals", result.stdout)


if __name__ == "__main__":
    unittest.main()
