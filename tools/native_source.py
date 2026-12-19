"""Read one native implementation root and its private include units."""

from pathlib import Path
import re


NATIVE_ROOT = Path(__file__).resolve().parents[1] / "firmware/native_transport"
_PRIVATE_INCLUDE = re.compile(
    r'^[ \t]*#include "(?P<name>[A-Za-z0-9_]+\.inc\.(?:h|hpp))"[ \t]*\r?\n',
    re.M,
)


def _root_path(root):
    path = Path(root)
    if not path.is_absolute():
        path = NATIVE_ROOT / path
    path = path.resolve()
    try:
        relative = path.relative_to(NATIVE_ROOT)
    except ValueError as error:
        raise ValueError("native source root must be inside native_transport") from error
    if len(relative.parts) != 1 or path.suffix not in (".c", ".cpp"):
        raise ValueError("expected a top-level C or C++ native implementation root")
    return path


def _private_path(parent, include_name):
    if "/" in include_name or "\\" in include_name:
        raise ValueError("private native includes must be flat siblings")
    path = parent / include_name
    if path.parent != NATIVE_ROOT or not path.is_file():
        raise FileNotFoundError("private native include not found: %s" % include_name)
    return path


def _walk_units(path, active, selected=None):
    if path in active:
        raise ValueError("recursive private native include: %s" % path.name)
    active.add(path)
    text = path.read_text(encoding="utf-8")
    yield path.name, text
    for match in _PRIVATE_INCLUDE.finditer(text):
        if selected is not None and match.group("name") not in selected:
            continue
        child = _private_path(path.parent, match.group("name"))
        yield from _walk_units(child, active)
    active.remove(path)


def read_native_units(root, *, selected=None):
    """Return the root and recursively included private units in source order."""
    return tuple(_walk_units(_root_path(root), set(), selected))


def _expand(path, active, selected=None):
    if path in active:
        raise ValueError("recursive private native include: %s" % path.name)
    active.add(path)
    source = path.read_text(encoding="utf-8")

    def expand_include(match):
        if selected is not None and match.group("name") not in selected:
            return match.group(0)
        child = _private_path(path.parent, match.group("name"))
        return _expand(child, active)

    expanded = _PRIVATE_INCLUDE.sub(expand_include, source)
    active.remove(path)
    return expanded


def read_native_source(root, *, selected=None):
    """Expand sibling units. Selection restricts direct includes of the root only."""
    return _expand(_root_path(root), set(), selected)


def _definition_end(source, start):
    opening = source.index("{", start)
    depth = 0
    for position in range(opening, len(source)):
        if source[position] == "{":
            depth += 1
        elif source[position] == "}":
            depth -= 1
            if depth == 0:
                return position + 1
    raise AssertionError("unterminated production definition at offset %d" % start)


def extract_cpp_struct(source, signature):
    """Extract a production type without depending on the declaration after it."""
    start = source.index(signature)
    return source[start:source.index(";", _definition_end(source, start)) + 1]


def extract_function(source, signature, last=False):
    """Extract one function without including the next native owner."""
    start = source.rindex(signature) if last else source.index(signature)
    return source[start:_definition_end(source, start)]
