"""Packaging preserves executable behavior and diagnostic line numbers."""
import ast
import shutil
import subprocess
import tempfile
import unittest
import zlib
from pathlib import Path

from tools.build_release_bundle import (BOARD_FILES, ROOT,
                                       compact_python_indentation,
                                       minify_analysis_worker,
                                       release_sources)
from tools.browser_source import (app_source_refs, assemble_analysis_worker,
                                  check_browser_source_refs,
                                  write_browser_source_refs)


class ReleaseSourceTests(unittest.TestCase):
    def test_firmware_browser_source_inventory_is_generated_from_app_imports(self):
        inventory_path = ROOT / "firmware" / "browser_source_refs.py"
        self.assertTrue(check_browser_source_refs())
        namespace = {}
        exec(compile(inventory_path.read_bytes(), str(inventory_path), "exec"), namespace)
        self.assertEqual(namespace["APP_SOURCE_REFS"], app_source_refs())

        with tempfile.TemporaryDirectory() as directory:
            generated = Path(directory) / "browser_source_refs.py"
            write_browser_source_refs(generated)
            self.assertTrue(check_browser_source_refs(generated))
            generated.write_text('APP_SOURCE_REFS = ()\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "is stale"):
                check_browser_source_refs(generated)

    def test_packaged_python_preserves_code_line_numbers_and_local_imports(self):
        packaged = release_sources(ROOT, minified_app=b"", minified_analysis_worker=b"")
        firmware = ROOT / "firmware"
        for name in BOARD_FILES:
            if not name.endswith(".py"):
                continue
            original = (firmware / name).read_bytes()
            compact = packaged["controller/" + name]
            tree = ast.parse(compact)
            self.assertEqual(ast.dump(ast.parse(original)), ast.dump(tree), name)
            self.assertEqual(original.count(b"\n"), compact.count(b"\n"), name)
            for node in ast.walk(tree):
                if isinstance(node, ast.ImportFrom) and node.module:
                    modules = [node.module]
                elif isinstance(node, (ast.Import, ast.ImportFrom)):
                    modules = [alias.name for alias in node.names]
                else:
                    continue
                for module in modules:
                    dependency = module.split(".")[0] + ".py"
                    if (firmware / dependency).is_file():
                        self.assertIn("controller/" + dependency, packaged.keys(), name)

    def test_comments_shrink_without_changing_literals_or_error_lines(self):
        source = (b"# package comment\r\n"
                  b"def example():\r\n"
                  b"    text = '''first # literal\r\n"
                  b"        # literal indentation\r\n"
                  b"    last''' # closing-line comment\r\n"
                  b"    suffix = '# kept' # inline comment\r\n"
                  b"    raise ValueError(text + suffix)\r\n"
                  b"# final comment")
        compact = compact_python_indentation(source)
        results = []
        for text in (source, compact):
            namespace = {}
            exec(compile(text, "<release>", "exec"), namespace)
            try:
                namespace["example"]()
            except ValueError as exc:
                results.append((str(exc), exc.__traceback__.tb_next.tb_lineno))
        self.assertEqual(results[0], results[1])
        self.assertEqual(results[1][1], 7)
        self.assertEqual(source.count(b"\r\n"), compact.count(b"\r\n"))
        self.assertNotIn(b"package comment", compact)
        self.assertNotIn(b"inline comment", compact)
        self.assertNotIn(b"closing-line comment", compact)
        self.assertNotIn(b"final comment", compact)
        self.assertLess(len(compact), len(source))

    def test_multiline_strings_continuations_and_nested_blocks(self):
        source = b'''def example():
    text = """first
        literal spaces
    last"""
    values = (
        1,
        2,
    )
    if values:
        return text, values
result = example()'''
        compact = compact_python_indentation(source)
        before, after = {}, {}
        exec(source, before)
        exec(compact, after)
        self.assertEqual(before["result"], after["result"])
        self.assertEqual(source.count(b"\n"), compact.count(b"\n"))
        self.assertFalse(compact.endswith(b"\n"))
        self.assertLess(len(compact), len(source))
        self.assertIn(b"\n1,\n2,\n)", compact)
        self.assertIn(b"\n        literal spaces\n    last", compact)

    def test_explicit_continuation_preserves_execution_and_traceback(self):
        source = (b"def example():\n"
                  b"    value = 1 + \\\n"
                  b"        2\n"
                  b"    raise ValueError(value)\n")
        compact = compact_python_indentation(source)
        self.assertIn(b"\\\n2\n", compact)
        results = []
        for text in (source, compact):
            namespace = {}
            exec(compile(text, "<release>", "exec"), namespace)
            try:
                namespace["example"]()
            except ValueError as exc:
                results.append((str(exc), exc.__traceback__.tb_next.tb_lineno))
        self.assertEqual(results, [("3", 4), ("3", 4)])

    def test_incompatible_mixed_indentation_is_rejected(self):
        with self.assertRaises((SyntaxError, ValueError)):
            compact_python_indentation(b"if True:\n if True:\n    x = 1\n")

    def test_operator_compaction_preserves_token_boundaries_and_execution(self):
        # Collapsing every horizontal gap would turn '+ +' into a different
        # spelling and merge the numeric attribute boundary in '1 .real'.
        source = b'''def example(value, *args, **options):
    literal = " spaced , = + text "
    return (value + +args[0], 1 .real, not value is None,
            options["scale"] * value, literal)
result = example(3, * (2,), ** {"scale": 4})
'''
        compact = compact_python_indentation(source)
        before, after = {}, {}
        exec(source, before)
        exec(compact, after)
        self.assertEqual(before["result"], after["result"])
        self.assertEqual(source.count(b"\n"), compact.count(b"\n"))
        self.assertLess(len(compact), len(source))

    def test_minified_worker_runs_full_harness_and_is_packaged(self):
        node = shutil.which("node")
        if node is None:
            self.skipTest("Node.js is required for the worker minification witness")
        worker_path = ROOT / "web" / "analysis-worker.js"
        editable_source = worker_path.read_bytes()
        original = assemble_analysis_worker()
        minified = minify_analysis_worker(original)
        self.assertLess(len(minified), len(original))
        self.assertEqual(minified, minify_analysis_worker(original),
                         "the pinned worker minifier is deterministic")
        packaged = release_sources(
            ROOT, minified_app=b"app-test",
            minified_analysis_worker=minified)
        self.assertEqual(zlib.decompress(packaged["browser/app.js.z"]), b"app-test")
        self.assertEqual(packaged["browser/analysis-worker.js"], minified)
        for filename in ("manifest.webmanifest", "icon.svg",
                         "icon-180.png", "icon-192.png", "icon-512.png"):
            self.assertEqual(packaged["browser/" + filename],
                             (ROOT / "web" / filename).read_bytes())
        self.assertEqual(worker_path.read_bytes(), editable_source,
                         "release minification leaves the editable source alone")

        raw = subprocess.run([node, str(ROOT / "tools" /
            "test_analysis_worker.js")], cwd=ROOT, capture_output=True,
            text=True)
        self.assertEqual(raw.returncode, 0, raw.stdout + raw.stderr)
        with tempfile.TemporaryDirectory(prefix="coffee-minified-worker-") as temp:
            minified_path = Path(temp) / "analysis-worker.min.js"
            minified_path.write_bytes(minified)
            result = subprocess.run([node, str(ROOT / "tools" /
                "test_analysis_worker.js"), str(minified_path)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
