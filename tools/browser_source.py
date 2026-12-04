"""Compose authored browser modules into the single served script."""
import argparse
from functools import lru_cache
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import tempfile
import zlib


ROOT = Path(__file__).resolve().parents[1]
WEB_ROOT = ROOT / "web"
MAX_SOURCE_BYTES = 65536
_INCLUDE = re.compile(
    rb"(?m)^/\* @include (app-source/[a-z0-9-]+\.js) \*/(?:\r?\n|$)")
_WORKER_REFS = re.compile(rb"/\* @app-source-refs \*/\s*\[\]")


@lru_cache(maxsize=256)
def _static_imports(source, owner):
    """Parse one module's static imports and re-exports with Acorn."""
    result = subprocess.run(
        ["node", str(ROOT / "tools" / "browser_module_graph.js"), owner],
        cwd=ROOT, input=source, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, check=False)
    if result.returncode:
        detail = result.stderr.decode("utf-8", "replace").strip()
        raise ValueError("cannot parse browser module %s: %s" % (owner, detail))
    try:
        imports = json.loads(result.stdout.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError("browser module parser returned invalid metadata for " + owner) from exc
    if not isinstance(imports, list) or any(not isinstance(item, str) for item in imports):
        raise ValueError("browser module parser returned invalid imports for " + owner)
    return tuple(imports)


def source_refs(template):
    """Return direct authored app units from a legacy or ES module entry."""
    refs = []
    seen = set()
    for line in template.splitlines(keepends=True):
        if b"@include" in line:
            match = _INCLUDE.fullmatch(line)
            if match is None:
                raise ValueError("invalid browser source include: " +
                                 line.decode("utf-8", "replace"))
            ref = match.group(1).decode("ascii")
        else:
            continue
        if ref in seen:
            raise ValueError("duplicate browser source include: " + ref)
        seen.add(ref)
        refs.append(ref)
    if refs:
        return tuple(refs)
    for ref in _imports(template, "app.js"):
        if ref not in seen:
            seen.add(ref)
            refs.append(ref)
    return tuple(refs)


def _imports(source, owner):
    """Return normalized source-unit imports resolved from one module."""
    owner = PurePosixPath(owner)
    result = []
    for imported in _static_imports(source, str(owner)):
        if not imported.startswith("."):
            continue
        target = PurePosixPath(os.path.normpath(str(owner.parent / imported)))
        if target.suffix != ".js" or target.is_absolute() or ".." in target.parts:
            raise ValueError("browser module import escapes its source tree: " + imported)
        if target.parts and target.parts[0] == "app-source":
            result.append(str(target))
    return result


def _module_sources(template, load_source):
    """Load the transitive app module graph in deterministic import order."""
    sources = {}
    visited = set()

    def visit(ref, content):
        if ref in visited:
            return
        visited.add(ref)
        if len(content) > MAX_SOURCE_BYTES:
            raise ValueError("browser source exceeds workspace limit: " + ref)
        sources[ref] = content
        for child in _imports(content, ref):
            visit(child, load_source(child))

    for ref in _imports(template, "app.js"):
        visit(ref, load_source(ref))
    return sources


def module_source_refs(template, load_source):
    """Return the app source inventory from a current or legacy entry."""
    if b"@include" in template:
        return source_refs(template)
    return tuple(_module_sources(template, load_source))


def _bundle_modules(template, load_source):
    modules = _module_sources(template, load_source)
    if not modules:
        return template
    with tempfile.TemporaryDirectory(prefix="coffee-browser-bundle-") as temporary:
        root = Path(temporary)
        (root / "app.js").write_bytes(template)
        for ref, content in modules.items():
            target = root / ref
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)
        environment = os.environ.copy()
        environment["COFFEE_APP_SOURCE_REFS"] = json.dumps(list(modules))
        result = subprocess.run(
            ["node", str(ROOT / "tools" / "browser_bundle.js"),
             str(root / "app.js")], cwd=ROOT, env=environment,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        if result.returncode:
            detail = result.stderr.decode("utf-8", "replace").strip()
            raise RuntimeError("could not bundle browser modules" +
                               (": " + detail if detail else ""))
        return result.stdout


def compose_browser_app(template, load_source):
    """Bundle current ES modules or expand a historical @include template."""
    matches = list(_INCLUDE.finditer(template))
    if template.count(b"@include") != len(matches):
        raise ValueError("browser app has malformed source includes")
    if not matches:
        return _bundle_modules(template, load_source)
    parts = []
    previous = 0
    seen = set()
    for match in matches:
        ref = match.group(1).decode("ascii")
        if ref in seen:
            raise ValueError("duplicate browser source include: " + ref)
        seen.add(ref)
        parts.append(template[previous:match.start()])
        source = load_source(ref)
        if not isinstance(source, bytes):
            raise TypeError("browser source loader must return bytes")
        if len(source) > MAX_SOURCE_BYTES:
            raise ValueError("browser source exceeds workspace limit: " + ref)
        parts.append(source)
        previous = match.end()
    parts.append(template[previous:])
    return b"".join(parts)


def app_source_refs(web_root=WEB_ROOT):
    """List the transitive app modules in entry-point import order."""
    web_root = Path(web_root)
    template = (web_root / "app.js").read_bytes()
    return module_source_refs(template,
        lambda ref: (web_root / ref).read_bytes())


def assemble_browser_app(web_root=WEB_ROOT):
    """Build the classic single-file app from a web source directory."""
    web_root = Path(web_root)
    template = (web_root / "app.js").read_bytes()
    return compose_browser_app(template,
        lambda ref: (web_root / ref).read_bytes())


def compose_analysis_worker(template, source_refs):
    """Insert the graph-derived static source allowlist into the classic Worker."""
    matches = list(_WORKER_REFS.finditer(template))
    if not matches:
        # Revisions predating the generated marker retain their static list.
        return template
    if len(matches) != 1:
        raise ValueError("analysis Worker must contain one source-ref marker")
    replacement = json.dumps(list(source_refs), separators=(",", ":")).encode("ascii")
    return _WORKER_REFS.sub(replacement, template, count=1)


def assemble_analysis_worker(web_root=WEB_ROOT):
    """Build the classic Worker with the same static source inventory as app.js."""
    web_root = Path(web_root)
    template = (web_root / "analysis-worker.js").read_bytes()
    refs = app_source_refs(web_root) if (web_root / "app.js").is_file() else ()
    return compose_analysis_worker(template, refs)


def compressed_app_source_assets(web_root=WEB_ROOT):
    """Return deflate-compressed source assets keyed by release asset path."""
    web_root = Path(web_root)
    result = {}
    for ref in app_source_refs(web_root):
        source = (web_root / ref).read_bytes()
        if len(source) > MAX_SOURCE_BYTES:
            raise ValueError("browser source exceeds workspace limit: " + ref)
        result["browser/" + ref + ".z"] = zlib.compress(source, 9)
    return result


def browser_source_refs_module(web_root=WEB_ROOT):
    """Render the immutable firmware-side inventory from the app import graph."""
    refs = app_source_refs(web_root)
    lines = [
        '"""Generated by tools.browser_source; do not edit directly."""',
        "",
        "APP_SOURCE_REFS = (",
    ]
    lines.extend("    %s," % json.dumps(ref) for ref in refs)
    lines.extend((")", ""))
    return "\n".join(lines).encode("ascii")


def write_browser_source_refs(path=ROOT / "firmware" / "browser_source_refs.py",
                              web_root=WEB_ROOT):
    """Regenerate the small static inventory imported by the controller."""
    Path(path).write_bytes(browser_source_refs_module(web_root))


def check_browser_source_refs(path=ROOT / "firmware" / "browser_source_refs.py",
                              web_root=WEB_ROOT):
    """Return true only when the checked-in controller inventory is current."""
    actual = Path(path).read_bytes()
    expected = browser_source_refs_module(web_root)
    if actual != expected:
        raise ValueError("firmware/browser_source_refs.py is stale; run "
                         "python -m tools.browser_source --write-source-refs")
    return True


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--emit-app", action="store_true",
                        help="write the composed app.js bytes to stdout")
    action.add_argument("--emit-worker", action="store_true",
                        help="write the Worker with its static source allowlist to stdout")
    action.add_argument("--write-source-refs", action="store_true",
                        help="regenerate firmware/browser_source_refs.py")
    action.add_argument("--check-source-refs", action="store_true",
                        help="check that firmware/browser_source_refs.py matches app imports")
    args = parser.parse_args(argv)
    if args.emit_app:
        sys.stdout.buffer.write(assemble_browser_app())
    elif args.emit_worker:
        sys.stdout.buffer.write(assemble_analysis_worker())
    elif args.write_source_refs:
        write_browser_source_refs()
    else:
        check_browser_source_refs()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
