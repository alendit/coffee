import datetime
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from tools import firmware_version as versioning


class FirmwareVersionTests(unittest.TestCase):
    def test_build_is_committed_and_tagged_without_unrelated_changes(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            versioning.git(project, "init", "-q")
            versioning.git(project, "config", "user.name", "Build Test")
            versioning.git(project, "config", "user.email", "test@example.invalid")
            (project / "firmware").mkdir()
            (project / versioning.VERSION_FILE).write_text("20261015000000\n")
            (project / "firmware/main.py").write_text("pass\n")
            (project / "notes.md").write_text("original\n")
            versioning.git(project, "add", ".")
            versioning.git(project, "commit", "-qm", "baseline")
            baseline = versioning.git(project, "rev-parse", "HEAD")
            (project / "notes.md").write_text("unrelated local edit\n")
            with mock.patch.object(versioning.datetime, "datetime", wraps=datetime.datetime) as clock:
                clock.now.return_value = datetime.datetime(2026, 10, 16, 12, 34, 56)
                version, revision = versioning.prepare_build(project)
            self.assertEqual(version, "20261016123456")
            self.assertNotEqual(revision, baseline)
            self.assertEqual(versioning.verify_fresh_build(project, baseline), (version, revision))
            with self.assertRaisesRegex(ValueError, "fresh firmware stamp"):
                versioning.verify_fresh_build(project, revision)
            (project / "build.rs").write_text("fn main() {}\\n")
            with self.assertRaisesRegex(ValueError, "build.rs"):
                versioning.verify_fresh_build(project, baseline)
            (project / "build.rs").unlink()
            self.assertEqual(versioning.verify_build(project), (version, revision))
            self.assertEqual(versioning.git(project, "show", "--format=", "--name-only", "HEAD"),
                             versioning.VERSION_FILE)
            self.assertEqual((project / "notes.md").read_text(), "unrelated local edit\n")
            self.assertEqual(versioning.git(project, "show", "HEAD:notes.md"), "original")

            (project / "firmware/main.py").write_text("dirty\n")
            with self.assertRaisesRegex(ValueError, "commit firmware"):
                versioning.prepare_build(project)
            with self.assertRaisesRegex(ValueError, "commit firmware"):
                versioning.verify_build(project)
            versioning.git(project, "checkout", "--", "firmware/main.py")
            versioning.git(project, "tag", "-d", version)
            versioning.git(project, "tag", version, baseline)
            with self.assertRaisesRegex(ValueError, "tag must point"):
                versioning.verify_build(project)

    def test_untracked_build_input_and_staged_unrelated_edit_block_build(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary)
            versioning.git(project, "init", "-q")
            (project / "firmware").mkdir()
            (project / "firmware/new.py").write_text("pass\n")
            with self.assertRaisesRegex(ValueError, "new.py"):
                versioning.prepare_build(project)
            (project / "firmware/new.py").unlink()
            (project / "notes.md").write_text("staged\n")
            versioning.git(project, "add", "notes.md")
            with self.assertRaisesRegex(ValueError, "Git index"):
                versioning.prepare_build(project)
