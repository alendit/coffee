#!/usr/bin/env python3
"""Check selected compiled Xtensa storage, query, binding, and OTA paths.

Run after a clean stamped firmware build, for example:

    python tools/check_storage_startup_stack.py build/micropython.elf \
        --toolchain-dir /path/to/xtensa-esp-elf/bin

This follows known startup/retry-to-PRAGMA, candidate restore, activation, and
OTA backup/journal paths, checks selected query/catalog owner edges and binding
frames and charges a cap on file, SHA and NVS operations. The combined
firmware gate independently walks those SDK operations. The selected SQL
chains do not establish a bound on arbitrary recursive SQLite evaluation.
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

if __package__:
    from . import check_rust_stack as rust_stack, check_sqlite_stack as sqlite
    from .data_plane_source import read_data_plane_source, read_data_plane_units
    from .native_source import read_native_source, read_native_units
else:
    import check_rust_stack as rust_stack
    import check_sqlite_stack as sqlite
    from data_plane_source import read_data_plane_source, read_data_plane_units
    from native_source import read_native_source, read_native_units


ROOT = Path(__file__).resolve().parents[1]
SHOT_STORE = ROOT / "firmware/native_transport/shot_store.cpp"
# The combined verifier requires a separate linked graph for each
# operation below this cap. It rejects a larger peak even if its owner
# has additional space.
if __package__:
    from .check_storage_drivers import FILE_CAP, ROOTS as STORAGE_OPERATIONS
else:
    from check_storage_drivers import FILE_CAP, ROOTS as STORAGE_OPERATIONS

# Observed while the production close-fit witness prepares the learning-state
# SELECT. The old check stopped at sqlite3_step and missed query compilation.
THERMAL_FIT_SELECT_PATH = (
    "sqlite3Select", "selectInnerLoop", "sqlite3ExprCodeExprList",
    "sqlite3ExprCodeTarget", "sqlite3ExprCodeGetColumnOfTable",
    "sqlite3ColumnDefault", "columnDefaultUncommonCase", "sqlite3ValueFromExpr",
    "valueFromExpr", "sqlite3MPrintf", "sqlite3VMPrintf",
    "sqlite3_str_vappendf", "sqlite3StrAppend64",
)

FUNCTION_MATCHERS = {
    "storage_dispatch": lambda name: name.endswith("storage_dispatch(void*, StorageTurn*)"),
    "storage_service": lambda name: "storage_service" in name,
    "initialize_storage": lambda name: "initialize_storage(" in name,
    "initialize_storage_part": lambda name: _is_initialize_storage_part_symbol(name),
    "coffee_update_mount": lambda name: name == "coffee_update_mount",
    "initialize_shot_store": lambda name:
        "initialize_shot_store" in name and "::{lambda" not in name,
    "process_ota_command": lambda name: "process_ota_command" in name,
    "coffee_receive_execute": lambda name: name == "coffee_receive_execute",
    **{key: (lambda name, key=key: name == key) for key in sorted(rust_stack.SLOT_DRIVERS)},
    "sync_file": lambda name: "sync_file(__sFILE*)" in name,
    "coffee::ota::usb::nvs::persist": lambda name:
        name == "coffee::ota::usb::nvs::persist",
    "mbedtls_sha256_update": lambda name: name == "mbedtls_sha256_update",
    "mbedtls_sha256_finish": lambda name: name == "mbedtls_sha256_finish",
    "stdio_fwrite": lambda name: name == "_fwrite_r",
    "stdio_fclose": lambda name: name == "fclose",
    "coffee_storage_take": lambda name: name == "coffee_storage_take",
    "coffee_storage_deliver": lambda name: name == "coffee_storage_deliver",
    "recover_delivery": lambda name: name == "<coffee::storage::delivery_adapter::Delivery>::recover",
    "report_delivery": lambda name: name == "<coffee::storage::delivery_adapter::Delivery>::report",
    "coffee_storage_health": lambda name: name == "coffee_storage_health",
    "storage_capture": lambda name: "storage_capture(" in name,
    "storage_shot_service": lambda name: "storage_shot_service(" in name,
    # Xtensa nm leaves those $constprop clones mangled.
    "storage_shot_event": lambda name: "storage_shot_event" in name,
    "storage_shot_loss": lambda name: "storage_shot_loss" in name,
    "storage_shot_query": lambda name: "storage_shot_query" in name,
    "storage_task_log_batch": lambda name: name.endswith(
        "storage_task_log_batch(bool)"),
    "storage_task_resource_history_batch": lambda name:
        "storage_task_resource_history_batch" in name,
    "coffee_resource_history_append": lambda name:
        name == "coffee_resource_history_append",
    "resource_recover_partial_tail": lambda name:
        "resource_history_recover_partial_tail(" in name,
    "resource_file_size": lambda name:
        "resource_history_file_size(" in name or
        ("_ZN12_GLOBAL__N_126resource_history_file_size" in name and
         "$constprop$" in name),
    "resource_rotate_current": lambda name:
        "resource_history_rotate_current(" in name,
    "resource_sync_and_close": lambda name:
        "resource_history_sync_and_close(" in name,
    "refresh_catalog": lambda name: name.endswith("refresh_catalog()"),
    "status_error": lambda name: name.endswith("status_error(char const*)"),
    "set_job": lambda name: name.endswith(
        "set_job(unsigned long, unsigned char, char const*)") or
        re.fullmatch(r"_ZN12_GLOBAL__N_17set_jobEmhPKc\$constprop\$[0-9]+", name),
    "coffee_job_status": lambda name: name == "coffee_job_status",
    "set_shot_store_health": lambda name: name == "set_shot_store_health",
    "coffee_db_query": lambda name: name == "coffee_db_query",
    "coffee_db_apply": lambda name: name == "coffee_db_apply",
    "coffee_db_start": lambda name: name == "coffee_db_start",
    "sqlite3_prepare_v2": lambda name: name == "sqlite3_prepare_v2",
    "sqlite3LockAndPrepare": lambda name: name == "sqlite3LockAndPrepare",
    "sqlite3Prepare": lambda name: name == "sqlite3Prepare",
    "sqlite3RunParser": lambda name: name == "sqlite3RunParser",
    "sqlite3Parser": lambda name: name == "sqlite3Parser",
    "sqlite3Pragma": lambda name: name == "sqlite3Pragma",
    "journal_load": lambda name: name == "coffee::ota::media::load",
    "journal_read": lambda name: name == "coffee::ota::media::read",
    "journal_select": lambda name: name == "coffee::ota::record::select",
    "ota_record_valid": lambda name: name == "coffee_ota_record_valid",
    "ota_record_crc32": lambda name: name == "coffee_ota_record_crc32",
    "coffee_db_fit_next": lambda name: name == "coffee_db_fit_next",
    "coffee_db_fit_begin": lambda name: name == "coffee_db_fit_begin",
    "sqlite3_step": lambda name: name == "sqlite3_step",
    "coffee_uart_log_files": lambda name: name == "coffee_uart_log_files",
    "coffee_uart_recipe_selected": lambda name: name == "coffee_uart_recipe_selected",
    "coffee_uart_recipe_profile_save": lambda name: name == "coffee_uart_recipe_profile_save",
    "coffee_uart_control_poll": lambda name: name == "coffee_uart_control_poll",
    "coffee_uart_brew_status": lambda name: name == "coffee_uart_brew_status",
    "brew_issue_command": lambda name: name == "brew_issue_command",
    "brew_status_object": lambda name: name == "brew_status_object",
    **{name: (lambda symbol, name=name:
              symbol == name or symbol.startswith(name + "$"))
       for name in THERMAL_FIT_SELECT_PATH},
}

# Local frame caps complement the explicit owner paths below; they do not
# replace a live minimum-free measurement of nested interpreter/IDF calls.
COMPILED_FRAME_BUDGETS = {
    "storage_dispatch": 128,
    "storage_service": 256,
    "initialize_storage": 384,
    "coffee_update_mount": 512,
    "initialize_shot_store": 128,
    "coffee_db_start": 512,
    "process_ota_command": 512,
    "coffee_receive_execute": 512,
    **dict.fromkeys(sorted(rust_stack.SLOT_DRIVERS), 256),
    "sync_file": 256,
    "coffee::ota::usb::nvs::persist": 256,
    "mbedtls_sha256_update": 256,
    "mbedtls_sha256_finish": 256,
    "stdio_fwrite": 256,
    "stdio_fclose": 256,
    "storage_capture": 512,
    "storage_shot_service": 256,
    "storage_shot_event": 1536,
    "storage_shot_loss": 1536,
    "storage_shot_query": 1536,
    "storage_task_log_batch": 512,
    "storage_task_resource_history_batch": 256,
    "coffee_resource_history_append": 512,
    "resource_recover_partial_tail": 256,
    "resource_file_size": 128,
    "resource_rotate_current": 128,
    "resource_sync_and_close": 128,
    "refresh_catalog": 1280,
    "coffee_storage_take": 128,
    "coffee_storage_deliver": 128,
    "recover_delivery": 128,
    "report_delivery": 128,
    "coffee_storage_health": 128,
    # The thermal close fitter is worker-only and must not inflate the always-on
    # event handler frame. Its target frame is checked with the recovery path.
    "coffee_db_query": 512,
    "coffee_db_fit_next": 512,
    "coffee_db_fit_begin": 256,
    "sqlite3_step": 256,
    "status_error": 256,
    "set_job": 256,
    "coffee_job_status": 256,
    "set_shot_store_health": 256,
    "coffee_uart_log_files": 512,
    "coffee_uart_recipe_selected": 512,
    "coffee_uart_recipe_profile_save": 512,
    "coffee_uart_control_poll": 512,
    # Candidate 20261106135445 aborted in mp_thread during startup. Adding a
    # 192 B revocation record to coffee_brew_status_t grew both binding frames
    # from 1008 to 1200 B. Keep diagnostics out of these worker-stack copies.
    "coffee_uart_brew_status": 1024,
    "brew_issue_command": 1024,
    "brew_status_object": 64,
}

OPTIONAL_COMPILED_FRAME_BUDGETS = {
    "initialize_storage_part": 512,
}
OPTIONAL_FUNCTION_SYMBOLS = {"initialize_storage_part"}

CALL_EDGES = (
    ("storage_dispatch", "initialize_storage"),
    ("storage_dispatch", "storage_service"),
    ("storage_service", "initialize_storage"),
    ("storage_service", "initialize_shot_store"),
    ("storage_service", "storage_capture"),
    ("storage_service", "storage_shot_service"),
    ("storage_service", "storage_task_log_batch"),
    ("storage_service", "storage_task_resource_history_batch"),
    ("initialize_storage", "status_error"),
    ("storage_capture", "refresh_catalog"),
    ("storage_task_log_batch", "refresh_catalog"),
    ("storage_task_resource_history_batch", "coffee_resource_history_append"),
    ("storage_task_resource_history_batch", "refresh_catalog"),
    ("coffee_resource_history_append", "resource_recover_partial_tail"),
    ("coffee_resource_history_append", "resource_file_size"),
    ("coffee_resource_history_append", "resource_rotate_current"),
    ("coffee_resource_history_append", "resource_sync_and_close"),
    ("resource_recover_partial_tail", "resource_sync_and_close"),
    ("resource_rotate_current", "resource_file_size"),
    ("storage_shot_service", "storage_shot_event"),
    ("storage_shot_service", "storage_shot_loss"),
    ("storage_shot_service", "storage_shot_query"),
    ("storage_shot_event", "coffee_storage_take"),
    ("storage_shot_event", "coffee_storage_deliver"),
    ("storage_shot_loss", "coffee_storage_deliver"),
    ("coffee_storage_deliver", "coffee_db_apply"),
    ("coffee_storage_deliver", "recover_delivery"),
    ("coffee_storage_deliver", "report_delivery"),
    ("coffee_storage_deliver", "coffee_db_fit_begin"),
    ("recover_delivery", "coffee_db_apply"),
    ("recover_delivery", "report_delivery"),
    ("report_delivery", "coffee_storage_health"),
    ("coffee_storage_health", "set_shot_store_health"),
    ("storage_shot_service", "coffee_db_fit_next"),
    ("storage_shot_query", "coffee_db_query"),
    ("set_job", "coffee_job_status"),
    ("initialize_shot_store", "coffee_db_start"),
    ("sqlite3_prepare_v2", "sqlite3LockAndPrepare"),
    ("sqlite3LockAndPrepare", "sqlite3Prepare"),
    ("sqlite3Prepare", "sqlite3RunParser"),
    ("sqlite3RunParser", "sqlite3Parser"),
    ("sqlite3Parser", "sqlite3Pragma"),
    ("journal_load", "journal_read"),
    ("journal_load", "journal_select"),
    ("journal_read", "ota_record_valid"),
    ("journal_select", "ota_record_valid"),
    ("ota_record_valid", "ota_record_crc32"),
    ("process_ota_command", "coffee_receive_execute"),
) + tuple(zip(THERMAL_FIT_SELECT_PATH, THERMAL_FIT_SELECT_PATH[1:]))

SHOT_STORE_SQL_PREPARE_PATH = (
    "sqlite3_prepare_v2", "sqlite3LockAndPrepare",
    "sqlite3Prepare", "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

# COMMIT/ROLLBACK and a failed staged write can reach the statement
# compiler too. Count them separately from admission, which has returned.
SQL_EXECUTE = SHOT_STORE_SQL_PREPARE_PATH
# Both event and loss consume the same exclusive Rust admission loan.
# Its linked prefix includes the active transaction, cleanup, and query
# frames. The SQL compiler and VM retain separate native stacks.
ADMISSION_PATHS = (
    ("coffee_db_apply",) + SQL_EXECUTE,
    ("coffee_db_apply", "sqlite3_step"),
)
DELIVERY_FAILURE = ("report_delivery", "coffee_storage_health", "set_shot_store_health")
SHOT_EVENT_SQL_PATHS = ADMISSION_PATHS + (DELIVERY_FAILURE, ("coffee_db_fit_begin",))

SHOT_THERMAL_FIT_PATHS = (
    ("coffee_db_fit_next",)
        + SQL_EXECUTE[:-1] + THERMAL_FIT_SELECT_PATH,
    ("coffee_db_fit_next", "sqlite3_step"),
)


SHOT_LOSS_PATHS = tuple(
    ("recover_delivery",) + path for path in ADMISSION_PATHS + (DELIVERY_FAILURE,)
)


STARTUP_PATH = (
    "storage_dispatch", "initialize_storage", "initialize_shot_store",
    "coffee_db_start",
    "sqlite3_prepare_v2", "sqlite3LockAndPrepare", "sqlite3Prepare",
    "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

STAGING_PREPARE_PATH = (
    "storage_dispatch", "initialize_storage", "initialize_shot_store",
    "coffee_db_start",
    "sqlite3_prepare_v2", "sqlite3LockAndPrepare",
    "sqlite3Prepare", "sqlite3RunParser", "sqlite3Parser",
)

RETRY_MOUNT_PATH = (
    "storage_dispatch", "storage_service", "initialize_storage",
    "initialize_shot_store", "coffee_db_start",
    "sqlite3_prepare_v2", "sqlite3LockAndPrepare",
    "sqlite3Prepare", "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

RETRY_STORE_PATH = (
    "storage_dispatch", "storage_service", "initialize_shot_store",
    "coffee_db_start",
    "sqlite3_prepare_v2", "sqlite3LockAndPrepare", "sqlite3Prepare",
    "sqlite3RunParser", "sqlite3Parser", "sqlite3Pragma",
)

RESOURCE_HISTORY_APPEND_PATHS = (
    ("storage_task_resource_history_batch", "coffee_resource_history_append",
     "resource_sync_and_close"),
    ("storage_task_resource_history_batch", "coffee_resource_history_append",
     "resource_recover_partial_tail", "resource_sync_and_close"),
    ("storage_task_resource_history_batch", "coffee_resource_history_append",
     "resource_rotate_current", "resource_file_size"),
)
RESOURCE_HISTORY_CATALOG_PATH = (
    "storage_task_resource_history_batch", "refresh_catalog")


def _run(command):
    try:
        result = subprocess.run(command, check=True, text=True,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
    except (OSError, subprocess.CalledProcessError) as exc:
        detail = getattr(exc, "stderr", "") or str(exc)
        raise RuntimeError(detail.strip()) from exc
    return result.stdout


def _read_constant(source, name):
    match = re.search(
        r"constexpr\s+uint32_t\s+" + re.escape(name) + r"\s*=\s*(\d+)\s*;",
        source)
    if not match:
        raise RuntimeError("could not read %s from data-plane sources" % name)
    return int(match.group(1))


def _parse_symbols(output):
    symbols = []
    for line in output.splitlines():
        match = re.match(
            r"^\s*([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+\w\s+(.+?)\s*$",
            line)
        if match:
            symbols.append((int(match.group(1), 16),
                            int(match.group(2), 16), match.group(3)))
    return symbols


def _select_symbol(symbols, key):
    matches = FUNCTION_MATCHERS[key]
    found = [symbol for symbol in symbols if matches(symbol[2])]
    if len(found) != 1:
        names = ", ".join(symbol[2] for symbol in found) or "none"
        raise RuntimeError("expected one %s symbol, found %d (%s)" %
                           (key, len(found), names))
    return found[0]


def _select_symbols(symbols):
    return {key: _select_symbol(symbols, key) for key in FUNCTION_MATCHERS
            if key not in OPTIONAL_FUNCTION_SYMBOLS}


def _select_optional_symbol(symbols, predicate):
    found = [symbol for symbol in symbols if predicate(symbol[2])]
    if len(found) > 1:
        raise RuntimeError("ambiguous process_ota_command symbols: %s" %
                           ", ".join(symbol[2] for symbol in found))
    return found[0] if found else None


def _is_initialize_storage_part_symbol(name):
    return "initialize_storage" in name and name.endswith("$part$0")


def _initializer_call_edges(part_present):
    if part_present:
        return (
            ("initialize_storage", "initialize_storage_part"),
            ("initialize_storage_part", "coffee_update_mount"),
            ("initialize_storage_part", "refresh_catalog"),
            ("initialize_storage_part", "initialize_shot_store"),
        )
    return (
        ("initialize_storage", "coffee_update_mount"),
        ("initialize_storage", "refresh_catalog"),
        ("initialize_storage", "initialize_shot_store"),
    )


def _initializer_path(path, part_present):
    if not part_present:
        return path
    index = path.index("initialize_storage") + 1
    return path[:index] + ("initialize_storage_part",) + path[index:]


def _initializer_part_frame_failure(frame):
    budget = OPTIONAL_COMPILED_FRAME_BUDGETS["initialize_storage_part"]
    if frame > budget:
        return ("initialize_storage_part", frame, budget)
    return None


def _is_process_ota_dispatcher_symbol(name):
    # Xtensa nm may leave GCC's `$constprop$0` clone mangled, without `(`.
    return "process_ota_command" in name


def _journal_guarded_depth(frame_sizes,
                          io_allowance=FILE_CAP):
    return sum(frame_sizes) + io_allowance


def _resource_history_guarded_depth(frame_sizes, steady_outer_depth,
                                    io_allowance=FILE_CAP):
    write_depth = max(sum(frame_sizes[name] for name in path)
                      for path in RESOURCE_HISTORY_APPEND_PATHS)
    catalog_depth = sum(frame_sizes[name]
                        for name in RESOURCE_HISTORY_CATALOG_PATH)
    return steady_outer_depth + max(write_depth, catalog_depth) + io_allowance


def _update_storage_depths(owner_frames, frames,
                                io_allowance=FILE_CAP):
    """Charge the full Rust prefix, including the candidate re-read on reuse."""
    adapter = max(frames[key] for key in rust_stack.SLOT_DRIVERS)
    return {"update worker": sum(owner_frames) + frames["coffee_receive_execute"] +
            adapter + io_allowance}


def _usb_ota_poc_nvs_initialization_depths(task_frame, retry_outer_depth,
                                          frames, initializer_part_frame=0,
                                          nvs_allowance=FILE_CAP):
    """Bound the short NVS cache load separately from later SQLite startup."""
    initializer = sum(frames[name] for name in (
        "initialize_storage", "coffee_update_mount")) + \
        initializer_part_frame
    return {
        "POC NVS cold startup": task_frame + initializer + nvs_allowance,
        "POC NVS mount retry": retry_outer_depth + initializer + nvs_allowance,
    }


def _journal_decode_depth(reader_frame, selector_frame, validator_frame,
                          crc_frame):
    return max(reader_frame, selector_frame) + validator_frame + crc_frame


def _parse_frames(output):
    fde_re = re.compile(r"\bFDE\b.*\bpc=([0-9a-fA-F]+)\.\.")
    # IDF's unoptimized flash acquisition saves SP in a7 immediately
    # after ENTRY. The linked graph checks that alias before using it.
    frame_re = re.compile(r"DW_CFA_def_cfa(?:_offset:\s*|: r7 ofs )(\d+)")
    frames = {}
    current = None
    for line in output.splitlines():
        fde = fde_re.search(line)
        if fde:
            current = int(fde.group(1), 16)
            continue
        if current is not None:
            frame = frame_re.search(line)
            if frame:
                frames.setdefault(current, set()).add(int(frame.group(1)))
                current = None
    return frames


def _direct_edges(objdump, elf, symbol):
    address, size, _name = symbol
    output = _run([str(objdump), "-dC",
                   "--start-address=0x%x" % address,
                   "--stop-address=0x%x" % (address + size), str(elf)])
    return _parse_direct_edges(output)


def _parse_direct_edges(output):
    return re.findall(
        r"\b(call8|j(?:\.l)?)\s+[0-9a-fA-F]+\s+<([^>]+)>", output)


def _source_call_lines(source, function_start, function_end, callee):
    start = source.index(function_start)
    end = source.index(function_end, start)
    first_line = source.count("\n", 0, start) + 1
    return tuple(first_line + index for index, line in enumerate(
        source[start:end].splitlines()) if callee + "(" in line)


def _source_function_body_lines(source, signature):
    start = source.index(signature)
    function = _source_function_body(source, signature)
    body_start = function.index("{") + 1
    first_line = source.count("\n", 0, start + body_start) + 1
    return first_line, function[body_start:].splitlines()


def _source_function_call_lines(source, signature, callee):
    first_line, body_lines = _source_function_body_lines(source, signature)
    return tuple(first_line + index for index, line in enumerate(body_lines)
                 if callee + "(" in line)


def _source_function_call_locations(source_units, signature, callee):
    """Return actual included source filename and local line for each call."""
    locations = []
    for source_name, source in source_units:
        if signature not in source:
            continue
        first_line, body_lines = _source_function_body_lines(source, signature)
        locations.extend((source_name, first_line + index)
                         for index, line in enumerate(body_lines)
                         if callee + "(" in line)
    return tuple(locations)


def _source_callers():
    """Map compiled callers to the actual source units that own their calls."""
    return {
        "storage_service": (
            ("data_plane_storage_worker.inc.hpp", "void storage_service("),),
        "process_ota_command": (
            ("data_plane_ota_processing.inc.hpp",
             "void process_ota_command("),),
        "initialize_shot_store": (
            ("data_plane_shot_store_init.inc.hpp", "bool initialize_shot_store("),),
        "storage_shot_query": (
            ("data_plane_storage_worker.inc.hpp", "bool storage_shot_query("),),
    }


def _source_call_locations_for_edge(source_units, caller, callee):
    locations = []
    for source_name, signature in _source_callers().get(caller, ()):
        if source_name not in source_units:
            raise RuntimeError("source unit missing for stack fallback: %s" % source_name)
        locations.extend(_source_function_call_locations(
            ((source_name, source_units[source_name]),), signature, callee))
    return tuple(locations)


def _debug_line_addresses(output, source_name, line_numbers,
                          function_start, function_end):
    wanted = set(line_numbers)
    basename = source_name.replace("\\", "/").rsplit("/", 1)[-1]
    row = re.compile(r"^\s*(\S+)\s+(\d+)\s+(0x[0-9a-fA-F]+)\b")
    addresses = set()
    for line in output.splitlines():
        match = row.match(line)
        if match is None:
            continue
        row_name = match.group(1).replace("\\", "/").rsplit("/", 1)[-1]
        address = int(match.group(3), 16)
        if row_name == basename and int(match.group(2)) in wanted and \
                function_start <= address < function_end:
            addresses.add(address)
    return tuple(sorted(addresses))


def _source_line_direct_edges(objdump, elf, symbol, decoded_lines,
                              source_name, line_numbers):
    address, size, name = symbol
    function_end = address + size
    edges = []
    for callsite in _debug_line_addresses(decoded_lines, source_name,
                                           line_numbers, address, function_end):
        edges.extend(_direct_edges(objdump, elf,
            (callsite, min(64, function_end - callsite), name)))
    return tuple(edges)


def _has_function_edge(edges, callee):
    return any(FUNCTION_MATCHERS[callee](target) for _kind, target in edges)


def _require_direct_call_edge(caller, callee, edges):
    if not _has_function_edge(edges, callee):
        raise RuntimeError("compiled direct call edge missing: %s -> %s" %
                           (caller, callee))


def _indirect_call_targets(objdump, elf, symbol, adjacent_only=False):
    address, size, _name = symbol
    output = _run([str(objdump), "-dC",
                   "--start-address=0x%x" % address,
                   "--stop-address=0x%x" % (address + size), str(elf)])
    return _parse_indirect_call_targets(output, adjacent_only=adjacent_only)


def _compiled_call_edges(objdump, elf, symbol):
    # Xtensa also emits fixed-target calls as adjacent l32r/callx8 pairs.
    # Resolve only those pairs, not arbitrary function-pointer loads.
    direct = _direct_edges(objdump, elf, symbol)
    resolved = _indirect_call_targets(objdump, elf, symbol, adjacent_only=True)
    return tuple(direct) + tuple(("callx8", target) for target in resolved)


def _parse_indirect_call_targets(output, adjacent_only=False):
    if adjacent_only:
        instruction_re = re.compile(
            r"^\s*([0-9a-fA-F]+):\s+(?:[0-9a-fA-F]{2,8}\s+)+"
            r"([a-zA-Z][a-zA-Z0-9.]*)\s*(.*)$")
        literal_re = re.compile(r"\bl32r\s+(a\d+),.*<([^>]+)>")
        call_re = re.compile(r"^\s*(a\d+)\b")
        instructions = [match.groups()[1:] for line in output.splitlines()
                        if (match := instruction_re.match(line)) is not None]
        targets = []
        for current, following in zip(instructions, instructions[1:]):
            mnemonic, operands = current
            next_mnemonic, next_operands = following
            if mnemonic != "l32r" or next_mnemonic != "callx8":
                continue
            literal = literal_re.search("l32r " + operands)
            call = call_re.match(next_operands)
            if literal is not None and call is not None and \
                    literal.group(1) == call.group(1):
                targets.append(literal.group(2))
        return targets

    loaded = {}
    targets = []
    for line in output.splitlines():
        literal = re.search(r"\bl32r\s+(a\d+),.*<([^>]+)>", line)
        if literal:
            loaded[literal.group(1)] = literal.group(2)
        call = re.search(r"\bcallx8\s+(a\d+)\b", line)
        if call:
            target = loaded.pop(call.group(1), None)
            if target is not None:
                targets.append(target)
        if adjacent_only and literal is None:
            loaded.clear()
    return targets


def _compiled_frame(frame_sets, symbol, label):
    return _extract_compiled_frame(frame_sets, symbol[0], label)


def _extract_compiled_frame(frame_sets, address, label):
    values = frame_sets.get(address, set())
    if len(values) != 1:
        raise RuntimeError("expected one compiled frame for %s at 0x%x, got %s" %
                           (label, address, sorted(values)))
    return next(iter(values))


def _frame_budget_failures(frame_sizes, budgets=COMPILED_FRAME_BUDGETS):
    return tuple((name, frame_sizes[name], budget)
                 for name, budget in budgets.items()
                 if frame_sizes[name] > budget)


def _max_compiled_path_depth(frame_sizes, paths):
    return max(sum(frame_sizes[name] for name in path) for path in paths)


HISTORY_QUERIES = ("coffee_db_query", "coffee_db_fit_next")
DEBUG_QUERIES = ("coffee_debug_store",)


def _shot_event_owner_depth(frame_sizes, steady_outer_depth):
    common = sum(frame_sizes[name] for name in (
        "storage_shot_service", "storage_shot_event",
        "coffee_storage_deliver"))
    event_path = _max_compiled_path_depth(frame_sizes, SHOT_EVENT_SQL_PATHS)
    close_fit_path = _max_compiled_path_depth(
        frame_sizes, SHOT_THERMAL_FIT_PATHS)
    return steady_outer_depth + max(common + event_path,
        frame_sizes["storage_shot_service"] + frame_sizes["storage_shot_event"]
        + frame_sizes["coffee_storage_take"],
        frame_sizes["storage_shot_service"] + close_fit_path)


def _shot_loss_owner_depth(frame_sizes, steady_outer_depth):
    event_common = sum(frame_sizes[name] for name in (
        "storage_shot_service", "storage_shot_event",
        "coffee_storage_deliver"))
    latch_common = sum(frame_sizes[name] for name in (
        "storage_shot_service", "storage_shot_loss",
        "coffee_storage_deliver"))
    return max(event_common, latch_common) + \
        _max_compiled_path_depth(frame_sizes, SHOT_LOSS_PATHS) + steady_outer_depth


def _shot_query_owner_depth(frame_sizes, outer):
    # The same entry now handles SQL, publication and failure. Its
    # peak includes all Rust code up to a driver. The platform walk
    # follows job copies, status changes and wakeups independently.
    sql = max(frame_sizes["sqlite3_step"],
              sum(frame_sizes[key] for key in SHOT_STORE_SQL_PREPARE_PATH))
    retained = max(frame_sizes[key] for key in (
        *DEBUG_QUERIES, *HISTORY_QUERIES))
    return (outer + frame_sizes["storage_shot_service"]
            + frame_sizes["storage_shot_query"] + sql + retained)


def _source_function_body(source, signature):
    start = source.index(signature)
    end = source.index("\n}", start)
    return source[start:end]


def _check_source_invariants(source, shot_store_source):
    """Check the source-side constraints paired with the compiled ELF guard."""
    task_bytes = _read_constant(source, "kStorageTaskStackBytes")
    reserve_bytes = _read_constant(source, "kStorageTaskStackReserveBytes")
    # The Rust owner now prepares staging after migration. Check both
    # outgoing paths in the linked image in _statement_prefixes below.
    helper_patterns = (
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_capture\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"void\s+storage_shot_service\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_shot_event\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_shot_loss\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_shot_query\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_task_log_batch\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+storage_task_resource_history_batch\s*\(",
    )
    if not all(re.search(pattern, source) for pattern in helper_patterns):
        raise RuntimeError("storage queue scratch must remain in noinline helpers")
    resource_source = (ROOT / "firmware/native_transport/resource_history.cpp").read_text(
        encoding="utf-8")
    resource_noinline_patterns = (
        r"extern\s+\"C\"\s+__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"coffee_resource_history_result_t\s+coffee_resource_history_append\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_recover_partial_tail\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_sync_and_close\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_rotate_current\s*\(",
        r"__attribute__\s*\(\(\s*noinline\s*\)\)\s*"
        r"bool\s+resource_history_file_size\s*\(",
    )
    if not all(re.search(pattern, resource_source)
               for pattern in resource_noinline_patterns):
        raise RuntimeError("resource file I/O helpers must retain checked stack frames")
    shot_batch_start = source.index("void storage_shot_service(")
    shot_batch_end = source.index("\nbool storage_task_log_batch(", shot_batch_start)
    shot_batch_source = source[shot_batch_start:shot_batch_end]
    if "coffee_shot_event_t" in shot_batch_source or \
            "coffee_shot_request_t" in shot_batch_source:
        raise RuntimeError("shot event and query scratch must stay in separate helpers")
    # The compiled query frame budget guards stack use. The worker startup
    # witness checks the PSRAM allocation shared by queries and close fitting.
    loop_start = source.index("void storage_service(")
    loop_end = source.index("\nbool storage_dispatch(", loop_start)
    loop_source = source[loop_start:loop_end]
    # The task schedule is exercised against the production Rust entry.
    # This gate verifies the compiled service edges and their separate frames.
    resource_batch_source = _source_function_body(
        source, "bool storage_task_resource_history_batch(bool mounted)")
    if "coffee_resource_history_append(kLogDirectory, buffer->line" \
            not in resource_batch_source or "buffer->length" not in resource_batch_source or \
            "resource_history_release(buffer)" not in resource_batch_source:
        raise RuntimeError("resource-history storage batch must return bounded PSRAM buffers")
    for scratch_type in ("coffee_capture_record_t record", "coffee_shot_event_t event",
                         "coffee_shot_request_t shot_request", "LogRequest request"):
        if scratch_type in loop_source:
            raise RuntimeError("large storage scratch remains in storage_service: %s" %
                               scratch_type)

    poc_router_source = _source_function_body(source, "void process_ota_command(")
    if "coffee_receive_execute(&command, mounted, files.bytes)" not in poc_router_source:
        raise RuntimeError("storage OTA router no longer dispatches the update worker")

    # The final ELF must show the update mount on both initializer paths
    # and reach the NVS and journal readers from that particular call.
    return task_bytes, reserve_bytes


def _statement_prefixes(rust):
    """Require the second leg of each selected statement operation in the ELF."""
    graph = rust["functions"]
    result = {}
    loans = (("coffee_db_start", "sqlite3_open_v2"),
             ("coffee_db_start", "sqlite3_step"),
             ("coffee_db_start", "sqlite3_finalize"),
             ("coffee_db_start", "sqlite3_prepare_v2"),
             ("coffee_db_start", "coffee_sql_stage"),
             ("coffee_db_apply", "sqlite3_finalize"),
             ("coffee_db_apply", "sqlite3_close"),
             ("coffee_db_apply", "sqlite3_shutdown"),
             ("coffee_db_apply", "sqlite3_bind_text"),
             ("coffee_db_apply", "sqlite3_bind_blob"),
             ("coffee_db_apply", "sqlite3_step"),
             ("coffee_db_apply", "sqlite3_reset"),
             ("coffee_db_apply", "sqlite3_clear_bindings"),
             ("coffee_db_apply", "sqlite3_prepare_v2"),
             ("coffee_db_apply", "coffee_sqlite_vfs_error_scope_begin"),
             ("coffee_db_apply", "coffee_sqlite_vfs_error_scope_end"))
    # Each public owner has to reach all three phases of its own loan.
    # A linked step through another operation cannot witness this one.
    loans += tuple((entry, target) for entry in (*DEBUG_QUERIES, *HISTORY_QUERIES)
                   for target in ("sqlite3_prepare_v2", "sqlite3_step", "sqlite3_finalize"))
    # The worker now runs every admitted query under one typed loan.
    # Include the blob and real parameters of profile revisions.
    loans += tuple(("coffee_db_query", bind) for bind in (
        "sqlite3_bind_blob", "sqlite3_bind_double", "sqlite3_bind_text",
        "sqlite3_bind_int64", "sqlite3_column_blob", "sqlite3_column_text",
        "sqlite3_column_double", "sqlite3_column_int64"))
    # Migrating the schema also prepares and steps statements. Demand a
    # separate path through the linked restore call for each saved value.
    restore = "<coffee::storage::restore::Startup>::restore"

    def descendants(entry, stop=None):
        pending = [pc for pc, fn in graph.items() if fn["name"] == entry]
        if len(pending) != 1:
            raise ValueError(f"missing or ambiguous SQLite owner {entry}")
        seen = set()
        while pending:
            pc = pending.pop()
            if pc not in seen and pc in graph and graph[pc]["name"] != stop:
                seen.add(pc)
                pending.extend(graph[pc]["callees"])
        return [graph[pc] for pc in seen]

    start = {node["name"] for node in descendants("coffee_db_start")}
    if not {restore, sqlite.OPEN} <= start:
        raise ValueError("unverified database opening and restore")
    opened = {target for node in descendants(sqlite.OPEN)
              for target in node["platform_callees"].values()}
    if missing := {target for source, target in loans if source == "coffee_db_start"} - opened:
        raise ValueError(f"unverified SQLite opening operations: {sorted(missing)}")
    reads = {node["name"] for node in descendants(restore)}
    for operation in ("selection", "load_program", "load_stop", "load_temperature"):
        entry = sqlite.STORE + operation
        if entry not in reads:
            linked = sorted(name[len(sqlite.STORE):] for name in reads
                            if name.startswith(sqlite.STORE))
            raise ValueError(f"unverified restore read {operation}, linked store calls: {linked}")
        phases = {"sqlite3_prepare_v2", "sqlite3_step", "sqlite3_finalize"}
        if operation == "load_program":
            phases.add("sqlite3_column_blob")
        # Selection includes its own SELECT followed by the program
        # read. Do not let the latter satisfy the former's SQL phases.
        stop = sqlite.STORE + "load_program" if operation == "selection" else None
        calls = {target for node in descendants(entry, stop)
                 for target in node["platform_callees"].values()}
        if missing := phases - calls:
            raise ValueError(f"unverified SQLite restore loan {entry}: {sorted(missing)}")
    loans += (("coffee_db_start", "sqlite3_column_blob"),)
    loans += tuple(("coffee_db_fit_next", target) for target in (
        "sqlite3_bind_text", "sqlite3_bind_int64", "sqlite3_column_int64",
        "sqlite3_column_blob", "sqlite3_column_text"))
    loans += tuple(("coffee_debug_store", target)
                   for target in ("sqlite3_bind_blob", "sqlite3_reset", "sqlite3_clear_bindings"))
    for bridge, target in loans:
        if not any(target in node["platform_callees"].values()
                   for node in descendants(bridge)):
            raise ValueError(f"unverified SQLite loan {bridge} -> {target}")
        result[bridge] = rust["retained_at_callback_bytes"][bridge]
    return result


def _update_guard(rust, entry="coffee_receive_execute"):
    """Charge the full I/O ceiling at each first driver call from Rust.

    Follow the final storage task graph so intermediate Rust and C frames
    (journal selection, write, readback and logging) contribute to the prefix too.
    A callee always has a lower peak than its caller. No recursion is used.
    """
    platform = rust["platform"]
    graph = platform["functions"]
    through_io = {}
    through_worker = {}
    for pc, fn in sorted(graph.items(), key=lambda item: item[1]["peak_bytes"]):
        calls = fn["callees"]
        if fn["name"] in STORAGE_OPERATIONS:
            through_io[pc] = FILE_CAP
        else:
            below = max((through_io.get(child, 0) for child in calls), default=0)
            if below:
                through_io[pc] = fn["frame_bytes"] + below
        if fn["name"] == entry:
            through_worker[pc] = through_io[pc]
        else:
            below = max((through_worker.get(child, 0) for child in calls), default=0)
            if below:
                through_worker[pc] = fn["frame_bytes"] + below
    return through_worker[platform["roots"]["coffee_storage_task"]["address"]]


def verify_shot_depths(rust, read_entry):
    """Rebuild the three shot guards without trusting either reported total.

    The general task walk stops at SQLite. Recover the selected compiler
    and VM frames from ENTRY instructions in the same unmodified image.
    """
    graph = rust["platform"]["functions"]
    owners = {"storage_dispatch", "storage_service", "storage_shot_service",
              "storage_shot_event", "storage_shot_loss", "coffee_storage_take",
              "coffee_storage_deliver", "recover_delivery", "report_delivery",
              "coffee_storage_health", "set_shot_store_health",
              "coffee_db_apply", "coffee_db_fit_begin", "coffee_db_fit_next",
              "storage_shot_query", "coffee_db_query"}
    frames = {}
    addresses = {}
    for key in owners:
        matches = [pc for pc, fn in graph.items() if FUNCTION_MATCHERS[key](fn["name"])]
        if len(matches) != 1:
            raise ValueError(f"unverified shot owner {key}")
        pc = addresses[key] = matches[0]
        frames[key] = graph[pc]["frame_bytes"]
    for caller, callee in CALL_EDGES:
        if caller in owners and callee in owners:
            if addresses[callee] not in graph[addresses[caller]]["callees"]:
                raise ValueError(f"missing shot owner edge {caller} -> {callee}")

    for name in {*SQL_EXECUTE, *THERMAL_FIT_SELECT_PATH, "sqlite3_step"}:
        frames[name] = read_entry(name, FUNCTION_MATCHERS[name])
    for name in ("coffee_db_apply", "coffee_storage_take", "coffee_db_fit_begin",
                 *DEBUG_QUERIES, *HISTORY_QUERIES):
        frames[name] = max(rust["entry_peaks_bytes"][name],
                           rust["retained_at_callback_bytes"][name])
    # Charge the dispatch frame even if a future compiler emits a tail call.
    outer = frames["storage_dispatch"] + frames["storage_service"]
    for key, depth in (("shot event", _shot_event_owner_depth),
                       ("shot loss", _shot_loss_owner_depth),
                       ("shot query", _shot_query_owner_depth)):
        if rust["storage"]["native_depths"][key] != depth(frames, outer):
            raise ValueError(f"incorrect linked storage depth for {key}")


def verify_storage(rust):
    data = rust["storage"]
    reserve = data["reserve_bytes"]
    if data.get("statement_prefix_bytes") != _statement_prefixes(rust):
        raise ValueError("unverified SQLite statement call prefixes")
    owner = rust["retained_at_callback_bytes"]["coffee_storage_task"]
    allocation = rust["platform"]["task_creations"]["coffee_storage_task"]["bytes"]
    safe = allocation - reserve - rust["port_reserve_bytes"] - rust["irq_reserve_bytes"]
    if (owner != data["owner_bytes"] or reserve != 2048
            or data["io_cap_bytes"] != FILE_CAP):
        raise ValueError("unexpected storage reserves or callback prefix")
    for op in STORAGE_OPERATIONS:
        root = rust["platform"]["roots"].get(op, {})
        node = rust["platform"]["functions"].get(root.get("address"), {})
        if node.get("name") != op or not 0 < node.get("peak_bytes", 0) <= FILE_CAP:
            raise ValueError(f"unverified storage operation {op}")
    depths = data["native_depths"]
    if set(depths) != {
        "initial mount", "staging", "mount retry", "database retry", "catalog",
        "resource history", "shot event", "shot loss", "shot query",
        "journal", "update worker", "NVS setup",
    }:
        raise ValueError("missing selected storage paths")
    if depths["update worker"] + owner < _update_guard(rust):
        raise ValueError("missing update driver prefix")
    if depths["journal"] + owner < _update_guard(rust, "coffee_update_mount"):
        raise ValueError("missing update mount prefix")
    for name, native in depths.items():
        depth = owner + native
        if (type(native) is not int or native < 16 or native % 16 or depth > safe
                or rust["selected_task_paths"].get("Storage " + name) != {
                    "depth_bytes": depth, "available_bytes": safe}):
            raise ValueError(f"inconsistent storage budget for {name}")


def _check_elf(elf, toolchain_dir, rust=None):
    if __package__:
        from . import check_telemetry_stack as tasks
    else:
        import check_telemetry_stack as tasks
    nm = toolchain_dir / "xtensa-esp32s3-elf-nm"
    objdump = toolchain_dir / "xtensa-esp32s3-elf-objdump"
    readelf = toolchain_dir / "xtensa-esp32s3-elf-readelf"
    for tool in (nm, objdump, readelf):
        if not tool.is_file():
            raise RuntimeError("Xtensa tool not found: %s" % tool)

    source = read_data_plane_source("storage", "ota")
    source_units = dict(read_data_plane_units("storage", "ota"))
    source_units.update(read_native_units(SHOT_STORE))
    shot_store_source = read_native_source(SHOT_STORE)
    task_bytes, reserve_bytes = _check_source_invariants(source, shot_store_source)

    all_symbols = _parse_symbols(_run([str(nm), "-C", "-S", str(elf)]))
    symbols = _select_symbols(all_symbols)
    initializer_part_symbol = _select_optional_symbol(
        all_symbols, _is_initialize_storage_part_symbol)
    frame_sets = _parse_frames(
        _run([str(readelf), "--debug-dump=frames", str(elf)]))
    frame_sizes = {
        key: _extract_compiled_frame(frame_sets, symbol[0], key)
        for key, symbol in symbols.items()
    }
    optional_sql_symbols = {}
    for name in sorted(OPTIONAL_FUNCTION_SYMBOLS - {"initialize_storage_part"}):
        optional_sql_symbols[name] = _select_optional_symbol(
            all_symbols, FUNCTION_MATCHERS[name])
    optional_sql_frame_failures = []
    for name, symbol in optional_sql_symbols.items():
        frame = 0 if symbol is None else _compiled_frame(frame_sets, symbol, name)
        frame_sizes[name] = frame
        if symbol is not None and frame > OPTIONAL_COMPILED_FRAME_BUDGETS[name]:
            optional_sql_frame_failures.append((
                name, frame, OPTIONAL_COMPILED_FRAME_BUDGETS[name]))
    initializer_part_frame = 0 if initializer_part_symbol is None else \
        _compiled_frame(frame_sets, initializer_part_symbol,
                        "initialize_storage_part")
    frame_budget_failures = list(_frame_budget_failures(frame_sizes))
    optional_part_failure = _initializer_part_frame_failure(
        initializer_part_frame) if initializer_part_symbol is not None else None
    if optional_part_failure is not None:
        frame_budget_failures.append(optional_part_failure)
    frame_budget_failures.extend(optional_sql_frame_failures)
    frame_budget_failures = tuple(frame_budget_failures)

    decoded_source_lines = None
    source_callers = _source_callers()
    caller_edges = {}
    for caller, callee in CALL_EDGES:
        if caller in ("journal_load", "journal_read", "journal_select", "ota_record_valid",
                      "coffee_storage_deliver", "recover_delivery", "report_delivery"):
            # The Rust ABI may schedule argument moves between loading a
            # callee and CALLX8. Resolve the register on all incoming edges.
            address, size, name = symbols[caller]
            body = _run([str(objdump), "-d", "--start-address=%#x" % address,
                         "--stop-address=%#x" % (address + size), str(elf)])
            targets = rust_stack.calls(body, address, size, frame_sizes[caller], name)
            if symbols[callee][0] not in targets:
                raise RuntimeError(f"compiled Rust call missing: {caller} -> {callee}")
            continue
        if caller not in caller_edges:
            caller_edges[caller] = _compiled_call_edges(
                objdump, elf, symbols[caller])
        edges = caller_edges[caller]
        if not _has_function_edge(edges, callee):
            # A linear disassembly can consume a call after Xtensa padding.
            # Re-enter at actual branch destinations before consulting DWARF.
            code = tasks._disassemble_blocks(objdump, elf, symbols[caller])
            edges = tuple(_parse_direct_edges(code)) + tuple(
                ("callx8", target) for target in _parse_indirect_call_targets(
                    code, adjacent_only=True))
        if not _has_function_edge(edges, callee) and caller in source_callers:
            if decoded_source_lines is None:
                decoded_source_lines = _run([
                    str(readelf), "--debug-dump=decodedline", str(elf)])
            call_locations = _source_call_locations_for_edge(
                source_units, caller, callee)
            for actual_source_name, source_line in call_locations:
                edges = tuple(edges) + _source_line_direct_edges(
                    objdump, elf, symbols[caller], decoded_source_lines,
                    actual_source_name, (source_line,))
        _require_direct_call_edge(caller, callee, edges)
        caller_edges[caller] = edges

    initializer_symbols = dict(symbols)
    if initializer_part_symbol is not None:
        initializer_symbols["initialize_storage_part"] = initializer_part_symbol
    for caller, callee in _initializer_call_edges(
            initializer_part_symbol is not None):
        edges = _compiled_call_edges(objdump, elf, initializer_symbols[caller])
        if not any(FUNCTION_MATCHERS[callee](target)
                   for _kind, target in edges):
            raise RuntimeError("compiled direct call edge missing: %s -> %s" %
                               (caller, callee))

    storage_helper_matchers = (
        ("capture", lambda name: "storage_capture" in name),
        ("shot", lambda name: "storage_shot_service" in name),
        ("log", lambda name: "storage_task_log_batch" in name),
        ("resource", lambda name:
            "storage_task_resource_history_batch" in name),
    )
    storage_helpers = tuple(
        _select_optional_symbol(all_symbols, matcher)
        for _label, matcher in storage_helper_matchers)
    if any(symbol is not None for symbol in storage_helpers) and \
            any(symbol is None for symbol in storage_helpers):
        raise RuntimeError("compiled storage scratch helper split is incomplete")
    compiled_storage_helper_frames = None
    if all(symbol is not None for symbol in storage_helpers):
        loop_edges = caller_edges["storage_service"]
        for (label, matcher), helper in zip(storage_helper_matchers,
                                            storage_helpers):
            if not any(matcher(target) for _kind, target in loop_edges):
                raise RuntimeError("compiled storage loop does not call %s helper" %
                                   label)
        compiled_storage_helper_frames = tuple(
            _compiled_frame(frame_sets, helper,
                            "storage_task_%s_batch" % label)
            for (label, _matcher), helper in zip(storage_helper_matchers,
                                                 storage_helpers))

    router = _select_optional_symbol(
        all_symbols, _is_process_ota_dispatcher_symbol)
    if router is None:
        raise RuntimeError("OTA router is missing from the ELF")
    loop_edges = _compiled_call_edges(objdump, elf, symbols["storage_service"])
    _require_direct_call_edge("storage_service", "process_ota_command", loop_edges)
    router_frame = _compiled_frame(frame_sets, router, "process_ota_command")

    journal_path_frames = tuple(
        frame_sizes[key] for key in (
            "coffee_update_mount", "journal_load", "journal_read", "journal_select",
            "ota_record_valid", "ota_record_crc32"))

    initializer_part_present = initializer_part_symbol is not None
    startup_path = _initializer_path(STARTUP_PATH, initializer_part_present)
    retry_mount_path = _initializer_path(RETRY_MOUNT_PATH,
                                         initializer_part_present)

    # Callers in the combined gate pass the freshly decoded graph in
    # memory. Running this tool independently requires the same evidence.
    if rust is None:
        rust = {}
        rust_stack.check(objdump, elf, all_symbols, frame_sets, rust)
        tasks.verify_port_layout(objdump, elf, all_symbols)
    prefixes = _statement_prefixes(rust)
    # This prefix already includes the Rust entry frame. Reuse its
    # maximum across open, migration, statement preparation and restore.
    frame_sizes["coffee_db_start"] = prefixes["coffee_db_start"]
    owner = rust["retained_at_callback_bytes"]["coffee_storage_task"]
    table = tasks._select_symbol(all_symbols, "storage driver",
                                 lambda name: name.endswith("::storage_driver"))
    tasks._verify_callbacks(objdump, elf, table, [symbols["storage_dispatch"][0], 0])
    # Charge all retained Rust frames on every return through this driver.
    frame_sizes["storage_dispatch"] += owner
    # Charge all live Rust frames at the deepest platform transition,
    # including network setup, join, and release of the final block.
    for name in ("coffee_receive_execute", "coffee_update_mount",
                 "coffee_storage_take", "coffee_db_fit_begin"):
        frame_sizes[name] = max(rust["entry_peaks_bytes"][name],
                                rust["retained_at_callback_bytes"][name])
    for entry in ("coffee_db_apply", *DEBUG_QUERIES, *HISTORY_QUERIES):
        frame_sizes[entry] = max(prefixes[entry], rust["entry_peaks_bytes"][entry])

    def selected_path_depth(path):
        return sum(initializer_part_frame if key == "initialize_storage_part" else
                   frame_sizes[key] for key in path)

    startup_depth = selected_path_depth(startup_path)
    staging_path = STAGING_PREPARE_PATH
    staging_prepare_depth = _max_compiled_path_depth(frame_sizes, (staging_path,))
    retry_mount_depth = selected_path_depth(retry_mount_path)
    retry_store_depth = sum(frame_sizes[key] for key in RETRY_STORE_PATH)
    port = tasks.FIXED_PORT_RESERVE_BYTES + tasks.MINIMUM_IRQ_ADMISSION_BYTES
    safe_depth = task_bytes - reserve_bytes - port
    task_loop_edges = _compiled_call_edges(objdump, elf, symbols["storage_dispatch"])
    task_loop_kind = next(
        kind for kind, target in task_loop_edges
        if FUNCTION_MATCHERS["storage_service"](target))
    steady_outer_depth = frame_sizes["storage_service"]
    if task_loop_kind not in ("j", "j.l"):
        steady_outer_depth += frame_sizes["storage_dispatch"]
    poc_nvs_initialization_depths = _usb_ota_poc_nvs_initialization_depths(
        frame_sizes["storage_dispatch"], steady_outer_depth, frame_sizes,
        initializer_part_frame)

    initializer_frame_depth = frame_sizes["initialize_storage"] + \
        initializer_part_frame

    catalog_owner_depths = (
        ("startup", frame_sizes["storage_dispatch"] +
         initializer_frame_depth + frame_sizes["refresh_catalog"]),
        ("mount retry", steady_outer_depth +
         initializer_frame_depth + frame_sizes["refresh_catalog"]),
        ("capture rollover", steady_outer_depth +
         frame_sizes["storage_capture"] + frame_sizes["refresh_catalog"]),
        ("log request", steady_outer_depth +
         frame_sizes["storage_task_log_batch"] + frame_sizes["refresh_catalog"]),
    )
    catalog_owner_depth = max(depth for _name, depth in catalog_owner_depths)
    resource_history_owner_depth = _resource_history_guarded_depth(
        frame_sizes, steady_outer_depth)
    # Keep both driver frames in the shot guards even on a tail jump.
    shot_outer = frame_sizes["storage_dispatch"] + frame_sizes["storage_service"]
    shot_event_owner_depth = _shot_event_owner_depth(frame_sizes, shot_outer)
    shot_loss_owner_depth = _shot_loss_owner_depth(frame_sizes, shot_outer)
    shot_query_owner_depth = _shot_query_owner_depth(frame_sizes, shot_outer)
    shot_owner_depth = max(shot_event_owner_depth, shot_loss_owner_depth, shot_query_owner_depth)

    journal_decode_depth = _journal_decode_depth(
        frame_sizes["journal_read"], frame_sizes["journal_select"],
        frame_sizes["ota_record_valid"], frame_sizes["ota_record_crc32"])
    # The mount peak already includes load, read, selection and CRC.
    # Check that fact independently, then add the largest file adapter
    # and the full driver ceiling at the deepest possible Rust frame.
    roots = rust["entry_peaks_bytes"]
    journal_decode_depth = max(journal_decode_depth,
        frame_sizes["journal_read"] + roots["coffee_ota_record_valid"],
        rust["functions"][hex(symbols["journal_select"][0])]["peak_bytes"])
    if frame_sizes["journal_load"] + journal_decode_depth > roots["coffee_update_mount"]:
        raise ValueError("journal validation exceeds the linked mount prefix")
    journal_io = _journal_guarded_depth((
        frame_sizes["coffee_update_mount"],
        max(frame_sizes[name] for name in rust_stack.JOURNAL_READ)))
    mount_journal_depth = (max(steady_outer_depth, frame_sizes["storage_dispatch"])
                           + initializer_frame_depth + journal_io)

    update_depths = _update_storage_depths(
        (steady_outer_depth, router_frame), frame_sizes,
        # Provisioning can also reach the USB record validator.
        io_allowance=max(FILE_CAP, rust_stack.MAX_INTERNAL_BYTES))

    if "platform" in rust:
        mount_journal_depth = max(mount_journal_depth, _update_guard(rust, "coffee_update_mount"))
        update_depths["update worker"] = max(update_depths["update worker"], _update_guard(rust))
    known_depth = max(startup_depth, staging_prepare_depth,
                      retry_mount_depth, retry_store_depth,
                      mount_journal_depth, resource_history_owner_depth,
                      *poc_nvs_initialization_depths.values(),
                      *update_depths.values())
    all_guarded_depth = max(known_depth, catalog_owner_depth, shot_owner_depth)
    depths = {
        "initial mount": startup_depth, "staging": staging_prepare_depth,
        "mount retry": retry_mount_depth, "database retry": retry_store_depth,
        "catalog": catalog_owner_depth, "resource history": resource_history_owner_depth,
        "shot event": shot_event_owner_depth, "shot loss": shot_loss_owner_depth,
        "shot query": shot_query_owner_depth,
        "journal": mount_journal_depth, "update worker": max(update_depths.values()),
        "NVS setup": max(poc_nvs_initialization_depths.values()),
    }
    if max(depths.values()) != all_guarded_depth:
        raise RuntimeError("missing storage owner path")
    rust["storage"] = {
        "owner_bytes": owner, "reserve_bytes": reserve_bytes,
        "io_cap_bytes": FILE_CAP, "statement_prefix_bytes": prefixes,
        "native_depths": {name: depth - owner for name, depth in depths.items()},
    }
    paths = rust.setdefault("selected_task_paths", {})
    for name, depth in depths.items():
        paths["Storage " + name] = {"depth_bytes": depth, "available_bytes": safe_depth}
    print("Rust storage task retains %d B across driver calls" % owner)
    print("Compiled storage-task startup and OTA path checks for %s" % elf)
    for key in startup_path:
        if key == "initialize_storage_part":
            print("  %-25s %4d B  %s" %
                  (key, initializer_part_frame, initializer_part_symbol[2]))
        else:
            print("  %-25s %4d B  %s" %
                  (key, frame_sizes[key], symbols[key][2]))
    print("  initializer topology: %s" %
          ("outlined part" if initializer_part_present else "direct"))
    print("  initial SQLite depth: %d B" % startup_depth)
    print("  cached TEMP statement compilation depth: %d B" %
          staging_prepare_depth)
    print("  SQLite open owner retains up to %d B before driver calls" %
          prefixes["coffee_db_start"])
    print("  mount-retry SQLite depth (wrapper+loop conservative): %d B" %
          retry_mount_depth)
    print("  store-retry SQLite depth (wrapper+loop conservative): %d B" %
          retry_store_depth)
    print("  worst guarded startup/OTA depth: %d B" % known_depth)
    print("  configured stack:   %d B" % task_bytes)
    print("  required reserve:   %d B plus %d B for the port and interrupts" % (reserve_bytes, port))
    print("  safe depth limit:   %d B" % safe_depth)
    print("  steady loop outer frames: %d B (tail transfer=%s; deeper calls excluded)" %
          (steady_outer_depth, task_loop_kind in ("j", "j.l")))
    print("  catalog compiled owner chains (filesystem descent excluded): %s" %
          ", ".join("%s=%d B" % item for item in catalog_owner_depths))
    print("  resource-history guarded storage path: %d B (includes bounded SD I/O allowance)" %
          resource_history_owner_depth)
    print("  shot event SQL owner-chain depth: %d B "
          "(prepared-query and finalization transaction frames included)" %
          shot_event_owner_depth)
    print("  shot loss owner-chain depth: %d B (snapshot and staged cleanup including SQL)" %
          shot_loss_owner_depth)
    print("  shot query/error owner-chain max: %d B" %
          shot_query_owner_depth)
    print("  shot event/loss/query/error owner-chain max: %d B" % shot_owner_depth)
    print("  worst checked path depth: %d B" % all_guarded_depth)
    print("  selected compiled frame budgets: bindings=%d B, shot helpers=%d B, catalog=%d B" %
          (COMPILED_FRAME_BUDGETS["coffee_uart_control_poll"],
           COMPILED_FRAME_BUDGETS["storage_shot_event"],
           COMPILED_FRAME_BUDGETS["refresh_catalog"]))
    print("  brew status/command/boxing frames: %d/%d/%d B" %
          (frame_sizes["coffee_uart_brew_status"],
           frame_sizes["brew_issue_command"], frame_sizes["brew_status_object"]))
    if compiled_storage_helper_frames is not None:
        print("  returned-before-OTA queue helper frames: capture=%d shot=%d log=%d resource=%d B" %
              compiled_storage_helper_frames)
    else:
        print("  legacy ELF retains queue scratch in storage_service")
    print("  storage driver cap: %d B" % FILE_CAP)
    print("  guarded mount journal depth: %d B" % mount_journal_depth)
    print("  guarded update paths: %s" %
          ", ".join("%s=%d B" % item for item in update_depths.items()))
    print("  guarded dual-slot POC NVS initialization paths: %s" %
          ", ".join("%s=%d B" % item
                    for item in poc_nvs_initialization_depths.items()))
    print("  fresh journal/CRC compiled frames (individual, not a summed path): "
          "load=%d load-detail=%d read=%d select=%d validate=%d crc=%d B" %
          journal_path_frames)
    if mount_journal_depth > safe_depth:
        print("FAIL: mount journal path exceeds reserve budget by %d B" %
              (mount_journal_depth - safe_depth))
        return 1
    if resource_history_owner_depth > safe_depth:
        print("FAIL: resource-history path exceeds reserve budget by %d B" %
              (resource_history_owner_depth - safe_depth))
        return 1
    for path_name, path_depth in update_depths.items():
        if path_depth > safe_depth:
            print("FAIL: %s path exceeds reserve budget by %d B" %
                  (path_name, path_depth - safe_depth))
            return 1
    for path_name, path_depth in poc_nvs_initialization_depths.items():
        if path_depth > safe_depth:
            print("FAIL: %s path exceeds reserve budget by %d B" %
                  (path_name, path_depth - safe_depth))
            return 1
    if steady_outer_depth > task_bytes:
        print("FAIL: steady task+loop frames exceed stack capacity by %d B" %
              (steady_outer_depth - task_bytes))
        return 1
    if known_depth > safe_depth:
        print("FAIL: known path exceeds the reserve budget by %d B" %
              (known_depth - safe_depth))
        return 1
    if all_guarded_depth > safe_depth:
        print("FAIL: storage owner path exceeds the reserve budget by %d B" %
              (all_guarded_depth - safe_depth))
        return 1
    if catalog_owner_depth > safe_depth or shot_owner_depth > safe_depth:
        print("FAIL: compiled storage owner-chain frames exceed the reserve")
        return 1
    if frame_budget_failures:
        for name, frame, budget in frame_budget_failures:
            print("FAIL: %s frame is %d B; budget is %d B" %
                  (name, frame, budget))
        return 1
    print("PASS: guarded paths retain at least %d B" %
          (task_bytes - port - all_guarded_depth))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="linked Xtensa firmware ELF")
    parser.add_argument("--toolchain-dir", type=Path, required=True,
                        help="directory containing xtensa-esp32s3-elf-nm/objdump/readelf")
    args = parser.parse_args(argv)
    try:
        return _check_elf(args.elf, args.toolchain_dir)
    except (OSError, RuntimeError) as exc:
        print("ERROR: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
