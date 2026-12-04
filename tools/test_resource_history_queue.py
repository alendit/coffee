"""Extract the production nonblocking resource-mailbox handoff for a host witness."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.data_plane_test_source import data_plane_source_for_test


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


def extract_function(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for position in range(opening, len(source)):
        if source[position] == "{":
            depth += 1
        elif source[position] == "}":
            depth -= 1
            if depth == 0:
                return source[start:position + 1]
    raise AssertionError("unterminated production function: " + signature)


class ResourceHistoryQueueTests(unittest.TestCase):
    def test_pool_is_small_psram_and_never_starts_another_worker(self):
        source = data_plane_source_for_test(__file__, 'test_pool_is_small_psram_and_never_starts_another_worker')
        start = source.index("bool create_resource_history_queues()")
        end = source.index("\nvoid delete_resource_history_queues()", start)
        creation = source[start:end]
        self.assertIn("xQueueCreate(2, sizeof(ResourceHistoryBuffer *))", creation)
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", creation)
        self.assertIn("resource queue allocation failed", creation)
        self.assertNotIn("xTaskCreate", creation)
        submit = source[source.index('extern "C" bool coffee_data_plane_resource_submit('):]
        submit = submit[:submit.index("\n}") + 2]
        for file_io in ("fopen(", "fwrite(", "fsync("):
            self.assertNotIn(file_io, submit)
        self.assertIn("xQueueSend(s_resource_ready_queue, &buffer, 0)", submit)

    def test_production_submit_pop_and_release_are_bounded(self):
        source = data_plane_source_for_test(__file__, 'test_production_submit_pop_and_release_are_bounded')
        signatures = (
            "void resource_history_drop(",
            "ResourceHistoryBuffer *resource_history_pop()",
            "void resource_history_release(",
            'extern "C" bool coffee_data_plane_resource_submit(',
            "bool storage_task_resource_history_batch(bool mounted)",
        )
        functions = "\n\n".join(extract_function(source, item)
                                   for item in signatures)
        template = (ROOT / "tools/native_transport/test_resource_history_queue.cpp").read_text(
            encoding="utf-8")
        witness = template.replace("// RESOURCE_QUEUE_FUNCTIONS", functions)
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="coffee-resource-queue-") as temp:
            path = Path(temp)
            (path / "test.cpp").write_text(witness, encoding="utf-8")
            binary = path / "test-resource-queue"
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(path / "test.cpp"), "-o", str(binary)],
                capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
            self.assertIn("PASS resource queue bounded admission and loss accounting",
                          completed.stdout)


if __name__ == "__main__":
    unittest.main()
