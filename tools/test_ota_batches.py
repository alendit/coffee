"""Exercise the actual native batch submit/consume functions without ESP-IDF."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import extract_cpp_struct, read_native_source


ROOT = Path(__file__).resolve().parents[1]


class OtaBatchTests(unittest.TestCase):
    def test_native_batch_ownership_and_durable_acknowledgements(self):
        source = read_native_source("data_plane.cpp")
        storage_yield_start = source.index(
            "constexpr uint32_t kStorageYieldIntervalBytes =")
        storage_yield_constant = source[storage_yield_start:
            source.index("\n", storage_yield_start)]
        dma_buffer_start = source.index("constexpr size_t kOtaDmaBufferBytes =")
        dma_buffer_constant = source[dma_buffer_start:
            source.index("\n", dma_buffer_start)]
        hash_start = source.index("bool hash_file(")
        hash_file = source[hash_start:
                           source.index("\nvoid ota_upload_integrity_reset", hash_start)]
        command = extract_cpp_struct((ROOT / "firmware/native_transport/shot_storage.hpp").read_text(),
                                     "struct OtaCommand {")
        integrity_start = source.index("void ota_upload_integrity_reset()")
        integrity = source[integrity_start:
                           source.index("\nstruct OtaImageFileReader", integrity_start)]
        backup_start = source.index("bool copy_active_main_to_backup(")
        backup_copy = source[backup_start:
                             source.index("\nvoid make_ota_path", backup_start)]
        backup_reuse_start = source.index("bool ota_backup_matches_candidate(")
        backup_reuse = source[backup_reuse_start:
                              source.index("\nbool backup_running_main", backup_reuse_start)]
        poc_helper_start = source.index(
            "coffee_usb_ota_poc_lookup_t usb_ota_poc_lookup_snapshot()")
        poc_helpers = source[poc_helper_start:
            source.index("\nvoid publish_usb_ota_poc", poc_helper_start)]
        consume = source[source.index("void process_ota_stream("):
                         source.index("void candidate_restore_failed(")]
        submit = source[source.index(
            'extern "C" uint32_t coffee_data_plane_ota_upload_begin('):
            source.index('extern "C" uint32_t coffee_data_plane_ota_activate(')]
        template = (ROOT / "tools/native_transport/test_ota_batches.cpp").read_text()
        witness = template.replace("// COFFEE_DMA_BUFFER_CONSTANT",
            dma_buffer_constant).replace(
            "// COFFEE_STORAGE_YIELD_CONSTANT", storage_yield_constant).replace(
            "// COFFEE_COMMAND", command).replace(
            "// COFFEE_HASH_FILE", hash_file).replace(
            "// COFFEE_INTEGRITY", integrity).replace(
            "// COFFEE_BACKUP_COPY", backup_copy).replace(
            "// COFFEE_BACKUP_REUSE", backup_reuse).replace(
            "// COFFEE_USB_OTA_POC_HELPERS", poc_helpers).replace(
            "// COFFEE_FUNCTIONS", consume + submit)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / "test.cpp").write_text(witness)
            c_compiler = shutil.which("cc") or shutil.which("clang")
            self.assertIsNotNone(c_compiler)
            identity_object = path / "ota_image_identity.o"
            identity_built = subprocess.run([
                c_compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"), "-c",
                str(ROOT / "firmware/native_transport/ota_image_identity.c"),
                "-o", str(identity_object)], capture_output=True, text=True)
            self.assertEqual(identity_built.returncode, 0, identity_built.stderr)
            built = subprocess.run([
                shutil.which("c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(path / "test.cpp"), str(identity_object), *rust_link_args(),
                "-o", str(path / "test")],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(path / "test")], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("PASS OTA stream integrity, backup copy and durable ownership",
                          result.stdout)
