"""Focused public error behavior for the MicroPython workspace framework."""

import unittest

from firmware.workspace_framework import WorkspaceFramework, WorkspaceFrameworkError


class WorkspaceFrameworkErrorTests(unittest.TestCase):
    def test_invalid_description_has_stable_error_fields_and_text(self):
        workspace = WorkspaceFramework(
            workspace_id="controller",
            runtime_id="runtime-test",
            language={"name": "Python"},
            limits={},
            areas=(),
        )

        with self.assertRaises(WorkspaceFrameworkError) as raised:
            workspace.describe("missing-section")

        error = raised.exception
        self.assertIsInstance(error, ValueError)
        self.assertEqual(error.code, "section_missing")
        self.assertEqual(error.message,
                         "workspace description section does not exist")


if __name__ == "__main__":
    unittest.main()
