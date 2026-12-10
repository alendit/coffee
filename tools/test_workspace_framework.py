"""Focused public error behavior for the MicroPython workspace framework."""

import unittest

from firmware.workspace_framework import WorkspaceFramework, WorkspaceFrameworkError


class WorkspaceFrameworkErrorTests(unittest.TestCase):
    def test_missing_description_section_has_public_error_code(self):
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
        self.assertTrue(error.message)


if __name__ == "__main__":
    unittest.main()
