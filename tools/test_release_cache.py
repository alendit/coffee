"""Host witnesses for confirmed OTA release-cache retention."""

import ast
import asyncio
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from firmware import release_cache
from tools.native_source import read_native_source
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]
CURRENT = "a" * 64
PREVIOUS = "b" * 64
OLDER = "c" * 64
FAILED_CANDIDATE = "d" * 64
CURRENT_SHA = "1" * 64
PREVIOUS_SHA = "2" * 64


class NativeJournalStatusTests(unittest.TestCase):
    def test_legacy_status_projects_journal_predecessor_through_load_persist_and_api(self):
        native = ROOT / "firmware/native_transport"
        uart_source = read_native_source(native / "coffee_uart.c")
        data_plane_source = read_native_source(native / "data_plane.cpp")

        def production_function(source, signature):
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
            raise AssertionError("production function is unterminated: " + signature)

        uart_status = production_function(
            uart_source, "static mp_obj_t coffee_uart_ota_status(")
        load_ota = production_function(
            data_plane_source,
            "bool load_ota_record(StorageJournal &journal)")
        persist_ota = production_function(
            data_plane_source,
            "bool persist_ota_record(void *context, const coffee_ota_record_t *record)")
        status_api = production_function(
            data_plane_source,
            'extern "C" bool coffee_data_plane_ota_status(')
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "ota_status.inc").write_text(uart_status, encoding="utf-8")
            (root / "ota_journal_state.inc").write_text(
                "\n".join((load_ota, persist_ota, status_api)) + "\n",
                encoding="utf-8")
            exe = root / "status"
            subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra",
                            "-Wno-missing-field-initializers", "-Wno-missing-braces",
                            "-Werror", "-I", str(native), "-I", str(root),
                            str(ROOT / "tools/fixtures/ota_status_release_ids.cpp"),
                            *rust_link_args(), "-o", str(exe)],
                           check=True)
            subprocess.run([str(exe)], check=True)


class ReleaseCacheTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="coffee-release-cache-")
        self.flash = Path(self.temporary.name)
        self.release_root = self.flash / "releases"
        self.release_root.mkdir()
        self.old_root = release_cache.RELEASE_ROOT
        release_cache.RELEASE_ROOT = str(self.release_root)

    def tearDown(self):
        release_cache.RELEASE_ROOT = self.old_root
        self.temporary.cleanup()

    def add_release(self, release_id, files=None):
        path = self.release_root / release_id
        (path / "controller").mkdir(parents=True)
        (path / ".installed").write_text(release_id + "\n")
        if files is None:
            files = {"main.py": "release " + release_id[:4]}
        for name, content in files.items():
            (path / "controller" / name).write_text(content)
        return path

    def latest_marker(self):
        entries = self.release_root.iterdir()
        names = [path.name for path in entries]
        marker = release_cache._latest_marker(str(self.release_root), names)
        return marker

    def poc_status(self, state="GOOD", good_release=CURRENT,
                   other_release=PREVIOUS, lookup="present", good_slot=0):
        def identity(release_id, sha256):
            if release_id is None:
                return {"size": 0, "sha256": None, "release_id": None}
            return {"size": 1024, "sha256": sha256,
                    "release_id": release_id}

        slots = [identity(good_release, CURRENT_SHA),
                 identity(other_release, PREVIOUS_SHA)]
        if good_slot == 1:
            slots.reverse()
        return {"lookup": lookup, "state": state, "good_slot": good_slot,
                "slots": slots}

    def load_main_cleanup(self, transport, current=CURRENT):
        source = (ROOT / "firmware/main.py").read_text(encoding="utf-8")
        module = ast.parse(source)
        function = next(node for node in module.body
                        if isinstance(node, ast.AsyncFunctionDef) and
                        node.name == "_cleanup_confirmed_release_cache")

        async def sleep_ms(_duration):
            return None

        namespace = {
            "release_cache": release_cache,
            "_RELEASE_ID": current,
            "_RELEASE_CACHE_STATUS": {},
            "_TRANSPORT": transport,
            "asyncio": type("AsyncioStub", (), {
                "sleep_ms": staticmethod(sleep_ms)})(),
        }
        isolated = ast.Module(body=[function], type_ignores=[])
        exec(compile(isolated, str(ROOT / "firmware/main.py"), "exec"),
             namespace)
        return namespace

    def test_main_confirmation_keeps_exact_pair_and_removes_other_hash_directories(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)
        malformed = self.release_root / ("e" * 63 + "g")
        malformed.mkdir()
        installer_temp = self.release_root / (".install-" + "f" * 64)
        installer_temp.mkdir()
        hash_named_file = self.release_root / ("e" * 64)
        hash_named_file.write_text("keep non-directory entries")
        user_ui = self.flash / "user-ui"
        user_ui.mkdir()
        (user_ui / "custom.py").write_text("keep user UI")
        (self.flash / "hardware.json").write_text("keep configuration")
        boot_log = self.flash / ".coffee-boot.log"
        boot_log.write_text("keep logs")

        result = release_cache.retain_confirmed_releases(
            CURRENT, CURRENT, PREVIOUS, release_cache.MAIN_CONFIRMED_PHASE)

        self.assertEqual(result["state"], "cleaned")
        self.assertEqual(result["deleted"], [OLDER])
        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())
        self.assertFalse(older.exists())
        self.assertTrue(malformed.is_dir())
        self.assertTrue(installer_temp.is_dir())
        self.assertTrue(hash_named_file.is_file())
        self.assertEqual((user_ui / "custom.py").read_text(), "keep user UI")
        self.assertEqual((self.flash / "hardware.json").read_text(),
                         "keep configuration")
        self.assertEqual(boot_log.read_text(), "keep logs")
        self.assertEqual(self.latest_marker(), (1, CURRENT, PREVIOUS))

    def test_pending_confirmation_never_prunes_or_writes_history(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)

        for phase in (5, 11):
            result = release_cache.retain_confirmed_releases(
                CURRENT, CURRENT, PREVIOUS, phase)
            self.assertEqual(result["state"], "skipped")
            self.assertEqual(result["reason"], "boot_confirmation_not_committed")
            self.assertTrue(current.is_dir())
            self.assertTrue(previous.is_dir())
            self.assertTrue(older.is_dir())
            self.assertIsNone(self.latest_marker())

    def test_next_main_confirmation_advances_exact_pair_and_marker(self):
        self.add_release(OLDER)
        first_current = self.add_release(PREVIOUS)
        first_previous = self.add_release("e" * 64)
        first = release_cache.retain_confirmed_releases(
            PREVIOUS, PREVIOUS, "e" * 64,
            release_cache.MAIN_CONFIRMED_PHASE)
        self.assertEqual(first["state"], "cleaned")

        next_current = self.add_release(CURRENT)
        obsolete = self.add_release("f" * 64)
        second = release_cache.retain_confirmed_releases(
            CURRENT, CURRENT, PREVIOUS,
            release_cache.MAIN_CONFIRMED_PHASE)

        self.assertEqual(second["state"], "cleaned")
        self.assertTrue(next_current.is_dir())
        self.assertTrue(first_current.is_dir())
        self.assertFalse(first_previous.exists())
        self.assertFalse(obsolete.exists())
        self.assertFalse((self.release_root / OLDER).exists())
        self.assertEqual(self.latest_marker(), (2, CURRENT, PREVIOUS))
        markers = [name for name in (path.name for path in self.release_root.iterdir())
                   if name.startswith(".retention-")]
        self.assertEqual(markers, [".retention-0000000002"])

    def test_rollback_reuses_last_confirmed_pair_not_failed_candidate(self):
        restored = self.add_release(PREVIOUS)
        predecessor = self.add_release(OLDER)
        self.assertEqual(release_cache.retain_confirmed_releases(
            PREVIOUS, PREVIOUS, OLDER,
            release_cache.MAIN_CONFIRMED_PHASE)["state"], "cleaned")

        failed = self.add_release(FAILED_CANDIDATE)
        other_old = self.add_release("f" * 64)
        result = release_cache.retain_confirmed_releases(
            PREVIOUS, FAILED_CANDIDATE, PREVIOUS,
            release_cache.ROLLBACK_CONFIRMED_PHASE)

        self.assertEqual(result["state"], "cleaned")
        self.assertEqual(result["current_release_id"], PREVIOUS)
        self.assertEqual(result["previous_release_id"], OLDER)
        self.assertTrue(restored.is_dir())
        self.assertTrue(predecessor.is_dir())
        self.assertFalse(failed.exists())
        self.assertFalse(other_old.exists())
        self.assertEqual(self.latest_marker(), (1, PREVIOUS, OLDER))

    def test_rollback_without_matching_history_skips_safely(self):
        current = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)
        candidate = self.add_release(FAILED_CANDIDATE)

        result = release_cache.retain_confirmed_releases(
            PREVIOUS, FAILED_CANDIDATE, PREVIOUS,
            release_cache.ROLLBACK_CONFIRMED_PHASE)

        self.assertEqual(result["state"], "skipped")
        self.assertEqual(result["reason"], "rollback_history_unavailable")
        self.assertTrue(current.is_dir())
        self.assertTrue(older.is_dir())
        self.assertTrue(candidate.is_dir())

    def test_poc_good_retention_keeps_known_good_and_valid_alternate(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)

        result = release_cache.retain_poc_confirmed_releases(
            CURRENT, self.poc_status(good_slot=1))

        self.assertEqual(result["state"], "cleaned")
        self.assertEqual(result["deleted"], [OLDER])
        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())
        self.assertFalse(older.exists())
        self.assertEqual(self.latest_marker(), (1, CURRENT, PREVIOUS))

    def test_poc_good_with_empty_alternate_keeps_current_only_after_rollback(self):
        current = self.add_release(CURRENT)
        older = self.add_release(OLDER)

        result = release_cache.retain_poc_confirmed_releases(
            CURRENT, self.poc_status(other_release=None))

        self.assertEqual(result["state"], "cleaned")
        self.assertEqual(result["deleted"], [OLDER])
        self.assertTrue(current.is_dir())
        self.assertFalse(older.exists())
        self.assertEqual(self.latest_marker(), (1, CURRENT, CURRENT))

    def test_poc_mismatch_and_unconfirmed_states_never_prune(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)
        unsafe = (
            self.poc_status(good_release=PREVIOUS),
            self.poc_status(state="READY"),
            self.poc_status(state="PENDING"),
            self.poc_status(state="ROLLBACK"),
            self.poc_status(state="UNKNOWN"),
            self.poc_status(lookup="corrupt"),
        )

        for status in unsafe:
            with self.subTest(status=status):
                result = release_cache.retain_poc_confirmed_releases(
                    CURRENT, status)
                self.assertEqual(result["state"], "skipped")
                self.assertTrue(current.is_dir())
                self.assertTrue(previous.is_dir())
                self.assertTrue(older.is_dir())
                self.assertIsNone(self.latest_marker())

    def test_poc_malformed_slot_metadata_never_prunes(self):
        current = self.add_release(CURRENT)
        older = self.add_release(OLDER)
        malformed_statuses = []
        malformed_slot = self.poc_status()
        malformed_slot["slots"][1]["sha256"] = "bad"
        malformed_statuses.append((malformed_slot, "invalid_other_slot"))
        boolean_empty_slot = self.poc_status(other_release=None)
        boolean_empty_slot["slots"][1]["size"] = False
        malformed_statuses.append((boolean_empty_slot, "invalid_other_slot"))
        float_index = self.poc_status()
        float_index["good_slot"] = 0.0
        malformed_statuses.append((float_index, "invalid_slot_metadata"))

        for status, reason in malformed_statuses:
            with self.subTest(status=status):
                result = release_cache.retain_poc_confirmed_releases(
                    CURRENT, status)

                self.assertEqual(result["state"], "skipped")
                self.assertEqual(result["reason"], reason)
                self.assertTrue(current.is_dir())
                self.assertTrue(older.is_dir())
                self.assertIsNone(self.latest_marker())

    def test_main_cleanup_uses_one_good_poc_snapshot_without_legacy_polling(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)

        class Transport:
            def __init__(self):
                self.poc_calls = 0
                self.legacy_calls = 0

            def usb_ota_poc_status(self):
                self.poc_calls += 1
                return self_status

            def ota_status(self):
                self.legacy_calls += 1
                raise AssertionError("POC cleanup must not poll legacy OTA status")

        self_status = self.poc_status()
        transport = Transport()
        namespace = self.load_main_cleanup(transport)
        asyncio.run(namespace["_cleanup_confirmed_release_cache"]())

        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())
        self.assertFalse(older.exists())
        self.assertEqual(transport.poc_calls, 1)
        self.assertEqual(transport.legacy_calls, 0)
        self.assertEqual(namespace["_RELEASE_CACHE_STATUS"]["state"], "cleaned")

    def test_main_cleanup_fails_closed_for_unknown_or_unconfirmed_poc(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)
        statuses = (
            self.poc_status(good_release=PREVIOUS),
            self.poc_status(state="READY"),
            self.poc_status(state="PENDING"),
            self.poc_status(state="ROLLBACK"),
            {"lookup": "corrupt"},
            {"lookup": "unknown"},
        )

        for status in statuses:
            class Transport:
                poc_calls = 0
                legacy_calls = 0

                def usb_ota_poc_status(inner_self):
                    inner_self.poc_calls += 1
                    return status

                def ota_status(inner_self):
                    inner_self.legacy_calls += 1
                    raise AssertionError(
                        "unknown POC state must not enter legacy cleanup")

            with self.subTest(status=status):
                transport = Transport()
                namespace = self.load_main_cleanup(transport)
                asyncio.run(namespace["_cleanup_confirmed_release_cache"]())
                self.assertEqual(transport.poc_calls, 1)
                self.assertEqual(transport.legacy_calls, 0)
                self.assertEqual(
                    namespace["_RELEASE_CACHE_STATUS"]["state"], "skipped")
                self.assertTrue(current.is_dir())
                self.assertTrue(previous.is_dir())
                self.assertTrue(older.is_dir())
                self.assertIsNone(self.latest_marker())

    def test_main_cleanup_status_error_fails_closed(self):
        current = self.add_release(CURRENT)
        older = self.add_release(OLDER)

        class Transport:
            def __init__(self):
                self.poc_calls = 0
                self.legacy_calls = 0

            def usb_ota_poc_status(self):
                self.poc_calls += 1
                raise OSError("native status unavailable")

            def ota_status(self):
                self.legacy_calls += 1
                raise AssertionError("status error must not enter legacy cleanup")

        transport = Transport()
        namespace = self.load_main_cleanup(transport)
        asyncio.run(namespace["_cleanup_confirmed_release_cache"]())

        self.assertEqual(transport.poc_calls, 1)
        self.assertEqual(transport.legacy_calls, 0)
        self.assertEqual(namespace["_RELEASE_CACHE_STATUS"]["state"], "failed")
        self.assertTrue(current.is_dir())
        self.assertTrue(older.is_dir())
        self.assertIsNone(self.latest_marker())

    def test_main_cleanup_helper_exception_is_reported_and_retried(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)

        class Transport:
            def __init__(self):
                self.poc_calls = 0

            def usb_ota_poc_status(self):
                self.poc_calls += 1
                return self_status

        self_status = self.poc_status()
        transport = Transport()
        namespace = self.load_main_cleanup(transport)
        with mock.patch.object(release_cache, "retain_poc_confirmed_releases",
                               side_effect=OSError("injected helper failure")) as retain:
            asyncio.run(namespace["_cleanup_confirmed_release_cache"]())

        self.assertEqual(retain.call_count, 2)
        self.assertEqual(transport.poc_calls, 1)
        self.assertEqual(namespace["_RELEASE_CACHE_STATUS"], {
            "state": "failed", "reason": "OSError", "deleted_count": 0,
            "failed_count": 0, "attempts": 2, "retry_on_next_boot": True,
        })
        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())
        self.assertTrue(older.is_dir())
        self.assertIsNone(self.latest_marker())

    def test_main_cleanup_keeps_legacy_path_for_explicitly_absent_poc(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)

        class Transport:
            def __init__(self):
                self.poc_calls = 0
                self.legacy_calls = 0

            def usb_ota_poc_status(self):
                self.poc_calls += 1
                return {"lookup": "absent"}

            def ota_status(self):
                self.legacy_calls += 1
                return {"release_id": CURRENT, "previous_release_id": PREVIOUS,
                        "journal_phase": release_cache.MAIN_CONFIRMED_PHASE}

        transport = Transport()
        namespace = self.load_main_cleanup(transport)
        asyncio.run(namespace["_cleanup_confirmed_release_cache"]())

        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())
        self.assertFalse(older.exists())
        self.assertEqual(transport.poc_calls, 1)
        self.assertEqual(transport.legacy_calls, 1)
        self.assertEqual(namespace["_RELEASE_CACHE_STATUS"]["state"], "cleaned")

    def test_marker_write_failure_prevents_release_deletion(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER)
        with mock.patch.object(release_cache, "_write_marker",
                               return_value=(None, "marker_write_failed")):
            result = release_cache.retain_confirmed_releases(
                CURRENT, CURRENT, PREVIOUS,
                release_cache.MAIN_CONFIRMED_PHASE)

        self.assertEqual(result["state"], "failed")
        self.assertEqual(result["reason"], "marker_write_failed")
        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())
        self.assertTrue(older.is_dir())
        self.assertIsNone(self.latest_marker())

    def test_interrupted_delete_is_safe_to_retry(self):
        current = self.add_release(CURRENT)
        previous = self.add_release(PREVIOUS)
        older = self.add_release(OLDER, {"one.py": "one", "two.py": "two"})
        remove_tree = release_cache._remove_tree
        interrupted = [False]

        def fail_after_one_delete(path):
            if path == str(older) and not interrupted[0]:
                (older / "controller" / "one.py").unlink()
                interrupted[0] = True
                raise OSError("injected interruption")
            return remove_tree(path)

        with mock.patch.object(release_cache, "_remove_tree",
                               side_effect=fail_after_one_delete):
            first = release_cache.retain_confirmed_releases(
                CURRENT, CURRENT, PREVIOUS,
                release_cache.MAIN_CONFIRMED_PHASE)

        self.assertEqual(first["state"], "partial")
        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())
        self.assertTrue(older.is_dir())
        self.assertTrue((older / "controller" / "two.py").is_file())
        second = release_cache.retain_confirmed_releases(
            CURRENT, CURRENT, PREVIOUS, release_cache.MAIN_CONFIRMED_PHASE)
        self.assertEqual(second["state"], "cleaned")
        self.assertFalse(older.exists())
        self.assertTrue(current.is_dir())
        self.assertTrue(previous.is_dir())


if __name__ == "__main__":
    unittest.main()
