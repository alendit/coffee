"""Read and validate the controller's rollback-safe startup NVS records."""
import json


SCHEMA_VERSION = 2
NVS_NAMESPACE = "coffee_startup"
NVS_KEYS = ("current", "prior")
MAX_RECORD_BYTES = 1536

REMOTE_READ_CODE_TEMPLATE = r'''import esp32
import json

key = __STARTUP_KEY__
result = {"status": "ok", "key": key}
try:
    nvs = esp32.NVS(__STARTUP_NAMESPACE__)
except OSError as exc:
    result = {"status": "error", "key": key, "error": str(exc)}
else:
    try:
        buffer = bytearray(1536)
        length = nvs.get_blob(key, buffer)
        raw = bytes(buffer[:length]).decode("utf-8")
        result["record"] = {"status": "present", "raw": raw}
    except OSError as exc:
        message = str(exc)
        code = exc.args[0] if exc.args else None
        # Pinned ESP-IDF ESP_ERR_NVS_NOT_FOUND is 0x1102; MicroPython's
        # check_esp_err_ maps it to -4354 when it cannot allocate the name.
        missing = ("ESP_ERR_NVS_NOT_FOUND" in message or
                   code in (-0x1102, 0x1102))
        result["record"] = {
            "status": "missing" if missing else "error",
            "error": message,
        }
print(json.dumps(result))
'''


_REQUIRED_FIELDS = {
    "schema_version", "sequence", "firmware_version", "release_id",
    "reset_reason", "stage", "task", "status", "stage_status", "error",
    "internal_heap_free_bytes", "internal_heap_min_free_bytes",
    "internal_heap_largest_block_bytes", "psram_heap_free_bytes",
    "task_stack_high_water_bytes", "startup_min_stack_high_water_bytes",
    "diagnostic_write_failures", "diagnostic_error", "participants",
}
_PARTICIPANT_NAMES = ("main", "storage", "telemetry", "touch", "display", "target")


def _decode_record(value):
    if not isinstance(value, dict) or value.get("status") != "present":
        if isinstance(value, dict) and value.get("status") in ("missing", "error"):
            return value
        return {"status": "error", "error": "NVS record result is malformed"}
    raw = value.get("raw")
    if not isinstance(raw, str) or len(raw.encode("utf-8")) > MAX_RECORD_BYTES:
        return {"status": "corrupt", "error": "NVS record size or type is invalid"}
    try:
        record = json.loads(raw)
    except (TypeError, ValueError) as exc:
        return {"status": "corrupt", "error": str(exc)[:160]}
    if not isinstance(record, dict):
        return {"status": "corrupt", "error": "NVS record must be an object"}
    version = record.get("schema_version")
    if not isinstance(version, int) or isinstance(version, bool):
        return {"status": "corrupt", "error": "schema_version is invalid"}
    if version != SCHEMA_VERSION:
        return {"status": "unsupported", "schema_version": version,
                "record": record}
    if not _REQUIRED_FIELDS.issubset(record):
        return {"status": "corrupt", "error": "required record fields are missing"}
    integer_fields = (
        "sequence", "reset_reason", "internal_heap_free_bytes",
        "internal_heap_min_free_bytes", "internal_heap_largest_block_bytes",
        "psram_heap_free_bytes", "task_stack_high_water_bytes",
        "startup_min_stack_high_water_bytes", "diagnostic_write_failures",
    )
    string_fields = (
        "firmware_version", "release_id", "stage", "task", "status",
        "stage_status", "error", "error_stage", "error_task",
        "diagnostic_error",
    )
    if any(not isinstance(record.get(field), int) or
           isinstance(record.get(field), bool) or record.get(field) < 0
           for field in integer_fields) or \
            any(not isinstance(record.get(field), str) for field in string_fields):
        return {"status": "corrupt", "error": "record field types are invalid"}
    if len(record["release_id"]) != 64 or any(
            char not in "0123456789abcdef" for char in record["release_id"]):
        return {"status": "corrupt", "error": "release_id is invalid"}
    participants = record.get("participants")
    if not isinstance(participants, list) or len(participants) != len(
            _PARTICIPANT_NAMES):
        return {"status": "corrupt", "error": "participants are invalid"}
    decoded_participants = {}
    for item in participants:
        if not isinstance(item, list) or len(item) != 6:
            return {"status": "corrupt", "error": "participant entry is invalid"}
        name, sequence, stage, status, high_water, minimum = item
        if name not in _PARTICIPANT_NAMES or name in decoded_participants or \
                not isinstance(sequence, int) or isinstance(sequence, bool) or \
                sequence < 0 or not isinstance(stage, str) or \
                not isinstance(status, str) or \
                not isinstance(high_water, int) or isinstance(high_water, bool) or \
                not isinstance(minimum, int) or isinstance(minimum, bool):
            return {"status": "corrupt", "error": "participant fields are invalid"}
        decoded_participants[name] = {
            "sequence": sequence,
            "stage": stage,
            "status": status,
            "stack_high_water_bytes": None if sequence == 0 else high_water,
            "min_stack_high_water_bytes": None if sequence == 0 else minimum,
        }
    if set(decoded_participants) != set(_PARTICIPANT_NAMES):
        return {"status": "corrupt", "error": "participant names are incomplete"}
    record["participants"] = decoded_participants
    optional_integers = {
        "startup_elapsed_ms": ("elapsed_ms", "startup_elapsed_ms"),
        "trial_active": ("trial", "trial_active"),
        "poc_trial_generation": ("poc_generation", "poc_trial_generation"),
        "poc_candidate_slot": ("poc_slot", "poc_candidate_slot"),
    }
    for output_name, keys in optional_integers.items():
        value = next((record[key] for key in keys if key in record), None)
        if value is not None and (not isinstance(value, int) or
                                  isinstance(value, bool) or value < 0):
            return {"status": "corrupt",
                    "error": "%s is invalid" % output_name}
        record[output_name] = value
    trial_active = record["trial_active"]
    trial_generation = record["poc_trial_generation"]
    candidate_slot = record["poc_candidate_slot"]
    if (trial_active is not None and trial_active not in (0, 1)) or \
            (candidate_slot is not None and
             candidate_slot not in (0, 1, 255, 0xFFFFFFFF)) or \
            (trial_generation not in (None, 0) and
             (trial_active != 1 or candidate_slot not in (0, 1))):
        return {"status": "corrupt", "error": "early trial fields are inconsistent"}
    if candidate_slot in (255, 0xFFFFFFFF):
        record["poc_candidate_slot"] = None
    transaction_id = record.get(
        "candidate_tx", record.get("candidate_transaction_id"))
    if transaction_id is not None and (not isinstance(transaction_id, str) or
            len(transaction_id) not in (0, 64) or any(
                char not in "0123456789abcdef" for char in transaction_id)):
        return {"status": "corrupt", "error": "candidate_transaction_id is invalid"}
    record["candidate_transaction_id"] = transaction_id
    payload_path = record.get(
        "payload_path", record.get("release_payload_path"))
    if payload_path is not None and payload_path not in (
            "unobserved", "cold", "cache_hit"):
        return {"status": "corrupt", "error": "release_payload_path is invalid"}
    record["release_payload_path"] = payload_path
    return {"status": "ok", "record": record}


def remote_read_code(key):
    if key not in NVS_KEYS:
        raise ValueError("startup diagnostic key is unsupported")
    return REMOTE_READ_CODE_TEMPLATE.replace(
        "__STARTUP_NAMESPACE__", json.dumps(NVS_NAMESPACE)).replace(
            "__STARTUP_KEY__", json.dumps(key))


def decode_workspace_result(result, expected_key):
    """Decode one generic workspace execution receipt without changing NVS."""
    if not isinstance(result, dict) or result.get("status") != "ok":
        return {"status": "error", "error": result}
    if result.get("output_truncated"):
        return {"status": "error", "error": "workspace output was truncated"}
    output = result.get("output")
    if not isinstance(output, str):
        return {"status": "error", "error": "workspace output is missing"}
    try:
        payload = json.loads(output.strip())
    except (TypeError, ValueError) as exc:
        return {"status": "error", "error": "workspace JSON is invalid: %s" % exc}
    if not isinstance(payload, dict):
        return {"status": "error", "error": "workspace payload must be an object"}
    if payload.get("key") != expected_key:
        return {"status": "error", "error": "workspace key did not match"}
    if payload.get("status") != "ok":
        return {"status": "error", "error": payload.get("error", payload)}
    return _decode_record(payload.get("record"))


def read_startup_diagnostics(client, namespace_exists=False):
    """Read only after an explicit attestation of the existing NVS namespace.

    The pinned MicroPython `esp32.NVS(name)` constructor opens read-write and
    may create a missing namespace, so the generic fallback is opt-in.
    """
    if not namespace_exists:
        return {"status": "unsupported", "reason": "namespace_existence_unknown",
                "message": (
                    "No remote read was issued. The pinned MicroPython NVS "
                    "constructor opens read-write and can create a missing "
                    "namespace; pass --namespace-exists only after verifying "
                    "coffee_startup already exists.")}
    return {"status": "ok", "records": {
        key: decode_workspace_result(client.execute(remote_read_code(key)), key)
        for key in NVS_KEYS
    }}
