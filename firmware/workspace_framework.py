"""Small explicit publication framework shared by runtime code workspaces."""
import hashlib
import json

try:
    import ubinascii
except ImportError:
    import binascii as ubinascii


FRAMEWORK_ID = "coffee-workspace"
FRAMEWORK_VERSION = "1.0.0"
MAX_SOURCE_BYTES = 65536
MAX_SOURCE_SLICE = 256
MAX_DESCRIPTION_ITEMS = 32

DOCUMENTATION_REF = "workspace.describe('api')"
ROOT_METHODS = ("describe", "areas", "area", "source")
DESCRIPTION_SECTIONS = ("api", "framework", "identity", "areas", "limits",
                        "language", "source_refs", "instructions")
INSTRUCTIONS = (
    "Explore workspace.areas() and area(name).describe(section). Code is trusted "
    "and not isolated."
)


class WorkspaceFrameworkError(ValueError):
    def __init__(self, code, message):
        self.code = code
        self.message = message
        self.args = (message,)

    def __str__(self):
        return self.message


def _identifier(value, limit=64):
    if not isinstance(value, str) or not value or len(value) > limit:
        return False
    for char in value:
        number = ord(char)
        if not (48 <= number <= 57 or 65 <= number <= 90 or
                97 <= number <= 122 or char in "_.-/"):
            return False
    return True


def _source_revision(data):
    return ubinascii.hexlify(hashlib.sha256(data).digest()).decode()


class WorkspaceFramework:
    """Published root with explicitly registered areas and source readers."""

    def __init__(self, workspace_id, runtime_id, language, limits, areas,
                 source_readers=None, source_revision=None,
                 instructions=INSTRUCTIONS):
        self.workspace_id = workspace_id
        self.runtime_id = runtime_id
        self.language = dict(language or {})
        self.limits = dict(limits or {})
        self.instructions = instructions
        self.source_revision = source_revision or runtime_id
        self._areas = {}
        self._source_readers = dict(source_readers or {})
        for area in areas or ():
            if area.area_id in self._areas:
                raise WorkspaceFrameworkError("duplicate_area", "area id is already registered")
            self._areas[area.area_id] = area

    def describe(self, section=None):
        if section is None:
            return {
                "framework": {"id": FRAMEWORK_ID, "version": FRAMEWORK_VERSION},
                "root_binding": "workspace",
                "root_methods": list(ROOT_METHODS),
                "area_names": list(self._areas.keys()),
                "documentation_ref": DOCUMENTATION_REF,
                "instructions": self.instructions,
                "source_revision": self.source_revision,
            }
        if section == "api":
            return {
                "methods": {
                    "describe": "(section=None)",
                    "areas": "()",
                    "area": "(name)",
                    "source": "(reference,offset=0,limit=256)",
                },
                "describe_sections": list(DESCRIPTION_SECTIONS),
                "source_limits": {"max_bytes": MAX_SOURCE_BYTES,
                                  "slice_characters": MAX_SOURCE_SLICE},
            }
        if section == "framework":
            return {"id": FRAMEWORK_ID, "version": FRAMEWORK_VERSION}
        if section == "identity":
            return {"workspace_id": self.workspace_id,
                    "runtime_id": self.runtime_id,
                    "source_revision": self.source_revision}
        if section == "areas":
            return self.areas()
        if section == "limits":
            return dict(self.limits)
        if section == "language":
            return dict(self.language)
        if section == "source_refs":
            return list(self._source_readers.keys())
        if section == "instructions":
            return self.instructions
        raise WorkspaceFrameworkError("section_missing", "workspace description section does not exist")

    def areas(self):
        return [area.index() for area in self._areas.values()]

    def area(self, name):
        if not isinstance(name, str) or name not in self._areas:
            raise WorkspaceFrameworkError("area_missing", "published area does not exist")
        return self._areas[name]

    def source(self, reference, offset=0, limit=MAX_SOURCE_SLICE):
        if not isinstance(reference, str) or reference not in self._source_readers:
            raise WorkspaceFrameworkError("source_missing", "source reference is not published")
        if not isinstance(offset, int) or isinstance(offset, bool) or offset < 0:
            raise WorkspaceFrameworkError("invalid_offset", "source offset must be a nonnegative integer")
        if not isinstance(limit, int) or isinstance(limit, bool):
            raise WorkspaceFrameworkError("invalid_limit", "source limit must be an integer")
        limit = max(1, min(limit, MAX_SOURCE_SLICE))
        value = self._source_readers[reference]()
        if isinstance(value, bytes):
            data = value
            text = value.decode("utf-8", "replace")
        elif isinstance(value, str):
            text = value
            data = value.encode("utf-8")
        else:
            raise WorkspaceFrameworkError("source_invalid", "published source reader returned invalid data")
        if len(data) > MAX_SOURCE_BYTES:
            raise WorkspaceFrameworkError("source_limit", "published source exceeds the source limit")
        end = min(len(text), offset + limit)
        return {
            "source_ref": reference,
            "revision": _source_revision(data),
            "offset": offset,
            "next_offset": end,
            "has_more": end < len(text),
            "text": text[offset:end],
        }


class PublishedArea:
    """Area facade whose public objects and methods are supplied by its owner."""

    __slots__ = ("area_id", "title", "summary", "_objects", "_object_docs",
                 "_operations", "_examples", "_constraints", "_source_refs")

    def __init__(self, area_id, title, summary, objects=None, object_docs=None,
                 operations=None, examples=None, constraints=None,
                 source_refs=None):
        if not _identifier(area_id):
            raise WorkspaceFrameworkError("invalid_area", "area id is invalid")
        self.area_id = area_id
        self.title = str(title)[:80]
        self.summary = str(summary)[:240]
        self._objects = dict(objects or {})
        self._object_docs = dict(object_docs or {})
        self._operations = dict(operations or {})
        self._examples = list(examples or [])[:MAX_DESCRIPTION_ITEMS]
        self._constraints = list(constraints or [])[:MAX_DESCRIPTION_ITEMS]
        self._source_refs = list(source_refs or [])[:MAX_DESCRIPTION_ITEMS]

    def index(self):
        return {"id": self.area_id, "title": self.title,
                "summary": self.summary}

    def _operation_doc(self, name):
        value = self._operations[name]
        document = {key: item for key, item in value.items()
                    if key != "callable"}
        document["name"] = name
        return document

    def describe(self, section=None):
        if section is None:
            return {
                "id": self.area_id,
                "title": self.title,
                "summary": self.summary,
                "objects": [self._object_docs.get(name, {"name": name})
                            for name in self._objects.keys()],
                "operations": [self._operation_doc(name)
                               for name in self._operations.keys()],
                "examples": list(self._examples),
                "constraints": list(self._constraints),
                "source_refs": list(self._source_refs),
            }
        if section == "api":
            sections = ["api", "objects", "operations", "examples",
                        "constraints", "source_refs", "index"]
            sections.extend(self._object_docs.keys())
            sections.extend(self._operations.keys())
            sections = sections[:MAX_DESCRIPTION_ITEMS]
            return {
                "id": self.area_id,
                "methods": {"describe": "(section=None)",
                            "get": "(name)"},
                "describe_sections": sections,
                "operations": [self._operation_doc(name)
                               for name in self._operations.keys()],
            }
        if section in self._object_docs:
            document = dict(self._object_docs[section])
            public_object = self._objects.get(section)
            describe = getattr(public_object, "describe", None)
            if callable(describe):
                return {"object": document, "value": describe()}
            return document
        if section in self._operations:
            return self._operation_doc(section)
        if section == "objects":
            return [self._object_docs.get(name, {"name": name})
                    for name in self._objects.keys()]
        if section == "operations":
            return [self._operation_doc(name)
                    for name in self._operations.keys()]
        if section == "examples":
            return list(self._examples)
        if section == "constraints":
            return list(self._constraints)
        if section == "source_refs":
            return list(self._source_refs)
        if section == "index":
            return self.index()
        raise WorkspaceFrameworkError("section_missing", "published section does not exist")

    def get(self, name):
        if not isinstance(name, str) or name not in self._objects:
            raise WorkspaceFrameworkError("object_missing", "published object does not exist")
        return self._objects[name]

    def __getattr__(self, name):
        operation = self._operations.get(name)
        if operation is None:
            raise AttributeError(name)
        function = operation.get("callable")
        if not callable(function):
            raise AttributeError(name)
        return function
