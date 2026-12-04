#!/usr/bin/env python3
"""Build the pinned ESP32-S3 brew algorithm ELF outside the source tree."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys


MAX_PLUGIN_BYTES = 256 * 1024
ELF_MACHINE_XTENSA = 94
ELF_SHT_STRTAB = 3
ELF_SHT_DYNSYM = 11
ELF_SHN_UNDEF = 0
ELF32_SECTION_BYTES = 40
ELF32_SYMBOL_BYTES = 16
LOADER_UNDEFINED_IMPORTS = frozenset(("memset",))
EXPECTED_DEPENDENCY_LOCK_SHA256 = (
    "cae23356629db2500f9ec061535819fd58c69819f85f16131d787931eda86730")
COMMITTED_BUILD_INPUTS = (
    "firmware/native_transport/brew_plugin/CMakeLists.txt",
    "firmware/native_transport/brew_plugin/sdkconfig.defaults",
    "firmware/native_transport/brew_plugin/dependencies.lock",
    "firmware/native_transport/brew_plugin/main/CMakeLists.txt",
    "firmware/native_transport/brew_plugin/main/idf_component.yml",
    "firmware/native_transport/brew_plugin/main/pid_plugin.c",
    "firmware/native_transport/brew_algorithm_abi.h",
    "firmware/native_transport/brew_pid_plugin/pid_plugin.c",
    "firmware/native_transport/brew_elf_check.c",
    "firmware/native_transport/brew_elf_check.h",
    "tools/native_transport/test_brew_elf_check.c",
    "tools/build_brew_algorithm.py",
)


def _require_committed_source(project):
    project = Path(project).resolve()
    root = subprocess.run(["git", "-C", str(project), "rev-parse",
                           "--show-toplevel"], check=True, capture_output=True,
                          text=True).stdout.strip()
    if Path(root).resolve() != project:
        raise ValueError("--project must name the root of a Git checkout")
    status = subprocess.run(["git", "-C", str(project), "status", "--porcelain",
                             "--untracked-files=no"], check=True,
                            capture_output=True, text=True).stdout
    if status.strip():
        raise ValueError("brew plugin build requires clean committed tracked source")
    try:
        subprocess.run(["git", "-C", str(project), "ls-files", "--error-unmatch",
                        *COMMITTED_BUILD_INPUTS], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    except subprocess.CalledProcessError as error:
        raise ValueError("brew plugin build inputs must be tracked and committed") \
            from error


def _validate_elf(path):
    raw = path.read_bytes()
    if len(raw) < 52 or len(raw) > MAX_PLUGIN_BYTES or \
            raw[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("brew plugin is not a bounded ELF32 little-endian file")
    e_type = int.from_bytes(raw[16:18], "little")
    e_machine = int.from_bytes(raw[18:20], "little")
    if e_type != 3 or e_machine != ELF_MACHINE_XTENSA:
        raise ValueError("brew plugin target must be Xtensa ET_DYN")
    return hashlib.sha256(raw).hexdigest()


def _undefined_dynamic_symbols(path):
    raw = Path(path).read_bytes()
    if len(raw) < 52 or raw[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("brew plugin import check requires ELF32 little-endian")
    section_offset = int.from_bytes(raw[32:36], "little")
    section_bytes = int.from_bytes(raw[46:48], "little")
    section_count = int.from_bytes(raw[48:50], "little")
    names_index = int.from_bytes(raw[50:52], "little")
    if section_bytes != ELF32_SECTION_BYTES or section_count == 0 or \
            names_index >= section_count or \
            section_offset + section_bytes * section_count > len(raw):
        raise ValueError("brew plugin section table is invalid")
    sections = [struct.unpack_from("<IIIIIIIIII", raw,
        section_offset + index * section_bytes) for index in range(section_count)]

    def table_bytes(index, expected_type, description):
        if index >= len(sections):
            raise ValueError("brew plugin %s index is invalid" % description)
        section = sections[index]
        offset, size = section[4], section[5]
        if section[1] != expected_type or offset + size > len(raw):
            raise ValueError("brew plugin %s table is invalid" % description)
        return raw[offset:offset + size]

    def c_string(table, offset, description):
        if offset >= len(table):
            raise ValueError("brew plugin %s name is invalid" % description)
        end = table.find(b"\0", offset)
        if end < 0:
            raise ValueError("brew plugin %s name is unterminated" % description)
        try:
            return table[offset:end].decode("ascii")
        except UnicodeDecodeError as error:
            raise ValueError("brew plugin %s name is not ASCII" % description) \
                from error

    section_names = table_bytes(names_index, ELF_SHT_STRTAB,
                                "section-name string")
    dynsym_indices = []
    named_dynsym = []
    for index, section in enumerate(sections):
        name = c_string(section_names, section[0], "section")
        if section[1] == ELF_SHT_DYNSYM:
            dynsym_indices.append(index)
        if name == ".dynsym":
            named_dynsym.append(index)
    if len(dynsym_indices) != 1 or named_dynsym != dynsym_indices:
        raise ValueError("brew plugin dynamic symbol table is missing or ambiguous")

    dynsym = sections[dynsym_indices[0]]
    if dynsym[9] != ELF32_SYMBOL_BYTES or dynsym[5] % ELF32_SYMBOL_BYTES:
        raise ValueError("brew plugin dynamic symbol entries are invalid")
    dynstr = table_bytes(dynsym[6], ELF_SHT_STRTAB,
                         "dynamic-symbol string")
    symbol_offset, symbol_size = dynsym[4], dynsym[5]
    undefined = set()
    for offset in range(symbol_offset, symbol_offset + symbol_size,
                        ELF32_SYMBOL_BYTES):
        name_offset, _, _, info, _, section_index = struct.unpack_from(
            "<IIIBBH", raw, offset)
        name = c_string(dynstr, name_offset, "dynamic symbol")
        if section_index == ELF_SHN_UNDEF and info >> 4 in (1, 2) and name:
            undefined.add(name)
    return undefined


def _validate_plugin_imports(path):
    undefined = _undefined_dynamic_symbols(path)
    unsupported = sorted(undefined - LOADER_UNDEFINED_IMPORTS)
    if unsupported:
        raise ValueError("brew plugin has undefined imports not supplied by "
                         "elf_loader 1.3.5: %s" % ", ".join(unsupported))


def _preflight_with_runtime_validator(project, workspace, artifact):
    compiler = os.environ.get("CC", "cc")
    executable = workspace / "brew-elf-preflight"
    native = project / "firmware/native_transport"
    subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra",
        "-Werror", "-I", str(native),
        str(project / "tools/native_transport/test_brew_elf_check.c"),
        str(native / "brew_elf_check.c"), "-o", str(executable)],
        check=True, cwd=workspace)
    subprocess.run([str(executable), str(artifact), "--require-brew-exports"],
                   check=True, cwd=workspace)


def build(project, workspace):
    project = Path(project).resolve()
    workspace = Path(workspace).resolve()
    _require_committed_source(project)
    source = project / "firmware/native_transport/brew_plugin"
    lock = source / "dependencies.lock"
    if hashlib.sha256(lock.read_bytes()).hexdigest() != \
            EXPECTED_DEPENDENCY_LOCK_SHA256:
        raise ValueError("brew plugin dependency lock changed")
    for name in ("IDF_PATH", "IDF_TOOLS_PATH"):
        if not os.environ.get(name):
            raise ValueError("%s must be set by the pinned firmware build" % name)
    staged_root = workspace / "brew-plugin-project"
    staged_project = staged_root / "firmware/native_transport/brew_plugin"
    build_dir = workspace / "brew-plugin-build"
    artifact_dir = workspace / "brew-plugin-artifact"
    for path in (staged_root, build_dir, artifact_dir):
        if path.exists():
            shutil.rmtree(path)
    staged_project.mkdir(mode=0o700, parents=True)
    for name in ("CMakeLists.txt", "sdkconfig.defaults", "dependencies.lock"):
        shutil.copy2(source / name, staged_project / name)
    staged_native = staged_root / "firmware/native_transport"
    for name in ("brew_algorithm_abi.h",):
        shutil.copy2(project / "firmware/native_transport" / name,
                     staged_native / name)
    shutil.copytree(source / "main", staged_project / "main")
    shutil.copytree(project / "firmware/native_transport/brew_pid_plugin",
                    staged_native / "brew_pid_plugin")

    idf_py = Path(os.environ["IDF_PATH"]) / "tools/idf.py"
    if not idf_py.is_file():
        raise ValueError("pinned ESP-IDF idf.py is missing")
    subprocess.run([str(idf_py), "-C", str(staged_project), "-B",
                    str(build_dir), "set-target", "esp32s3"], check=True,
                   cwd=workspace)
    subprocess.run([str(idf_py), "-C", str(staged_project), "-B",
                    str(build_dir), "so"], check=True, cwd=workspace)
    built = build_dir / "coffee_brew_algorithm.so"
    digest = _validate_elf(built)
    _validate_plugin_imports(built)
    _preflight_with_runtime_validator(project, workspace, built)
    artifact_dir.mkdir(mode=0o700, parents=True)
    packaged = artifact_dir / "coffee_brew_algorithm.so"
    shutil.copyfile(built, packaged)
    os.chmod(packaged, 0o600)
    if hashlib.sha256(packaged.read_bytes()).hexdigest() != digest:
        raise ValueError("brew plugin artifact changed while staging")
    print("Built pinned Xtensa brew plugin %s (%d bytes, sha256 %s)" %
          (packaged, packaged.stat().st_size, digest))
    return packaged


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Build the committed ESP32-S3 brew algorithm plugin without staging firmware.",
        epilog="Requires IDF_PATH and IDF_TOOLS_PATH; checks clean tracked source and committed plugin inputs.")
    parser.add_argument("--project", type=Path, required=True,
                        help="root of the clean committed project checkout")
    parser.add_argument("--workspace", type=Path, required=True,
                        help="scratch workspace for staged project, build, and artifact")
    args = parser.parse_args(argv)
    try:
        artifact = build(args.project, args.workspace)
    except subprocess.CalledProcessError as error:
        command = error.cmd
        stage = " ".join(str(part) for part in command[-2:]) \
            if isinstance(command, (list, tuple)) else str(command)
        print("brew plugin build failed at %s (exit %s)" %
              (stage, error.returncode), file=sys.stderr)
        return error.returncode if error.returncode > 0 else 1
    except (OSError, ValueError) as error:
        print("brew plugin build failed: %s" % error, file=sys.stderr)
        return 1
    print("Artifact: %s" % artifact)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
