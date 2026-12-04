#!/usr/bin/env python3
"""Stage native controller files and assemble a deployable CoreS3 bundle."""
import argparse
import ast
import datetime
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tokenize
import zlib

sys.dont_write_bytecode = True

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "firmware"))
import hardware_profile
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.release_payload import build_payload, render_c_source
from tools.browser_source import (assemble_analysis_worker, assemble_browser_app,
                                  check_browser_source_refs,
                                  compressed_app_source_assets)
from firmware.source_catalog import (
    BROWSER_ASSETS, browser_storage_name, controller_files)
from tools import ota_bundle, ota_layout
from tools.firmware_version import prepare_build, verify_build
from tools.build_brew_algorithm import build as build_brew_algorithm


ROOT = Path(__file__).resolve().parents[1]
BOARD_FILES = controller_files()
WEB_FILES = tuple(asset[0] for asset in BROWSER_ASSETS)
FLASH_BYTES = 16 * 1024 * 1024
MERGED_IMAGE_BYTES = ota_bundle.BOOTSTRAP_BYTES
MIN_FATFS_MAX_LFN = 128
STABLE_FILES = {
    "boot.py": "firmware/ota/launchers/boot.py",
    "main.py": "firmware/ota/launchers/main.py",
    "ota_boot.py": "firmware/ota/ota_boot.py",
}
TERSER_VERSION = "5.51.2"
MIN_BROWSER_APP_SAVINGS_BYTES = 45 * 1024
MINIFIER_ROOT = ROOT / "tools" / "browser-minifier"
PERIPHERAL_SIZE_TARGETS = (
    ("esp-dl", "m5stack/components/esp_dl/esp-dl"),
    ("esp32-camera", "m5stack/components/esp32-camera"),
    ("espressif__esp_jpeg", "m5stack/managed_components/espressif__esp_jpeg"),
    ("human_face_detect", "m5stack/components/esp_dl/models/human_face_detect"),
    ("pedestrian_detect", "m5stack/components/esp_dl/models/pedestrian_detect"),
    ("human_face_recognition",
     "m5stack/components/esp_dl/models/human_face_recognition"),
    ("espressif__quirc", "m5stack/managed_components/espressif__quirc"),
    ("audio_pipeline", "esp-adf/components/audio_pipeline"),
    ("espressif__esp_codec_dev",
     "m5stack/managed_components/espressif__esp_codec_dev"),
    ("esp-adf-libs", "esp-adf/components/esp-adf-libs"),
)
COFFEE_NATIVE_SOURCE_ROOT = "m5stack/cmodules/coffee_uart"
OPTIMIZATION_FLAG = re.compile(r"-O(?:[0-3sgz]|fast)")


def selected_hardware_profile(project):
    source = (project / "firmware" / "hardware.json").resolve()
    relative = source.relative_to(project)
    if not source.is_file():
        raise ValueError("hardware profile is missing: %s" % relative)
    raw = source.read_bytes()
    hardware_profile.decode_profile(raw)
    return source, relative.as_posix(), hashlib.sha256(raw).hexdigest()


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _expand_compile_tokens(tokens, directory, depth=0):
    if depth > 8:
        raise ValueError("compiler response-file nesting is too deep")
    expanded = []
    for token in tokens:
        if token.startswith("@") and len(token) > 1:
            response = Path(token[1:])
            if not response.is_absolute():
                response = directory / response
            try:
                response_tokens = shlex.split(response.read_text(encoding="utf-8"))
            except OSError as exc:
                raise ValueError("compiler response file is missing: %s" % response) from exc
            expanded.extend(_expand_compile_tokens(
                response_tokens, response.parent, depth + 1))
        else:
            expanded.append(token)
    return expanded


def _compile_optimization_flags(entry):
    directory = Path(entry["directory"]).resolve()
    command = entry.get("arguments")
    if command is None:
        command = shlex.split(entry["command"])
    elif not isinstance(command, list):
        raise ValueError("compile command arguments must be a list")
    tokens = _expand_compile_tokens(command, directory)
    return [token for token in tokens if OPTIMIZATION_FLAG.fullmatch(token)]


def build_optimization_evidence(project, workspace, build_dir, source_revision):
    """Validate and describe the committed, component-local size-fit recipe."""
    project = Path(project).resolve()
    workspace = Path(workspace).resolve()
    build_dir = Path(build_dir).resolve()
    recipe_paths = (
        "tools/build-firmware.sh",
        "tools/build_release_bundle.py",
        "firmware/native_transport/peripheral-size-fit.patch",
    )
    recipe_files = []
    for relative in recipe_paths:
        path = project / relative
        if not path.is_file():
            raise ValueError("build optimization recipe file is missing: %s" % relative)
        recipe_files.append({"path": relative, "sha256": sha256(path)})

    compile_commands = build_dir / "compile_commands.json"
    if not compile_commands.is_file():
        raise ValueError("main build compile_commands.json is missing")
    try:
        commands = json.loads(compile_commands.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError("main build compile_commands.json is invalid") from exc
    if not isinstance(commands, list):
        raise ValueError("main build compile_commands.json must contain a list")

    uiflow = workspace / "uiflow"
    target_roots = [(name, (uiflow / relative).resolve(), relative)
                    for name, relative in PERIPHERAL_SIZE_TARGETS]
    target_commands = {name: [] for name, _, _ in target_roots}
    native_root = (uiflow / COFFEE_NATIVE_SOURCE_ROOT).resolve()
    native_commands = []
    source_extensions = {".c", ".cc", ".cpp", ".cxx"}

    for entry in commands:
        source = Path(entry.get("file", ""))
        if not source.is_absolute():
            source = Path(entry.get("directory", build_dir)) / source
        source = source.resolve()
        if source.suffix.lower() not in source_extensions:
            continue
        for name, root, _ in target_roots:
            try:
                source.relative_to(root)
            except ValueError:
                continue
            target_commands[name].append((source, _compile_optimization_flags(entry)))
            break
        else:
            try:
                source.relative_to(native_root)
            except ValueError:
                continue
            native_commands.append((source, _compile_optimization_flags(entry)))

    component_evidence = []
    for name, _, relative in target_roots:
        rows = target_commands[name]
        if not rows:
            raise ValueError("compile commands contain no sources for %s" % name)
        wrong = [source for source, flags in rows
                 if not flags or flags[-1] != "-Os"]
        if wrong:
            raise ValueError("%s does not end with component-local -Os: %s" %
                             (name, wrong[0].name))
        sequences = sorted({tuple(flags) for _, flags in rows})
        component_evidence.append({
            "component": name,
            "source_directory": relative,
            "translation_units": len(rows),
            "unique_sources": len({source for source, _ in rows}),
            "optimization_flag_sequences": [list(sequence) for sequence in sequences],
            "effective_final_optimization_flag": "-Os",
        })

    if not native_commands:
        raise ValueError("compile commands contain no Coffee native C-module sources")
    wrong_native = [source for source, flags in native_commands
                    if not flags or flags[-1] != "-Os"]
    if wrong_native:
        raise ValueError("Coffee native compile optimization changed unexpectedly: %s" %
                         wrong_native[0].name)
    sdkconfig = build_dir / "sdkconfig"
    try:
        sdkconfig_text = sdkconfig.read_text(encoding="utf-8")
    except OSError as exc:
        raise ValueError("main build sdkconfig is missing") from exc
    if "CONFIG_COMPILER_OPTIMIZATION_PERF=y" not in sdkconfig_text.splitlines():
        raise ValueError("main build global optimization is not the accepted PERF profile")

    native_sequences = sorted({tuple(flags) for _, flags in native_commands})
    return {
        "profile": "cores3-peripheral-size-fit-v2",
        "purpose": "Fit the fixed ota_0 app slot without removing features or changing partitions.",
        "scope": (
            "Component-local -Os for the ESP-DL/camera/JPEG libraries, M5Stack "
            "vision models and QR decoder, and compiled ADF audio pipeline/codec "
            "sources. Precompiled vendor audio archives are untouched. Global "
            "PERF and Coffee native control, UART, telemetry, and network "
            "compilation remain unchanged."),
        "peripheral_runtime_performance": "Not measured by this code-size build profile.",
        "source_recipe": {
            "source_revision": source_revision,
            "files": recipe_files,
        },
        "global_optimization": {
            "sdkconfig_option": "CONFIG_COMPILER_OPTIMIZATION_PERF=y",
            "verified": True,
        },
        "compile_command_evidence": {
            "file": "compile_commands.json",
            "sha256": sha256(compile_commands),
            "peripheral_components": component_evidence,
            "coffee_native_cmodules": {
                "source_directory": COFFEE_NATIVE_SOURCE_ROOT,
                "translation_units": len(native_commands),
                "unique_sources": len({source for source, _ in native_commands}),
                "optimization_flag_sequences": [list(sequence)
                                                 for sequence in native_sequences],
                "effective_final_optimization_flag": "-Os",
            },
        },
    }


def compact_python_indentation(source):
    """Shrink source whitespace without changing tokens or traceback lines."""
    text = source.decode("utf-8")
    protected = set()
    comments = {}
    for token in tokenize.generate_tokens(io.StringIO(text).readline):
        if token.type == tokenize.STRING:
            protected.update(range(token.start[0] + 1, token.end[0] + 1))
        elif token.type == tokenize.COMMENT:
            comments[token.start[0]] = token.start[1]
    lines = text.splitlines(keepends=True)
    for index, line in enumerate(lines, 1):
        if index in comments:
            ending = "\r\n" if line.endswith("\r\n") else \
                "\n" if line.endswith("\n") else ""
            line = line[:comments[index]].rstrip(" \t") + ending
            lines[index - 1] = line
        if index in protected:
            continue
        spaces = len(line) - len(line.lstrip(" "))
        # Repository blocks use four spaces. Keep unusual prefixes unchanged;
        # the syntax-tree check below rejects incompatible indentation styles.
        if spaces and spaces % 4 == 0:
            lines[index - 1] = " " * (spaces // 4) + line[spaces:]
    compact = "".join(lines)
    # Strip horizontal gaps around punctuation and operators. Keep word
    # boundaries, indentation, dot/number boundaries and adjacent operators
    # (notably ``* *`` versus ``**``) intact. Tokens and AST are verified below.
    tokens = list(tokenize.generate_tokens(io.StringIO(compact).readline))
    lines = compact.splitlines(keepends=True)
    gaps = {}
    boundaries = {",", ":", ";", "(", ")", "[", "]", "{", "}", "="}
    for previous, current in zip(tokens, tokens[1:]):
        if previous.end[0] != current.start[0] or previous.type in (
                tokenize.INDENT, tokenize.DEDENT, tokenize.NEWLINE, tokenize.NL) or \
                current.type in (tokenize.NEWLINE, tokenize.NL, tokenize.ENDMARKER):
            continue
        row, start, end = current.start[0], previous.end[1], current.start[1]
        simple_operator = (previous.type == tokenize.OP or current.type == tokenize.OP) and \
            not (previous.type == tokenize.OP and current.type == tokenize.OP) and \
            previous.string != "." and current.string != "."
        if end > start and lines[row - 1][start:end].isspace() and (
                simple_operator or previous.string in boundaries or current.string in boundaries):
            gaps.setdefault(row, []).append((start, end))
    for row, ranges in gaps.items():
        for start, end in reversed(ranges):
            lines[row - 1] = lines[row - 1][:start] + lines[row - 1][end:]
    compact = "".join(lines)
    # Leading whitespace on a continued logical line is not block indentation.
    # Remove it while leaving multiline string contents and physical lines intact.
    continuation_rows = set()
    seen_rows = set()
    logical_start = True
    for token in tokenize.generate_tokens(io.StringIO(compact).readline):
        if token.type == tokenize.NEWLINE:
            logical_start = True
            continue
        if token.type in (tokenize.INDENT, tokenize.DEDENT, tokenize.NL,
                          tokenize.ENDMARKER, tokenize.COMMENT):
            continue
        row = token.start[0]
        if row not in seen_rows and not logical_start and \
                not lines[row - 1][:token.start[1]].strip():
            continuation_rows.add(row)
        seen_rows.add(row)
        logical_start = False
    for row in continuation_rows - protected:
        lines[row - 1] = lines[row - 1].lstrip(" \t")
    compact = "".join(lines)
    compact_tokens = tokenize.generate_tokens(io.StringIO(compact).readline)
    if [(token.type, token.string) for token in tokens] != \
            [(token.type, token.string) for token in compact_tokens]:
        raise ValueError("release source compaction changed Python tokens")
    if ast.dump(ast.parse(text)) != ast.dump(ast.parse(compact)):
        raise ValueError("release source compaction changed Python semantics")
    return compact.encode("utf-8")


def minify_pinned_javascript(source, source_name):
    """Minify a generated release script with the pinned local Terser binary."""
    node = shutil.which("node")
    package_path = MINIFIER_ROOT / "node_modules" / "terser" / "package.json"
    cli_path = MINIFIER_ROOT / "node_modules" / "terser" / "bin" / "terser"
    lock_path = MINIFIER_ROOT / "package-lock.json"
    if node is None or not package_path.is_file() or not cli_path.is_file() or \
            not lock_path.is_file():
        raise ValueError("pinned Terser is missing; run npm ci --prefix %s" %
                         MINIFIER_ROOT)
    try:
        package = json.loads(package_path.read_text(encoding="utf-8"))
        lock = json.loads(lock_path.read_text(encoding="utf-8"))
        lock_version = lock["packages"]["node_modules/terser"]["version"]
        dependency_version = lock["packages"][""]["devDependencies"]["terser"]
    except (OSError, KeyError, TypeError, ValueError) as exc:
        raise ValueError("Terser package or lockfile is invalid: %s" % exc) from exc
    if package.get("version") != TERSER_VERSION or \
            lock_version != TERSER_VERSION or dependency_version != TERSER_VERSION:
        raise ValueError("release minifier must use Terser %s; run npm ci --prefix %s" %
                         (TERSER_VERSION, MINIFIER_ROOT))
    result = subprocess.run([
        node, str(cli_path), "--compress", "ecma=2020", "--mangle"],
        input=source, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        check=False)
    if result.returncode != 0 or not result.stdout:
        detail = result.stderr.decode("utf-8", "replace")[:400]
        raise ValueError("Terser failed to minify %s: %s" %
                         (source_name, detail))
    return result.stdout


def minify_browser_app(source):
    """Minify the generated release app with pinned Terser."""
    return minify_pinned_javascript(source, "browser/app.js")


def minify_analysis_worker(source):
    """Minify the generated release worker with pinned Terser."""
    return minify_pinned_javascript(source, "browser/analysis-worker.js")


def release_sources(project, algorithm_asset=None, minified_app=None,
                    minified_analysis_worker=None):
    files = {}
    for name in BOARD_FILES:
        source = (project / "firmware" / name).read_bytes()
        files["controller/" + name] = (
            compact_python_indentation(source) if name.endswith(".py") else source)
    for asset in BROWSER_ASSETS:
        name = asset[0]
        if name == "app.js":
            source = minified_app if minified_app is not None else \
                minify_browser_app(assemble_browser_app(project / "web"))
        elif name == "analysis-worker.js":
            source = minified_analysis_worker if minified_analysis_worker is not None else \
                minify_analysis_worker(assemble_analysis_worker(project / "web"))
        else:
            source = (project / "web" / name).read_bytes()
        stored = browser_storage_name(asset)
        files["browser/" + stored] = zlib.compress(source, 9) if stored != name else source
    files.update(compressed_app_source_assets(project / "web"))
    if algorithm_asset is not None:
        source = Path(algorithm_asset)
        if not source.is_file():
            raise ValueError("built brew algorithm asset is missing: %s" % source)
        files["controller/brew/algorithm.so"] = source.read_bytes()
    return files


def embedded_sources(files):
    """Keep source for inspection, while executable modules are frozen bytecode."""
    import zlib
    return {name + ".z" if name.endswith(".py") else name:
            zlib.compress(source, 9) if name.endswith(".py") else source
            for name, source in files.items()}


def validate_partition_table_binary(workspace, binary_path, csv_path):
    partition_lib = Path(workspace) / "esp-idf" / "components" / "partition_table"
    if not partition_lib.is_dir():
        raise ValueError("pinned ESP-IDF partition-table parser is missing")
    sys.path.insert(0, str(partition_lib))
    try:
        import gen_esp32part
        expected = gen_esp32part.PartitionTable.from_csv(
            Path(csv_path).read_text(encoding="utf-8"))
        actual = gen_esp32part.PartitionTable.from_binary(
            Path(binary_path).read_bytes())
        normalize = lambda table: [
            (item.name, item.type, item.subtype, item.offset, item.size)
            for item in table
        ]
        if normalize(actual) != normalize(expected):
            raise ValueError("built partition table differs from accepted CSV")
    finally:
        sys.path.remove(str(partition_lib))


def stage(args):
    project = Path(args.project).resolve()
    workspace = Path(args.workspace).resolve()
    browser_source = assemble_browser_app(project / "web")
    minified_app = minify_browser_app(browser_source)
    app_savings = len(browser_source) - len(minified_app)
    if app_savings < MIN_BROWSER_APP_SAVINGS_BYTES:
        raise ValueError("minified browser app saves %d bytes; release requires at least %d" %
                         (app_savings, MIN_BROWSER_APP_SAVINGS_BYTES))
    check_browser_source_refs(project / "firmware" / "browser_source_refs.py",
                              project / "web")
    worker_source = assemble_analysis_worker(project / "web")
    minified_analysis_worker = minify_analysis_worker(worker_source)
    profile, profile_name, _ = selected_hardware_profile(project)
    m5stack = workspace / "uiflow" / "m5stack"
    if not m5stack.is_dir():
        raise ValueError("pinned UIFlow checkout is missing under workspace")
    version, revision = prepare_build(project)
    algorithm_asset = build_brew_algorithm(project, workspace)

    user_fs = m5stack / "fs" / "user"
    system_fs = m5stack / "fs" / "system"
    for path in (user_fs, system_fs,
                 m5stack / "boards" / "M5STACK_CoreS3" / "files" / "user",
                 m5stack / "boards" / "M5STACK_CoreS3" / "files" / "system"):
        if path.exists():
            shutil.rmtree(path)
    user_fs.mkdir(mode=0o755, parents=True)

    payload_files = release_sources(project, algorithm_asset,
        minified_app=minified_app,
        minified_analysis_worker=minified_analysis_worker)
    payload, release_id, entries = build_payload(embedded_sources(payload_files))
    frozen = m5stack / "coffee-frozen"
    if frozen.exists():
        shutil.rmtree(frozen)
    frozen.mkdir()
    for name in BOARD_FILES:
        if not name.endswith(".py"):
            continue
        module_name = "coffee_" + name if name in ("boot.py", "main.py") else name
        (frozen / module_name).write_bytes(payload_files["controller/" + name])
    for name, source in STABLE_FILES.items():
        shutil.copy2(project / source, user_fs / name)
    shutil.copy2(profile, user_fs / "hardware.json")
    cmodule_dir = m5stack / "cmodules" / "coffee_uart"
    cmodule_dir.mkdir(mode=0o755, parents=True, exist_ok=True)
    if (cmodule_dir / "micropython.cmake").is_file():
        from tools.stage_sqlite import stage as stage_sqlite
        sqlite_dir = stage_sqlite(workspace / "dependencies" / "sqlite-3.54.1")
        for source_name in ("sqlite3.c", "sqlite3.h", "sqlite3ext.h"):
            shutil.copy2(sqlite_dir / source_name, cmodule_dir / source_name)
    shutil.copy2(project / "firmware/native_transport/coffee_release.c",
                 cmodule_dir / "coffee_release.c")
    shutil.copy2(project / "firmware/native_transport/coffee_release_assets.h",
                 cmodule_dir / "coffee_release_assets.h")
    (cmodule_dir / "coffee_release_payload.c").write_text(
        render_c_source(payload, release_id) +
        'const char coffee_firmware_version[] = "%s";\n' % version +
        'const char coffee_firmware_version_marker[] = "COFFEE_FIRMWARE_VERSION:%s";\n' % version,
        encoding="utf-8")
    print("Firmware v%s, commit %s (tag %s)" % (version, revision, version))
    print("Staged frozen modules and embedded release %s (%d bytes, %d assets)"
          % (release_id, len(payload), len(entries)))


def _git_revision(path):
    return subprocess.check_output(
        ["git", "-C", str(path), "rev-parse", "HEAD"], text=True).strip()


def _copy_mode(source, destination, mode=0o644):
    destination.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    shutil.copyfile(source, destination)
    os.chmod(destination, mode)


def validate_main_fatfs_lfn(sdkconfig_path):
    sdkconfig_path = Path(sdkconfig_path)
    try:
        sdkconfig = sdkconfig_path.read_text(encoding="utf-8")
    except OSError as exc:
        raise ValueError("main build sdkconfig is missing: %s" % sdkconfig_path) from exc
    match = re.search(r"(?m)^CONFIG_FATFS_MAX_LFN=(\d+)\s*$", sdkconfig)
    if match is None:
        raise ValueError("main build sdkconfig does not define CONFIG_FATFS_MAX_LFN: %s"
                         % sdkconfig_path)
    maximum = int(match.group(1))
    if maximum < MIN_FATFS_MAX_LFN:
        raise ValueError(
            "main build CONFIG_FATFS_MAX_LFN must be at least %d (got %d): %s" %
            (MIN_FATFS_MAX_LFN, maximum, sdkconfig_path))


def finish(args):
    project = Path(args.project).resolve()
    workspace = Path(args.workspace).resolve()
    version, revision = verify_build(project)
    profile, profile_name, profile_digest = selected_hardware_profile(project)
    source_components = {
        "bootloader": Path(args.bootloader).resolve(),
        "partition_table": Path(args.partition_table).resolve(),
        "nvs": Path(args.nvs).resolve(),
        "main": Path(args.firmware).resolve(),
        "recovery": Path(args.recovery).resolve(),
        "user_fs": Path(args.user_fs).resolve(),
    }
    validate_main_fatfs_lfn(source_components["main"].parent / "sdkconfig")
    partition_csv = project / "firmware" / "partitions_coffee_ota.csv"
    layout = ota_layout.validate_partition_csv(partition_csv)
    validate_partition_table_binary(
        workspace, source_components["partition_table"], partition_csv)
    build_optimization = build_optimization_evidence(
        project, workspace, source_components["main"].parent, revision)
    ota_layout.validate_app_image(source_components["main"], "ota_0")
    if source_components["recovery"].stat().st_size > layout["ota_1"][3]:
        raise ValueError("recovery image exceeds the 1 MiB ota_1 slot")
    if source_components["user_fs"].stat().st_size > layout["vfs"][3]:
        raise ValueError("LittleFS image exceeds its partition")

    algorithm_asset = workspace / "brew-plugin-artifact" / \
        "coffee_brew_algorithm.so"
    payload, release_id, source_manifest = build_payload(
        embedded_sources(release_sources(project, algorithm_asset)))
    release_marker = ("COFFEE_RELEASE_ID:" + release_id).encode("ascii") + b"\0"
    image = source_components["main"].read_bytes()
    if release_marker not in image:
        raise ValueError("main app image does not contain the staged release identity")
    version_marker = ("COFFEE_FIRMWARE_VERSION:" + version).encode("ascii") + b"\0"
    if version_marker not in image:
        raise ValueError("main app image does not contain the committed firmware version")
    if version.encode("ascii") + b"\0" not in source_components["recovery"].read_bytes():
        raise ValueError("recovery app image does not contain the committed firmware version")
    release = Path(args.output).resolve()
    release.mkdir(mode=0o700, parents=True, exist_ok=False)
    os.chmod(release, 0o700)
    copied = {}
    output_names = {
        "bootloader": "bootloader.bin",
        "partition_table": "partition-table.bin",
        "nvs": "nvs.bin",
        "main": "main.bin",
        "recovery": "recovery.bin",
        "user_fs": "user-fs.bin",
    }
    for name, source in source_components.items():
        destination = release / "bootstrap" / output_names[name]
        _copy_mode(source, destination)
        copied[name] = destination
    bootstrap_path = release / "bootstrap.bin"
    bootstrap_components = ota_bundle.assemble_bootstrap(
        copied, bootstrap_path, partition_csv)
    ota_dir = release / "ota"
    ota_dir.mkdir(mode=0o700)
    _copy_mode(source_components["main"], ota_dir / "main.bin")
    ota_manifest = {
        "artifact_schema": "coffee-cores3-ota-v1",
        "board": "M5STACK_CoreS3 / ESP32-S3",
        "release_id": release_id,
        "firmware_version": version,
        "source_revision": revision,
        "build_optimization": build_optimization,
        "firmware": {
            "path": "main.bin",
            "bytes": (ota_dir / "main.bin").stat().st_size,
            "sha256": sha256(ota_dir / "main.bin"),
            "slot": "ota_0",
            "max_bytes": layout["ota_0"][3],
        },
        "sources": source_manifest,
    }
    ota_manifest_path = ota_dir / "manifest.json"
    ota_manifest_path.write_text(
        json.dumps(ota_manifest, indent=2, sort_keys=True) + "\n",
        encoding="utf-8")

    idf_path = workspace / "esp-idf"
    uiflow_path = workspace / "uiflow"
    manifest = {
        "artifact_schema": "coffee-cores3-ota-v1",
        "created_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "source_revision": revision,
        "firmware_version": version,
        "board": "M5STACK_CoreS3 / ESP32-S3 / 16 MiB flash",
        "build_revisions": {
            "uiflow": _git_revision(uiflow_path),
            "esp_idf": _git_revision(idf_path),
        },
        "build_optimization": build_optimization,
        "build_name": Path(args.firmware).resolve().parent.name,
        "release_id": release_id,
        "release_payload_bytes": len(payload),
        "runtime_storage": {"python": "frozen-bytecode",
                            "assets": "embedded-read-only-streams",
                            "inspection_source": "embedded-zlib"},
        "hardware_profile": {
            "source": profile_name,
            "sha256": profile_digest,
        },
        "personalization_required": True,
        "partition_layout": {
            name: {"type": kind, "subtype": subtype,
                   "offset": hex(offset), "bytes": hex(size)}
            for name, (kind, subtype, offset, size) in layout.items()
        },
        "preserved_storage": {"offset": "0xf60000", "bytes": "0x0a0000"},
        "bootstrap": {
            "path": "bootstrap.bin", "bytes": bootstrap_path.stat().st_size,
            "sha256": sha256(bootstrap_path), "write_offset": "0x0",
            "writes_through": "0xf5ffff", "components": bootstrap_components,
        },
        "ota": {
            "manifest": "ota/manifest.json",
            "manifest_sha256": sha256(ota_manifest_path),
            "firmware": dict(ota_manifest["firmware"], path="ota/main.bin"),
        },
        "personalizer": "tools/personalize-release.py",
        "bootstrap_command": (
            "python3 tools/deploy-workspace.py <PRIVATE-BUNDLE> --port <PORT> --execute"),
        "ota_command": (
            "python3 tools/ota_update.py --url http://<CONTROLLER-IP> "
            "--token-file <PRIVATE-TOKEN> --bundle <BUNDLE> --update --machine-off --observe-boot"),
    }
    (release / "manifest.json").write_text(
        json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    (release / "DEPLOYMENT.md").write_text(_deployment_text(manifest), encoding="utf-8")

    checksummed = [bootstrap_path, release / "manifest.json", release / "DEPLOYMENT.md",
                   ota_dir / "main.bin", ota_manifest_path]
    checksummed += sorted((release / "bootstrap").iterdir())
    sums = "".join("%s  %s\n" % (sha256(path), path.relative_to(release))
                   for path in checksummed)
    (release / "SHA256SUMS").write_text(sums, encoding="utf-8")
    print("Release bundle: %s" % release)
    print("Release identity: %s" % release_id)
    print("OTA main image SHA-256: %s" % ota_manifest["firmware"]["sha256"])


def _deployment_text(manifest):
    return """# CoreS3 OTA release

This public bundle contains one credential-free `ota/main.bin` with its Python
application and browser assets embedded under release identity
`%s`. Native firmware, editable Python sources, and dashboard assets therefore
move together. The authenticated OTA uploader sends only that app image.

Personalize the one-time USB bootstrap with private Wi-Fi and controller-token
inputs. The personalizer writes credentials only to the global filesystem; it
does not rebuild or alter the public OTA image.

```sh
python3 tools/personalize-release.py --bundle <BUNDLE> \\
  --workspace <PINNED-BUILD-WORKSPACE> \\
  --private-secrets <PRIVATE-COFFEE-SECRETS.PY> \\
  --api-secrets <PRIVATE-WORKSPACE-SECRETS.PY> \\
  --output <PRIVATE-PERSONALIZED-DIR>
python3 tools/deploy-workspace.py <PRIVATE-PERSONALIZED-DIR> \\
  --port <PORT> --execute
```

The bootstrap writes through `0xf5ffff`; the internal storage partition at
`0xf60000` remains intact. Keep an SD card installed for network updates and
rollback. The CoreS3 serves its dashboard at `http://<CONTROLLER-IP>/`.

After bootstrap, upload and install a release with the authenticated CLI:

```sh
python3 tools/ota_update.py --url http://<CONTROLLER-IP> \\
  --token-file <PRIVATE-TOKEN> --bundle <BUNDLE> --update --machine-off --observe-boot
```

The controller installs verified Wi-Fi uploads automatically. The command observes
the reboot and GOOD confirmation. Keep the machine off throughout the update.
If the completion response is lost, observe the same transaction with `--status
--transaction-id <ID> --observe-boot` instead of starting another update.
""" % manifest["release_id"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    for command in ("stage", "finish"):
        child = subparsers.add_parser(command)
        child.add_argument("--project", default=str(ROOT))
        child.add_argument("--workspace", required=True)
        if command == "finish":
            child.add_argument("--firmware", required=True)
            child.add_argument("--recovery", required=True)
            child.add_argument("--bootloader", required=True)
            child.add_argument("--partition-table", required=True)
            child.add_argument("--nvs", required=True)
            child.add_argument("--user-fs", required=True)
            child.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        stage(args) if args.command == "stage" else finish(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
