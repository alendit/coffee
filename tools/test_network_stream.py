"""Run the production TCP producer with real sockets and host RTOS primitives."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args

ROOT = Path(__file__).resolve().parents[1]


def network_headers(root):
    for name in ('freertos/FreeRTOS.h', 'freertos/queue.h', 'freertos/semphr.h',
                 'freertos/task.h', 'freertos/idf_additions.h',
                 'esp_heap_caps.h', 'esp_timer.h'):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('#include "network_test_platform.h"\n')


class NetworkStreamTests(unittest.TestCase):
    def test_native_tcp_pipeline(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            network_headers(root)
            built = subprocess.run([shutil.which('c++'), '-std=c++17', '-pthread',
                '-Wall', '-Wextra', '-Werror', '-I', str(root),
                '-I', str(ROOT / 'tools/native_transport'),
                '-I', str(ROOT / 'firmware/native_transport'),
                str(ROOT / 'firmware/native_transport/network_stream.cpp'),
                str(ROOT / 'tools/native_transport/test_network_stream.cpp'),
                *rust_link_args(feature="stream-host"), '-o', str(root / 'test')], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            try:
                result = subprocess.run([str(root / 'test')], capture_output=True, text=True, timeout=30)
            except subprocess.TimeoutExpired as error:
                self.fail('Native pipeline stalled: %r' % error.stderr)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('PASS native TCP pipeline', result.stdout)
