#!/usr/bin/env python3
"""Update dashboard Python and assets through the trusted controller workspace.

Requires exact committed before/after revisions. No firmware build is performed.
`--defer-python` installs controller modules for the next restart while browser
assets can activate now. Unknown workspace outcomes must be reconciled before
rerunning this command.
"""
import argparse
import base64
import difflib
import hashlib
import json
from pathlib import Path
import subprocess
import time
import zlib
from urllib.request import Request, urlopen

try:
    from .workspace import DEFAULT_CONFIG, load_config
    from .workspace_client import WorkspaceClient
    from .build_release_bundle import (compact_python_indentation,
                                       minify_analysis_worker,
                                       minify_browser_app)
    from .browser_source import (app_source_refs, compose_analysis_worker,
                                 compose_browser_app, module_source_refs,
                                 source_refs)
except ImportError:
    from workspace import DEFAULT_CONFIG, load_config
    from workspace_client import WorkspaceClient
    from build_release_bundle import (compact_python_indentation,
                                     minify_analysis_worker,
                                     minify_browser_app)
    from browser_source import (app_source_refs, compose_analysis_worker,
                                compose_browser_app, module_source_refs,
                                source_refs)


from firmware.source_catalog import (
    BROWSER_ASSETS, browser_storage_name, dashboard_controller_files)


ROOT = Path(__file__).resolve().parents[1]
FILES = tuple(("firmware/" + name, "controller/" + name)
              for name in dashboard_controller_files())
FILES += tuple(("web/" + asset[0], "browser/" + browser_storage_name(asset))
               for asset in BROWSER_ASSETS)
APP_SOURCE_REFS = app_source_refs(ROOT / "web")
APP_SOURCE_LOCALS = frozenset("web/" + ref for ref in APP_SOURCE_REFS)
FILES += tuple((local, "browser/" + local[len("web/"):] + ".z")
               for local in sorted(APP_SOURCE_LOCALS))
APP_SOURCE_COMPAT_FILES = (("web/app.js", "browser/app.js"),) + tuple(
    (local, "browser/" + local[len("web/"):])
    for local in sorted(APP_SOURCE_LOCALS))
APP_SOURCE_COMPAT_PATHS = frozenset(remote for _, remote in APP_SOURCE_COMPAT_FILES)
FILES += APP_SOURCE_COMPAT_FILES

PYTHON_RESTART_REQUIRED = (
    "This release activates updated controller modules at restart. Use --defer-python "
    "to install the controller modules for restart while activating browser assets now.")


def raw_source(revision, path, missing_ok=False):
    if missing_ok and not subprocess.check_output(
            ["git", "ls-tree", revision, "--", path], cwd=ROOT):
        return None
    return subprocess.check_output(
        ["git", "show", revision + ":" + path], cwd=ROOT)


def source(revision, path, missing_ok=False):
    value = raw_source(revision, path, missing_ok)
    if value is None:
        return None
    if path == "web/app.js":
        return compose_browser_app(
            value, lambda ref: source(revision, "web/" + ref))
    if path == "web/analysis-worker.js":
        template = raw_source(revision, "web/app.js")
        refs = module_source_refs(
            template, lambda ref: raw_source(revision, "web/" + ref))
        return compose_analysis_worker(value, refs)
    return value


def plan(before, after, compact_python=False, minify_browser=False):
    result = []
    for local, remote in FILES:
        old, new = source(before, local, missing_ok=True), source(after, local)
        if local == "web/app.js" and remote == "browser/app.js.z":
            old_template = raw_source(before, local, missing_ok=True)
            if old_template is None or not source_refs(old_template):
                old = None
            old = minify_browser_app(old) if old is not None else None
            new = minify_browser_app(new)
            old = zlib.compress(old, 9) if old is not None else None
            new = zlib.compress(new, 9)
        elif local == "web/app.js" and remote == "browser/app.js":
            previous_template = raw_source(before, local, missing_ok=True)
            if old is not None and (minify_browser or
                                    (previous_template is not None and
                                     source_refs(previous_template))):
                old = minify_browser_app(old)
            new = minify_browser_app(new)
        elif minify_browser and local == "web/app.js":
            old = minify_browser_app(old) if old is not None else None
            new = minify_browser_app(new)
        elif minify_browser and local == "web/analysis-worker.js":
            old = minify_analysis_worker(old) if old is not None else None
            new = minify_analysis_worker(new)
        elif local in APP_SOURCE_LOCALS and remote.endswith(".z"):
            old = zlib.compress(old, 9) if old is not None else None
            new = zlib.compress(new, 9)
        if compact_python and local.endswith('.py'):
            old = compact_python_indentation(old) if old is not None else None
            new = compact_python_indentation(new)
        if old == new:
            continue
        edits = []
        old_bytes = old if old is not None else b""
        matcher = difflib.SequenceMatcher(None, old_bytes.splitlines(True),
                                          new.splitlines(True), autojunk=False)
        old_lines, new_lines = old_bytes.splitlines(True), new.splitlines(True)
        offsets = [0]
        for line in old_lines:
            offsets.append(offsets[-1] + len(line))
        for tag, a, b, c, d in matcher.get_opcodes():
            if tag != "equal":
                edits.append([offsets[a], offsets[b],
                              base64.b64encode(b"".join(new_lines[c:d])).decode()])
        item = {"path": remote,
                "before": hashlib.sha256(old).hexdigest() if old is not None else None,
                "after": hashlib.sha256(new).hexdigest(),
                "edits": edits}
        optional_before = False
        if remote in APP_SOURCE_COMPAT_PATHS:
            previous_template = raw_source(before, "web/app.js", missing_ok=True)
            if previous_template is not None and source_refs(previous_template):
                optional_before = True
        if optional_before:
            item["optional_before"] = True
        result.append(item)
    return result


def public_asset_path(asset_path):
    """Map stored browser assets to the unchanged HTTP URL they serve."""
    if not asset_path.startswith("browser/"):
        raise ValueError("not a browser asset: " + asset_path)
    logical = asset_path[len("browser/"):]
    if logical.endswith(".z"):
        logical = logical[:-2]
    return "/" + logical


def _response_hashes(response):
    wire_hash = hashlib.sha256()
    decoded_hash = hashlib.sha256()
    encoding = (response.headers.get("Content-Encoding") or "").lower()
    decoder = zlib.decompressobj() if encoding == "deflate" else None
    while True:
        chunk = response.read(4096)
        if not chunk:
            break
        wire_hash.update(chunk)
        decoded_hash.update(decoder.decompress(chunk) if decoder else chunk)
    if decoder:
        decoded_hash.update(decoder.flush())
    return wire_hash.hexdigest(), decoded_hash.hexdigest(), encoding


def verify_served_assets(base_url, files):
    """Verify public URLs against both stored bytes and decoded asset hashes."""
    grouped = {}
    for item in files:
        grouped.setdefault(public_asset_path(item["path"]), []).append(item)
    results = []
    for path, items in grouped.items():
        request = Request(base_url.rstrip("/") + path,
                          headers={"Cache-Control": "no-cache"})
        with urlopen(request, timeout=30) as response:
            wire_hash, decoded_hash, encoding = _response_hashes(response)
        packed = {item["after"] for item in items if item["path"].endswith(".z")}
        plain = {item["after"] for item in items if not item["path"].endswith(".z")}
        if encoding == "deflate" and wire_hash in packed:
            if plain and decoded_hash not in plain:
                raise RuntimeError("decoded served asset hash mismatch: " + path)
        elif wire_hash in plain:
            # Legacy routes serve plain assets; clients may also decode deflate.
            pass
        else:
            raise RuntimeError("served asset wire hash mismatch: " + path)
        results.append((path, wire_hash, decoded_hash, encoding))
    return results


def requires_deferred_python_activation(before, after, files=None):
    """Read the activation policy of the release being installed."""
    files = plan(before, after) if files is None else files
    has_controller_python = any(
        item["path"].startswith("controller/") and item["path"].endswith(".py")
        for item in files)
    if not has_controller_python:
        return False
    manifest = source(after, "firmware/runtime.json", missing_ok=True)
    if manifest is not None:
        metadata = json.loads(manifest)
        if "dashboard_python_activation" in metadata:
            policy = metadata["dashboard_python_activation"]
            if policy not in ("live", "restart"):
                raise ValueError("unknown dashboard_python_activation: " + repr(policy))
            return policy == "restart"
    # Historical release trees predate the declaration. Preserve their updater's
    # distinction even in a shallow clone without the migration commit.
    return b"self._output_stop_persist_completion_pending = False" in source(
        after, "firmware/coffee_control.py")


def python_activation_error(before, after, defer_python, files=None):
    if not defer_python and requires_deferred_python_activation(
            before, after, files):
        return PYTHON_RESTART_REQUIRED
    return None


SETUP = """
import connection, coffee_control, machine_data, display_ui_runtime, os, hashlib, ubinascii, json
if '/' not in connection.__file__:
    raise ValueError('Frozen release: browser assets are embedded; deploy a firmware build with tools/deploy_firmware.py instead')
_dashboard_root = connection.__file__.rsplit('/', 2)[0]
_dashboard_files = []
def _dashboard_sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while True:
            chunk = f.read(1024)
            if not chunk: break
            h.update(chunk)
    return ubinascii.hexlify(h.digest()).decode()
print(json.dumps({'root': _dashboard_root, 'server_ready': connection.server_ready()}))
"""

PREPARE = """
_dashboard_staged = []
_dashboard_backups = {}
_dashboard_namespace = None
_dashboard_machine_namespace = None
_dashboard_display_runtime_namespace = None
_dashboard_control_namespace = None
for item in _dashboard_files:
    if item['path'].startswith('browser/app-source/'):
        for _dashboard_parent in (_dashboard_root + '/browser',
                                  _dashboard_root + '/browser/app-source'):
            try:
                os.mkdir(_dashboard_parent)
            except OSError:
                os.stat(_dashboard_parent)
    path = _dashboard_root + '/' + item['path']
    optional_missing_before = False
    if item['before']:
        try:
            current = _dashboard_sha(path)
        except OSError:
            if not item.get('optional_before'):
                raise
            item['before'] = None
            optional_missing_before = True
        else:
            assert current == item['before'], 'live source differs: ' + path
    backup = path + '.workspace-backup-' + item['before'][:12] if item['before'] else None
    if not item['before'] and not optional_missing_before:
        try:
            os.stat(path)
        except OSError:
            pass
        else:
            raise ValueError('new asset already exists: ' + path)
    if backup:
        try:
            os.stat(backup)
        except OSError:
            pass
        else:
            raise ValueError('workspace backup already exists: ' + path)
    old = b''
    if item['before']:
        with open(path, 'rb') as f:
            old = f.read()
    with open(path + '.workspace-new', 'wb') as f:
        offset = 0
        for start, end, encoded in item['edits']:
            f.write(old[offset:start])
            f.write(ubinascii.a2b_base64(encoded))
            offset = end
        f.write(old[offset:])
        f.flush()
    assert _dashboard_sha(path + '.workspace-new') == item['after'], 'staged hash mismatch'
    _dashboard_staged.append(path)
    _dashboard_backups[path] = backup
    if _dashboard_defer_python and item['path'].startswith('controller/'):
        continue
    if item['path'] == 'controller/connection.py':
        _dashboard_namespace = dict(connection.__dict__)
        with open(path + '.workspace-new') as f:
            exec(compile(f.read(), path, 'exec'), _dashboard_namespace)
        _dashboard_namespace['_SERVER'] = connection._SERVER
        _dashboard_namespace['_SERVER_STATE'] = connection._SERVER_STATE
    if item['path'] == 'controller/machine_data.py':
        _dashboard_machine_namespace = dict(machine_data.__dict__)
        with open(path + '.workspace-new') as f:
            exec(compile(f.read(), path, 'exec'), _dashboard_machine_namespace)
    if item['path'] == 'controller/coffee_control.py':
        _dashboard_control_namespace = dict(coffee_control.__dict__)
        with open(path + '.workspace-new') as f:
            exec(compile(f.read(), path, 'exec'), _dashboard_control_namespace)
    if item['path'] == 'controller/display_ui.py':
        with open(path + '.workspace-new') as f:
            compile(f.read(), path, 'exec')
    if item['path'] == 'controller/scale_flow_display.py':
        with open(path + '.workspace-new') as f:
            compile(f.read(), path, 'exec')
    if item['path'] == 'controller/shot_output.py':
        with open(path + '.workspace-new') as f:
            compile(f.read(), path, 'exec')
    if item['path'] == 'controller/display_ui_runtime.py':
        _dashboard_display_runtime_namespace = dict(display_ui_runtime.__dict__)
        with open(path + '.workspace-new') as f:
            exec(compile(f.read(), path, 'exec'),
                 _dashboard_display_runtime_namespace)
print('staged and verified; active files unchanged')
"""

ACTIVATE = """
_dashboard_renamed = []
_dashboard_original = dict(connection.__dict__)
_dashboard_connection_added = []
_dashboard_machine_original = {}
_dashboard_display_runtime_original = {}
_dashboard_control_original = {}
try:
    for path in _dashboard_staged:
        if _dashboard_backups[path]:
            os.rename(path, _dashboard_backups[path])
        _dashboard_renamed.append(path)
        os.rename(path + '.workspace-new', path)
    if _dashboard_namespace is not None:
        for name, value in _dashboard_namespace.items():
            if not name.startswith('__') and name not in ('serve', 'server_ready', '_SERVER', '_SERVER_STATE'):
                if name not in _dashboard_original:
                    _dashboard_connection_added.append(name)
                setattr(connection, name, value)
    if _dashboard_machine_namespace is not None:
        for name in ('__init__', '_extraction_windows',
                     'bind_scale_provider', 'snapshot'):
            _dashboard_machine_original[name] = getattr(machine_data.MachineDataService, name, None)
            setattr(machine_data.MachineDataService, name,
                    getattr(_dashboard_machine_namespace['MachineDataService'], name))
    if _dashboard_control_namespace is not None:
        for name in ('__init__', 'bind_output_stop_scale_provider',
                     'bind_output_stop_settings_store',
                     '_ensure_output_stop', '_publish_output_stop',
                     '_append_output_stop_request',
                     'output_stop_snapshot', 'output_stop_update',
                     'submit_output_stop_update', '_output_stop_update_direct',
                     '_prepare_output_stop_update',
                     '_submit_output_stop_update',
                     '_take_output_stop_persist_completion',
                     'output_stop_persisted',
                     '_output_stop_persist_complete_direct',
                     'pump_flow_snapshot', 'pump_flow_update',
                     'submit_pump_flow_update', '_pump_flow_update_direct',
                     'process_owner_request', '_step_direct',
                     '_wait_for_owner_work'):
            _dashboard_control_original[name] = getattr(
                coffee_control.ControlService, name, None)
            setattr(coffee_control.ControlService, name,
                    getattr(_dashboard_control_namespace['ControlService'], name))
    if _dashboard_display_runtime_namespace is not None:
        for name in ('__init__', '_render_once', 'reset', 'refresh_baseline'):
            _dashboard_display_runtime_original[name] = getattr(
                display_ui_runtime.DisplayUIRuntime, name, None)
            setattr(display_ui_runtime.DisplayUIRuntime, name,
                    getattr(_dashboard_display_runtime_namespace[
                        'DisplayUIRuntime'], name))
    assert connection.server_ready(), 'server stopped'
    # Enable request binding last.
    if _dashboard_namespace is not None:
        _dashboard_namespace['_OUTPUT_STOP_RUNTIME_ENABLED'] = True
    connection._OUTPUT_STOP_RUNTIME_ENABLED = True
    _dashboard_ui_assets = getattr(connection, '_UI_ASSETS', None)
    if isinstance(_dashboard_ui_assets, dict):
        _dashboard_ui_assets = dict(_dashboard_ui_assets)
        for item in _dashboard_files:
            path = item['path']
            if path.startswith('browser/app-source/') and not path.endswith('.z'):
                reference = path[len('browser/'):]
                route = '/' + reference
                if route not in _dashboard_ui_assets:
                    _dashboard_ui_assets[route] = (
                        reference, 'application/javascript; charset=utf-8')
        connection._UI_ASSETS = _dashboard_ui_assets
except BaseException:
    for name, value in _dashboard_machine_original.items():
        if value is None:
            delattr(machine_data.MachineDataService, name)
        else:
            setattr(machine_data.MachineDataService, name, value)
    for name, value in _dashboard_display_runtime_original.items():
        if value is None:
            delattr(display_ui_runtime.DisplayUIRuntime, name)
        else:
            setattr(display_ui_runtime.DisplayUIRuntime, name, value)
    for name, value in _dashboard_control_original.items():
        if value is None:
            delattr(coffee_control.ControlService, name)
        else:
            setattr(coffee_control.ControlService, name, value)
    for name in _dashboard_connection_added:
        try:
            delattr(connection, name)
        except AttributeError:
            pass
    for name, value in _dashboard_original.items():
        if not name.startswith('__'):
            setattr(connection, name, value)
    for path in reversed(_dashboard_renamed):
        try: os.remove(path)
        except OSError: pass
        if _dashboard_backups[path]:
            os.rename(_dashboard_backups[path], path)
    raise
if _dashboard_defer_python:
    print('browser assets activated; controller Python changes require restart')
else:
    print('activated without firmware build, flash, or restart')
"""

ACTIVATE = compact_python_indentation(ACTIVATE.encode("utf-8")).decode("utf-8")


def _commands(files, revision, defer_python=False):
    yield SETUP
    yield "_dashboard_defer_python = " + repr(defer_python)
    for item in files:
        header = {key: value for key, value in item.items() if key != "edits"}
        header["edits"] = []
        yield "_dashboard_files.append(" + repr(header) + ")"
        for start, end, encoded in item["edits"]:
            # The workspace accepts at most 4096 bytes per request.
            yield "_dashboard_files[-1]['edits'].append([%d, %d, ''])" % (start, end)
            for offset in range(0, len(encoded), 3000):
                yield "_dashboard_files[-1]['edits'][-1][2] += " + repr(encoded[offset:offset + 3000])
    yield PREPARE
    yield ACTIVATE
    metadata = {"source_revision": revision,
                "python_activation": "restart" if defer_python else "live",
                "files": []}
    yield "_dashboard_meta = " + repr(metadata)
    for item in files:
        header = {key: value for key, value in item.items() if key != "edits"}
        yield "_dashboard_meta['files'].append(" + repr(header) + ")"
    yield ("try:\n"
           "    with open(_dashboard_root + '/.workspace-update.json') as f:\n"
           "        _dashboard_previous = json.load(f)\n"
           "    if _dashboard_previous.get('python_activation') == 'restart' and not any(item['path'].startswith('controller/') and item['path'].endswith('.py') for item in _dashboard_meta['files']):\n"
           "        _dashboard_meta['python_activation'] = 'restart'\n"
           "    _dashboard_paths = [item['path'] for item in _dashboard_meta['files']]\n"
           "    _dashboard_meta['files'].extend(item for item in _dashboard_previous['files'] if item['path'] not in _dashboard_paths)\n"
           "except OSError:\n"
           "    pass\n"
           "with open(_dashboard_root + '/.workspace-update.json', 'w') as f:\n"
           "    json.dump(_dashboard_meta, f)\n"
           "for item in _dashboard_files:\n"
           "    print(item['path'], _dashboard_sha(_dashboard_root + '/' + item['path']))")


def commands(files, revision, defer_python=False):
    # Pack transfer statements; keep preparation and activation separate.
    pending = ""
    for code in _commands(files, revision, defer_python):
        boundary = code in (SETUP, PREPARE, ACTIVATE)
        if pending and (boundary or len((pending + code).encode()) > 3900):
            yield pending
            pending = ""
        if boundary:
            yield code
        else:
            pending += code + "\n"
    if pending:
        yield pending


EMBEDDED_SETUP = """
import connection, os, hashlib, ubinascii, json, deflate
_dashboard_assets = connection._release_assets
assert _dashboard_assets.available(), 'embedded assets unavailable'
_dashboard_files = []
class _DashboardCompressedAsset:
    def __init__(self, path, size):
        self.path, self.size, self.position = path, size, 0
        self.raw = open(path, 'rb')
        self.stream = deflate.DeflateIO(self.raw, deflate.ZLIB)
    def read(self, count=-1):
        if self.position == self.size: return b''
        data = self.stream.read(count)
        self.position += len(data)
        return data
    def seek(self, offset, whence=0):
        # Asset responses seek to the end for Content-Length, then rewind.
        if offset == 0 and whence == 2:
            self.position = self.size
        elif offset == 0 and whence == 0:
            self.close()
            self.__init__(self.path, self.size)
        else:
            raise OSError('compressed asset supports length and rewind only')
        return self.position
    def tell(self):
        return self.position
    def close(self):
        self.stream.close()
        self.raw.close()
    def __enter__(self):
        return self
    def __exit__(self, *args):
        self.close()
def _dashboard_digest(source):
    h = hashlib.sha256()
    while True:
        chunk = source.read(1024)
        if not chunk: break
        h.update(chunk)
    return ubinascii.hexlify(h.digest()).decode()
try:
    os.mkdir(_dashboard_directory)
except OSError:
    os.stat(_dashboard_directory)
"""

EMBEDDED_ACTIVATE = """
for item in _dashboard_files:
    if item['before'] is not None:
        try:
            with _dashboard_assets.open_asset(item['path']) as source:
                assert _dashboard_digest(source) == item['before'], 'live asset changed before activation'
        except OSError:
            if not item.get('optional_before'): raise
    with _DashboardCompressedAsset(item['replacement'], item['size']) as source:
        assert _dashboard_digest(source) == item['after'], 'replacement changed before activation'
_dashboard_paths = dict(getattr(_dashboard_assets, '_workspace_dashboard_paths', {}))
_dashboard_sizes = dict(getattr(_dashboard_assets, '_workspace_dashboard_sizes', {}))
_dashboard_previous_paths = dict(_dashboard_paths)
for item in _dashboard_files:
    _dashboard_paths[item['path']] = item['replacement']
    _dashboard_sizes[item['path']] = item['size']
_dashboard_original = getattr(_dashboard_assets, '_workspace_dashboard_original_open', _dashboard_assets.open_asset)
def _dashboard_open(path, _paths=_dashboard_paths, _sizes=_dashboard_sizes, _reader=_DashboardCompressedAsset, _original=_dashboard_original):
    if path in _paths:
        if path in _sizes:
            return _reader(_paths[path], _sizes[path])
        return open(_paths[path], 'rb')
    return _original(path)
with open(_dashboard_directory + '/dashboard-' + _dashboard_revision + '.json', 'w') as receipt:
    json.dump({'source_revision': _dashboard_revision, 'runtime_only': True,
               'previous_paths': _dashboard_previous_paths,
               'files': _dashboard_files}, receipt)
_dashboard_assets._workspace_dashboard_original_open = _dashboard_original
_dashboard_assets._workspace_dashboard_paths = _dashboard_paths
_dashboard_assets._workspace_dashboard_sizes = _dashboard_sizes
_dashboard_assets.open_asset = _dashboard_open
for item in _dashboard_files:
    with _dashboard_assets.open_asset(item['path']) as source:
        assert _dashboard_digest(source) == item['after'], 'active asset hash mismatch'
    print(item['path'], item['after'])
_dashboard_ui_assets = getattr(connection, '_UI_ASSETS', None)
if isinstance(_dashboard_ui_assets, dict):
    _dashboard_ui_assets = dict(_dashboard_ui_assets)
    for item in _dashboard_files:
        path = item['path']
        if path.startswith('browser/app-source/') and not path.endswith('.z'):
            reference = path[len('browser/'):]
            route = '/' + reference
            if route not in _dashboard_ui_assets:
                _dashboard_ui_assets[route] = (
                    reference, 'application/javascript; charset=utf-8')
    connection._UI_ASSETS = _dashboard_ui_assets
print('embedded browser override active until restart')
"""


def embedded_commands(files, revision, minify_browser=False,
                      directory="/flash/user-ui"):
    """Stage bounded compressed transfers, then activate verified browser assets."""
    if any(not item["path"].startswith("browser/") for item in files):
        raise ValueError("embedded workspace updates support browser assets only")
    yield ("_dashboard_directory = " + repr(directory) + "\n"
           "_dashboard_revision = " + repr(revision) + "\n" + EMBEDDED_SETUP)
    # Keep the replacement compressed on flash and stream decoded HTTP bytes.
    staged = []
    # Check every baseline before transferring any replacements.
    for item in files:
        local = next(local for local, remote in FILES if remote == item["path"])
        data = source(revision, local)
        if local == "web/app.js" and item["path"] == "browser/app.js.z":
            data = minify_browser_app(data)
            data = zlib.compress(data, 9)
        elif local == "web/app.js" and item["path"] == "browser/app.js":
            data = minify_browser_app(data)
        elif minify_browser and local == "web/app.js":
            data = minify_browser_app(data)
        elif minify_browser and local == "web/analysis-worker.js":
            data = minify_analysis_worker(data)
        elif local in APP_SOURCE_LOCALS and item["path"].endswith(".z"):
            data = zlib.compress(data, 9)
        assert hashlib.sha256(data).hexdigest() == item["after"]
        header = {key: value for key, value in item.items() if key != "edits"}
        header["replacement"] = directory + "/" + item["after"] + "-" + \
            item["path"].rsplit("/", 1)[1] + ".z"
        header["size"] = len(data)
        staged.append((header, zlib.compress(data, 9)))
        yield ("_dashboard_item = " + repr(header) + "\n"
               "if _dashboard_item['before'] is not None:\n"
               "    try:\n"
               "        with _dashboard_assets.open_asset(_dashboard_item['path']) as source:\n"
               "            assert _dashboard_digest(source) == _dashboard_item['before'], 'live asset differs: ' + _dashboard_item['path']\n"
               "    except OSError:\n"
               "        if not _dashboard_item.get('optional_before'): raise\n"
               "_dashboard_files.append(_dashboard_item)")
    for item, data in staged:
        replacement = item["replacement"]
        yield ("_dashboard_replacement = " + repr(replacement) + "\n"
               "with open(_dashboard_replacement + '.new', 'wb') as target:\n"
               "    target.write(b'')")
        for offset in range(0, len(data), 2048):
            encoded = base64.b64encode(data[offset:offset + 2048]).decode()
            yield ("with open(_dashboard_replacement + '.new', 'ab') as target:\n"
                   "    target.write(ubinascii.a2b_base64(" + repr(encoded) + "))")
        yield ("with _DashboardCompressedAsset(_dashboard_replacement + '.new', " + repr(item["size"]) + ") as source:\n"
               "    assert _dashboard_digest(source) == " + repr(item["after"]) + ", 'staged asset hash mismatch'\n"
               "os.rename(_dashboard_replacement + '.new', _dashboard_replacement)")
    yield EMBEDDED_ACTIVATE


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", help="revision matching the live dashboard files")
    parser.add_argument("after", help="committed dashboard revision to install")
    parser.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    parser.add_argument("--apply", action="store_true", help="apply through the controller workspace")
    parser.add_argument("--defer-python", action="store_true",
                        help="install controller Python for next restart while updating browser assets now")
    parser.add_argument("--compact-python", action="store_true",
                        help="match release-bundle compact Python indentation for both revisions")
    parser.add_argument("--minify-browser", action="store_true",
                        help="match pinned release minification for app.js and analysis-worker.js")
    parser.add_argument("--embedded-browser", action="store_true",
                        help="activate browser assets on frozen releases until restart")
    parser.add_argument("--asset", action="append",
                        choices=[remote for _, remote in FILES if remote.startswith("browser/")],
                        help="update only this browser asset (repeatable)")
    args = parser.parse_args()
    revision = subprocess.check_output(
        ["git", "rev-parse", args.after + "^{commit}"], cwd=ROOT, text=True).strip()
    files = plan(args.before, revision, args.compact_python, args.minify_browser)
    if args.asset:
        requested_paths = {public_asset_path(path) for path in args.asset}
        files = [item for item in files
                 if item["path"].startswith("browser/") and
                 public_asset_path(item["path"]) in requested_paths]
    if not files:
        print("No dashboard files differ.")
        return
    activation_error = python_activation_error(args.before, revision, False, files)
    deferred_python_required = activation_error is not None
    if args.apply and deferred_python_required and not args.defer_python:
        parser.error(activation_error)
    for local, remote in FILES:
        if remote.endswith('.py') and any(item['path'] == remote for item in files):
            compile(source(revision, local), local, 'exec')
    if args.embedded_browser and any(not item["path"].startswith("browser/")
                                     for item in files):
        parser.error("--embedded-browser supports browser-only changes")
    code = list(embedded_commands(files, revision, args.minify_browser)
                if args.embedded_browser else
                commands(files, revision, args.defer_python))
    assert all(len(value.encode()) <= 4096 for value in code)
    if not args.apply:
        print(json.dumps({"revision": revision, "requests": len(code),
                          "deferred_python_required": deferred_python_required,
                          "files": [{k: v for k, v in item.items() if k != "edits"} for item in files]}, indent=2))
        return
    with WorkspaceClient(load_config(args.config), execution_timeout=120) as client:
        print("runtime_id=" + client.hello["runtime_id"], flush=True)
        for value in code:
            deadline = time.monotonic() + 30
            while True:
                result = client.execute(value, on_request_id=lambda request_id:
                                        print("request_id=" + request_id, flush=True))
                # Admission busy is a definite rejection before execution.
                # Never retry an unknown outcome or an executing-code error.
                if result.get("error", {}).get("code") != "busy" or time.monotonic() >= deadline:
                    break
                time.sleep(0.1)
            if result.get("status") != "ok":
                raise RuntimeError(json.dumps(result))
            if result.get("output"):
                print(result["output"], end="", flush=True)
        if args.embedded_browser:
            for path, wire_hash, decoded_hash, encoding in verify_served_assets(
                    client.connection.base_url, files):
                print("HTTP verified %s wire=%s decoded=%s encoding=%s" %
                      (path, wire_hash, decoded_hash, encoding or "identity"),
                      flush=True)


if __name__ == "__main__":
    main()
